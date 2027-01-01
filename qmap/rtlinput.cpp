// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "rtlinput.h"
#include "FlexBands.h"
#include "sdrwindow.h"

#include <QCoreApplication>
#include <QDir>
#include <QLibrary>
#include <QStringList>
#include <QMetaObject>
#include <QTimer>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <thread>

namespace {

// ---------------------------------------------------------------- librtlsdr, loaded at run time
struct rtlsdr_dev;
using ReadCb = void (*)(unsigned char* buf, uint32_t len, void* ctx);

struct Api {
  uint32_t    (*get_device_count)() = nullptr;
  int         (*get_device_usb_strings)(uint32_t, char*, char*, char*) = nullptr;
  int         (*open)(rtlsdr_dev**, uint32_t) = nullptr;
  int         (*close)(rtlsdr_dev*) = nullptr;
  int         (*set_center_freq)(rtlsdr_dev*, uint32_t) = nullptr;
  int         (*set_sample_rate)(rtlsdr_dev*, uint32_t) = nullptr;
  int         (*set_tuner_gain_mode)(rtlsdr_dev*, int) = nullptr;
  int         (*set_tuner_gain)(rtlsdr_dev*, int) = nullptr;
  int         (*get_tuner_gains)(rtlsdr_dev*, int*) = nullptr;
  int         (*set_agc_mode)(rtlsdr_dev*, int) = nullptr;
  int         (*set_direct_sampling)(rtlsdr_dev*, int) = nullptr;
  int         (*reset_buffer)(rtlsdr_dev*) = nullptr;
  int         (*read_async)(rtlsdr_dev*, ReadCb, void*, uint32_t, uint32_t) = nullptr;
  int         (*cancel_async)(rtlsdr_dev*) = nullptr;
  int         (*set_bias_tee)(rtlsdr_dev*, int) = nullptr;   // optional: librtlsdr 0.6 and later
  QString     problem;     // empty = all resolved
  QString     path;        // where it came from
};

template <typename F> bool bind(F& fn, void* p) { fn = reinterpret_cast<F>(p); return p != nullptr; }

Api load()
{
  Api a;
  // Where a user's librtlsdr can be: next to wsmap (an installer that ships
  // it), on the PATH (MSYS2's mingw-w64-x86_64-rtl-sdr), or the RTL-SDR RX
  // Bridge's own copy - every bridge user already has one.
  std::function<void*(const char*)> resolve;
#ifdef Q_OS_WIN
  const QString app = QCoreApplication::applicationDirPath();
  const QString pf = qEnvironmentVariable("ProgramFiles", QStringLiteral("C:/Program Files"));
  const QStringList tries {app + "/rtlsdr.dll", app + "/librtlsdr.dll",
                           QStringLiteral("librtlsdr.dll"), QStringLiteral("rtlsdr.dll"),
                           pf + "/RTL-SDR RX Bridge/rtlsdr.dll"};
  HMODULE h = nullptr;
  for (const QString& t : tries) {
    const std::wstring w = QDir::toNativeSeparators(t).toStdWString();
    // An absolute path loads its own dependencies (libusb) from its folder.
    h = t.contains('/') ? LoadLibraryExW(w.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH)
                        : LoadLibraryW(w.c_str());
    if (h) { a.path = t; break; }
  }
  if (!h) { a.problem = QStringLiteral("the RTL-SDR library (rtlsdr.dll) was not found"); return a; }
  resolve = [h](const char* n) { return reinterpret_cast<void*>(GetProcAddress(h, n)); };
#else
  static QLibrary lib;
  const QStringList tries {QStringLiteral("rtlsdr"), QStringLiteral("/opt/homebrew/lib/librtlsdr.dylib"),
                           QStringLiteral("/usr/local/lib/librtlsdr.dylib")};
  bool loaded = false;
  for (const QString& t : tries) {
    lib.setFileName(t);
    if (lib.load()) { loaded = true; a.path = lib.fileName(); break; }
    // Without librtlsdr-dev there is no plain librtlsdr.so: Ubuntu 24.04 /
    // Mint 22 ship librtlsdr.so.2 (rtl-sdr 2.x), older ones librtlsdr.so.0.
    for (int v : {2, 0}) {
      lib.setFileNameAndVersion(t, v);
      if (lib.load()) { loaded = true; a.path = lib.fileName(); break; }
    }
    if (loaded) break;
  }
  if (!loaded) { a.problem = QStringLiteral("the RTL-SDR library (librtlsdr) was not found"); return a; }
  resolve = [](const char* n) { return reinterpret_cast<void*>(lib.resolve(n)); };
#endif
  const bool ok =
      bind(a.get_device_count,       resolve("rtlsdr_get_device_count")) &&
      bind(a.get_device_usb_strings, resolve("rtlsdr_get_device_usb_strings")) &&
      bind(a.open,                   resolve("rtlsdr_open")) &&
      bind(a.close,                  resolve("rtlsdr_close")) &&
      bind(a.set_center_freq,        resolve("rtlsdr_set_center_freq")) &&
      bind(a.set_sample_rate,        resolve("rtlsdr_set_sample_rate")) &&
      bind(a.set_tuner_gain_mode,    resolve("rtlsdr_set_tuner_gain_mode")) &&
      bind(a.set_tuner_gain,         resolve("rtlsdr_set_tuner_gain")) &&
      bind(a.get_tuner_gains,        resolve("rtlsdr_get_tuner_gains")) &&
      bind(a.set_agc_mode,           resolve("rtlsdr_set_agc_mode")) &&
      bind(a.set_direct_sampling,    resolve("rtlsdr_set_direct_sampling")) &&
      bind(a.reset_buffer,           resolve("rtlsdr_reset_buffer")) &&
      bind(a.read_async,             resolve("rtlsdr_read_async")) &&
      bind(a.cancel_async,           resolve("rtlsdr_cancel_async"));
  if (!ok) a.problem = QStringLiteral("%1 lacks a function WS-MAP needs").arg(a.path);
  bind(a.set_bias_tee, resolve("rtlsdr_set_bias_tee"));
  return a;
}

const Api& api() { static const Api a = load(); return a; }

constexpr uint64_t kDirectBelowHz = 25000000;   // Q-branch direct sampling under 25 MHz

}  // namespace

