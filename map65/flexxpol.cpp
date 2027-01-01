// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "flexxpol.h"
#include "FlexRadioDevice.h"

#include <QDateTime>
#include <QDir>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>

namespace {
  // The Linrad datagram EME65's SoundInThread reads: 24-byte header, then
  // 1392 bytes of int16 -- 348 I/Q pairs for one polarization (nrx=+1), or
  // 174 samples of X I, X Q, Y I, Y Q for two (nrx=+2).
  constexpr int PAYLOAD_I16 = 696;
  struct Packet {
    double   cfreq;          // panadapter center, MHz
    int32_t  msec;           // ms of the UTC day
    float    userfreq;
    int32_t  iptr;
    uint16_t iblk;
    int8_t   nrx;
    char     iusb;
    int16_t  d[PAYLOAD_I16];
  };
  static_assert(sizeof(Packet) == 1416, "Linrad datagram layout");
  constexpr size_t MAX_QUEUED = 800;   // ~1.5 s at 192 kHz; the oldest go first

  // Calibration, see Impl::calibrate(). Measured on a FLEX-8600: after a
  // retune or an antenna switch the radio's IQ is unusable for 1.5-2 s.
  constexpr double CAL_SETTLE_S  = 2.5;
  constexpr double CAL_MEASURE_S = 0.5;
  // How far the radio's timestamps leave the two streams apart, either way:
  // -2..+1 samples on a FLEX-8600 (fw 4.4.0), -411..+166 on a FLEX-6400
  // (fw 4.3.15). A sixteenth of a second covers both with room to spare.
  constexpr int    CAL_MAX_LAG_DIV = 16;  // max lag = rate / 16
  constexpr double CAL_MIN_CORR  = 0.9;   // same ADC: 0.98-1.00 when it works
  // Packet-to-packet timestamp jitter to ignore: the FLEX-6400 (fw 4.3.15)
  // stamps the sample count within the second, and where the second rolls
  // over it is 256 samples off either way. Larger is a real jump.
  constexpr int64_t STAMP_JITTER = 1024;
  // A FLEX-6600 with firmware 3.10.15 counts its stamps in ADC clocks, 28
  // bits wide: at 245.76 MHz they roll over every 2^28 ticks = 1.0923 s,
  // 104857.6 samples at 96 kHz. N1AV's log (2026-11-19) had both receivers
  // jump back exactly that much once every 1.092 s, and each jump restarted a
  // timeline -- the other receiver zero-filled a quarter second at a time
  // and samples around every rollover were lost. A step back by one such
  // period (give or take the stamps' own jitter) is the counter wrapping:
  // returns that period in samples, else 0.
  double stampWrapPeriod(int64_t back, int rate)
  {
    for (double clk : {245.76e6, 122.88e6})
      for (int bits = 24; bits <= 32; ++bits) {
        double const w = std::ldexp(1.0, bits) * rate / clk;
        if (std::abs(double(back) - w) <= 600.0) return w;
      }
    return 0.0;
  }
  // Our own antenna switch (calibration) may upset the stamps for a moment:
  // on a FLEX-6600 with firmware 3.10.15 receiver 2's jumped every time, and
  // each jump started a new calibration, whose switch back jumped them again
  // -- calibrating every few seconds, for ever (N1AV, 2026-11-08). The
  // calibrations all found the same offset, so the jump does not move the
  // receivers against each other: within this time of our own switch it only
  // starts the timeline over.
  constexpr qint64 OWN_SWITCH_GRACE_MS = 5000;
  // Whatever else makes the stamps jump does not calibrate either: on the
  // same 6600 they kept jumping, a calibration every 34 s, each in the middle
  // of a receive period and each finding the same 1 sample, -88.2 deg (N1AV's
  // video, 2026-11-09). The stamps are on the radio's one clock, so starting
  // the timeline over from them keeps V lined up. Measured on a FLEX-8600:
  // with the window where it is, nothing but a retune or a new stream moves
  // the phase or the offset -- not time (0.1 deg over minutes), not moving a
  // receiver to the other SCU and back -- and those calibrate anyway.
  // After the switch back to V the radio's IQ is unusable for 1.5-2 s, like
  // after any antenna switch: V stays muted this long.
  constexpr double V_MUTE_AFTER_S = 2.0;
  // Attached: SmartSDR re-centers each panadapter on its own when a slice is
  // tuned off it, so H and V end up kHz apart (Maestro on a FLEX-8600: 13.8
  // kHz after tuning both slices from 14.150 to 14.300), and a knob turn
  // moves H in dozens of steps -- each of which started a calibration that
  // could only fail (N6NU, 2026-11-18). So: wait until the panadapters have
  // been still this long, move V onto H's center, then calibrate once.
  constexpr int ALIGN_SETTLE_MS = 1000;
  constexpr int ALIGN_MAX_TRIES = 3;      // V would not move: say so, leave V out

  // flexradio.log beside eme65.ini: what the radio did, for a tester's report
  // (stderr goes nowhere in an installed EME65). Started afresh each run.
  void xlog(const char* fmt, ...)
  {
    static QMutex m;
    static FILE* f = nullptr;
    static bool tried = false;
    QMutexLocker lock(&m);
    if (!tried) {
      tried = true;
      QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
      if (dir.isEmpty()) dir = QDir::home().absoluteFilePath(QStringLiteral(".map65"));
      QDir{}.mkpath(dir);
      f = std::fopen(QDir(dir).absoluteFilePath(QStringLiteral("flexradio.log")).toLocal8Bit().constData(), "w");
    }
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    std::fputs(line, stderr);
    if (!f) return;
    std::fprintf(f, "%s %s", QDateTime::currentDateTimeUtc().toString(QStringLiteral("HH:mm:ss.zzz"))
                                 .toLatin1().constData(), line);
    std::fflush(f);
  }

  // In-place radix-2 FFT (inverse with inv), n a power of two. The
  // calibration's cross-correlation is the only user: once per calibration.
  void fft(std::vector<std::complex<double>>& a, bool inv)
  {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
      size_t bit = n >> 1;
      for (; j & bit; bit >>= 1) j ^= bit;
      j ^= bit;
      if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
      const double ang = 2.0 * M_PI / double(len) * (inv ? 1.0 : -1.0);
      const std::complex<double> wl(std::cos(ang), std::sin(ang));
      for (size_t i = 0; i < n; i += len) {
        std::complex<double> w(1.0, 0.0);
        for (size_t k = 0; k < len / 2; ++k) {
          const std::complex<double> u = a[i + k], v = a[i + k + len / 2] * w;
          a[i + k] = u + v;
          a[i + k + len / 2] = u - v;
          w *= wl;
        }
      }
    }
    if (inv) for (auto& x : a) x /= double(n);
  }

  // H against V over +-maxLag samples: the whole-sample lag with the highest
  // normalized correlation (V[i + lag] is H[i]: V that much late), that
  // correlation and its phase (H's against V's, radians). With fine, also
  // what V is late beyond the lag, in fractions of a sample, from how the
  // phase between them runs across the band (0 when nothing to tell).
  // vh: V's level against H's; sharp: the peak against 8 samples off it.
  struct XCorr { int lag = 0; double corr = 0.0; double phase = 0.0; double frac = 0.0; double vh = 0.0;
                 double sharp = 0.0; };
  XCorr xcorr(const std::vector<std::complex<float>>& h, const std::vector<std::complex<float>>& v,
              int maxLag, bool fine)
  {
    XCorr r;
    const int N = int(std::min(h.size(), v.size()));
    if (N <= 2 * maxLag) return r;
    size_t M = 1;
    while (M < size_t(N + maxLag)) M <<= 1;
    std::vector<std::complex<double>> A(M), B(M);
    for (int i = 0; i < N; ++i) { A[size_t(i)] = h[size_t(i)]; B[size_t(i)] = v[size_t(i)]; }
    fft(A, false);
    fft(B, false);
    for (size_t i = 0; i < M; ++i) A[i] = std::conj(A[i]) * B[i];   // sum h(n) conj(v(n+lag)), conjugated
    fft(A, true);
    double peak = -1.0;
    for (int lag = -maxLag; lag <= maxLag; ++lag) {
      const double m = std::abs(A[size_t((lag + int(M)) % int(M))]);
      if (m > peak) { peak = m; r.lag = lag; }
    }
    // Noise across the band makes the peak sharp; one carrier correlates at
    // any lag (about 1), and then the lag says nothing.
    auto at = [&](int lag) { return std::abs(A[size_t(((lag % int(M)) + int(M)) % int(M))]); };
    r.sharp = peak / (std::max(at(r.lag - 8), at(r.lag + 8)) + 1e-30);
    std::complex<double> R;
    double eh = 0.0, ev = 0.0;
    const int i0 = std::max(0, -r.lag), i1 = std::min(N, N - r.lag);
    for (int i = i0; i < i1; ++i) {
      const std::complex<double> a(h[size_t(i)]), b(v[size_t(i + r.lag)]);
      R += a * std::conj(b);
      eh += std::norm(a);
      ev += std::norm(b);
    }
    r.corr = std::abs(R) / std::sqrt(eh * ev + 1e-30);
    r.phase = std::arg(R);
    r.vh = std::sqrt(ev / (eh + 1e-30));               // V's level against H's
    if (fine) {
      // Lined up by the lag, V late by d more is H(k) e^(-j 2pi k d / K) in
      // a K-point spectrum: the cross spectrum, averaged over K-sample
      // pieces, turns by 2pi d / K from bin to bin.
      constexpr size_t K = 1024;
      std::vector<std::complex<double>> X(K), H(K), V(K);
      for (int s = i0; s + int(K) <= i1; s += int(K)) {
        for (size_t i = 0; i < K; ++i) { H[i] = h[size_t(s) + i]; V[i] = v[size_t(s + r.lag) + i]; }
        fft(H, false);
        fft(V, false);
        for (size_t k = 0; k < K; ++k) X[k] += H[k] * std::conj(V[k]);
      }
      std::complex<double> S;
      // The middle 80 % of the band, from the lowest frequency up: what
      // leaks across +-rate/2 near the edges pulls the slope toward 0.
      for (size_t j = K / 10; j < K - K / 10; ++j) {
        const size_t k = (K / 2 + j) % K, k0 = (K / 2 + j - 1) % K;
        S += X[k] * std::conj(X[k0]);
      }
      r.frac = std::arg(S) * double(K) / (2.0 * M_PI);
    }
    return r;
  }

  int16_t clamp16(int v) { return int16_t(std::max(-32767, std::min(32767, v))); }

  // One receiver's samples waiting for the other's: int16 I/Q pairs, and the
  // radio's sample index of the first one waiting.
  struct Fifo {
    std::vector<int16_t> v;
    size_t  r = 0;            // read position (in int16s)
    int64_t base = -1;        // sample index of v[r]; -1 = nothing timed yet
    size_t  size() const { return (v.size() - r) / 2; }
    int64_t end() const { return base + int64_t(size()); }
    void clear() { v.clear(); r = 0; base = -1; }
    void drop(size_t n) {
      n = std::min(n, size());
      r += 2 * n;
      base += int64_t(n);
      if (r > 1 << 16 && r * 2 > v.size()) { v.erase(v.begin(), v.begin() + long(r)); r = 0; }
    }
    void zeros(size_t n) { v.insert(v.end(), 2 * n, int16_t(0)); }
    const int16_t* at(size_t i) const { return &v[r + 2 * i]; }
  };
}

