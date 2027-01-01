// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "sdrplayinput.h"
#include "FlexBands.h"
#include "sdrwindow.h"
#include "xpolwindow.h"

#include <memory>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QLibrary>
#include <QMetaObject>
#include <QSettings>
#include <QStringList>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <utility>

#if __has_include(<sdrplay_api.h>)
#include <sdrplay_api.h>
#define WSMAP_SDRPLAY 1
#endif

#ifdef WSMAP_SDRPLAY
namespace {

// ---------------------------------------------------------------- the API, loaded at run time
struct Api {
  sdrplay_api_Open_t            Open = nullptr;
  sdrplay_api_Close_t           Close = nullptr;
  sdrplay_api_ApiVersion_t      ApiVersion = nullptr;
  sdrplay_api_LockDeviceApi_t   LockDeviceApi = nullptr;
  sdrplay_api_UnlockDeviceApi_t UnlockDeviceApi = nullptr;
  sdrplay_api_GetDevices_t      GetDevices = nullptr;
  sdrplay_api_SelectDevice_t    SelectDevice = nullptr;
  sdrplay_api_ReleaseDevice_t   ReleaseDevice = nullptr;
  sdrplay_api_GetErrorString_t  GetErrorString = nullptr;
  sdrplay_api_GetLastError_t    GetLastError = nullptr;
  sdrplay_api_GetDeviceParams_t GetDeviceParams = nullptr;
  sdrplay_api_Init_t            Init = nullptr;
  sdrplay_api_Uninit_t          Uninit = nullptr;
  sdrplay_api_Update_t          Update = nullptr;
  QString problem;              // empty = loaded and opened
  QString path;
  bool    openFailed = false;   // DLL fine, service not reachable: worth trying again
  qint64  lastOpenTry = 0;      // ms since epoch
};

template <typename F> bool bind(F& fn, QFunctionPointer p) { fn = reinterpret_cast<F>(p); return p != nullptr; }

const Api& api();

Api load()
{
  Api a;
  static QLibrary lib;
  QStringList tries;
#ifdef Q_OS_WIN
  // The SDRplay installer records its folder in the registry, not the PATH.
  const QSettings reg(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\SDRplay\\Service\\API"),
                      QSettings::Registry64Format);
  const QString dir = reg.value(QStringLiteral("Install_Dir")).toString();
  if (!dir.isEmpty()) tries << QDir::fromNativeSeparators(dir) + "/x64/sdrplay_api.dll";
  tries << qEnvironmentVariable("ProgramFiles", QStringLiteral("C:/Program Files")) + "/SDRplay/API/x64/sdrplay_api.dll"
        << QStringLiteral("sdrplay_api.dll");
#else
  tries << QStringLiteral("sdrplay_api") << QStringLiteral("/usr/local/lib/libsdrplay_api.so.3");
#endif
  bool loaded = false;
  for (const QString& t : tries) {
    lib.setFileName(t);
    if (lib.load()) { loaded = true; a.path = lib.fileName(); break; }
#ifndef Q_OS_WIN
    lib.setFileNameAndVersion(t, 3);
    if (lib.load()) { loaded = true; a.path = lib.fileName(); break; }
#endif
  }
  if (!loaded) {
    a.problem = QStringLiteral("the SDRplay API is not installed (get it from sdrplay.com)");
    return a;
  }
  const bool ok =
      bind(a.Open,            lib.resolve("sdrplay_api_Open")) &&
      bind(a.Close,           lib.resolve("sdrplay_api_Close")) &&
      bind(a.ApiVersion,      lib.resolve("sdrplay_api_ApiVersion")) &&
      bind(a.LockDeviceApi,   lib.resolve("sdrplay_api_LockDeviceApi")) &&
      bind(a.UnlockDeviceApi, lib.resolve("sdrplay_api_UnlockDeviceApi")) &&
      bind(a.GetDevices,      lib.resolve("sdrplay_api_GetDevices")) &&
      bind(a.SelectDevice,    lib.resolve("sdrplay_api_SelectDevice")) &&
      bind(a.ReleaseDevice,   lib.resolve("sdrplay_api_ReleaseDevice")) &&
      bind(a.GetErrorString,  lib.resolve("sdrplay_api_GetErrorString")) &&
      bind(a.GetLastError,    lib.resolve("sdrplay_api_GetLastError")) &&
      bind(a.GetDeviceParams, lib.resolve("sdrplay_api_GetDeviceParams")) &&
      bind(a.Init,            lib.resolve("sdrplay_api_Init")) &&
      bind(a.Uninit,          lib.resolve("sdrplay_api_Uninit")) &&
      bind(a.Update,          lib.resolve("sdrplay_api_Update"));
  if (!ok) { a.problem = QStringLiteral("%1 lacks a function WS-MAP needs").arg(a.path); return a; }
  a.problem = QStringLiteral("the SDRplay API service is not running");
  a.openFailed = true;          // api() opens it, now and on later calls
  return a;
}

// One Open for the whole process (the Setup dialog lists devices while the
// input streams); Close when the application goes. Started right after
// Windows boots, the SDRplay service may not be up yet (DL1SUZ 12-02): then
// try again, at most every 3 s, instead of failing until a restart.
void tryOpen(Api& a)
{
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  if (a.lastOpenTry != 0 && now - a.lastOpenTry < 3000) return;
  a.lastOpenTry = now;
  const sdrplay_api_ErrT rc = a.Open();
  if (rc != sdrplay_api_Success) {
    a.problem = QStringLiteral("the SDRplay API service is not running (%1)").arg(a.GetErrorString(rc));
    return;
  }
  a.problem.clear();
  a.openFailed = false;
  float ver = 0.0f;
  a.ApiVersion(&ver);
  std::fprintf(stderr, "[qmap] SDRplay API %.2f from %s\n", double(ver), a.path.toUtf8().constData());
  qAddPostRoutine([] { if (!api().problem.isEmpty()) return; api().Close(); });
}

const Api& api()
{
  static Api a = load();
  if (a.openFailed) tryOpen(a);
  return a;
}

QString hwName(unsigned char hw)
{
  switch (hw) {
    case SDRPLAY_RSP1_ID:   return QStringLiteral("RSP1");
    case SDRPLAY_RSP1A_ID:  return QStringLiteral("RSP1A");
    case SDRPLAY_RSP1B_ID:  return QStringLiteral("RSP1B");
    case SDRPLAY_RSP2_ID:   return QStringLiteral("RSP2");
    case SDRPLAY_RSPduo_ID: return QStringLiteral("RSPduo");
    case SDRPLAY_RSPdx_ID:  return QStringLiteral("RSPdx");
    case SDRPLAY_RSPdxR2_ID: return QStringLiteral("RSPdx-R2");
    default:                return QStringLiteral("RSP");
  }
}

// The API's gain tables (SDRplay API specification, "Gain reduction tables"),
// 50 ohm ports: how many LNA states the model has at a frequency.
int lnaStatesFor(unsigned char hw, double hz)
{
  const double mhz = hz / 1e6;
  switch (hw) {
    case SDRPLAY_RSP1_ID:
      return 4;
    case SDRPLAY_RSP2_ID:
      return mhz < 420.0 ? 9 : 6;
    case SDRPLAY_RSPdx_ID:
    case SDRPLAY_RSPdxR2_ID:
      return mhz < 12.0 ? 19 : mhz < 60.0 ? 20 : mhz < 250.0 ? 27 : mhz < 420.0 ? 28 : mhz < 1000.0 ? 21 : 19;
    case SDRPLAY_RSP1A_ID:
    case SDRPLAY_RSP1B_ID:
    case SDRPLAY_RSPduo_ID:
    default:
      return mhz < 60.0 ? 7 : mhz < 1000.0 ? 10 : 9;
  }
}

// Zero-IF, decimated by 4 in the API to the window's capture rate: 3.84 MHz ->
// 960 kHz for 96 and 192 kHz windows, 4.096 MHz -> 1.024 MHz for 128 and 256.
constexpr int    kApiDecim = 4;
static_assert(SdrWindow::kCapture * kApiDecim == 3840000, "RSP stream rate");

}  // namespace