// ---------------------------------------------------------------- RtlInput
struct RtlInput::Impl {
  RtlInput*    q = nullptr;
  rtlsdr_dev*  dev = nullptr;
  std::thread  reader;
  QTimer*      retry = nullptr;
  QString      serial;
  int          gain = -1;              // tenths of a dB, < 0 = AGC
  bool         dsAuto = true;
  int          dsMode = -1;            // what the dongle is set to
  uint64_t     dial = 0;               // WS's dial
  uint64_t     fixedCentre = 0;        // setCenter(): the window here, not by the band rule
  int          biasTee = -1;           // setBiasTee(): 1 on, 0 off, -1 leave it
  QString      levelText;              // "level -40 dB" once setLevelDb() was called
  SdrWindow    window;

  Impl(int outRate, int pairs) : window(10.0f, outRate, pairs) {}

  void openNow();
  void closeNow();
  void retune();
  static void onRead(unsigned char* buf, uint32_t len, void* ctx)
  {
    static_cast<Impl*>(ctx)->window.pushU8(buf, len);
  }
};

QString RtlInput::libraryProblem() { return api().problem; }

QList<RtlInput::Dongle> RtlInput::dongles()
{
  QList<Dongle> out;
  const Api& a = api();
  if (!a.problem.isEmpty()) return out;
  const uint32_t count = a.get_device_count();
  for (uint32_t i = 0; i < count; ++i) {
    char man[256] = {0}, prod[256] = {0}, ser[256] = {0};
    a.get_device_usb_strings(i, man, prod, ser);
    Dongle d;
    d.index = int(i);
    d.serial = QString::fromLatin1(ser).trimmed();
    QString label = QStringLiteral("%1 %2").arg(QString::fromLatin1(man).trimmed(),
                                                QString::fromLatin1(prod).trimmed()).trimmed();
    if (label.isEmpty()) label = QStringLiteral("RTL2832U");
    if (!d.serial.isEmpty()) label += QStringLiteral("  SN ") + d.serial;
    d.label = label;
    out << d;
  }
  return out;
}