struct FlexXpolInput::Impl {
  FlexXpolInput*   q = nullptr;
  QThread          thread;
  QObject*         ctx = nullptr;        // lives in `thread`; parent of device + timers
  FlexRadioDevice* dev = nullptr;
  QTimer*          retry = nullptr;
  QTimer*          watch = nullptr;      // 1 s: does IQ still arrive on both?
  QTimer*          panelTimer = nullptr; // 250 ms: the Radio panel's snapshot
  QString          lastCal;              // the last calibration, for the panel
  QString          notice;               // the panel's answer to the last request
  bool             noticeRefused = false;
  qint64           noticeUntil = 0;      // ms since epoch; then the line goes back
  double           pow2[2] = {0.0, 0.0}; // sum of |iq|^2 since the last panel tick
  uint64_t         powN[2] = {0, 0};
  float            levelDb[2] = {-200.0f, -200.0f};
  int              gainLo = 0, gainHi = 0, gainStep = 0;   // the radio's RF gain steps
  void say(const QString& text, bool refused);
  QString          host, antH, antV;
  int              rate = 96000;
  uint64_t         center = 144125000;
  bool             attached = false;
  QString          openError;            // why the last open failed, for the Radio panel
  bool             xpol = false;         // receiver 2 asked for
  bool             second = false;       // receiver 2 running
  bool             calOnTune = true;     // calibrate again after each retune
  bool             attach = false;       // SmartSDR's panadapters, not our own
  bool             vMismatch = false;    // attached: V's panadapter not on H's center
  QTimer*          settle = nullptr;     // attached: panadapters still for ALIGN_SETTLE_MS
  bool             hMoved = false;       // attached: SmartSDR moved H since the last settle
  bool             needCal = false;      // attached: calibrate once the panadapters are still
  int              alignTries = 0;       // attached: moves of V onto H's center that did not take
  bool             vFollowsH = true;     // attached: move V onto H's center ourselves
  bool             singleScu = false;    // the radio has one SCU: H only
  bool             keyed = false;        // the radio transmits (interlock), as last emitted

  // Driver thread only.
  Fifo     fifo[2];
  uint64_t n = 0;                        // running sample index for (-1)^n
  uint16_t blk = 0;
  std::atomic<uint64_t> got[2] {{0}, {0}};
  uint64_t seen[2] = {0, 0};
  int      quiet[2] = {0, 0};
  uint64_t padded = 0, resyncs = 0;      // samples zero-filled, timeline restarts
  uint64_t stampEvents = 0;              // gaps and jumps logged so far
  qint64   ownSwitchMs = 0;              // when we last moved receiver 2's antenna
  int64_t  muteTo = -1;                  // V muted up to this sample of receiver 1's timeline

  // Receiver 2 against receiver 1, see calibrate(). The radio's timestamps
  // line the two streams up only to a few samples, with an offset that is
  // new each time the streams are made, and every retune turns the phase
  // between them. Both are measured with receiver 2 briefly on receiver 1's
  // antenna -- the same ADC, so the same signal and the same noise -- and
  // taken out here: V is moved by vOffset samples and turned by vRot.
  enum class Cal { Off, Settling, Measuring, Done };
  Cal      cal = Cal::Off;
  int64_t  vSamples = 0;                 // samples receiver 2 has delivered
  int64_t  calFrom = 0;                  // vSamples when this calibration began
  int      calTries = 0;
  std::vector<std::complex<float>> calH, calV;
  int64_t  vOffset = 0;                  // added to receiver 2's sample index
  double   wrapW = 0.0;                  // the radio's stamp counter period in samples; 0 = it does not wrap
  int64_t  wrapK[2] = {0, 0};            // per receiver: turns of the counter undone
  double   wrapPend[2] = {0.0, 0.0};     // per receiver: a step back that looked like one turn ...
  int64_t  wrapPendAt[2] = {0, 0};       // ... and how many samples it had had by then
  int64_t  rxSamples[2] = {0, 0};        // per receiver: samples received since the stream opened
  uint64_t wraps = 0;                    // roll-overs seen
  std::complex<float> vRot {1.0f, 0.0f};
  // The check after a calibration, see crossCheck(): H and V, each on its
  // own port again, as EME65 gets them.
  enum class Xchk { Off, Waiting, Measuring };
  Xchk     xchk = Xchk::Off;
  int64_t  xFrom = 0;                    // receiver 1's sample the check starts at
  std::vector<std::complex<float>> xH, xV;

  // Shared with pop().
  QMutex             mx;
  std::deque<Packet> queue;

  void openNow();
  void openSecondAttached();
  void tune(uint64_t hz);
  void startCalibration(const char* why = "");
  void stopCalibration();
  void panMoved();
  void alignTick();
  void alignSlice();
  void switchSecondAntenna(const QString& ant);
  void logPans(const char* when);
  void calibrate();
  void startCrossCheck(double afterS);
  void crossCheck();
  void onIq(int idx, const int16_t* iq, size_t pairs);
  void unwrapStamp(int idx, int64_t& t);
  void emitPackets();
  void push(const Packet& p);
  void watchTick();
  void panelTick();
};

FlexXpolInput::FlexXpolInput(QObject* parent) : QObject(parent), d(new Impl)
{
  d->q = this;
  qRegisterMetaType<FlexPanelState>("FlexPanelState");   // crosses from the driver thread
  d->ctx = new QObject;                  // no parent: moved to the driver thread
  d->ctx->moveToThread(&d->thread);
  connect(&d->thread, &QThread::finished, d->ctx, &QObject::deleteLater);
  // Every status line into flexradio.log as well (direct: from either thread).
  connect(this, &FlexXpolInput::status, [](const QString& s) { xlog("%s\n", s.toUtf8().constData()); });
}

FlexXpolInput::~FlexXpolInput()
{
  if (d->thread.isRunning()) {
    // Close on the driver's own thread: it removes our streams, slices and
    // panadapters from the radio.
    QMetaObject::invokeMethod(d->ctx, [this] {
      if (d->retry) d->retry->stop();
      // Attached and mid-calibration: SmartSDR's V panadapter is on the H
      // antenna. Put it back first; the socket sends it before closing.
      if (d->dev && d->attach && d->second && d->antV != d->antH && !d->antV.isEmpty()
          && (d->cal == Impl::Cal::Settling || d->cal == Impl::Cal::Measuring))
        d->dev->setSecondCaptureAntenna(d->antV);
      if (d->dev) { d->dev->closeSecondCapture(); d->dev->close(); }
    }, Qt::BlockingQueuedConnection);
    d->thread.quit();
    d->thread.wait(3000);
  }
  delete d;
}

