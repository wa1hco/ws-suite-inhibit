// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "flexinput.h"
#include "FlexBands.h"
#include "FlexRadioDevice.h"

#include <QDateTime>
#include <QHostAddress>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>

namespace {
  // The Linrad datagram as SoundInThread reads it (its linradBuffer): 24-byte
  // header, then int16 I/Q pairs. 1024 pairs is the wide-mode packet it accepts;
  // an even count keeps the (-1)^n sign running on across packets.
  constexpr int PAIRS = 1024;
  struct Packet {
    double   cfreq;          // panadapter centre, MHz
    int32_t  msec;           // ms of the UTC day
    float    userfreq;
    int32_t  iptr;
    uint16_t iblk;
    int8_t   nrx;            // +1: one channel, int16 pairs
    char     iusb;
    int16_t  iq[2 * PAIRS];
  };
  static_assert(sizeof(Packet) == 24 + 4 * PAIRS, "Linrad datagram layout");
  constexpr size_t MAX_QUEUED = 400;   // ~2 s at 192 kHz; the oldest go first

  int16_t clamp16(int v) { return int16_t(std::max(-32767, std::min(32767, v))); }
}

struct FlexInput::Impl {
  FlexInput*       q = nullptr;
  QThread          thread;
  QObject*         ctx = nullptr;        // lives in `thread`; parent of device + timer
  FlexRadioDevice* dev = nullptr;
  QTimer*          retry = nullptr;
  QTimer*          iqWatchdog = nullptr;  // 1 s: does IQ still arrive?
  QTimer*          panelTimer = nullptr;  // 250 ms: the Radio panel's snapshot
  QString          radioName;             // as last sent with radioChanged
  std::atomic<uint64_t> iqPackets {0};    // onIq calls
  uint64_t         iqSeen = 0;            // iqPackets at the last watchdog tick
  int              iqQuiet = 0;           // ticks without IQ
  bool             iqMissing = false;
  QString          host;
  int              rate = 192000;
  Panadapter       pan = Panadapter::FollowSmartSDR;
  QHash<QString, quint64> centres;       // Own: manual centre per band name
  QString          slice;                // followed slice letter, "" = TX slice
  QString          wsSliceGui;           // GUI thread: last handed over by setWsSlice()
  QString          wsSlice;              // driver thread: the slice WS works, "A@RYZEN"
  bool             wsWaited = false;     // the first open waited once for WS's slice
  bool             attached = false;
  uint64_t         ownCentre = 0;        // Own: where our panadapter is
  uint64_t         txHz = 0;             // the radio's TX slice, as last reported
  QString          txAnt;

  // Driver thread only.
  double   cfreqMhz = 0.0;
  Packet   cur {};
  int      fill = 0;
  uint16_t blk = 0;
  uint64_t n = 0;                        // running sample index for (-1)^n
  double   nco = 0.0;                    // phase of the shift onto the whole kHz (onIq)

  // Shared with pop().
  QMutex             mx;
  std::deque<Packet> queue;

  void openNow();
  void placeOwnPan(uint64_t vfoHz, const QString& rxant);
  void followSlice(uint64_t vfoHz);
  void iqWatch();
  void panelTick();
  void onIq(const int16_t* iq, size_t pairs);
};

bool FlexInput::parseDiscovery(const QByteArray& datagram, const QHostAddress& sender, Radio& out)
{
  FlexRadioDevice::RadioInfo ri;
  if (!FlexRadioDevice::parseDiscovery(datagram, sender, ri)) return false;
  out.ip = ri.ip;
  // A SmartSDR station to attach to is listed in gui_client_stations (comma
  // separated, spaces sent as 0x7F). "status" is no guide: a radio with a client
  // slot to spare (the 8600's second licence) says "Available" while SmartSDR
  // is connected to it.
  QString stations;
  const int at = datagram.indexOf("gui_client_stations=");
  if (at >= 0) {
    int end = at + 20;
    while (end < datagram.size() && datagram[end] != ' ' && datagram[end] != '\0') ++end;
    stations = QString::fromLatin1(datagram.mid(at + 20, end - at - 20)).replace(QChar(0x7F), ' ').replace(',', ", ");
  }
  QString label = ri.model.isEmpty() ? QStringLiteral("FlexRadio") : ri.model;
  if (!ri.nickname.isEmpty()) label += QStringLiteral(" \"%1\"").arg(ri.nickname);
  label += QStringLiteral("  %1").arg(ri.ip);
  out.usable = !stations.isEmpty();
  out.label = out.usable ? label + QStringLiteral("  (SmartSDR: %1)").arg(stations) : label;
  out.reason = out.usable ? QString() : QStringLiteral("SmartSDR is not connected to this radio");
  out.freeSlot = ri.available_clients != 0;   // -1: an older radio that does not say
  return true;
}