QList<int> RtlInput::gainSteps()
{
  return {0, 9, 14, 27, 37, 77, 87, 125, 144, 157, 166, 197, 207, 229, 254, 280, 297,
          328, 338, 364, 372, 386, 402, 421, 434, 439, 445, 480, 496};
}

RtlInput::RtlInput(QObject* parent, int outRate, int pairs) : QObject(parent), d(new Impl(outRate, pairs))
{
  d->q = this;
  d->retry = new QTimer(this);
  d->retry->setSingleShot(true);
  connect(d->retry, &QTimer::timeout, this, [this] { d->openNow(); });
}

RtlInput::~RtlInput()
{
  d->closeNow();
  delete d;
}

void RtlInput::start(const QString& serial, int gainTenthsDb, bool directSamplingAuto, quint64 startDialHz,
                     double ppm)
{
  d->window.setPpm(ppm);
  d->serial = serial.trimmed();
  d->gain = gainTenthsDb;
  d->dsAuto = directSamplingAuto;
  d->dial = startDialHz ? startDialHz : 14074000;
  d->openNow();
}

void RtlInput::setDial(quint64 hz)
{
  if (!hz) return;
  QMetaObject::invokeMethod(this, [this, hz] {
    if (hz == d->dial) return;
    d->dial = hz;
    if (d->dev) d->retune();
  }, Qt::AutoConnection);
}

void RtlInput::setCenter(quint64 hz)
{
  if (!hz) return;
  QMetaObject::invokeMethod(this, [this, hz] {
    if (hz == d->fixedCentre) return;
    d->fixedCentre = hz;
    if (d->dev) d->retune();
  }, Qt::AutoConnection);
}

void RtlInput::setLevelDb(double db)
{
  d->window.setGain(float(std::pow(10.0, db / 20.0)));
  QMetaObject::invokeMethod(this, [this, db] {
    d->levelText = QStringLiteral(", level %1 dB").arg(db, 0, 'f', 0);
  }, Qt::AutoConnection);
}

void RtlInput::setBiasTee(bool on) { d->biasTee = on ? 1 : 0; }

int RtlInput::pop(char* buf, int maxBytes) { return d->window.pop(buf, maxBytes); }