void FlexXpolInput::start(const QString& host, int rateHz, quint64 centerHz,
                          const QString& antH, const QString& antV, bool attach)
{
  d->attach = attach;
  d->host = host.trimmed();
  d->rate = (rateHz == 192000) ? 192000 : 96000;
  d->center = centerHz ? centerHz : d->center;
  d->antH = antH.trimmed().toUpper();
  d->antV = antV.trimmed().toUpper();
  d->xpol = !d->antV.isEmpty();
  if (!d->thread.isRunning()) d->thread.start();
  QMetaObject::invokeMethod(d->ctx, [this] { d->openNow(); }, Qt::QueuedConnection);
}

void FlexXpolInput::setCenter(quint64 hz)
{
  if (!hz) return;
  QMetaObject::invokeMethod(d->ctx, [this, hz] { d->tune(hz); }, Qt::QueuedConnection);
}

// Which SCU a port belongs to, measured on a FLEX-8600 (2026-11-09; the
// radio does not say, but RF gain is per SCU, so two panadapters that share
// it share one): RX_A and XVTA on one, RX_B and XVTB on the other. ANT1 and
// ANT2 go to whichever SCU is free, so they never clash.
QString FlexXpolInput::sameScuWarning(const QString& antH, const QString& antV)
{
  auto group = [](const QString& a) -> QChar {
    const QString p = a.trimmed().toUpper();
    if (p == QLatin1String("RX_A") || p == QLatin1String("XVTA")) return QLatin1Char('A');
    if (p == QLatin1String("RX_B") || p == QLatin1String("XVTB")) return QLatin1Char('B');
    return QChar();
  };
  const QChar gh = group(antH), gv = group(antV);
  if (gh.isNull() || gh != gv || antH.trimmed().toUpper() == antV.trimmed().toUpper())
    return QString();                 // other SCUs, or one port on purpose (a test)
  return QStringLiteral("H on %1 and V on %2 are on one SCU (RX_A and XVTA share one, RX_B and XVTB "
                        "the other): it hears one of them at a time. Put V on the other SCU's port, "
                        "or on ANT1 / ANT2.").arg(antH.trimmed().toUpper(), antV.trimmed().toUpper());
}

bool FlexXpolInput::parseDiscovery(const QByteArray& datagram, const QHostAddress& sender, Radio& out)
{
  FlexRadioDevice::RadioInfo ri;
  if (!FlexRadioDevice::parseDiscovery(datagram, sender, ri)) return false;
  out.ip = ri.ip;
  // GUI clients -- SmartSDR's station, a Flex Bridge, EME65 itself -- are in
  // gui_client_stations (comma separated, spaces sent as 0x7F); "status" is
  // no guide (WS-MAP's FlexInput, same rule).
  QString stations;
  const int at = datagram.indexOf("gui_client_stations=");
  if (at >= 0) {
    int end = at + 20;
    while (end < datagram.size() && datagram[end] != ' ' && datagram[end] != '\0') ++end;
    stations = QString::fromLatin1(datagram.mid(at + 20, end - at - 20)).replace(QChar(0x7F), ' ').replace(',', ", ");
  }
  out.smartSdr = !stations.isEmpty();
  out.freeSlot = ri.available_clients != 0;   // -1: an older radio that does not say
  QString label = ri.model.isEmpty() ? QStringLiteral("FlexRadio") : ri.model;
  if (!ri.nickname.isEmpty()) label += QStringLiteral(" \"%1\"").arg(ri.nickname);
  label += QStringLiteral("  %1").arg(ri.ip);
  if (out.smartSdr) label += QStringLiteral("  (in use by: %1)").arg(stations);
  else if (!out.freeSlot) label += QStringLiteral("  (no free client slot)");
  out.label = label;
  return true;
}

void FlexXpolInput::setCalibrateOnTune(bool on)
{
  QMetaObject::invokeMethod(d->ctx, [this, on] { d->calOnTune = on; }, Qt::QueuedConnection);
}

void FlexXpolInput::setVFollowsH(bool on)
{
  QMetaObject::invokeMethod(d->ctx, [this, on] {
    if (d->vFollowsH == on) return;
    d->vFollowsH = on;
    d->alignTries = 0;
    xlog("[FlexXpol] V follows H %s\n", on ? "on" : "off");
    if (on && d->attach && d->second) d->alignTick();   // bring V over now, not after a retune
  }, Qt::QueuedConnection);
}

void FlexXpolInput::setGain(int receiver, int db)
{
  QMetaObject::invokeMethod(d->ctx, [this, receiver, db] {
    if (!d->dev || !d->attached) return;
    if (d->attach) { d->say(QStringLiteral("Attached: SmartSDR sets its panadapters' gain"), true); return; }
    if (receiver == 1 && !d->second) return;
    if (d->dev->setCaptureRfGain(receiver, db))
      d->say(QStringLiteral("%1 gain %2%3 dB").arg(receiver ? QStringLiteral("V") : QStringLiteral("H"))
                 .arg(db > 0 ? QStringLiteral("+") : QString()).arg(db), false);
  }, Qt::QueuedConnection);
}

void FlexXpolInput::calibrateNow()
{
  QMetaObject::invokeMethod(d->ctx, [this] {
    if (!d->second) { d->say(QStringLiteral("No receiver 2 to line up"), true); return; }
    if (d->cal == Impl::Cal::Settling || d->cal == Impl::Cal::Measuring) return;
    // Attached with V not on H's center (alignTick() gave up while the
    // operator dragged): the two would hear different spectrum, correlation
    // 0 (N1AV, 2026-11-21). Line V up first; alignTick() calibrates then.
    if (d->attach && d->vMismatch) {
      xlog("[FlexXpol] Calibrate H/V pressed: V not on H's frequency - lining it up first\n");
      d->alignTries = 0;
      d->needCal = true;
      d->alignTick();
      return;
    }
    d->startCalibration("Calibrate H/V pressed");
  }, Qt::QueuedConnection);
}

// Driver thread: a line for the panel's status (and the status bar), for 10 s.
void FlexXpolInput::Impl::say(const QString& text, bool refused)
{
  notice = text;
  noticeRefused = refused;
  noticeUntil = QDateTime::currentMSecsSinceEpoch() + 10000;
  emit q->status(QStringLiteral("FlexRadio: ") + text);
}

int FlexXpolInput::pop(char* buf, int maxBytes)
{
  if (maxBytes < int(sizeof(Packet))) return 0;
  QMutexLocker lock(&d->mx);
  if (d->queue.empty()) return 0;
  std::memcpy(buf, &d->queue.front(), sizeof(Packet));
  d->queue.pop_front();
  return int(sizeof(Packet));
}