FlexInput::FlexInput(QObject* parent) : QObject(parent), d(new Impl)
{
  d->q = this;
  qRegisterMetaType<FlexPanelState>("FlexPanelState");   // crosses from the driver thread
  d->ctx = new QObject;                  // no parent: moved to the driver thread
  d->ctx->moveToThread(&d->thread);
  connect(&d->thread, &QThread::finished, d->ctx, &QObject::deleteLater);
}

FlexInput::~FlexInput()
{
  if (d->thread.isRunning()) {
    // Close on the driver's own thread: it removes our DAX IQ stream from the
    // radio and leaves SmartSDR's panadapter exactly as it was.
    QMetaObject::invokeMethod(d->ctx, [this] {
      if (d->retry) d->retry->stop();
      if (d->dev) d->dev->close();
    }, Qt::BlockingQueuedConnection);
    d->thread.quit();
    d->thread.wait(3000);
  }
  delete d;
}

void FlexInput::start(const QString& host, int rateHz, Panadapter pan,
                      const QHash<QString, quint64>& centres, const QString& slice)
{
  d->slice = slice.trimmed().toUpper();
  d->host = host;
  d->rate = (rateHz == 96000) ? 96000 : 192000;
  d->pan = pan;
  d->centres = centres;
  if (!d->thread.isRunning()) d->thread.start();
  QMetaObject::invokeMethod(d->ctx, [this] { d->openNow(); }, Qt::QueuedConnection);
}

// The user picked a band from the Frequency menu. Own panadapter only; while
// we follow SmartSDR's, its dial is the one that counts. Remembering it in txHz
// is what makes it work before the radio is open, too: openNow() ends with
// placeOwnPan(txHz, txAnt).
void FlexInput::setDial(quint64 hz)
{
  if (!hz) return;
  QMetaObject::invokeMethod(d->ctx, [this, hz] {
    if (d->pan != Panadapter::Own) return;
    d->txHz = hz;
    d->placeOwnPan(hz, d->txAnt);
  }, Qt::QueuedConnection);
}

// WS works another slice (picked in its Radio panel, its own created, back on
// SmartSDR's): attach again, to that station and that slice's panadapter.
void FlexInput::setWsSlice(const QString& letterAtStation)
{
  const QString s = letterAtStation.trimmed();
  if (s.isEmpty() || !s.contains('@') || s == d->wsSliceGui) return;
  d->wsSliceGui = s;
  QMetaObject::invokeMethod(d->ctx, [this, s] {
    d->wsSlice = s;
    // Own panadapter, or a letter set for this instance: WS's slice is not ours
    // to follow. Not attached yet: the next open takes it.
    if (d->pan == Panadapter::Own || !d->slice.isEmpty() || !d->dev || !d->attached) return;
    const QString letter = s.section('@', 0, 0), station = s.section('@', 1);
    if (d->dev->boundStation().compare(station, Qt::CaseInsensitive) == 0 &&
        d->dev->config().follow_slice.compare(letter, Qt::CaseInsensitive) == 0) return;
    emit d->q->status(QStringLiteral("FlexRadio: WS works slice %1 of %2 now - following it").arg(letter, station));
    if (d->retry) d->retry->stop();
    d->dev->close();                     // our DAX IQ stream goes, their panadapter stays as it was
    d->attached = false;
    emit d->q->radioChanged(QString());
    d->openNow();
  }, Qt::QueuedConnection);
}

int FlexInput::pop(char* buf, int maxBytes)
{
  if (maxBytes < int(sizeof(Packet))) return 0;
  QMutexLocker lock(&d->mx);
  if (d->queue.empty()) return 0;
  std::memcpy(buf, &d->queue.front(), sizeof(Packet));
  d->queue.pop_front();
  return int(sizeof(Packet));
}