void RtlInput::Impl::openNow()
{
  const Api& a = api();
  if (!a.problem.isEmpty()) {
    emit q->status(QStringLiteral("RTL-SDR: ") + a.problem);
    return;
  }
  const QList<Dongle> all = RtlInput::dongles();
  int index = -1;
  QString name;
  for (const Dongle& g : all)
    if (serial.isEmpty() || g.serial == serial) { index = g.index; name = g.label; break; }
  if (index < 0) {
    emit q->status(serial.isEmpty() ? QStringLiteral("RTL-SDR: no dongle found - retrying in 5 s")
                                    : QStringLiteral("RTL-SDR: dongle SN %1 not found - retrying in 5 s").arg(serial));
    retry->start(5000);
    return;
  }
  if (a.open(&dev, uint32_t(index)) != 0 || !dev) {
    dev = nullptr;
    emit q->status(QStringLiteral("RTL-SDR: %1 could not be opened (in use by another program, or no WinUSB "
                                  "driver - install it with Zadig) - retrying in 5 s").arg(name));
    retry->start(5000);
    return;
  }
  a.set_sample_rate(dev, uint32_t(window.captureRate()));
  a.set_agc_mode(dev, 0);
  if (gain < 0) {
    a.set_tuner_gain_mode(dev, 0);
  } else {
    a.set_tuner_gain_mode(dev, 1);
    int g[64] = {0};
    const int count = std::min(a.get_tuner_gains(dev, nullptr), 64);
    a.get_tuner_gains(dev, g);
    int best = gain;
    for (int i = 0; i < count; ++i)
      if (i == 0 || std::abs(g[i] - gain) < std::abs(best - gain)) best = g[i];
    a.set_tuner_gain(dev, best);
  }
  QString bias;
  if (biasTee >= 0) {
    if (!a.set_bias_tee) bias = QStringLiteral(", this librtlsdr cannot switch the bias-tee");
    else if (a.set_bias_tee(dev, biasTee) != 0) bias = QStringLiteral(", the dongle has no bias-tee");
    else bias = biasTee ? QStringLiteral(", bias-tee ON") : QString();
  }
  dsMode = -1;
  window.setCentre(0);
  retune();
  a.reset_buffer(dev);
  window.clear();
  rtlsdr_dev* const dv = dev;
  reader = std::thread([this, dv] {
    api().read_async(dv, &Impl::onRead, this, 0, 0);
    // Returns on cancel_async (closing) or when the dongle went away.
    QMetaObject::invokeMethod(q, [this] {
      if (!dev) return;                  // closed on purpose
      emit q->status(QStringLiteral("RTL-SDR: the dongle stopped streaming - reopening in 5 s"));
      closeNow();
      emit q->deviceChanged(QString());
      retry->start(5000);
    }, Qt::QueuedConnection);
  });
  emit q->deviceChanged(name);
  emit q->status(QStringLiteral("RTL-SDR: streaming %1, %2 kHz window, gain %3, correction %4 ppm%5%6")
                     .arg(name).arg(window.outRate() / 1000)
                     .arg(gain < 0 ? QStringLiteral("AGC") : QStringLiteral("%1 dB").arg(gain / 10.0, 0, 'f', 1))
                     .arg(ppmText(window)).arg(levelText, bias));
}

void RtlInput::Impl::closeNow()
{
  rtlsdr_dev* const dv = dev;
  dev = nullptr;
  if (dv) api().cancel_async(dv);
  if (reader.joinable()) reader.join();
  if (dv) api().close(dv);
}

// Put the window where the band rule says for WS's dial (or on the fixed
// centre); the LO goes below it by the window's shift, so the NCO shift never
// changes - only the LO and the label do.
void RtlInput::Impl::retune()
{
  const uint64_t c = fixedCentre ? fixedCentre : window.centreFor(dial);
  if (c == window.centre() && dsMode >= 0) return;
  const uint64_t lo = window.loFor(c);
  const int ds = (dsAuto && lo < kDirectBelowHz) ? 2 : 0;
  if (ds != dsMode) {
    api().set_direct_sampling(dev, ds);
    dsMode = ds;
  }
  api().set_center_freq(dev, uint32_t(lo));
  window.setCentre(c);
  if (fixedCentre) {
    emit q->status(QStringLiteral("RTL-SDR: window %1 MHz, LO %2 MHz%3")
                       .arg(c / 1e6, 0, 'f', 3).arg(lo / 1e6, 0, 'f', 3)
                       .arg(ds ? QStringLiteral(", direct sampling") : QString()));
    return;
  }
  const flexbands::Band* b = flexbands::bandFor(dial);
  const QString why = b && c == flexbands::autoCentre(*b, window.outRate())
                          ? QStringLiteral("%1 band start").arg(b->name) : QStringLiteral("dial");
  emit q->status(QStringLiteral("RTL-SDR: window %1 MHz (%2, dial %3 MHz), LO %4 MHz%5")
                     .arg(c / 1e6, 0, 'f', 3).arg(why).arg(dial / 1e6, 0, 'f', 3)
                     .arg(lo / 1e6, 0, 'f', 3).arg(ds ? QStringLiteral(", direct sampling") : QString()));
}