// Driver thread.
void FlexXpolInput::Impl::openNow()
{
  if (!panelTimer) {
    panelTimer = new QTimer(ctx);
    QObject::connect(panelTimer, &QTimer::timeout, ctx, [this] { panelTick(); });
    panelTimer->start(250);
  }
  if (!retry) {
    retry = new QTimer(ctx);
    retry->setSingleShot(true);
    QObject::connect(retry, &QTimer::timeout, ctx, [this] { openNow(); });
  }
  if (!dev) {
    dev = new FlexRadioDevice(ctx);
    dev->setRxCallback(0, [this](const int16_t* iq, size_t pairs) { onIq(0, iq, pairs); });
    dev->setRxCallback(1, [this](const int16_t* iq, size_t pairs) { onIq(1, iq, pairs); });
    QObject::connect(dev, &FlexRadioDevice::connectionLost, ctx, [this](const QString& why) {
      emit q->status(QStringLiteral("FlexRadio: ") + why);
      if (!dev->isOpen()) {
        attached = false;
        second = false;
        cal = Cal::Off;
        if (keyed) { keyed = false; emit q->radioKeyed(false); }
        retry->start(5000);
      }
    });
    // The radio transmits, whoever keyed it (WS, SmartSDR, a footswitch):
    // EME65 mutes its receiver for it. PTT requested and unkey requested
    // count too: the relays move and the receivers hear the transmitter.
    QObject::connect(dev, &FlexRadioDevice::interlockChanged, ctx,
                     [this](const FlexRadioDevice::InterlockInfo& il) {
      const QString st = il.state.toUpper();
      const bool k = st.contains(QStringLiteral("TRANSMIT")) || st.contains(QStringLiteral("PTT"))
                     || st.contains(QStringLiteral("UNKEY"));
      if (k == keyed) return;
      keyed = k;
      xlog("[FlexXpol] radio %s (interlock %s)\n", k ? "transmits - receiver muted" : "back on receive",
           st.toUtf8().constData());
      emit q->radioKeyed(k);
    });
    // Attached: SmartSDR moved its H panadapter (the operator tuned). Once
    // the panadapters are still, alignTick() moves V onto H's center and
    // calibrates; until then watchTick() holds Y at zero.
    QObject::connect(dev, &FlexRadioDevice::panCenterChanged, ctx, [this](uint64_t hz) {
      if (!attach || !hz || hz == center) return;
      center = hz;
      hMoved = true;
      alignTries = 0;                               // a new place for V: try again (N1AV, 2026-11-21)
      if (second && calOnTune) needCal = true;
      stopCalibration();                            // its samples are from before the move
      panMoved();
    });
    // SmartSDR went away and came back: the driver re-attached receiver 1;
    // receiver 2 is opened again from scratch.
    QObject::connect(dev, &FlexRadioDevice::reattached, ctx, [this] {
      second = false;
      cal = Cal::Off;
      fifo[1].clear();
      wrapK[1] = 0; wrapPend[1] = 0.0; rxSamples[1] = 0;
      center = dev->config().freq_hz ? dev->config().freq_hz : center;
      emit q->status(QStringLiteral("FlexRadio: SmartSDR is back - streaming again"));
      if (xpol && !singleScu) openNow();
    });
  }
  if (attached) {
    if (attach) {                                   // SmartSDR's V panadapter
      if (xpol && !second) openSecondAttached();
      return;
    }
    // Receiver 1 is up; this is a retry for receiver 2 alone. It starts on
    // receiver 1's antenna and goes to its own when calibrated.
    if (xpol && !second) {
      const uint32_t pan = dev->createPanadapter(center, antH.isEmpty() ? antV : antH);
      QString why;
      if (pan && dev->openSecondCapture(pan, center, true, why)) {
        second = true;
        startCalibration("receiver 2 opened");
      } else {
        // No panadapter: the radio has none left for it at this frequency --
        // a one-SCU radio (FLEX-6400) allows one per transverter band.
        emit q->status(QStringLiteral("FlexRadio: receiver 2 (V) not started: %1 - retrying in 5 s")
                           .arg(pan ? why : QStringLiteral("the radio has no panadapter for it at %1 MHz")
                                                .arg(center / 1e6, 0, 'f', 3)));
        retry->start(5000);
      }
    }
    return;
  }

  FlexRadioDevice::Config c;
  c.host = host;
  c.sample_rate = rate;
  c.freq_hz = center;
  c.rx_ant = antH;
  if (attach) {
    // SmartSDR's station; its H panadapter by antenna: the one near our saved
    // center, else the nearest on any band. The center cannot be typed while
    // attached, so a new EME65 on 432 kept looking at 144.125 (N1AV, 2026-12-29).
    c.mode = FlexRadioDevice::Config::Mode::Attach;
    c.pan_hz = center;
    c.pan_ant = antH;
    c.pan_any_band = true;
  } else {
    c.mode = FlexRadioDevice::Config::Mode::Standalone;  // a GUI client: one of the radio's slots
  }
  c.station = QStringLiteral("EME65");
  // A slice of our own on each panadapter: an Antenna Genius maps its ports
  // by SLICE, and with none it selects no antenna at all (WS-MAP, measured
  // 2026-10-31). Transverter ports do not care either way.
  c.own_slice = true;
  c.daxiq_channel = 1;
  c.radio_audio = false;                            // IQ only: no DAX audio streams
  c.roamer_slice = false;
  c.tx_enabled = false;                             // never keys anything
  c.designate_tx = false;                           // and no TX slice, so no footswitch keys ours
  dev->configure(c);
  if (!dev->open()) {
    const QString why = QString::fromStdString(dev->lastOpenError());
    // Own panadapters refused (0x50000007) while another station has its
    // panadapters there: on a transverter band the radio gives no more out
    // (N1AV's 6600 with SmartSDR started first; a FLEX-8600 with a Maestro on
    // 2 m the same, 2026-11-18). Each try connects as a station of its own,
    // which SmartSDR flashes as multiFLEX -- so say what to do, and try
    // again only every 30 s.
    const bool noPan = !attach && why.contains(QStringLiteral("50000007"));
    if (noPan) {
      openError = QStringLiteral("The radio has no panadapter left for EME65 at %1 MHz - another station "
                                 "(SmartSDR, a Maestro) has its panadapters there. Use \"Attach to SmartSDR\" "
                                 "in Settings, or start EME65 before SmartSDR")
                      .arg(center / 1e6, 0, 'f', 3);
      emit q->status(QStringLiteral("FlexRadio: %1 - retrying in 30 s").arg(openError));
      retry->start(30000);
      return;
    }
    // Attach mode with no SmartSDR / Maestro on the radio: the Radio panel
    // said only "Connecting to the radio" and the reason went by in the
    // status bar, so it looked like no IQ (N1AV, 2026-11-19).
    openError = attach && why.contains(QStringLiteral("no SmartSDR"))
                    ? QStringLiteral("Attach to SmartSDR: no SmartSDR or Maestro is connected to the radio. "
                                     "Start one, or choose \"Own panadapters\" in Settings > I/O Devices")
                    : why;
    emit q->status(QStringLiteral("FlexRadio: %1 - retrying in 5 s%2")
                       .arg(why, why.contains(QStringLiteral("cannot tune")) && !attach
                                 ? QStringLiteral(" (the Wide Graph's center frequency is the dial: type one the "
                                                  "radio can receive and press Enter)")
                                 : QString()));
    retry->start(5000);
    return;
  }
  if (dev->actualSampleRate() != rate) {
    emit q->status(QStringLiteral("FlexRadio: the radio will not stream %1 kHz DAX IQ (it offers %2 kHz) - "
                                  "set EME65's sample rate to match")
                       .arg(rate / 1000).arg(dev->actualSampleRate() / 1000));
    dev->close();
    return;                                         // no retry: it would refuse again
  }
  dev->startRx();
  attached = true;
  openError.clear();
  second = false;
  if (attach && dev->config().freq_hz) center = dev->config().freq_hz;   // SmartSDR's, not ours
  cal = Cal::Off;
  xchk = Xchk::Off;
  fifo[0].clear(); fifo[1].clear();
  vOffset = 0;
  wrapW = 0.0;
  for (int i = 0; i < 2; ++i) { wrapK[i] = 0; wrapPend[i] = 0.0; rxSamples[i] = 0; }
  vRot = {1.0f, 0.0f};
  const auto& ri = dev->radioInfo();
  const QString name = ri.nickname.isEmpty() ? ri.model
                       : QStringLiteral("%1 \"%2\"").arg(ri.model, ri.nickname);
  // One SCU (FLEX-6400, 6300, 6500, 8400): both panadapters would share it,
  // so moving V's antenna would move H's too. H alone, Y zeros.
  // Both on one antenna is fine there (two panadapters on one SCU): that
  // is a test setup, not H and V.
  singleScu = dev->scuCount() == 1 && antV != antH;
  if (xpol && singleScu)
    emit q->status(QStringLiteral("FlexRadio: %1 has one SCU - H only, V needs a radio with two "
                                  "(FLEX-6600 / 6700 / 8600); untick Xpol for one polarization")
                       .arg(name));
  emit q->status(QStringLiteral("FlexRadio: %1%2, receiver 1 (H) on %3 at %4 MHz, %5 kHz IQ")
                     .arg(name, attach ? QStringLiteral(" (attached to SmartSDR)") : QString(),
                          antH.isEmpty() ? QStringLiteral("the band's antenna") : antH)
                     .arg(center / 1e6, 0, 'f', 6).arg(rate / 1000));
  if (!watch) {
    watch = new QTimer(ctx);
    QObject::connect(watch, &QTimer::timeout, ctx, [this] { watchTick(); });
    watch->start(1000);
  }
  if (xpol && !singleScu) {
    const QString w = sameScuWarning(antH, antV);
    if (!w.isEmpty()) {
      xlog("[FlexXpol] %s\n", w.toUtf8().constData());
      say(w, true);
    }
    openNow();                                       // receiver 2
  }
}