// ---------------------------------------------------------------- SdrplayInput
struct SdrplayInput::Impl {
  SdrplayInput* q = nullptr;
  QTimer*       retry = nullptr;
  QString       serial;
  bool          agc = false;
  int           gr = 40;
  int           lna = 2;
  uint64_t      dial = 0;
  uint64_t      fixedCentre = 0;        // setCenter(): the window here, not by the band rule
  int           tuner = 1;              // RSPduo: 1 = A, 2 = B
  int           biasTee = -1;           // 1 on, 0 off, -1 leave it
  bool          wantDual = false;       // setDualTuner()
  bool          dualMode = false;       // the RSPduo is selected in dual-tuner mode
  std::atomic<bool> dualOn {false};     // streaming that way (stream threads, pop)
  std::unique_ptr<XpolWindow> xwin;     // made once, kept: pop() may run any time
  float         gainLin = 10.0f;        // the output gain, for xwin when it is made
  QString       levelText;              // ", level -30 dB" once setLevelDb() was called
  sdrplay_api_DeviceT dev {};
  sdrplay_api_DeviceParamsT* params = nullptr;
  bool          selected = false;
  bool          inited = false;
  QString       name;
  SdrWindow     window;
  std::atomic<qint64> lastOverloadMs {0};   // status line at most every 10 s
  int           lnaCount = 10;              // LNA states at the current frequency
  bool          txHeld = false;             // setTransmitting(): the AGC is frozen ...
  QTimer*       txRelease = nullptr;        // ... until this runs out after the transmission
  std::deque<std::pair<qint64, int>> grLog; // the AGC's gRdB by GUI tick, last 1.5 s

  // The Radio panel's meter, written by the API's threads, taken by the GUI.
  std::atomic<quint64> sumSq {0};           // I^2 + Q^2 over the samples since the last take
  std::atomic<quint64> nSamples {0};
  std::atomic<int>     peak {0};            // largest |I| or |Q|
  std::atomic<bool>    ovlNow {false};
  std::atomic<bool>    ovlSeen {false};
  std::atomic<int>     evGr {-1};
  std::atomic<int>     evLnaGr {-1};
  std::atomic<double>  evGain {0.0};