// Driver thread.
void FlexInput::Impl::openNow()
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
    dev->setRxCallback([this](const int16_t* iq, size_t pairs) { onIq(iq, pairs); });
    dev->setFollowWsBand(true);         // attached: followSlice() may move SmartSDR's panadapter
    QObject::connect(dev, &FlexRadioDevice::panCenterChanged, ctx, [this](uint64_t hz) {
      cfreqMhz = hz / 1e6;
      emit q->status(QStringLiteral("FlexRadio: SmartSDR's panadapter moved to %1 MHz")
                         .arg(cfreqMhz, 0, 'f', 3));
    });
    QObject::connect(dev, &FlexRadioDevice::reattached, ctx, [this] {
      cfreqMhz = dev->config().freq_hz / 1e6;
      emit q->status(QStringLiteral("FlexRadio: SmartSDR is back - streaming again"));
    });
    QObject::connect(dev, &FlexRadioDevice::followedSliceChanged, ctx, [this](quint64 hz, const QString& ant) {
      txAnt = ant;
      if (pan == Panadapter::Own) {
        // Own: we hold a slice of our own now, so the radio's TX slice IS ours
        // and following it would echo our own dial back at us. Worse, a status
        // that arrives before our retune has landed drags the slice back to
        // where band persistence had it (measured: adopted at 14.096, pulled
        // to 14.100 one status later). On our own panadapter the dial comes
        // from the Frequency menu or Follow WS, never from the slice.
        return;
      }
      txHz = hz;                         // also while open() runs: placed once it returns
      if (attached) followSlice(hz);
    });
    QObject::connect(dev, &FlexRadioDevice::connectionLost, ctx, [this](const QString& why) {
      emit q->status(QStringLiteral("FlexRadio: ") + why);
      // SmartSDR going away is handled inside the driver (it re-attaches);
      // losing the radio itself closes the driver, so attach again from scratch.
      if (!dev->isOpen()) {
        attached = false;
        emit q->radioChanged(QString());
        retry->start(5000);
      }
    });
  }
  if (attached) return;

  const bool own = pan == Panadapter::Own;
  // Following SmartSDR with no slice letter of our own: the slice WS works.
  // At the very first open WS may not have said yet (WS-MAP zeroes the shared
  // segment at its start and WS rewrites it within a tick): wait for it once,
  // briefly, else it would be the TX slice of whichever station comes first.
  const bool followWs = !own && slice.isEmpty();
  if (followWs && wsSlice.isEmpty() && !wsWaited) {
    wsWaited = true;
    retry->start(1500);
    return;
  }
  FlexRadioDevice::Config c;
  c.host = host;
  c.sample_rate = rate;
  c.radio_audio = false;                            // IQ only: no DAX audio streams
  c.roamer_slice = false;                           // no slices created
  c.tx_enabled = false;                             // never keys anything
  c.follow_slice = slice;                           // "" = the TX slice
  if (followWs && !wsSlice.isEmpty()) {             // WS's slice, on its station
    c.follow_slice = wsSlice.section('@', 0, 0);
    c.attach_station = wsSlice.section('@', 1);
  }
  if (own) {
    c.mode = FlexRadioDevice::Config::Mode::Standalone;  // a GUI client: one of the radio's slots
    c.station = QStringLiteral("WS-MAP");
    // Own a slice. The Antenna Genius maps its ports by SLICE, not by
    // panadapter: with none on our SCU it reports band=0 with no antenna
    // selected, and the capture then hears a radio input with nothing
    // connected -- measured 2026-10-31, flat noise across all 192 kHz of
    // 20 m at midday. It costs nothing: the radio restores a slice onto
    // every panadapter we create and the driver adopts that one instead of
    // asking for another.
    c.own_slice = true;
    c.daxiq_channel = 1;                            // channels count per client: SmartSDR keeps its own 1
    // Until the radio says where its TX slice is: where we were, else 20 m.
    c.freq_hz = ownCentre ? ownCentre : 14000000 + uint64_t(rate / 2);
    ownCentre = c.freq_hz;
  } else {
    c.mode = FlexRadioDevice::Config::Mode::Attach; // SmartSDR's station, never a GUI client of our own
    c.pan_hz = 0;                                   // the panadapter holding SmartSDR's TX slice
  }
  dev->configure(c);
  if (!dev->open()) {
    emit q->status(QStringLiteral("FlexRadio: %1 - retrying in 5 s")
                       .arg(QString::fromStdString(dev->lastOpenError())));
    retry->start(5000);
    return;
  }
  if (dev->actualSampleRate() != rate)
    emit q->rateRefused(rate, dev->actualSampleRate());
  dev->startRx();
  attached = true;
  {
    const auto& ri = dev->radioInfo();
    const QString name = ri.nickname.isEmpty() ? ri.model
                         : QStringLiteral("%1 \"%2\"").arg(ri.model, ri.nickname);
    radioName = c.follow_slice.isEmpty() ? name : name + QStringLiteral(" slice ") + c.follow_slice;
    if (!c.attach_station.isEmpty() && !own) radioName += QStringLiteral(" (%1)").arg(c.attach_station);
    emit q->radioChanged(radioName);
  }
  if (dev->iqTakenOver())
    emit q->status(QStringLiteral("FlexRadio: DAX IQ %1 was in use by another program (SmartSDR DAX, "
                                  "CW Skimmer?) - the radio sends it to WS-MAP now, that one receives nothing")
                       .arg(dev->config().daxiq_channel));
  if (!iqWatchdog) {
    iqWatchdog = new QTimer(ctx);
    QObject::connect(iqWatchdog, &QTimer::timeout, ctx, [this] { iqWatch(); });
    iqWatchdog->start(1000);
  }
  cfreqMhz = dev->config().freq_hz / 1e6;
  if (own) {
    emit q->status(QStringLiteral("FlexRadio: own panadapter at %1 MHz, %2 kHz IQ on DAX IQ %3")
                       .arg(cfreqMhz, 0, 'f', 3).arg(dev->actualSampleRate() / 1000).arg(dev->config().daxiq_channel));
    placeOwnPan(txHz, txAnt);
  } else {
    emit q->status(QStringLiteral("FlexRadio: streaming SmartSDR's panadapter at %1 MHz, %2 kHz IQ")
                       .arg(cfreqMhz, 0, 'f', 3).arg(dev->actualSampleRate() / 1000));
    followSlice(txHz);
  }
}