// Driver thread, attached: receiver 2 is SmartSDR's panadapter on the V
// antenna nearest receiver 1's center. Its slice stays SmartSDR's; if it has
// none in the window the driver adds one (an Antenna Genius needs it).
void FlexXpolInput::Impl::openSecondAttached()
{
  uint32_t pan = 0;
  uint64_t best = 0;
  QStringList have;
  for (const auto& pc : dev->availablePans()) {
    have << pc.label();
    // By RX antenna or by transverter name: on a transverter band antKey()
    // is the transverter ("2mT"), and V on RX_B was never found (2026-11-18).
    if (pc.current || (pc.rxant.compare(antV, Qt::CaseInsensitive) != 0
                       && pc.antKey().compare(antV, Qt::CaseInsensitive) != 0)) continue;
    const uint64_t dist = pc.center_hz > center ? pc.center_hz - center : center - pc.center_hz;
    if (dist > FlexRadioDevice::kPanPickTolerHz) continue;
    if (!pan || dist < best) { pan = pc.id; best = dist; }
  }
  QString why;
  if (pan && dev->openSecondCapture(pan, center, false, why)) {
    second = true;
    needCal = true;                                // alignTick(): V onto H's center first
    alignTries = 0;
    panMoved();
    return;
  }
  emit q->status(QStringLiteral("FlexRadio: no V panadapter on %1 near %2 MHz in SmartSDR%3 - open one on the "
                                "same frequency as H; retrying in 5 s. Open now: %4")
                     .arg(antV).arg(center / 1e6, 0, 'f', 3)
                     .arg(why.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(why))
                     .arg(have.join(QStringLiteral(", "))));
  retry->start(5000);
}

// Driver thread: both receivers to `hz`, panadapter and slice alike. A
// retune turns the phase between the two receivers, so calibrate again --
// unless the operator turned that off (then dPhi needs finding again).
void FlexXpolInput::Impl::tune(uint64_t hz)
{
  if (attach) {                                    // SmartSDR tunes; we follow it
    if (hz != center)
      emit q->status(QStringLiteral("FlexRadio: attached to SmartSDR - tune its panadapters there"));
    return;
  }
  if (hz == center) return;
  // Not while the radio is on the air: our slices are on these panadapters,
  // and one of them may be the TX slice (the design's TX interlock rule).
  if (dev && attached) {
    const QString st = dev->interlockInfo().state.toUpper();
    if (dev->txInfo().tune || st.contains(QStringLiteral("TRANSMIT")) || st.contains(QStringLiteral("PTT"))
        || st.contains(QStringLiteral("UNKEY"))) {
      say(QStringLiteral("Not retuned: the radio is transmitting - try again when it is back on receive"), true);
      return;
    }
  }
  center = hz;
  if (!dev || !attached) return;                   // opens there when it attaches
  dev->setFrequency(hz);
  dev->setSliceFrequency(hz);
  if (second) {
    dev->setSecondCapturePanCenter(hz);
    dev->setSecondCaptureSliceFreq(hz);
    if (calOnTune) startCalibration("retuned");
  }
  say(QStringLiteral("Receivers to %1 MHz").arg(hz / 1e6, 0, 'f', 6), false);
}

// Driver thread: receiver 2 onto receiver 1's antenna, then let it settle
// and measure (calibrate(), from emitPackets()). Meanwhile the Y channel
// carries zeros, so EME65 hears H alone for those few seconds.
void FlexXpolInput::Impl::startCalibration(const char* why)
{
  if (!second) return;
  xlog("[FlexXpol] calibration starts (%s)\n", why);
  // Attached, this is SmartSDR's V panadapter: its antenna shows H for the
  // few seconds this takes, then goes back (calibrate()).
  if (!antH.isEmpty() && antH != antV) switchSecondAntenna(antH);
  cal = Cal::Settling;
  xchk = Xchk::Off;
  lastCal.clear();
  calFrom = vSamples;
  calH.clear();
  calV.clear();
  emit q->status(QStringLiteral("FlexRadio: calibrating receiver 2 against receiver 1 on %1%2")
                     .arg(antH.isEmpty() ? QStringLiteral("receiver 1's antenna") : antH,
                          attach ? QStringLiteral(" - SmartSDR's V panadapter shows %1 for ~3 s").arg(antH)
                                 : QString()));
}

// Driver thread: a calibration whose samples no longer count (a panadapter
// moved). V goes back to its own antenna; the next one is alignTick()'s.
void FlexXpolInput::Impl::stopCalibration()
{
  if (cal != Cal::Settling && cal != Cal::Measuring) return;
  xlog("[FlexXpol] calibration stopped: a panadapter moved\n");
  cal = Cal::Off;
  calH.clear();
  calV.clear();
  calTries = 0;
  if (!antV.isEmpty() && antV != antH) {
    switchSecondAntenna(antV);
    muteTo = fifo[0].end() + int64_t(V_MUTE_AFTER_S * rate);
  }
}

// Driver thread, attached: a panadapter moved; look again once they are
// still (every further move starts the wait over).
void FlexXpolInput::Impl::panMoved()
{
  if (!settle) {
    settle = new QTimer(ctx);
    settle->setSingleShot(true);
    QObject::connect(settle, &QTimer::timeout, ctx, [this] { alignTick(); });
  }
  settle->start(ALIGN_SETTLE_MS);
}

// Driver thread, attached, both panadapters on one center: SmartSDR's slice
// on V's panadapter to the frequency of its slice on H's, so the operator
// sees one frequency on both (N6NU, 2026-11-18). autopan=0: the panadapter
// stays. Never while the radio transmits -- V's slice may be the TX slice.
void FlexXpolInput::Impl::alignSlice()
{
  int hi = -1, vi = -1;
  uint64_t hHz = 0, vHz = 0;
  bool hTx = false, vTx = false;
  if (!dev->captureSlice(0, hi, hHz, hTx) || !dev->captureSlice(1, vi, vHz, vTx) || !hHz || hHz == vHz)
    return;
  const QString st = dev->interlockInfo().state.toUpper();
  if (dev->txInfo().tune || st.contains(QStringLiteral("TRANSMIT")) || st.contains(QStringLiteral("PTT"))
      || st.contains(QStringLiteral("UNKEY"))) {
    xlog("[FlexXpol] V's slice not moved: the radio is transmitting\n");
    panMoved();                                    // try again when it is back on receive
    return;
  }
  if (dev->tuneSliceOnPan(vi, hHz))
    emit q->status(QStringLiteral("FlexRadio: SmartSDR's slice on V (%1 MHz) to H's slice frequency %2 MHz")
                       .arg(vHz / 1e6, 0, 'f', 6).arg(hHz / 1e6, 0, 'f', 6));
  else
    xlog("[FlexXpol] tuning V's slice %d to %.6f MHz refused\n", vi, hHz / 1e6);
}

// Driver thread, attached: the panadapters have been still for
// ALIGN_SETTLE_MS. V not on H's center: move it there and wait again. On it:
// calibrate if anything moved.
void FlexXpolInput::Impl::alignTick()
{
  if (!dev || !attached || !attach || !second) return;
  if (cal == Cal::Settling || cal == Cal::Measuring) return;   // the button's; it finishes
  if (hMoved) {
    hMoved = false;
    emit q->status(QStringLiteral("FlexRadio: SmartSDR moved H to %1 MHz").arg(center / 1e6, 0, 'f', 6));
  }
  uint64_t vc = 0;
  for (const auto& pc : dev->availablePans())
    if (pc.id == dev->secondCapturePan()) vc = pc.center_hz;
  if (vc && vc != center) {
    if (!vFollowsH) {                              // the operator lines them up
      if (alignTries++ == 0)
        emit q->status(QStringLiteral("FlexRadio: SmartSDR's V panadapter is at %1 MHz, H at %2 MHz - "
                                      "V is left out until both are on one frequency")
                           .arg(vc / 1e6, 0, 'f', 6).arg(center / 1e6, 0, 'f', 6));
      return;
    }
    if (alignTries >= ALIGN_MAX_TRIES) {
      if (alignTries++ == ALIGN_MAX_TRIES)
        emit q->status(QStringLiteral("FlexRadio: SmartSDR's V panadapter stays at %1 MHz, H is at %2 MHz - "
                                      "V is left out until both are on one frequency")
                           .arg(vc / 1e6, 0, 'f', 6).arg(center / 1e6, 0, 'f', 6));
      return;
    }
    ++alignTries;
    if (dev->moveSecondCapturePan(center)) {
      emit q->status(QStringLiteral("FlexRadio: SmartSDR's V panadapter was at %1 MHz - moved to H's %2 MHz")
                         .arg(vc / 1e6, 0, 'f', 6).arg(center / 1e6, 0, 'f', 6));
      if (calOnTune) needCal = true;
      else muteTo = fifo[0].end() + int64_t(V_MUTE_AFTER_S * rate);
    } else {
      xlog("[FlexXpol] moving V's panadapter to %.6f MHz refused\n", center / 1e6);
    }
    panMoved();                                    // look again once it has gone there
    return;
  }
  alignTries = 0;
  if (vMismatch) {
    vMismatch = false;
    emit q->status(QStringLiteral("FlexRadio: H and V on one frequency again"));
  }
  if (vFollowsH) alignSlice();
  if (needCal) {
    needCal = false;
    startCalibration("panadapters still");
  }
}