  void openNow();
  void closeNow();
  void retune();
  void lost(const QString& why);
  bool updateGain();
  void reportGain();
  bool agcRuns() const { return agc && !txHeld; }
  void holdAgc();
  void resumeAgc();
  Impl(int outRate, int pairs) : window(10.0f, outRate, pairs) {}
  sdrplay_api_TunerSelectT tunerSel() const
  {
    return dev.hwVer == SDRPLAY_RSPduo_ID ? dev.tuner : sdrplay_api_Tuner_A;
  }
  // The active tuner's parameters: an RSPduo's tuner B in single-tuner mode
  // has them in rxChannelB where the API provides it (as the bridge does).
  sdrplay_api_RxChannelParamsT* chan() const
  {
    if (!params) return nullptr;
    if (dualMode) return params->rxChannelA;     // the settings; copied to B by update()
    return (dev.hwVer == SDRPLAY_RSPduo_ID && tuner == 2 && params->rxChannelB) ? params->rxChannelB
                                                                                : params->rxChannelA;
  }
  // An update of the running RSP: both tuners in dual-tuner mode (B gets A's
  // frequency and gain first), else the one.
  sdrplay_api_ErrT update(sdrplay_api_ReasonForUpdateT reason)
  {
    if (!dualMode || !params || !params->rxChannelB)
      return api().Update(dev.dev, tunerSel(), reason, sdrplay_api_Update_Ext1_None);
    params->rxChannelB->tunerParams.rfFreq = params->rxChannelA->tunerParams.rfFreq;
    params->rxChannelB->tunerParams.gain = params->rxChannelA->tunerParams.gain;
    params->rxChannelB->ctrlParams.agc = params->rxChannelA->ctrlParams.agc;
    const sdrplay_api_ErrT rc = api().Update(dev.dev, sdrplay_api_Tuner_A, reason, sdrplay_api_Update_Ext1_None);
    if (rc != sdrplay_api_Success) return rc;
    return api().Update(dev.dev, sdrplay_api_Tuner_B, reason, sdrplay_api_Update_Ext1_None);
  }
  uint64_t windowCentre() const { return fixedCentre ? fixedCentre : window.centreFor(dial); }
  void applyBiasTee(sdrplay_api_RxChannelParamsT* ch);

  static void streamA(short* xi, short* xq, sdrplay_api_StreamCbParamsT*, unsigned int n,
                      unsigned int, void* ctx)
  {
    Impl* const self = static_cast<Impl*>(ctx);
    if (self->dualOn.load(std::memory_order_relaxed))
      self->xwin->push(self->tuner == 1 ? 0 : 1, xi, xq, n);   // tuner A: H when it is the chosen one
    else
      self->window.pushI16(xi, xq, n);
    quint64 s = 0;
    int pk = 0;
    for (unsigned int i = 0; i < n; ++i) {
      const int a = xi[i], b = xq[i];
      s += quint64(qint64(a) * a + qint64(b) * b);
      pk = std::max(pk, std::max(std::abs(a), std::abs(b)));
    }
    self->sumSq.fetch_add(s);
    self->nSamples.fetch_add(n);
    int old = self->peak.load();
    while (pk > old && !self->peak.compare_exchange_weak(old, pk)) {}
  }
  // Single-tuner mode streams on one callback only; an RSPduo on tuner B may
  // use B's, so take it too.
  static void streamB(short* xi, short* xq, sdrplay_api_StreamCbParamsT* p, unsigned int n,
                      unsigned int reset, void* ctx)
  {
    Impl* const self = static_cast<Impl*>(ctx);
    if (self->dualOn.load(std::memory_order_relaxed))
      self->xwin->push(self->tuner == 1 ? 1 : 0, xi, xq, n);   // tuner B: V unless B is the chosen one
    else
      streamA(xi, xq, p, n, reset, ctx);
  }
  static void event(sdrplay_api_EventT id, sdrplay_api_TunerSelectT tuner, sdrplay_api_EventParamsT* params, void* ctx)
  {
    Impl* const self = static_cast<Impl*>(ctx);
    switch (id) {
      case sdrplay_api_GainChange:
        if (params) {
          self->evGr.store(int(params->gainParams.gRdB));
          self->evLnaGr.store(int(params->gainParams.lnaGRdB));
          self->evGain.store(params->gainParams.currGain);
        }
        break;
      case sdrplay_api_PowerOverloadChange: {
        // The API holds the gain until the overload message is acknowledged.
        api().Update(self->dev.dev, tuner, sdrplay_api_Update_Ctrl_OverloadMsgAck, sdrplay_api_Update_Ext1_None);
        const bool detected = params && params->powerOverloadParams.powerOverloadChangeType == sdrplay_api_Overload_Detected;
        self->ovlNow.store(detected);
        if (detected) self->ovlSeen.store(true);
        // With a fixed gain (the default) nothing backs it off by itself: say
        // so, at most every 10 s.
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (detected && now - self->lastOverloadMs.load() > 10000) {
          self->lastOverloadMs.store(now);
          QMetaObject::invokeMethod(self->q, [self] {
            emit self->q->status(QStringLiteral("SDRplay: overload - raise the IF gain reduction or the LNA state "
                                                "(View > Radio panel)"));
          }, Qt::QueuedConnection);
        }
        break;
      }
      case sdrplay_api_DeviceRemoved:
        QMetaObject::invokeMethod(self->q, [self] { self->lost(QStringLiteral("the RSP was unplugged")); },
                                  Qt::QueuedConnection);
        break;
      case sdrplay_api_DeviceFailure:
        QMetaObject::invokeMethod(self->q, [self] { self->lost(QStringLiteral("the RSP failed")); },
                                  Qt::QueuedConnection);
        break;
      default:
        break;
    }
  }
};