// Driver thread: the Radio panel's snapshot, from the driver's getters.
void FlexInput::Impl::panelTick()
{
  FlexPanelState s;
  s.connection = attached ? (pan == Panadapter::Own ? QStringLiteral("Own panadapter")
                             : dev && !dev->boundStation().isEmpty()
                               ? QStringLiteral("Attached to %1").arg(dev->boundStation())
                               : QStringLiteral("Attached to SmartSDR"))
                          : QStringLiteral("Connecting to the radio");
  if (dev && attached) {
    s.connected = true;
    s.model = dev->radioInfo().model;
    s.nickname = dev->radioInfo().nickname;
    s.daxIq = dev->config().daxiq_channel;
    s.iqMissing = iqMissing;
    s.iqTaken = iqMissing && dev->daxIqChannelBusy();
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
  }
  emit q->panelState(s);
}

// Driver thread, every second: no IQ for 3 s says so where it stays visible
// (title, waterfall label). A program that opened our DAX IQ channel after us
// has its data now (the radio feeds only the newest stream): wait for it to
// close, never take the channel from it. Otherwise reopen every 5 s - the new
// stream is the newest, so its data comes to us again.
void FlexInput::Impl::iqWatch()
{
  if (!dev || !attached) { iqQuiet = 0; return; }
  const uint64_t seen = iqPackets.load();
  if (seen != iqSeen) {
    iqSeen = seen;
    iqQuiet = 0;
    if (iqMissing) {
      iqMissing = false;
      emit q->radioChanged(radioName);
      emit q->status(QStringLiteral("FlexRadio: IQ back on DAX IQ %1").arg(dev->config().daxiq_channel));
    }
    return;
  }
  if (++iqQuiet < 3) return;
  const int ch = dev->config().daxiq_channel;
  const bool taken = dev->daxIqChannelBusy();
  if (!iqMissing) {
    iqMissing = true;
    const QString why = taken ? QStringLiteral("no IQ: DAX IQ %1 taken by another program").arg(ch)
                              : QStringLiteral("no IQ from the radio on DAX IQ %1").arg(ch);
    emit q->radioChanged(radioName + QStringLiteral(" - ") + why);
    emit q->status(taken ? QStringLiteral("FlexRadio: %1 (SmartSDR DAX, CW Skimmer?) - WS-MAP resumes "
                                          "by itself when that program closes").arg(why)
                         : QStringLiteral("FlexRadio: %1 - reopening it every 5 s").arg(why));
  }
  if (!taken && (iqQuiet - 3) % 5 == 0) dev->reopenIq();
}

// Driver thread, attached: SmartSDR's panadapter stays where its operator put
// it while the followed slice is inside our IQ. When the slice leaves it - WS
// changed band - their panadapter goes to the slice's band on the band table's
// rule, as the bridge's "Follow WS band" does.
void FlexInput::Impl::followSlice(uint64_t vfoHz)
{
  if (!dev || !vfoHz) return;
  const uint64_t now = dev->config().freq_hz;
  const double half = rate / 2.0 - double(flexbands::kEdgeMarginHz);
  if (now && std::abs(double(vfoHz) - double(now)) < half) return;
  const flexbands::Band* b = flexbands::bandFor(vfoHz);
  const quint64 manual = b ? centres.value(QString::fromLatin1(b->name), 0) : 0;
  const uint64_t c = flexbands::panCentre(vfoHz, rate, manual, 0);
  if (!dev->setFrequency(c)) return;
  cfreqMhz = c / 1e6;
  emit q->status(QStringLiteral("FlexRadio: SmartSDR's panadapter moved to %1 MHz (%2slice %3 at %4 MHz)")
                     .arg(cfreqMhz, 0, 'f', 3)
                     .arg(b ? QString::fromLatin1(b->name) + QLatin1Char(' ') : QString())
                     .arg(slice.isEmpty() ? QStringLiteral("TX") : slice)
                     .arg(vfoHz / 1e6, 0, 'f', 3));
}