// Driver thread: receiver 2 to `ant`, noting when (see OWN_SWITCH_GRACE_MS).
void FlexXpolInput::Impl::switchSecondAntenna(const QString& ant)
{
  ownSwitchMs = QDateTime::currentMSecsSinceEpoch();
  dev->setSecondCaptureAntenna(ant);
}

// Driver thread: both panadapters as the radio reports them, into the log.
void FlexXpolInput::Impl::logPans(const char* when)
{
  for (const auto& pc : dev->availablePans())
    xlog("[FlexXpol] %s: pan %s%s at %.6f MHz, rxant %s, xvtr %s\n", when, pc.label().toUtf8().constData(),
         pc.current ? " (H)" : pc.id == dev->secondCapturePan() ? " (V)" : "",
         pc.center_hz / 1e6, pc.rxant.toUtf8().constData(), pc.xvtr.toUtf8().constData());
  // Which panadapter each DAX IQ stream really carries: V must not be H's.
  for (const auto& [id, pan] : dev->daxIqStreamPans())
    xlog("[FlexXpol] %s: DAX IQ stream 0x%08X on pan 0x%08X%s\n", when, id, pan,
         id == dev->captureStreamId(0) ? " (H)" : id == dev->captureStreamId(1) ? " (V)" : "");
}

// Driver thread: half a second of both receivers on one antenna, lined up by
// the radio's timestamps and by what is already corrected. The same ADC feeds
// both, so V is H moved by a whole number of samples and turned by the
// difference between their NCOs: find the lag with the highest normalized
// correlation, take V's index back by it and turn V by its phase.
void FlexXpolInput::Impl::calibrate()
{
  // The lag by FFT cross-correlation over +-rate/16, zero-padded so it does
  // not wrap; then the exact normalized correlation and its phase at that
  // lag, in the time domain.
  const XCorr xc = xcorr(calH, calV, rate / CAL_MAX_LAG_DIV, false);
  const int best = xc.lag;
  const double bestC = xc.corr;
  if (bestC < CAL_MIN_CORR) {
    // Not one signal on both: receiver 2 not on receiver 1's antenna after
    // all, or the radio still settling. Try again, then give up and leave
    // things as they were.
    xlog("[FlexXpol] calibration %d failed: correlation %.3f at %+d samples\n",
         calTries + 1, bestC, best);
    if (++calTries < 3) { startCalibration("retry after a failed calibration"); return; }
    emit q->status(QStringLiteral("FlexRadio: calibration failed (correlation %1) - H and V may not be "
                                  "lined up; check that both receivers can use %2")
                       .arg(bestC, 0, 'f', 2).arg(antH));
    lastCal = QStringLiteral("calibration FAILED %1 UTC (correlation %2)")
                  .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("HH:mm:ss")))
                  .arg(bestC, 0, 'f', 2);
  } else {
    // V[i + best] is H[i]: receiver 2's samples belong `best` earlier.
    // (best is the lag left after the timestamps: a few samples on a
    // FLEX-8600, hundreds on a FLEX-6400.)
    vOffset -= best;
    fifo[1].base -= best;
    // calV was taken with vRot already applied: add what is still missing.
    const float ph = float(xc.phase);
    vRot *= std::polar(1.0f, ph);
    xlog("[FlexXpol] calibrated: receiver 2 %+d samples, %+.1f deg (correlation %.4f); "
         "total offset %+lld samples, rotation %+.1f deg\n",
         best, ph * 180.0 / M_PI, bestC, (long long)vOffset, double(std::arg(vRot)) * 180.0 / M_PI);
    emit q->status(QStringLiteral("FlexRadio: H and V lined up (receiver 2 moved %1 samples, turned %2 deg, "
                                  "correlation %3)")
                       .arg(best).arg(double(ph) * 180.0 / M_PI, 0, 'f', 1).arg(bestC, 0, 'f', 3));
    lastCal = QStringLiteral("lined up %1 UTC: %2 samples, %3 deg, correlation %4")
                  .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("HH:mm:ss")))
                  .arg((long long)vOffset).arg(double(std::arg(vRot)) * 180.0 / M_PI, 0, 'f', 1)
                  .arg(bestC, 0, 'f', 3);
  }
  calH.clear();
  calV.clear();
  calTries = 0;
  cal = Cal::Done;
  stampEvents = 0;      // the start's backlog is logged; log what comes later too
  logPans("calibration done");
  // Our own V panadapter belongs on H's center (on firmware 3.10.15 it was
  // seen 25 kHz off); SmartSDR's, attached, is watchTick()'s business.
  if (!attach) {
    for (const auto& pc : dev->availablePans())
      if (pc.id == dev->secondCapturePan() && pc.center_hz && pc.center_hz != center) {
        xlog("[FlexXpol] V panadapter at %.6f MHz, H at %.6f MHz - moving V\n", pc.center_hz / 1e6, center / 1e6);
        dev->setSecondCapturePanCenter(center);
      }
  }
  if (!antV.isEmpty() && antV != antH) {
    switchSecondAntenna(antV);
    muteTo = fifo[0].end() + int64_t(V_MUTE_AFTER_S * rate);
    emit q->status(QStringLiteral("FlexRadio: receiver 2 (V) on %1").arg(antV));
    startCrossCheck(V_MUTE_AFTER_S + 1.0);
  }
}

// Driver thread: the check after a calibration, `afterS` from now on
// receiver 1's timeline.
void FlexXpolInput::Impl::startCrossCheck(double afterS)
{
  xchk = Xchk::Waiting;
  xFrom = fifo[0].end() + int64_t(afterS * rate);
  xH.clear();
  xV.clear();
}

// Driver thread: a second of H and V, each on its own port again, as EME65
// gets them. The calibration lines the two up with receiver 2 on receiver
// 1's antenna, and so on receiver 1's SCU: it cannot see what differs
// between the SCUs (RX_A is on one, RX_B on the other). With one signal on
// both ports (a splitter), this shows that difference: a lag, a phase, and
// a delay below a sample that turns the phase across the band. Without one,
// the correlation is low and the line says so; it is then not repeated.
void FlexXpolInput::Impl::crossCheck()
{
  const XCorr xc = xcorr(xH, xV, rate / CAL_MAX_LAG_DIV, true);
  xH.clear();
  xV.clear();
  xchk = Xchk::Off;
  const double late = xc.lag + xc.frac;                       // samples, V behind H
  const double edge = 180.0 * xc.frac;                         // deg at +-rate/2 from the delay below a sample
  // Two antennas that hear one strong signal tell the lag too: theirs
  // differ by nanoseconds, a sample is microseconds. The phase and the
  // delay below a sample are the SCUs' alone only with a splitter.
  const bool common = xc.corr >= 0.3;
  const bool wide = xc.sharp >= 3.0;
  xlog("[FlexXpol] H/V check, V on %s, H on %s: V %+d samples %+.3f (%+.3f us) late, phase %+.1f deg, "
       "%+.1f deg at the band edges from the delay, V %+.1f dB against H (a straight wave at %.1f deg), "
       "correlation %.4f, peak %.1fx%s\n",
       antV.toUtf8().constData(), antH.toUtf8().constData(), xc.lag, xc.frac, late / rate * 1e6,
       xc.phase * 180.0 / M_PI, edge, 20.0 * std::log10(xc.vh + 1e-30),
       std::atan(xc.vh) * 180.0 / M_PI, xc.corr, xc.sharp,
       !common ? " - the two ports hear different signals, so this means nothing (one signal on both, "
                 "e.g. a splitter, measures the SCUs against each other)"
       : !wide ? " - a narrow signal: the phase and the level hold, the lag and the delay need one across "
                 "the band (noise)"
               : "");
  if (common) startCrossCheck(30.0);                           // one signal on both: watch it
}

// Driver thread: receiver `idx`'s raw stamp `t` onto the unwrapped scale,
// for a radio whose stamp counter wraps (see stampWrapPeriod()). The period
// is learned from two steps back by the same one, that period of samples
// apart -- a stream's start-up jumps are not mistaken for it. From then on
// each stamp takes the turn of the counter that puts it next to where this
// receiver is, or, starting, where the other one is: both on one scale.
void FlexXpolInput::Impl::unwrapStamp(int idx, int64_t& t)
{
  Fifo const& f = fifo[idx];
  Fifo const& o = fifo[1 - idx];
  int64_t const own = f.base >= 0 ? f.end() - (idx == 1 ? vOffset : 0) : -1;
  if (wrapW == 0.0) {
    if (own < 0) return;
    int64_t const back = own - t;
    if (back <= STAMP_JITTER) return;
    double const w = stampWrapPeriod(back, rate);
    if (w == 0.0) return;
    if (wrapPend[idx] != w || std::abs(double(rxSamples[idx] - wrapPendAt[idx]) - w) > 2.0 * STAMP_JITTER) {
      wrapPend[idx] = w;                            // the first such step: wait for the next
      wrapPendAt[idx] = rxSamples[idx];
      return;
    }
    wrapW = w;
    xlog("[FlexXpol] receiver %d: the radio's stamp counter wraps every %.1f samples (%.4f s) - "
         "unwrapping it\n", idx + 1, w, w / rate);
  }
  int64_t const ref = own >= 0 ? own : o.base >= 0 ? o.end() - (idx == 0 ? vOffset : 0) : -1;
  if (ref >= 0) {
    int64_t const k = std::llround(double(ref - t) / wrapW);
    if (k != wrapK[idx] && (++wraps <= 4 || wraps % 1000 == 0))
      xlog("[FlexXpol] receiver %d stamp counter rolled over (turn %lld) - unwrapped; %llu so far\n",
           idx + 1, (long long)k, (unsigned long long)wraps);
    wrapK[idx] = k;
  }
  t += std::llround(double(wrapK[idx]) * wrapW);
}