QString SdrplayInput::apiProblem() { return api().problem; }

QList<SdrplayInput::Rsp> SdrplayInput::devices()
{
  QList<Rsp> out;
  const Api& a = api();
  if (!a.problem.isEmpty()) return out;
  sdrplay_api_DeviceT devs[SDRPLAY_MAX_DEVICES];
  unsigned int n = 0;
  if (a.LockDeviceApi() != sdrplay_api_Success) return out;
  a.GetDevices(devs, &n, SDRPLAY_MAX_DEVICES);
  a.UnlockDeviceApi();
  for (unsigned int i = 0; i < n; ++i) {
    Rsp r;
    r.serial = QString::fromLatin1(devs[i].SerNo, int(strnlen(devs[i].SerNo, SDRPLAY_MAX_SER_NO_LEN))).trimmed();
    r.label = hwName(devs[i].hwVer) + (r.serial.isEmpty() ? QString() : QStringLiteral("  SN ") + r.serial);
    out << r;
  }
  return out;
}

SdrplayInput::SdrplayInput(QObject* parent, int outRate, int pairs) : QObject(parent), d(new Impl(outRate, pairs))
{
  d->q = this;
  d->retry = new QTimer(this);
  d->retry->setSingleShot(true);
  connect(d->retry, &QTimer::timeout, this, [this] { d->openNow(); });
  d->txRelease = new QTimer(this);
  d->txRelease->setSingleShot(true);
  d->txRelease->setInterval(1000);
  connect(d->txRelease, &QTimer::timeout, this, [this] {
    d->txHeld = false;
    d->resumeAgc();
  });
}

SdrplayInput::~SdrplayInput()
{
  d->closeNow();
  delete d;
}

void SdrplayInput::start(const QString& serial, bool agc, int ifGainReductionDb, int lnaState, quint64 startDialHz,
                         double ppm)
{
  d->window.setPpm(ppm);
  d->serial = serial.trimmed();
  d->agc = agc;
  d->gr = std::clamp(ifGainReductionDb, 20, 59);
  d->lna = std::clamp(lnaState, 0, 27);
  d->dial = startDialHz ? startDialHz : 14074000;
  d->openNow();
}

void SdrplayInput::setDial(quint64 hz)
{
  if (!hz) return;
  QMetaObject::invokeMethod(this, [this, hz] {
    if (hz == d->dial) return;
    d->dial = hz;
    if (d->inited) d->retune();
  }, Qt::AutoConnection);
}

void SdrplayInput::setCenter(quint64 hz)
{
  if (!hz) return;
  QMetaObject::invokeMethod(this, [this, hz] {
    if (hz == d->fixedCentre) return;
    d->fixedCentre = hz;
    if (d->inited) d->retune();
  }, Qt::AutoConnection);
}

void SdrplayInput::setLevelDb(double db)
{
  d->gainLin = float(std::pow(10.0, db / 20.0));
  d->window.setGain(d->gainLin);
  if (d->xwin) d->xwin->setGain(d->gainLin);
  QMetaObject::invokeMethod(this, [this, db] {
    d->levelText = QStringLiteral(", level %1 dB").arg(db, 0, 'f', 0);
  }, Qt::AutoConnection);
}

void SdrplayInput::setTuner(int tuner) { d->tuner = tuner == 2 ? 2 : 1; }

bool SdrplayInput::isOpen() const { return d->selected; }

void SdrplayInput::setBiasTee(bool on) { d->biasTee = on ? 1 : 0; }

void SdrplayInput::setDualTuner(bool on) { d->wantDual = on; }

int SdrplayInput::pop(char* buf, int maxBytes)
{
  return d->dualOn.load() ? d->xwin->pop(buf, maxBytes) : d->window.pop(buf, maxBytes);
}