// Driver thread, Own: put our panadapter where the band table says for the
// radio's TX slice, on that slice's RX antenna.
void FlexInput::Impl::placeOwnPan(uint64_t vfoHz, const QString& rxant)
{
  if (!dev || !vfoHz) return;
  const flexbands::Band* b = flexbands::bandFor(vfoHz);
  const quint64 manual = b ? centres.value(QString::fromLatin1(b->name), 0) : 0;
  const uint64_t c = flexbands::panCentre(vfoHz, rate, manual, ownCentre);
  if (!rxant.isEmpty() && rxant != dev->config().rx_ant) dev->setRxAntenna(rxant);
  // Our slice sits on the dial itself, not on the panadapter centre: it is
  // what the Antenna Genius reads to pick the band's antenna. Ahead of the
  // early return below, because the dial can move inside a band the
  // panadapter already covers.
  dev->setSliceFrequency(vfoHz);
  if (c == ownCentre && c == dev->config().freq_hz) return;
  ownCentre = c;
  dev->setFrequency(c);
  cfreqMhz = c / 1e6;
  const QString why = manual ? QStringLiteral("manual")
                    : (b && c == flexbands::autoCentre(*b, rate)) ? QStringLiteral("band start")
                    : QStringLiteral("VFO");
  emit q->status(QStringLiteral("FlexRadio: panadapter %1 MHz (%2%3, slice %4 at %5 MHz)")
                     .arg(cfreqMhz, 0, 'f', 3)
                     .arg(b ? QString::fromLatin1(b->name) + QLatin1Char(' ') : QString(), why)
                     .arg(slice.isEmpty() ? QStringLiteral("TX") : slice)
                     .arg(vfoHz / 1e6, 0, 'f', 3));
}

// Driver thread: pack into Linrad datagrams exactly as the bridge does,
// x'[n] = (-1)^n * conj(x[n]) (see the Flex bridge's LinradServer::sendUdpPacket).
void FlexInput::Impl::onIq(const int16_t* iq, size_t pairs)
{
  ++iqPackets;
  // The Q65/JT65 decoder takes the centre in whole kHz (qmapa.f90 nkhz_center,
  // MainWindow::decode ifc). A SmartSDR panadapter the operator dragged sits
  // anywhere, e.g. 1296.073600: every decode was then labelled 400 Hz high and
  // a click put WS 400 Hz off (DF7KB). Mix the stream down by the part below
  // the kHz so it is centred on the nearest whole kHz, and report that kHz.
  const int64_t cHz = std::llround(cfreqMhz * 1e6);
  const int64_t kHz = (cHz + 500) / 1000 * 1000;
  const double fs = dev && dev->actualSampleRate() > 0 ? dev->actualSampleRate() : rate;
  constexpr double PI = 3.14159265358979323846;   // M_PI is not standard C++
  const double dph = 2.0 * PI * double(cHz - kHz) / fs;
  for (size_t i = 0; i < pairs; ++i, ++n) {
    double re = iq[2 * i], im = iq[2 * i + 1];
    if (dph != 0.0) {
      const double c = std::cos(nco), s = std::sin(nco);
      const double r = re * c - im * s;
      im = re * s + im * c;
      re = r;
      nco += dph;
      if (nco > PI) nco -= 2.0 * PI;
      else if (nco < -PI) nco += 2.0 * PI;
    }
    const int sign = (n & 1) ? -1 : 1;
    cur.iq[2 * fill]     = clamp16( sign * int(std::lround(re)));
    cur.iq[2 * fill + 1] = clamp16(-sign * int(std::lround(im)));
    if (++fill < PAIRS) continue;
    cur.cfreq = kHz / 1e6;
    cur.msec = int32_t(QDateTime::currentMSecsSinceEpoch() % 86400000);
    cur.userfreq = 0.0f;
    cur.iptr = 0;
    cur.iblk = blk++;
    cur.nrx = +1;
    cur.iusb = 0;
    {
      QMutexLocker lock(&mx);
      if (queue.size() >= MAX_QUEUED) queue.pop_front();
      queue.push_back(cur);
    }
    fill = 0;
  }
}