// Driver thread, from the radio's UDP stream: one delivery of capture `idx`.
// The radio's timestamp says where it sits on the shared sample clock; the
// two FIFOs are matched up on that, never on arrival order -- the two DAX IQ
// streams come in packets that do not start on the same sample.
void FlexXpolInput::Impl::onIq(int idx, const int16_t* iq, size_t pairs)
{
  ++got[idx];
  Fifo& f = fifo[idx];
  int64_t t = dev->iqDeliveryTime(idx);   // -1: the driver's zeros for a lost packet
  if (t >= 0) unwrapStamp(idx, t);
  if (t >= 0 && idx == 1) t += vOffset;
  if (t >= 0 && f.base < 0) {
    f.base = t;                                   // where this receiver starts on the radio's clock
  } else if (t >= 0 && second) {
    // Two receivers: the timestamps keep each on the shared clock. Within
    // the jitter they are trusted to the VITA counter (the driver already
    // fills its gaps); past it a loss the 4-bit counter missed is filled up
    // to the stamp -- which keeps the receiver on the shared clock, so no
    // calibration -- and a jump starts the timeline over.
    const int64_t gap = t - f.end();
    if (std::abs(gap) > STAMP_JITTER) {
      const bool own = QDateTime::currentMSecsSinceEpoch() - ownSwitchMs < OWN_SWITCH_GRACE_MS;
      const bool filled = gap > 0 && gap < rate;
      if (++stampEvents <= 50 || stampEvents % 1000 == 0)
        xlog("[FlexXpol] receiver %d stamp %s %+lld samples (%.3f s)%s%s; event %llu\n", idx + 1,
             filled ? "gap" : "jump", (long long)gap, double(gap) / rate,
             own ? ", just after our antenna switch" : "",
             cal == Cal::Done ? "" : ", while calibrating", (unsigned long long)stampEvents);
      if (filled) {
        f.zeros(size_t(gap));                     // lost more than the 4-bit counter saw
        padded += uint64_t(gap);
      } else {
        // Jumped (a long stall, a stream the radio started over): start this
        // receiver's timeline over from its stamp. Whatever the other one
        // holds that is older is dropped when they are matched up again. No
        // calibration (see the note at OWN_SWITCH_GRACE_MS): the stamps
        // keep the two on one clock.
        f.clear();
        f.base = t;
        ++resyncs;
        if (idx == 0) muteTo = -1;                // on the old timeline
        if (xchk != Xchk::Off) startCrossCheck(1.0);   // not across the break
      }
    }
  } else if (f.base < 0) {
    // One receiver needs no timestamps (the VITA counter keeps it whole);
    // without any, start it anywhere.
    if (second || xpol) { if (t < 0) return; }
    f.base = 0;
  }
  f.v.insert(f.v.end(), iq, iq + 2 * pairs);
  rxSamples[idx] += int64_t(pairs);
  if (idx == 1 && t >= 0) vSamples += int64_t(pairs);   // real samples, not the driver's filler
  if (t >= 0 || idx == 0) {                     // the level, for the panel
    double p = 0.0;
    for (size_t i = 0; i < 2 * pairs; ++i) p += double(iq[i]) * double(iq[i]);
    pow2[idx] += p;
    powN[idx] += pairs;
  }
  emitPackets();
}

// Driver thread: as many datagrams as both receivers have samples for.
// x'[n] = (-1)^n * conj(x[n]) on each polarization, the Linrad convention the
// Flex bridge's LinradServer uses, so a spectrum looks the same either way.
void FlexXpolInput::Impl::emitPackets()
{
  Fifo& h = fifo[0];
  Fifo& v = fifo[1];
  if (!xpol) {
    while (h.size() >= 348) {
      Packet p {};
      for (int j = 0; j < 348; ++j, ++n) {
        const int sign = (n & 1) ? -1 : 1;
        const int16_t* s = h.at(size_t(j));
        p.d[2 * j]     = clamp16( sign * int(s[0]));
        p.d[2 * j + 1] = clamp16(-sign * int(s[1]));
      }
      p.nrx = +1;
      h.drop(348);
      push(p);
    }
    return;
  }
  // No receiver 2 (yet, or ever on a one-SCU radio): H goes out as it comes,
  // Y zeros -- nothing to wait for.
  if (!second) {
    while (h.size() >= 174) {
      Packet p {};
      for (int j = 0; j < 174; ++j, ++n) {
        const int sign = (n & 1) ? -1 : 1;
        const int16_t* x = h.at(size_t(j));
        p.d[4 * j]     = clamp16( sign * int(x[0]));
        p.d[4 * j + 1] = clamp16(-sign * int(x[1]));
      }
      p.nrx = +2;
      h.drop(174);
      push(p);
    }
    v.clear();
    return;
  }
  // A receiver that has gone quiet must not hold the other one up: past half
  // a second ahead, the quiet one is zero-filled to a quarter second behind.
  const int64_t lead = rate / 2;
  for (int i = 0; i < 2; ++i) {
    Fifo& a = fifo[i];
    Fifo& b = fifo[1 - i];
    if (a.base < 0) continue;
    if (b.base < 0 ? int64_t(a.size()) > lead : a.end() - b.end() > lead) {
      if (b.base < 0) b.base = a.base;
      const int64_t to = a.end() - rate / 4;
      if (to > b.end()) { const size_t z = size_t(to - b.end()); b.zeros(z); padded += z; }
    }
  }
  if (h.base < 0 || v.base < 0) return;
  // Line them up: drop whatever one holds from before the other's first sample.
  if (h.base < v.base) h.drop(size_t(v.base - h.base));
  if (v.base < h.base) v.drop(size_t(h.base - v.base));
  if (h.base != v.base) return;                   // one ran dry while dropping
  const bool turn = vRot != std::complex<float>(1.0f, 0.0f);
  const int64_t settle = int64_t(CAL_SETTLE_S * rate);
  const size_t measure = size_t(CAL_MEASURE_S * rate);
  while (h.size() >= 174 && v.size() >= 174) {
    Packet p {};
    for (int j = 0; j < 174; ++j, ++n) {
      const int sign = (n & 1) ? -1 : 1;
      const int16_t* x = h.at(size_t(j));
      const int16_t* y = v.at(size_t(j));
      std::complex<float> yc(y[0], y[1]);
      if (turn) yc *= vRot;
      if (vMismatch) yc = 0.0f;                   // V on another frequency: H alone
      if (h.base + j < muteTo) yc = 0.0f;         // V just switched back: not settled yet
      if (xchk != Xchk::Off && cal == Cal::Done && !vMismatch && h.base + j >= xFrom) {
        xchk = Xchk::Measuring;
        if (xH.size() < size_t(rate)) {
          xH.emplace_back(float(x[0]), float(x[1]));
          xV.push_back(yc);
        }
      }
      if (cal == Cal::Settling || cal == Cal::Measuring) {
        if (cal == Cal::Settling && vSamples - calFrom >= settle) cal = Cal::Measuring;
        if (cal == Cal::Measuring && calH.size() < measure) {
          calH.emplace_back(float(x[0]), float(x[1]));
          calV.push_back(yc);
        }
        yc = 0.0f;                                // H alone while calibrating
      }
      p.d[4 * j]     = clamp16( sign * int(x[0]));
      p.d[4 * j + 1] = clamp16(-sign * int(x[1]));
      p.d[4 * j + 2] = clamp16( sign * int(std::lround(yc.real())));
      p.d[4 * j + 3] = clamp16(-sign * int(std::lround(yc.imag())));
    }
    p.nrx = +2;
    h.drop(174);
    v.drop(174);
    push(p);
    if (cal == Cal::Measuring && calH.size() >= measure) {
      calibrate();
      return;                                     // V's timeline moved: line up again next time
    }
    if (xchk == Xchk::Measuring && xH.size() >= size_t(rate)) crossCheck();
  }
}