void SdrplayInput::Impl::openNow()
{
  const Api& a = api();
  if (!a.problem.isEmpty()) {
    if (a.openFailed) {         // the service may still be starting
      emit q->status(QStringLiteral("SDRplay: ") + a.problem + QStringLiteral(" - retrying in 5 s"));
      retry->start(5000);
    } else {
      emit q->status(QStringLiteral("SDRplay: ") + a.problem);
    }
    return;
  }
  sdrplay_api_DeviceT devs[SDRPLAY_MAX_DEVICES];
  unsigned int n = 0;
  if (a.LockDeviceApi() != sdrplay_api_Success) {
    emit q->status(QStringLiteral("SDRplay: the API is busy - retrying in 5 s"));
    retry->start(5000);
    return;
  }
  a.GetDevices(devs, &n, SDRPLAY_MAX_DEVICES);
  int pick = -1;
  for (unsigned int i = 0; i < n; ++i) {
    const QString sn = QString::fromLatin1(devs[i].SerNo, int(strnlen(devs[i].SerNo, SDRPLAY_MAX_SER_NO_LEN))).trimmed();
    if (serial.isEmpty() || sn == serial) { pick = int(i); break; }
  }
  if (pick < 0) {
    a.UnlockDeviceApi();
    emit q->status(serial.isEmpty() ? QStringLiteral("SDRplay: no RSP found (or it is in use) - retrying in 5 s")
                                    : QStringLiteral("SDRplay: RSP SN %1 not found (or in use) - retrying in 5 s").arg(serial));
    retry->start(5000);
    return;
  }
  dev = devs[pick];
  dualMode = false;
  dualOn.store(false);
  QString dualNote;
  if (dev.hwVer == SDRPLAY_RSPduo_ID) {
    // rspDuoMode lists the modes the RSPduo is free for: another program on
    // one tuner leaves no dual-tuner mode.
    if (wantDual && (dev.rspDuoMode & sdrplay_api_RspDuoMode_Dual_Tuner)) {
      dualMode = true;
      dev.rspDuoMode = sdrplay_api_RspDuoMode_Dual_Tuner;   // the API's fixed scheme: 6 MHz, IF 1.620 MHz
      dev.tuner = sdrplay_api_Tuner_Both;
      dev.rspDuoSampleFreq = 6000000.0;
    } else {
      if (wantDual) dualNote = QStringLiteral(" - dual-tuner mode is not free, one tuner only (no V)");
      dev.rspDuoMode = sdrplay_api_RspDuoMode_Single_Tuner;   // one tuner, its 50 ohm port
      dev.tuner = tuner == 2 ? sdrplay_api_Tuner_B : sdrplay_api_Tuner_A;
      dev.rspDuoSampleFreq = 0.0;
    }
  } else if (wantDual) {
    dualNote = QStringLiteral(" - H/V needs an RSPduo, one receiver only");
  }
  const sdrplay_api_ErrT sel = a.SelectDevice(&dev);
  a.UnlockDeviceApi();
  if (sel != sdrplay_api_Success) {
    emit q->status(QStringLiteral("SDRplay: the RSP could not be selected (%1) - retrying in 5 s").arg(a.GetErrorString(sel)));
    retry->start(5000);
    return;
  }
  selected = true;
  name = hwName(dev.hwVer) + QStringLiteral("  SN ") +
         QString::fromLatin1(dev.SerNo, int(strnlen(dev.SerNo, SDRPLAY_MAX_SER_NO_LEN))).trimmed();
  params = nullptr;
  if (a.GetDeviceParams(dev.dev, &params) != sdrplay_api_Success || !params || !chan()) {
    emit q->status(QStringLiteral("SDRplay: no parameters for %1 - retrying in 5 s").arg(name));
    closeNow();
    retry->start(5000);
    return;
  }

  // Zero-IF at 4 x the capture rate (3.84 or 4.096 MHz), decimated by 4 to it
  // (960 kHz or 1.024 MHz); the LO below the window.
  window.setCentre(0);
  const uint64_t c = windowCentre();
  if (params->devParams)
    params->devParams->fsFreq.fsHz = dualMode ? 6000000.0 : double(window.captureRate()) * kApiDecim;
  sdrplay_api_RxChannelParamsT* ch = chan();
  ch->tunerParams.rfFreq.rfHz = double(window.loFor(c));
  lnaCount = lnaStatesFor(dev.hwVer, ch->tunerParams.rfFreq.rfHz);
  ch->tunerParams.ifType = dualMode ? sdrplay_api_IF_1_620 : sdrplay_api_IF_Zero;   // dual: 2 Msps zero-IF out
  ch->tunerParams.bwType = sdrplay_api_BW_1_536;
  ch->tunerParams.gain.gRdB = gr;
  ch->tunerParams.gain.LNAstate = static_cast<unsigned char>(std::min(lna, lnaCount - 1));
  ch->tunerParams.gain.minGr = sdrplay_api_NORMAL_MIN_GR;
  ch->ctrlParams.decimation.enable = dualMode ? 0 : 1;
  ch->ctrlParams.decimation.decimationFactor = kApiDecim;
  ch->ctrlParams.decimation.wideBandSignal = 1;
  ch->ctrlParams.dcOffset.DCenable = 1;
  ch->ctrlParams.dcOffset.IQenable = 1;
  ch->ctrlParams.agc.enable = agcRuns() ? sdrplay_api_AGC_50HZ : sdrplay_api_AGC_DISABLE;
  ch->ctrlParams.agc.setPoint_dBfs = -30;
  if (dualMode && params->rxChannelB) {
    *params->rxChannelB = *ch;            // the same settings on the other tuner
    ch->rspDuoTunerParams.biasTEnable = 0;
    applyBiasTee(params->rxChannelB);     // the RSPduo's bias-T is tuner 2's
  } else {
    applyBiasTee(ch);
  }
  if (dualMode) {
    if (!xwin) xwin.reset(new XpolWindow(gainLin, window.outRate()));
    xwin->setPpm(window.ppm());
    xwin->setCentre(c);
    xwin->clear();
  }

  sdrplay_api_CallbackFnsT cb;
  cb.StreamACbFn = &Impl::streamA;
  cb.StreamBCbFn = &Impl::streamB;
  cb.EventCbFn = &Impl::event;
  window.clear();
  window.setCentre(c);
  // HF has fewer LNA states than VHF: an out-of-range one fails Init with a
  // generic error, so walk it down (as the bridge does) instead of failing.
  sdrplay_api_ErrT rc = sdrplay_api_Fail;
  for (int attempt = 0; attempt < 11; ++attempt) {
    rc = a.Init(dev.dev, &cb, this);
    if (rc == sdrplay_api_Success) break;
    sdrplay_api_ErrorInfoT* ei = a.GetLastError(&dev);
    const bool lnaRange = ei && std::strstr(ei->message, "out of range") && std::strstr(ei->message, "LNAstate");
    if (!lnaRange || ch->tunerParams.gain.LNAstate == 0) break;
    ch->tunerParams.gain.LNAstate = static_cast<unsigned char>(ch->tunerParams.gain.LNAstate - 1);
    if (dualMode && params->rxChannelB) params->rxChannelB->tunerParams.gain.LNAstate = ch->tunerParams.gain.LNAstate;
  }
  if (rc != sdrplay_api_Success) {
    emit q->status(QStringLiteral("SDRplay: %1 would not start (%2) - retrying in 5 s").arg(name, a.GetErrorString(rc)));
    closeNow();
    retry->start(5000);
    return;
  }
  inited = true;
  dualOn.store(dualMode);
  evGr.store(-1);
  evLnaGr.store(-1);
  ovlNow.store(false);
  emit q->deviceChanged(name);
  emit q->tuned(c, window.loFor(c));
  updateGain();   // the API reports the gain it runs at only after an update
  emit q->status(QStringLiteral("SDRplay: streaming %1%2, %3 kHz window, LNA state %4, %5, correction %6 ppm%7%8")
                     .arg(name)
                     .arg(dualMode ? QStringLiteral(" dual tuner, H = tuner %1, V = tuner %2").arg(tuner).arg(3 - tuner)
                          : dev.hwVer == SDRPLAY_RSPduo_ID ? QStringLiteral(" tuner %1").arg(tuner) + dualNote
                          : dualNote)
                     .arg(window.outRate() / 1000).arg(int(ch->tunerParams.gain.LNAstate))
                     .arg(agc ? QStringLiteral("AGC") : QStringLiteral("IF gain reduction %1 dB").arg(gr))
                     .arg(ppmText(window)).arg(levelText)
                     .arg(biasTee == 1 ? QStringLiteral(", bias-T ON") : QString()));
  if (fixedCentre) {
    emit q->status(QStringLiteral("SDRplay: window %1 MHz, LO %2 MHz")
                       .arg(c / 1e6, 0, 'f', 3).arg(window.loFor(c) / 1e6, 0, 'f', 3));
    return;
  }
  const flexbands::Band* b = flexbands::bandFor(dial);
  emit q->status(QStringLiteral("SDRplay: window %1 MHz (%2, dial %3 MHz), LO %4 MHz")
                     .arg(c / 1e6, 0, 'f', 3)
                     .arg(b && c == flexbands::autoCentre(*b, window.outRate()) ? QStringLiteral("%1 band start").arg(b->name)
                                                                              : QStringLiteral("dial"))
                     .arg(dial / 1e6, 0, 'f', 3).arg(window.loFor(c) / 1e6, 0, 'f', 3));
}

// The bias-T as setBiasTee() asked, before Init: each RSP family keeps it in
// its own parameters (an RSPduo only on tuner 2).
void SdrplayInput::Impl::applyBiasTee(sdrplay_api_RxChannelParamsT* ch)
{
  if (biasTee < 0) return;
  const unsigned char on = biasTee ? 1 : 0;
  switch (dev.hwVer) {
    case SDRPLAY_RSPduo_ID: ch->rspDuoTunerParams.biasTEnable = on; break;
    case SDRPLAY_RSP1A_ID:
    case SDRPLAY_RSP1B_ID:  ch->rsp1aTunerParams.biasTEnable = on; break;
    case SDRPLAY_RSP2_ID:   ch->rsp2TunerParams.biasTEnable = on; break;
    case SDRPLAY_RSPdx_ID:
    case SDRPLAY_RSPdxR2_ID:
      if (params && params->devParams) params->devParams->rspDxParams.biasTEnable = on;
      break;
    default: break;   // the original RSP1 has none
  }
}

void SdrplayInput::Impl::closeNow()
{
  const Api& a = api();
  dualOn.store(false);
  if (inited) a.Uninit(dev.dev);
  inited = false;
  if (selected) a.ReleaseDevice(&dev);
  selected = false;
  params = nullptr;
}