void FlexXpolInput::Impl::push(const Packet& in)
{
  Packet p = in;
  p.cfreq = center / 1e6;
  p.msec = int32_t(QDateTime::currentMSecsSinceEpoch() % 86400000);
  p.iblk = blk++;
  QMutexLocker lock(&mx);
  if (queue.size() >= MAX_QUEUED) queue.pop_front();
  queue.push_back(p);
}

// Driver thread: the Radio panel's snapshot, as WS-MAP's Flex input builds
// it, plus a line per receiver and the last calibration.
void FlexXpolInput::Impl::panelTick()
{
  FlexPanelState s;
  s.connection = !attached ? (openError.isEmpty() ? QStringLiteral("Connecting to the radio")
                               : attach ? QStringLiteral("Waiting for SmartSDR") : QStringLiteral("Not connected"))
               : attach ? (dev && !dev->boundStation().isEmpty()
                           ? QStringLiteral("Attached to %1").arg(dev->boundStation())
                           : QStringLiteral("Attached to SmartSDR"))
                        : QStringLiteral("Own panadapters");
  if (dev && attached) {
    s.connected = true;
    s.model = dev->radioInfo().model;
    s.nickname = dev->radioInfo().nickname;
    s.daxIq = dev->config().daxiq_channel;
    s.iqMissing = quiet[0] >= 3 || (second && quiet[1] >= 3);
    auto const f = dev->followedSlice();
    if (f.valid) {
      s.sliceLetter = f.letter; s.sliceMode = f.mode; s.sliceHz = f.freq; s.sliceTx = f.tx;
      s.rxAnt = f.rxant; s.txAnt = f.txant; s.txAnts = f.txants;
    }
    s.txSliceLetter = f.tx_letter;
    auto const& il = dev->interlockInfo();
    s.txAllowed = il.tx_allowed; s.interlockState = il.state; s.interlockReason = il.reason;
    auto const& tx = dev->txInfo();
    s.tuning = tx.tune; s.rfPower = tx.rfpower; s.tunePower = tx.tunepower;
    auto const& m = dev->meters();
    s.fwdW = m.fwd_w; s.swr = m.swr; s.paTempC = m.pa_temp_c; s.volts = m.volts_a; s.paAmps = m.pa_amps;
    s.alcDbfs = m.alc_dbfs;
    auto const& a = dev->amplifier();
    s.ampPresent = a.present; s.ampModel = a.model; s.ampState = a.state;
    s.ampMetered = m.amp;
    s.ampFwdW = m.amp_fwd_w; s.ampSwr = m.amp_swr; s.ampDriveW = m.amp_drv_w; s.ampTempC = m.amp_temp_c;
    s.tunerMetered = m.tuner;
    s.tunerFwdW = m.tuner_fwd_w; s.tunerSwr = m.tuner_swr;
    auto const& t = dev->tuner();
    s.tunerPresent = t.present; s.tunerOperate = t.operate; s.tunerBypass = t.bypass; s.tunerTuning = t.tuning;

    QString hAnt = antH, vAnt;
    uint64_t vHz = 0;
    for (const auto& pc : dev->availablePans()) {
      if (pc.current) hAnt = pc.antKey();
      else if (second && pc.id == dev->secondCapturePan()) { vAnt = pc.antKey(); vHz = pc.center_hz; }
    }
    // Our own V panadapter is where we put it: H's center. The radio's status
    // keeps the center it was created with (the band's default slice, e.g.
    // 144.100 on a 2 m transverter) after `display pan set center` -- N1AV's
    // panel showed V 25 kHz off while the calibration's correlation of 1.000
    // proved both on one frequency; a FLEX-8600 did the same (2026-11-09).
    // SmartSDR's, attached, is where SmartSDR put it: the status is all we have.
    if (!attach) vHz = center;
    // Our own slice, likewise: firmware 3.10.15 moves it on `slice tune` but
    // sends us no status, so the header kept the frequency band persistence
    // restored it at -- N1AV's showed Slice B 144.130 with H and V on 144.125
    // (2026-11-15); on a FLEX-6400 with 3.10.15 only a new `sub slice all`
    // showed the tuned frequency.
    if (!attach && f.valid) s.sliceHz = center;
    QStringList lines;
    lines << QStringLiteral("H  %1  %2 MHz").arg(hAnt).arg(center / 1e6, 0, 'f', 6);
    if (xpol) {
      lines << (second ? QStringLiteral("V  %1  %2 MHz%3").arg(vAnt).arg(vHz / 1e6, 0, 'f', 6)
                             .arg(vMismatch ? QStringLiteral("  - not H's frequency, left out") : QString())
                       : singleScu ? QStringLiteral("V  none: one SCU (Y = zeros)")
                       : QStringLiteral("V  %1  not open").arg(antV));
      if (cal == Cal::Settling || cal == Cal::Measuring)
        lines << QStringLiteral("calibrating on %1 ...").arg(antH);
      else if (!lastCal.isEmpty())
        lines << lastCal;
    }
    s.receivers = lines.join(QLatin1Char('\n'));
    s.dialHz = center;
    s.dialEditable = !attach;                       // attached, SmartSDR tunes its panadapters
    s.canCalibrate = second;
    // Receivers: gain (the radio's steps, asked once) and IQ level.
    for (int i = 0; i < 2; ++i) {
      if (powN[i]) levelDb[i] = float(10.0 * std::log10(pow2[i] / double(powN[i]) / (32767.0 * 32767.0) + 1e-20));
      else if (i == 1 && !second) levelDb[i] = -200.0f;
      pow2[i] = 0.0;
      powN[i] = 0;
    }
    if (!gainStep) dev->captureRfGainRange(0, gainLo, gainHi, gainStep);
    s.receiverRows = true;
    s.hasV = second;
    s.vNote = !xpol ? QStringLiteral("Xpol off") : singleScu ? QStringLiteral("one SCU")
            : second ? QString() : QStringLiteral("not open");
    s.gainEditable = !attach;
    s.gainLo = gainLo; s.gainHi = gainHi; s.gainStep = gainStep;
    s.gainKnownH = dev->captureRfGain(0, s.gainH);
    s.gainKnownV = second && dev->captureRfGain(1, s.gainV);
    s.levelH = levelDb[0];
    s.levelV = levelDb[1];
  }
  if (!notice.isEmpty() && QDateTime::currentMSecsSinceEpoch() < noticeUntil) {
    s.notice = notice;
    s.noticeRefused = noticeRefused;
  }
  if (!attached && !openError.isEmpty()) {           // why it is not connected, in the status line
    s.notice = openError;
    s.noticeRefused = true;
  }
  emit q->panelState(s);
}

// Driver thread, every second: say so when a receiver stops delivering.
void FlexXpolInput::Impl::watchTick()
{
  if (!dev || !attached) return;
  // Attached: SmartSDR's V panadapter must sit on H's center, or X and Y
  // are two different slices of spectrum. Until it does, Y carries zeros.
  if (attach && second) {
    uint64_t vc = 0;
    for (const auto& pc : dev->availablePans())
      if (pc.id == dev->secondCapturePan()) vc = pc.center_hz;
    const bool mis = vc && vc != center;
    if (mis != vMismatch) {
      vMismatch = mis;
      xlog("[FlexXpol] V panadapter at %.6f MHz, H at %.6f MHz%s\n", vc / 1e6, center / 1e6,
           mis ? " - V left out until alignTick() lines them up" : "");
      if (mis) {
        // The operator moved V (or H, and V not yet after it): alignTick()
        // brings V over once both are still, then calibrates.
        stopCalibration();
        if (calOnTune) needCal = true;
      }
      if (!settle || !settle->isActive()) panMoved();
    }
    // A slice tuned within its panadapter moves no panadapter: B follows A
    // from here.
    int hi = -1, vi = -1;
    uint64_t hHz = 0, vHz = 0;
    bool hTx = false, vTx = false;
    if (vFollowsH && !mis && (!settle || !settle->isActive())
        && dev->captureSlice(0, hi, hHz, hTx) && dev->captureSlice(1, vi, vHz, vTx) && hHz && hHz != vHz)
      panMoved();
  }
  for (int i = 0; i < (second ? 2 : 1); ++i) {
    const uint64_t g = got[i].load();
    if (g != seen[i]) {
      if (quiet[i] >= 3)
        emit q->status(QStringLiteral("FlexRadio: receiver %1 IQ back").arg(i + 1));
      seen[i] = g;
      quiet[i] = 0;
    } else if (++quiet[i] == 3) {
      emit q->status(QStringLiteral("FlexRadio: no IQ from receiver %1 (%2)%3")
                         .arg(i + 1).arg(i ? QStringLiteral("V") : QStringLiteral("H"))
                         .arg(dev->daxIqChannelBusy() && i == 0
                              ? QStringLiteral(" - its DAX IQ channel was taken by another program")
                              : QString()));
    }
  }
}