void SdrplayInput::Impl::lost(const QString& why)
{
  if (!inited) return;
  emit q->status(QStringLiteral("SDRplay: %1 - reopening in 5 s").arg(why));
  closeNow();
  emit q->deviceChanged(QString());
  retry->start(5000);
}

// The window by the band rule; the LO kShift below it.
void SdrplayInput::Impl::retune()
{
  const uint64_t c = windowCentre();
  if (c == window.centre() || !chan()) return;
  const uint64_t lo = window.loFor(c);
  // The API checks the LNA state against the new frequency, so a state the
  // new band lacks (9 on 2 m, going to 20 m) fails the retune: lower it
  // first, while the RSP is still where it is valid.
  const int count = lnaStatesFor(dev.hwVer, double(lo));
  sdrplay_api_RxChannelParamsT* ch = chan();
  if (int(ch->tunerParams.gain.LNAstate) > count - 1) {
    lnaCount = count;
    updateGain();
  }
  const double oldHz = ch->tunerParams.rfFreq.rfHz;
  ch->tunerParams.rfFreq.rfHz = double(lo);
  sdrplay_api_ErrT rc = update(sdrplay_api_Update_Tuner_Frf);
  // Where the table is wrong: one LNA state lower at a time.
  while (rc != sdrplay_api_Success && ch->tunerParams.gain.LNAstate > 0) {
    sdrplay_api_ErrorInfoT* ei = api().GetLastError(&dev);
    if (!ei || !std::strstr(ei->message, "LNAstate")) break;
    ch->tunerParams.rfFreq.rfHz = oldHz;
    lnaCount = int(ch->tunerParams.gain.LNAstate);
    updateGain();
    ch->tunerParams.rfFreq.rfHz = double(lo);
    rc = update(sdrplay_api_Update_Tuner_Frf);
  }
  if (rc != sdrplay_api_Success) {
    ch->tunerParams.rfFreq.rfHz = oldHz;
    emit q->status(QStringLiteral("SDRplay: retune to %1 MHz failed (%2)").arg(lo / 1e6, 0, 'f', 3)
                       .arg(api().GetErrorString(rc)));
    return;
  }
  window.setCentre(c);
  if (xwin) xwin->setCentre(c);
  const flexbands::Band* b = flexbands::bandFor(dial);
  if (fixedCentre)
    emit q->status(QStringLiteral("SDRplay: window %1 MHz, LO %2 MHz").arg(c / 1e6, 0, 'f', 3).arg(lo / 1e6, 0, 'f', 3));
  else
    emit q->status(QStringLiteral("SDRplay: window %1 MHz (%2, dial %3 MHz), LO %4 MHz")
                       .arg(c / 1e6, 0, 'f', 3)
                       .arg(b && c == flexbands::autoCentre(*b, window.outRate()) ? QStringLiteral("%1 band start").arg(b->name)
                                                                                : QStringLiteral("dial"))
                       .arg(dial / 1e6, 0, 'f', 3).arg(lo / 1e6, 0, 'f', 3));
  emit q->tuned(c, lo);
  // Back on a band with more LNA states (HF -> VHF) the chosen one returns.
  lnaCount = count;
  if (std::min(lna, count - 1) != int(ch->tunerParams.gain.LNAstate)) updateGain();
  else reportGain();
}

// gRdB, LNA state and AGC from gr / lna / agc onto the running RSP.
bool SdrplayInput::Impl::updateGain()
{
  if (!inited || !chan()) return false;
  sdrplay_api_RxChannelParamsT* ch = chan();
  const sdrplay_api_AgcControlT agcMode = agcRuns() ? sdrplay_api_AGC_50HZ : sdrplay_api_AGC_DISABLE;
  bool ok = true;
  if (ch->ctrlParams.agc.enable != agcMode) {
    ch->ctrlParams.agc.enable = agcMode;
    ok = update(sdrplay_api_Update_Ctrl_Agc) == sdrplay_api_Success;
  }
  if (!(agc && txHeld)) ch->tunerParams.gain.gRdB = gr;   // a held AGC keeps its gain
  // An LNA state the table gets wrong fails like Init: walk it down.
  for (int state = std::min(lna, lnaCount - 1); state >= 0; --state) {
    ch->tunerParams.gain.LNAstate = static_cast<unsigned char>(state);
    const sdrplay_api_ErrT rc = update(sdrplay_api_Update_Tuner_Gr);
    if (rc == sdrplay_api_Success) break;
    sdrplay_api_ErrorInfoT* ei = api().GetLastError(&dev);
    const bool lnaRange = ei && std::strstr(ei->message, "LNAstate");
    if (!lnaRange || state == 0) {
      emit q->status(QStringLiteral("SDRplay: gain change failed (%1)").arg(api().GetErrorString(rc)));
      ok = false;
      break;
    }
    lnaCount = state;   // the RSP has no more states than this here
  }
  reportGain();
  return ok;
}

void SdrplayInput::Impl::reportGain()
{
  const int state = chan() ? int(chan()->tunerParams.gain.LNAstate)
                                                 : std::min(lna, lnaCount - 1);
  emit q->gainApplied(agc, gr, state, lnaCount);
}

// The AGC off, at the gain it had half a second ago: WS's Tx flag trails PTT
// by up to a GUI tick, and by then the AGC may have begun to back off.
void SdrplayInput::Impl::holdAgc()
{
  sdrplay_api_RxChannelParamsT* ch = chan();
  if (!inited || !agc || !ch) return;
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  int g = -1;
  for (const auto& e : grLog)
    if (now - e.first >= 500) g = e.second;          // the newest one at least 0.5 s old
  if (g < 0 && !grLog.empty()) g = grLog.front().second;
  if (g < 0) g = evGr.load();
  ch->ctrlParams.agc.enable = sdrplay_api_AGC_DISABLE;
  update(sdrplay_api_Update_Ctrl_Agc);
  if (g >= 20 && g <= 59) {
    ch->tunerParams.gain.gRdB = g;
    update(sdrplay_api_Update_Tuner_Gr);
  }
}

// The AGC on again, from the held gain.
void SdrplayInput::Impl::resumeAgc()
{
  sdrplay_api_RxChannelParamsT* ch = chan();
  if (!inited || !agc || !ch) return;
  ch->ctrlParams.agc.enable = sdrplay_api_AGC_50HZ;
  update(sdrplay_api_Update_Ctrl_Agc);
}

void SdrplayInput::setTransmitting(bool tx)
{
  if (tx) {
    d->txRelease->stop();
    if (!d->txHeld) {
      d->txHeld = true;
      d->holdAgc();
    }
    return;
  }
  if (d->txHeld) {
    if (!d->txRelease->isActive()) d->txRelease->start();
    return;
  }
  // Receiving: note the AGC's gain for the next hold.
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  const int g = d->evGr.load();
  if (g >= 0) d->grLog.emplace_back(now, g);
  while (!d->grLog.empty() && now - d->grLog.front().first > 1500) d->grLog.pop_front();
}

void SdrplayInput::setGain(bool agc, int ifGainReductionDb, int lnaState)
{
  d->agc = agc;
  d->gr = std::clamp(ifGainReductionDb, 20, 59);
  d->lna = std::clamp(lnaState, 0, 27);
  if (d->inited) d->updateGain();
  else d->reportGain();
}

SdrplayInput::Meter SdrplayInput::takeMeter()
{
  Meter m;
  m.streaming = d->inited;
  const quint64 n = d->nSamples.exchange(0);
  const quint64 s = d->sumSq.exchange(0);
  const int pk = d->peak.exchange(0);
  constexpr double fs = 32768.0;
  if (n > 0) {
    m.valid = true;
    const double mean = double(s) / double(n);
    m.rmsDbfs = mean > 0.0 ? 10.0 * std::log10(mean / (fs * fs)) : -200.0;
    m.peakDbfs = pk > 0 ? 20.0 * std::log10(pk / fs) : -200.0;
  }
  m.overload = d->ovlNow.load();
  m.overloadSeen = d->ovlSeen.exchange(false) || m.overload;
  m.grDb = d->evGr.load();
  m.lnaGrDb = d->evLnaGr.load();
  m.systemGainDb = d->evGain.load();
  return m;
}

int SdrplayInput::lnaStates(int hwVer, double rfHz) { return lnaStatesFor(static_cast<unsigned char>(hwVer), rfHz); }

#else  // built without the SDRplay API headers

struct SdrplayInput::Impl {};
QString SdrplayInput::apiProblem()
{
  return QStringLiteral("this program was built without the SDRplay API headers");
}
QList<SdrplayInput::Rsp> SdrplayInput::devices() { return {}; }
SdrplayInput::SdrplayInput(QObject* parent, int, int) : QObject(parent), d(nullptr) {}
SdrplayInput::~SdrplayInput() {}
void SdrplayInput::start(const QString&, bool, int, int, quint64, double)
{
  QMetaObject::invokeMethod(this, [this] { emit status(QStringLiteral("SDRplay: ") + apiProblem()); },
                            Qt::QueuedConnection);
}
void SdrplayInput::setDial(quint64) {}
void SdrplayInput::setCenter(quint64) {}
void SdrplayInput::setLevelDb(double) {}
void SdrplayInput::setTuner(int) {}
bool SdrplayInput::isOpen() const { return false; }
void SdrplayInput::setBiasTee(bool) {}
void SdrplayInput::setDualTuner(bool) {}
int SdrplayInput::pop(char*, int) { return 0; }
void SdrplayInput::setGain(bool, int, int) {}
void SdrplayInput::setTransmitting(bool) {}
SdrplayInput::Meter SdrplayInput::takeMeter() { return Meter(); }
int SdrplayInput::lnaStates(int, double) { return 10; }

#endif
