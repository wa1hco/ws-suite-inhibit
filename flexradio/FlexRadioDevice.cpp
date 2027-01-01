// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU

#include "FlexRadioDevice.h"
#include "FlexBands.h"

#include <QElapsedTimer>
#include <QNetworkDatagram>
#include <QRegularExpression>
#include <QTcpSocket>
#include <QTimer>
#include <QDateTime>
#include <QUdpSocket>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

// QString::split's skip flag: Qt::SkipEmptyParts only from Qt 5.14.
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
static const auto kSkipEmpty = Qt::SkipEmptyParts;
#else
static const auto kSkipEmpty = QString::SkipEmptyParts;
#endif

namespace {

constexpr quint16 kApiPort      = 4992;
constexpr quint16 kOurOui       = 0x1C2D;   // FlexRadio OUI in the VITA class id
constexpr quint16 kPccIq24k     = 0x02E3;
constexpr quint16 kPccIq192k    = 0x02E6;
constexpr quint16 kPccDiscovery = 0xFFFF;

int rateForPcc(quint16 pcc) {
    switch (pcc) {
    case 0x02E3: return 24000;
    case 0x02E4: return 48000;
    case 0x02E5: return 96000;
    case 0x02E6: return 192000;
    default:     return 0;
    }
}

// key=value pairs separated by spaces (status lines, discovery payload).
QMap<QString, QString> parseKv(const QString& s) {
    QMap<QString, QString> kv;
    for (const QString& tok : s.split(QLatin1Char(' '), kSkipEmpty)) {
        const int eq = tok.indexOf(QLatin1Char('='));
        if (eq > 0) kv.insert(tok.left(eq), tok.mid(eq + 1));
    }
    return kv;
}

uint32_t parseHex(QString s) {
    s = s.trimmed();
    if (s.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) s = s.mid(2);
    bool ok = false;
    const uint32_t v = s.toUInt(&ok, 16);
    return ok ? v : 0;
}

// Generic VITA-49 header: returns the payload offset and length in bytes,
// or false if the packet is malformed. See FlexLib Vita/VitaPacketBase.cs.
struct VitaHdr {
    int type = 0, count = 0;
    uint32_t stream_id = 0;
    quint16 oui = 0, pcc = 0;
    int payload_off = 0, payload_len = 0;
    int tsi = 0, tsf = 0;       // timestamp types (tsf 1 = sample count, 2 = picoseconds)
    uint32_t ts_int = 0;        // integer seconds
    uint64_t ts_frac = 0;       // fractional part, in tsf's unit
};

bool parseVita(const char* d, int len, VitaHdr& h) {
    if (len < 8) return false;
    const uint32_t w0 = qFromBigEndian<quint32>(d);
    h.type  = static_cast<int>(w0 >> 28);
    const bool has_class   = (w0 >> 27) & 1;
    const bool has_trailer = (w0 >> 26) & 1;
    const int  tsi   = static_cast<int>((w0 >> 22) & 3);
    const int  tsf   = static_cast<int>((w0 >> 20) & 3);
    h.count = static_cast<int>((w0 >> 16) & 0xF);
    const int size_bytes = static_cast<int>(w0 & 0xFFFF) * 4;
    if (size_bytes > len || size_bytes < 8) return false;
    int off = 4;
    const bool has_stream = (h.type == 1 || h.type == 3);
    if (has_stream) { h.stream_id = qFromBigEndian<quint32>(d + off); off += 4; }
    if (has_class) {
        if (off + 8 > size_bytes) return false;
        h.oui = static_cast<quint16>(qFromBigEndian<quint32>(d + off) & 0xFFFF);
        h.pcc = static_cast<quint16>(qFromBigEndian<quint32>(d + off + 4) & 0xFFFF);
        off += 8;
    }
    h.tsi = tsi;
    h.tsf = tsf;
    if (tsi) {
        if (off + 4 > size_bytes) return false;
        h.ts_int = qFromBigEndian<quint32>(d + off);
        off += 4;
    }
    if (tsf) {
        if (off + 8 > size_bytes) return false;
        h.ts_frac = qFromBigEndian<quint64>(d + off);
        off += 8;
    }
    const int end = size_bytes - (has_trailer ? 4 : 0);
    if (off > end) return false;
    h.payload_off = off;
    h.payload_len = end - off;
    return true;
}

/// Antenna arguments for `slice create`.
///
/// `slice create` takes **`ant=`** for the receive antenna and **`txant=`** for
/// transmit - NOT `rxant=`. An `rxant=` here is accepted syntactically and then
/// silently ignored, which is easy to miss because a slice created on a
/// panadapter inherits that panadapter's `rxant` anyway, so the slice ends up
/// with the antenna you asked for and the parameter looks like it worked. The
/// status field is `rxant` while the create argument is `ant`; FlexRadio is
/// tracking that inconsistency as SMART-13547 (Eric Gray, 2026-10-31).
///
/// Passing `txant=` at create time also matters: without it the slice exists
/// briefly on the radio's default TX antenna, and a 4O3A Antenna Genius in AUTO
/// routes on that default for the window before we correct it.
QString sliceAntArgs(const QString& ant) {
    if (ant.isEmpty()) return {};
    return QStringLiteral(" ant=%1 txant=%1").arg(ant);
}

} // namespace

FlexRadioDevice::FlexRadioDevice(QObject* parent) : QObject(parent) {
    audio_clock_ = new QElapsedTimer;
    audio_clock_->start();
}

FlexRadioDevice::~FlexRadioDevice() {
    close();
    delete audio_clock_;
}

bool FlexRadioDevice::audioLive(uint32_t stream, qint64 opened, qint64 last, qint64 nz) const {
    if (!stream || !audio_clock_) return false;
    const qint64 now = audio_clock_->elapsed();
    if (last < 0) return now - opened < 3000;   // grace until the first packets
    if (now - last >= 1500) return false;       // the stream stopped
    // Packets are arriving -- but the radio sends digitally silent DAX audio
    // when no DAX client has the channel running, and relaying that to WS
    // leaves it deaf with no sign of trouble. Real RF always carries noise,
    // so an exactly-zero stream means the radio is not actually giving us the
    // slice's audio: say so, and let the caller demodulate the IQ instead.
    if (nz < 0) return now - opened < 3000;     // same grace for first audio
    return now - nz < 2000;
}

int FlexRadioDevice::validRate(int hz) {
    for (int r : {24000, 48000, 96000, 192000})
        if (hz <= r) return r;
    return 192000;
}

bool FlexRadioDevice::configure(const Config& cfg) {
    cfg_ = cfg;
    cfg_.sample_rate   = validRate(cfg_.sample_rate);
    cfg_.daxiq_channel = std::clamp(cfg_.daxiq_channel, 1, 4);
    return true;
}

bool FlexRadioDevice::parseDiscovery(const QByteArray& b, const QHostAddress& sender,
                                     RadioInfo& ri) {
    VitaHdr h;
    if (!parseVita(b.constData(), b.size(), h) || h.pcc != kPccDiscovery) return false;
    const QString txt = QString::fromLatin1(b.constData() + h.payload_off,
                                            h.payload_len).split(QChar('\0')).first();
    const auto kv = parseKv(txt);
    ri = RadioInfo{};
    ri.ip       = kv.value("ip", sender.toString());
    ri.model    = kv.value("model");
    ri.serial   = kv.value("serial");
    ri.nickname = QString(kv.value("nickname")).replace('_', ' ');
    ri.callsign = kv.value("callsign");
    ri.version  = kv.value("version");
    ri.status   = kv.value("status");
    ri.inuse_host = QString(kv.value("inuse_host")).replace('_', ' ');
    ri.available_clients = kv.value("available_clients", "-1").toInt();
    return !ri.ip.isEmpty();
}

QString FlexRadioDevice::RadioInfo::label() const {
    QString s = model.isEmpty() ? QStringLiteral("FlexRadio") : model;
    if (!nickname.isEmpty()) s += QStringLiteral(" \"%1\"").arg(nickname);
    s += QStringLiteral("  %1").arg(ip);
    if (!status.isEmpty() && status != QLatin1String("Available"))
        s += QStringLiteral("  (%1%2)").arg(status,
                 inuse_host.isEmpty() ? QString() : QStringLiteral(" by ") + inuse_host);
    return s;
}

std::vector<FlexRadioDevice::RadioInfo> FlexRadioDevice::discover(int timeout_ms) {
    std::vector<RadioInfo> out;
    QUdpSocket s;
    if (!s.bind(QHostAddress::AnyIPv4, kApiPort,
                QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
        fprintf(stderr, "[Flex] discovery: cannot bind UDP %u (%s)\n",
                kApiPort, s.errorString().toUtf8().constData());
        return out;
    }
    // Each radio broadcasts about once a second: listen the whole window so a
    // second radio (8600 + 6400) is not missed.
    QElapsedTimer t; t.start();
    while (t.elapsed() < timeout_ms) {
        if (!s.waitForReadyRead(200)) continue;
        while (s.hasPendingDatagrams()) {
            const QNetworkDatagram dg = s.receiveDatagram();
            RadioInfo ri;
            if (!parseDiscovery(dg.data(), dg.senderAddress(), ri)) continue;
            if (std::none_of(out.begin(), out.end(),
                             [&](const RadioInfo& r) { return r.ip == ri.ip; }))
                out.push_back(ri);
        }
    }
    return out;
}

std::string FlexRadioDevice::hwName() const {
    if (info_.model.isEmpty()) return "FlexRadio";
    QString n = info_.model;
    if (!info_.nickname.isEmpty()) n += QStringLiteral(" \"%1\"").arg(info_.nickname);
    return n.toStdString();
}

std::string FlexRadioDevice::gainStatusLine() const {
    // "RX only" when another instance's panadapter holds SmartSDR's TX slice,
    // so the operator sees at a glance which window can transmit.
    return QStringLiteral("Ant %1  RF %2 dB  IQ %3k%4")
        .arg(rx_ant_.isEmpty() ? QStringLiteral("-") : rx_ant_)
        .arg(rf_gain_ > 0 ? QStringLiteral("+%1").arg(rf_gain_) : QString::number(rf_gain_))
        .arg(cfg_.sample_rate / 1000)
        .arg(cfg_.tx_enabled && !tx_on_our_pan_ ? QStringLiteral("  RX only") : QString())
        .toStdString();
}

// ── Connection ──────────────────────────────────────────────────────────

bool FlexRadioDevice::open() {
    close();
    last_error_.clear();

    QString host = cfg_.host.trimmed();
    if (host.isEmpty()) {
        const auto radios = discover();
        if (radios.empty()) {
            last_error_ = QStringLiteral("No FlexRadio found on the LAN (UDP 4992 discovery).");
            fprintf(stderr, "[Flex] %s\n", last_error_.toUtf8().constData());
            return false;
        }
        info_ = radios.front();
        host  = info_.ip;
        fprintf(stderr, "[Flex] discovered %s \"%s\" at %s (fw %s, %s)\n",
                info_.model.toUtf8().constData(), info_.nickname.toUtf8().constData(),
                host.toUtf8().constData(), info_.version.toUtf8().constData(),
                info_.status.toUtf8().constData());
    } else {
        info_ = RadioInfo{};
        info_.ip = host;
    }
    radio_addr_ = QHostAddress(host);

    tcp_ = new QTcpSocket(this);
    tcp_->connectToHost(host, kApiPort);
    if (!tcp_->waitForConnected(3000)) {
        last_error_ = QStringLiteral("Cannot connect to %1:%2 (%3)")
                          .arg(host).arg(kApiPort).arg(tcp_->errorString());
        fprintf(stderr, "[Flex] %s\n", last_error_.toUtf8().constData());
        delete tcp_; tcp_ = nullptr;
        return false;
    }
    // V<version> then H<handle> arrive unsolicited.
    QElapsedTimer t; t.start();
    while (handle_ == 0 && t.elapsed() < 3000) {
        if (tcp_->waitForReadyRead(200)) onTcpReadyRead();
    }
    if (handle_ == 0) {
        last_error_ = QStringLiteral("Radio did not send a client handle.");
        close();
        return false;
    }

    // UDP socket for VITA data; the radio sends to whatever port we register.
    udp_ = new QUdpSocket(this);
    if (!udp_->bind(QHostAddress(QHostAddress::AnyIPv4), 0)) {
        last_error_ = QStringLiteral("Cannot bind a UDP port: %1").arg(udp_->errorString());
        close();
        return false;
    }
    udp_->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 4 * 1024 * 1024);

    // Who else is on the radio? A GUI client (SmartSDR, another bridge) owns
    // the radio's only GUI slot on a single-client licence (8600: 1, 6400: 2).
    commandSync(QStringLiteral("sub client all"));
    pumpFor(400);
    // No station named: a real SmartSDR / Maestro (it reports its program)
    // before a client of our own programs (WS's own slice, WS-MAP, EME65 on
    // panadapters of their own), which only stand in when nothing else is
    // there (2026-11-27: EME65 attached to WS's own client next to SmartSDR).
    uint32_t other = 0;
    bool other_real = false;
    for (const auto& [h, gc] : gui_clients_) {
        if (h == handle_) continue;
        if (!cfg_.attach_station.isEmpty() &&
            gc.station.compare(cfg_.attach_station, Qt::CaseInsensitive) != 0) continue;
        const bool real = !gc.program.isEmpty();
        if (!other || (real && !other_real)) { other = h; other_real = real; }
        if (other_real || !cfg_.attach_station.isEmpty()) break;
    }
    attached_ = cfg_.mode == Config::Mode::Attach ||
                (cfg_.mode == Config::Mode::Auto && other != 0);
    if (attached_ && other == 0) {
        last_error_ = cfg_.attach_station.isEmpty()
            ? QStringLiteral("Attach mode: no SmartSDR (GUI client) is connected to the radio.")
            : QStringLiteral("Attach mode: station \"%1\" is not connected to the radio.")
                  .arg(cfg_.attach_station);
        close();
        return false;
    }

    QString msg;
    if (attached_) {
        bound_handle_  = other;
        bound_station_ = gui_clients_[other].station;
        if (!openAttached(msg)) { close(); return false; }
    } else {
        if (!openStandalone(msg)) { close(); return false; }
    }

    connect(tcp_, &QTcpSocket::readyRead,    this, &FlexRadioDevice::onTcpReadyRead);
    connect(tcp_, &QTcpSocket::disconnected, this, &FlexRadioDevice::onTcpDisconnected);
    connect(udp_, &QUdpSocket::readyRead,    this, &FlexRadioDevice::onUdpReadyRead);

    ping_ = new QTimer(this);
    ping_->setInterval(1000);
    connect(ping_, &QTimer::timeout, this, [this]() { command(QStringLiteral("ping")); });
    ping_->start();

    open_ = true;
    fprintf(stderr, "[Flex] connected (%s): %s, handle 0x%08X, pan %s @ %.6f MHz, "
            "DAX IQ ch%d stream %s @ %d Hz, UDP %u, TX slice %d\n",
            attached_ ? "attached" : "standalone", hwName().c_str(), handle_, hexId(pan_id_).toUtf8().constData(), cfg_.freq_hz / 1e6,
            cfg_.daxiq_channel, hexId(iq_[0].id).toUtf8().constData(),
            cfg_.sample_rate, udp_->localPort(), slice_);
    return true;
}

bool FlexRadioDevice::openStandalone(QString& msg) {
    // Another station's panadapter on the transverter band we want: the radio
    // gives no more out there (0x50000007), and registering anyway does harm.
    // `client gui` makes the radio open a default panadapter for us at 14.1
    // MHz, which takes over an SCU and moves the other station's panadapter on
    // it to ANT1 -- N1AV's SmartSDR slice A went from XVTA to ANT1 with every
    // retry (reproduced with a Maestro on a FLEX-8600, 2026-11-18). So look
    // first, as a non-GUI client, and stay away.
    commandSync(QStringLiteral("sub pan all"));
    pumpFor(400);
    for (const auto& [pid, pi] : pans_) {
        if (!pi.client || pi.client == handle_ || pi.xvtr.isEmpty()) continue;
        const uint64_t d = pi.center > cfg_.freq_hz ? pi.center - cfg_.freq_hz : cfg_.freq_hz - pi.center;
        if (d > kPanPickTolerHz) continue;
        const auto gc = gui_clients_.find(pi.client);
        last_error_ = QStringLiteral("No panadapter free (0x50000007): station \"%1\" already has its panadapters "
                                     "on transverter %2 at %3 MHz")
                          .arg(gc != gui_clients_.end() ? gc->second.station : QStringLiteral("?"), pi.xvtr)
                          .arg(pi.center / 1e6, 0, 'f', 3);
        fprintf(stderr, "[Flex] %s - not registering as a GUI client\n", last_error_.toUtf8().constData());
        return false;
    }
    int err = commandSync(QStringLiteral("client gui"), &msg);
    if (err != 0) {
        last_error_ = QStringLiteral("The radio refused a GUI client (0x%1 %2). "
                                     "Is SmartSDR connected to it?")
                          .arg(static_cast<uint32_t>(err), 8, 16, QLatin1Char('0')).arg(msg);
        return false;
    }
    {
        QString st = cfg_.station;
        commandSync(QStringLiteral("client station ") + st.replace(QLatin1Char(' '), QChar(0x7F)));
    }
    commandSync(QStringLiteral("keepalive enable"));
    commandSync(QStringLiteral("sub radio all"));
    commandSync(QStringLiteral("sub pan all"));
    commandSync(QStringLiteral("sub daxiq all"));
    commandSync(QStringLiteral("sub dax all"));
    commandSync(QStringLiteral("sub slice all"));
    commandSync(QStringLiteral("sub xvtr all"));
    commandSync(QStringLiteral("sub meter all"));
    commandSync(QStringLiteral("sub tx all"));          // transmit / interlock status for the radio panel
    commandSync(QStringLiteral("sub amplifier all"));   // Power Genius / Tuner Genius (the TGXL uses the amplifier API)
    commandSync(QStringLiteral("client udpport %1").arg(udp_->localPort()));
    readInfo();

    // What the radio restored for this client (its panadapters and slices
    // A/B from last time) goes BEFORE ours is created: the slice the radio
    // puts on our new panadapter then gets letter A, not B behind a stale A
    // that is removed a moment later (Andreas 2026-11-26: WS's own slice
    // should be A).
    pumpFor(600);
    {
        const auto restored_slices = slices_;
        for (const auto& [idx, si] : restored_slices)
            if (si.client == handle_) {
                commandSync(QStringLiteral("slice remove %1").arg(idx), nullptr, 1000);
                slices_.erase(idx);
            }
        const auto restored_pans = pans_;
        for (const auto& [id, pi] : restored_pans)
            if (pi.client == handle_)
                commandSync(QStringLiteral("display pan remove %1").arg(hexId(id)), nullptr, 1000);
        pumpFor(300);
    }
    // Create the panadapter ALREADY on our frequency. The radio puts a default
    // slice on a new panadapter (band persistence), and it lands wherever the
    // panadapter was born - so creating at the default frequency and moving the
    // center afterwards leaves that slice on the wrong band, which is what the
    // AG then follows. Eric Gray, FlexRadio, 2026-10-31. The center is still
    // set below, which is harmless and keeps older firmware right.
    err = commandSync(QStringLiteral("display panafall create x=100 y=100 freq=%1")
                          .arg(cfg_.freq_hz / 1e6, 0, 'f', 6), &msg);
    if (static_cast<uint32_t>(err) == 0x50000007u) {
        // No panadapter left: the radio restored this client's previous ones
        // when it registered -- two on a FLEX-6400 after a two-receiver
        // session (EME65 H and V, 2026-11-07), which is all it has. They are
        // removed below anyway; do it first and ask again.
        pumpFor(400);
        const auto pans = pans_;
        int removed = 0;
        for (const auto& [id, pi] : pans)
            if (pi.client == handle_) {
                commandSync(QStringLiteral("display pan remove %1").arg(hexId(id)), nullptr, 1000);
                ++removed;
            }
        if (removed) {
            fprintf(stderr, "[Flex] no panadapter free: removed %d restored panadapter(s) of ours, trying again\n",
                    removed);
            err = commandSync(QStringLiteral("display panafall create x=100 y=100 freq=%1")
                                  .arg(cfg_.freq_hz / 1e6, 0, 'f', 6), &msg);
        }
    }
    if (err != 0) {
        // 0x5000000C: a frequency the radio cannot tune -- 144 MHz on a
        // FLEX-6400 with no transverter set up for it (EME65's 2 m default,
        // 2026-11-07). Say that rather than send people hunting for a free
        // panadapter.
        last_error_ = static_cast<uint32_t>(err) == 0x5000000Cu
            ? QStringLiteral("The radio cannot tune %1 MHz (0x5000000c) - outside its range, or no "
                             "transverter set up for it in SmartSDR")
                  .arg(cfg_.freq_hz / 1e6, 0, 'f', 3)
            : QStringLiteral("Panadapter create failed (0x%1 %2). No free panadapter?")
                  .arg(static_cast<uint32_t>(err), 8, 16, QLatin1Char('0')).arg(msg);
        return false;
    }
    const QStringList ids = msg.split(QLatin1Char(','));
    pan_id_ = parseHex(ids.value(0));
    wf_id_  = parseHex(ids.value(1));
    const QString pan = hexId(pan_id_);
    // Small FFT/waterfall: the bridge draws its own from the IQ, so keep the
    // radio's display traffic down.
    commandSync(QStringLiteral("display pan set %1 xpixels=50 ypixels=50 fps=1").arg(pan));
    commandSync(QStringLiteral("display pan set %1 center=%2")
                    .arg(pan).arg(cfg_.freq_hz / 1e6, 0, 'f', 6));
    commandSync(QStringLiteral("display pan set %1 bandwidth=%2")
                    .arg(pan).arg(cfg_.sample_rate / 1e6, 0, 'f', 6));
    if (!cfg_.rx_ant.isEmpty())
        commandSync(QStringLiteral("display pan set %1 rxant=%2").arg(pan, cfg_.rx_ant));
    if (cfg_.rf_gain_set)
        commandSync(QStringLiteral("display pan set %1 rfgain=%2").arg(pan).arg(cfg_.rf_gain_db));
    if (cfg_.iq) {
        commandSync(QStringLiteral("display pan set %1 daxiq_channel=%2").arg(pan).arg(cfg_.daxiq_channel));
        if (!createIqStream(0, cfg_.daxiq_channel, msg)) return false;
    }

    // The radio restores this client's previous panadapter and slices A/B
    // (14.100 USB on the 8600) when a GUI client registers. An Antenna Genius
    // in AUTO follows those, so a stale band there would switch the wrong
    // antenna in. Remove everything of ours except our own panadapter...
    // Iterate copies: the removal replies' status lines edit the live maps.
    pumpFor(600);
    const auto slices = slices_;
    const auto pans   = pans_;
    for (const auto& [idx, si] : slices)
        if (si.client == handle_ && si.pan != pan_id_) {
            commandSync(QStringLiteral("slice remove %1").arg(idx), nullptr, 1000);
            slices_.erase(idx);   // our own removal is not always reported back to us
        }
    for (const auto& [id, pi] : pans)
        if (pi.client == handle_ && id != pan_id_)
            commandSync(QStringLiteral("display pan remove %1").arg(hexId(id)), nullptr, 1000);

    // ...and give the bridge a slice on the dial, designated TX, so the radio
    // (and the AG / PG XL following it) sees the band WS is on.
    if (!cfg_.own_slice) {
        // The panadapter alone. Restored slices can report in late (see the
        // second sweep below): none of ours may stay, on any panadapter.
        pumpFor(400);
        const auto snapshot = slices_;
        for (const auto& [idx, si] : snapshot)
            if (si.client == handle_) {
                commandSync(QStringLiteral("slice remove %1").arg(idx), nullptr, 1000);
                slices_.erase(idx);
            }
        noteFollowedSlice();
        return true;
    }

    // Band persistence has already put a slice of ours on the panadapter we
    // just created, and the sweep above deliberately spares it. Adopt and
    // retune THAT one rather than removing it and asking for a second: the
    // radio's four slices are shared with every client, so wanting two where
    // one will do is what made the create fail with 0x50000003 on a busy
    // radio -- and a failed create leaves us with no slice at all, which is
    // the condition the AG cannot follow. Eric Gray, FlexRadio, 2026-10-31:
    // "detect the slices that are created [by band persistence] and either
    // remove them or use them". Creating is now only the fallback for a radio
    // that restored nothing.
    const int restored = ourSliceOnPan(pan_id_);
    if (restored >= 0) {
        adoptPrimarySlice(restored);
    } else {
        // Nothing restored, so ask the radio for one. Inline, NOT via
        // tryCreatePrimarySlice(): that one guards on open_, which is still
        // false here (open() sets it after we return), so delegating would
        // silently do nothing and leave the bridge sliceless until some
        // status event triggered a retry.
        const QString ant = sliceAntArgs(cfg_.rx_ant);
        err = commandSync(QStringLiteral("slice create pan=%1 freq=%2 mode=DIGU%3")
                              .arg(pan).arg(cfg_.freq_hz / 1e6, 0, 'f', 6).arg(ant), &msg);
        bool slice_num = false;
        const int slice_made = msg.trimmed().toInt(&slice_num);
        if (err == 0 && slice_num) {
            slice_ = slice_made;
            owns_slice_ = true;
            slice_freq_ = cfg_.freq_hz;
            if (!cfg_.rx_ant.isEmpty()) setSliceAntenna(slice_, cfg_.rx_ant);
            commandSync(QStringLiteral("slice set %1 tx=%2").arg(slice_).arg(cfg_.designate_tx ? 1 : 0));
        } else if (err == 0) {
            // toInt() turns anything unparseable into 0 -- a REAL slice index,
            // possibly another client's. Taking it would mark that slice ours,
            // designate it TX, and remove it on the way out.
            slice_pending_ = true;
            fprintf(stderr, "[Flex] slice create returned %s - not usable; will retry\n",
                    msg.trimmed().isEmpty() ? "(nothing)" : msg.trimmed().toUtf8().constData());
        } else {
            // The radio's four slices are shared with every client, so this
            // can be refused purely because a peer holds them. Keep wanting one.
            slice_pending_ = true;
            fprintf(stderr, "[Flex] slice create failed - no radio slice "
                            "(AG/PG will not follow); will retry when one frees up\n");
        }
    }
    // Second sweep: the radio's restored slices can report in after the first
    // one (seen: slice B on 14.100 USB surviving, so the roamer became C).
    // Anything of ours but slice A goes, so the roamer gets the next letter.
    pumpFor(400);
    {
        const auto snapshot = slices_;
        for (const auto& [idx, si] : snapshot)
            if (si.client == handle_ && idx != slice_) {
                if (slice_ < 0 && si.pan == pan_id_) {
                    // Still without a slice, and here is one of ours on our
                    // own panadapter: that is the slice we wanted. Adopt it
                    // instead of removing it and waiting for a retry to find
                    // a free one.
                    adoptPrimarySlice(idx);
                    continue;
                }
                commandSync(QStringLiteral("slice remove %1").arg(idx), nullptr, 1000);
                slices_.erase(idx);
                fprintf(stderr, "[Flex] removed restored slice %d (%s)\n", idx,
                        si.letter.toUtf8().constData());
            }
    }
    openRxAudio();
    openRoamer();
    openTx();
    return true;
}

// Attached mode, the bound SmartSDR station came back: bind to its new client
// and build our streams on its panadapter again, as open() did.
void FlexRadioDevice::reattach(uint32_t handle) {
    if (!open_ || !attached_ || !gui_clients_.count(handle)) return;
    bound_handle_  = handle;
    bound_station_ = gui_clients_[handle].station;
    QString msg;
    if (!openAttached(msg)) {
        fprintf(stderr, "[Flex] re-attach to SmartSDR station \"%s\" failed: %s\n",
                bound_station_.toUtf8().constData(), last_error_.toUtf8().constData());
        emit connectionLost(QStringLiteral("Could not re-attach to SmartSDR: %1").arg(last_error_));
        return;
    }
    fprintf(stderr, "[Flex] re-attached to SmartSDR station \"%s\" (0x%08X)\n",
            bound_station_.toUtf8().constData(), bound_handle_);
    emit reattached();
}

bool FlexRadioDevice::openAttached(QString& msg) {
    // Non-GUI client bound to the SmartSDR station, the way DAX / CAT do it:
    // SmartSDR keeps its panadapters, slices and band; we only add a DAX IQ
    // stream on its panadapter and read the centre from its status.
    const QString id = gui_clients_[bound_handle_].client_id;
    int err = commandSync(QStringLiteral("client bind client_id=%1").arg(id), &msg);
    if (err != 0) {
        last_error_ = QStringLiteral("Could not attach to SmartSDR station \"%1\" (0x%2 %3)")
                          .arg(bound_station_).arg(static_cast<uint32_t>(err), 8, 16, QLatin1Char('0'))
                          .arg(msg);
        return false;
    }
    commandSync(QStringLiteral("keepalive enable"));
    commandSync(QStringLiteral("sub radio all"));
    commandSync(QStringLiteral("sub pan all"));
    commandSync(QStringLiteral("sub daxiq all"));
    commandSync(QStringLiteral("sub dax all"));
    commandSync(QStringLiteral("sub slice all"));
    commandSync(QStringLiteral("sub xvtr all"));
    commandSync(QStringLiteral("sub meter all"));
    commandSync(QStringLiteral("sub tx all"));          // transmit / interlock status for the radio panel
    commandSync(QStringLiteral("sub amplifier all"));   // Power Genius / Tuner Genius (the TGXL uses the amplifier API)
    commandSync(QStringLiteral("client udpport %1").arg(udp_->localPort()));
    readInfo();
    pumpFor(600);

    // WS's FlexRadio rig (no IQ): a slice of theirs to drive, picked first -
    // the letter asked for, else their TX slice - and its panadapter with it.
    if (!cfg_.iq) {
        slice_ = -1;
        for (const auto& [idx, si] : slices_) {
            if (si.client != bound_handle_) continue;
            const bool hit = cfg_.follow_slice.isEmpty()
                ? si.tx : si.letter.compare(cfg_.follow_slice, Qt::CaseInsensitive) == 0;
            if (hit) { slice_ = idx; break; }
        }
        if (slice_ < 0) {
            last_error_ = cfg_.follow_slice.isEmpty()
                ? QStringLiteral("SmartSDR station \"%1\" has no TX slice").arg(bound_station_)
                : QStringLiteral("SmartSDR station \"%1\" has no slice %2").arg(bound_station_, cfg_.follow_slice);
            return false;
        }
        const SliceInfo& si = slices_[slice_];
        pan_id_ = si.pan;
        slice_freq_ = si.freq;
        owns_slice_ = false;
        if (pans_.count(pan_id_)) {
            PanInfo& pi = pans_[pan_id_];
            if (pi.center) cfg_.freq_hz = pi.center;
            rx_ant_ = pi.rxant; rf_gain_ = pi.rfgain; ant_list_ = pi.ants;
        }
        updateTxOwnership();
        fprintf(stderr, "[Flex] attached to SmartSDR station \"%s\" (0x%08X): slice %s at %.6f MHz, no IQ\n",
                bound_station_.toUtf8().constData(), bound_handle_, si.letter.toUtf8().constData(), si.freq / 1e6);
        openRxAudio();
        openTx();
        return true;
    }

    // Their panadapter: the configured one (second instance / H+V), else the
    // one holding their TX slice, else their first.
    QString why;
    pan_id_ = pickPan(&why);
    if (!pan_id_) {
        last_error_ = why;
        return false;
    }
    PanInfo& pi = pans_[pan_id_];
    if (pi.center) cfg_.freq_hz = pi.center;
    rx_ant_ = pi.rxant; rf_gain_ = pi.rfgain; ant_list_ = pi.ants;   // status seen before pan_id_ was known
    int ch = pi.daxiq;
    if (ch <= 0) {
        // No DAX IQ channel on that panadapter yet: assign ours (removed again
        // on close, so SmartSDR's DAX panel is left as it was). Skip channels
        // another panadapter already uses - with a second instance streaming
        // that one, sharing a channel would cost one of the two streams.
        auto taken = [this](int c) {
            for (const auto& [pid, p] : pans_)
                if (pid != pan_id_ && p.daxiq == c) return true;
            return false;
        };
        ch = std::clamp(cfg_.daxiq_channel, 1, 4);
        for (int tries = 0; taken(ch) && tries < 4; ++tries) ch = ch % 4 + 1;
        if (taken(ch))
            fprintf(stderr, "[Flex] all four DAX IQ channels are assigned to panadapters; "
                            "taking ch%d anyway\n", ch);
        commandSync(QStringLiteral("display pan set %1 daxiq_channel=%2").arg(hexId(pan_id_)).arg(ch));
        set_daxiq_ = true;
    }
    cfg_.daxiq_channel = ch;
    // The slice WS drives: the followed letter, else their TX slice on that
    // panadapter, else their first one there. It stays SmartSDR's - never
    // removed by the bridge.
    for (const auto& [idx, si] : slices_)
        if (si.client == bound_handle_ && si.pan == pan_id_ && (si.tx || slice_ < 0)) {
            slice_ = idx; slice_freq_ = si.freq;
            if (si.tx && cfg_.follow_slice.isEmpty()) break;
        }
    if (!cfg_.follow_slice.isEmpty())
        for (const auto& [idx, si] : slices_)
            if (si.pan == pan_id_ && isFollowed(si)) { slice_ = idx; slice_freq_ = si.freq; break; }
    owns_slice_ = false;
    updateTxOwnership();
    iq_taken_over_ = false;
    for (const auto& [sid, s] : dax_iq_streams_)
        if (s.ch == ch && (!s.pan || s.pan == pan_id_)) iq_taken_over_ = true;
    if (iq_taken_over_)
        fprintf(stderr, "[Flex] DAX IQ ch%d was streamed by another program - the radio sends it "
                        "to the newest stream, ours, so that one stops receiving\n", ch);
    if (!createIqStream(0, ch, msg)) return false;
    // With a transverter defined in SmartSDR the panadapter and slices are in
    // RF (432.100 for a 28 MHz IF) and the radio does the conversion; the
    // log names it so the first line confirms the label QMAP gets.
    fprintf(stderr, "[Flex] attached to SmartSDR station \"%s\" (0x%08X): pan %s @ %.6f MHz%s, DAX IQ ch%d%s\n",
            bound_station_.toUtf8().constData(), bound_handle_, hexId(pan_id_).toUtf8().constData(),
            cfg_.freq_hz / 1e6,
            pi.xvtr.isEmpty() ? "" : QStringLiteral(" via transverter \"%1\"").arg(pi.xvtr).toUtf8().constData(),
            ch, set_daxiq_ ? " (assigned by the bridge)" : "");
    openRxAudio();
    openRoamer();
    openTx();
    return true;
}

QString FlexRadioDevice::PanChoice::label() const {
    QString s = QStringLiteral("%1 MHz").arg(center_hz / 1e6, 0, 'f', 3);
    QStringList bits;
    if (!xvtr.isEmpty())  bits << xvtr;
    if (!rxant.isEmpty()) bits << rxant;
    if (!bits.isEmpty()) s += QStringLiteral(" - ") + bits.join(QStringLiteral(" / "));
    return s;
}

std::vector<FlexRadioDevice::PanChoice> FlexRadioDevice::availablePans() const {
    std::vector<PanChoice> v;
    const uint32_t owner = attached_ ? bound_handle_ : handle_;
    for (const auto& [pid, pi] : pans_) {
        if (owner && pi.client && pi.client != owner) continue;
        v.push_back(PanChoice{pid, pi.center, pi.rxant, pi.xvtr, pid == pan_id_});
    }
    std::sort(v.begin(), v.end(), [](const PanChoice& a, const PanChoice& b) {
        return a.center_hz < b.center_hz;
    });
    return v;
}

// Another program streams this panadapter's DAX IQ (WS-MAP, EME65, SmartSDR's
// DAX for CW Skimmer). Ours are not open yet when a panadapter is picked.
bool FlexRadioDevice::panStreamedByOther(uint32_t pan) const {
    for (const auto& [sid, s] : dax_iq_streams_) {
        if (s.pan != pan) continue;
        bool ours = false;
        for (const IqStream& st : iq_) if (st.id && st.id == sid) ours = true;
        if (!ours) return true;
    }
    return false;
}

uint32_t FlexRadioDevice::pickPan(QString* why) const {
    std::vector<std::pair<uint32_t, const PanInfo*>> cand;
    for (const auto& [pid, pi] : pans_)
        if (pi.client == bound_handle_) cand.emplace_back(pid, &pi);
    if (cand.empty()) {
        if (why) *why = QStringLiteral("SmartSDR station \"%1\" has no panadapter open.")
                            .arg(bound_station_);
        return 0;
    }

    // Configured pick (a second instance on another band, or H / V): nearest
    // centre within the tolerance, optionally on a named antenna / transverter
    // port. No match is an error - falling back to another panadapter would
    // feed QMAP a band it is not labelled for.
    if (cfg_.pan_hz) {
        const QString want_ant = cfg_.pan_ant.trimmed();
        // A panadapter another program already streams goes last: the radio
        // sends a DAX IQ channel only to its newest stream, so taking it would
        // silence that program (EME65 attaching to WS-MAP's panadapter while
        // SmartSDR had a free one on the same frequency, 2026-11-27).
        uint32_t best = 0;
        uint64_t best_d = 0;
        bool best_busy = true;
        const bool any_band = cfg_.pan_any_band && !want_ant.isEmpty();
        for (int pass = 0; pass < (any_band ? 2 : 1) && !best; ++pass)
        for (const auto& [pid, pi] : cand) {
            if (!want_ant.isEmpty() &&
                pi->xvtr.compare(want_ant, Qt::CaseInsensitive) != 0 &&
                pi->rxant.compare(want_ant, Qt::CaseInsensitive) != 0) continue;
            const uint64_t d = pi->center > cfg_.pan_hz ? pi->center - cfg_.pan_hz
                                                        : cfg_.pan_hz - pi->center;
            if (pass == 0 && d > kPanPickTolerHz) continue;
            const bool busy = panStreamedByOther(pid);
            if (!best || (best_busy && !busy) || (busy == best_busy && d < best_d)) {
                best = pid; best_d = d; best_busy = busy;
            }
        }
        if (best && best_busy)
            fprintf(stderr, "[Flex] every panadapter near %.6f MHz is streamed by another program; "
                            "taking %s - that program stops receiving\n",
                    cfg_.pan_hz / 1e6, hexId(best).toUtf8().constData());
        if (best) return best;
        if (why) {
            QStringList have;
            for (const auto& [pid, pi] : cand)
                have << PanChoice{0, pi->center, pi->rxant, pi->xvtr, false}.label();
            if (any_band)
                *why = QStringLiteral("No panadapter on %1 on SmartSDR station \"%2\". "
                                      "Set a panadapter's RX antenna to %1 in SmartSDR. Open now: %3")
                           .arg(want_ant, bound_station_, have.join(QStringLiteral(", ")));
            else
            *why = QStringLiteral(
                       "No panadapter near %1 MHz%2 on SmartSDR station \"%3\". "
                       "Open it in SmartSDR (or pick another one in Settings) and "
                       "restart the bridge. Open now: %4")
                       .arg(cfg_.pan_hz / 1e6, 0, 'f', 3)
                       .arg(want_ant.isEmpty() ? QString()
                                               : QStringLiteral(" on %1").arg(want_ant))
                       .arg(bound_station_, have.join(QStringLiteral(", ")));
        }
        return 0;
    }

    // A slice letter (the second WS's slice): the panadapter holding it. No
    // such slice is an error, as above - the caller retries.
    if (!cfg_.follow_slice.isEmpty()) {
        for (const auto& [idx, si] : slices_)
            if (si.client == bound_handle_ && pans_.count(si.pan) &&
                si.letter.compare(cfg_.follow_slice, Qt::CaseInsensitive) == 0) return si.pan;
        if (why) *why = QStringLiteral("SmartSDR station \"%1\" has no slice %2 open.")
                            .arg(bound_station_, cfg_.follow_slice.toUpper());
        return 0;
    }

    // Auto: the panadapter holding their TX slice, else their first.
    for (const auto& [idx, si] : slices_)
        if (si.client == bound_handle_ && si.tx && pans_.count(si.pan)) return si.pan;
    return cand.front().first;
}

void FlexRadioDevice::updateTxOwnership() {
    // One transmitter per radio, and SmartSDR's TX slice decides its band: only
    // the instance streaming the panadapter that holds that slice may key. With
    // no TX slice anywhere (RX-only SmartSDR layout) nothing is gated, so a
    // single-instance setup behaves exactly as before.
    // WS's rig (no IQ) is exempt: it claims the TX flag for its own slice at
    // every key-up (setPtt), wherever SmartSDR's TX slice was before.
    bool on_ours = true;
    if (attached_ && pan_id_ && cfg_.iq) {
        bool any_tx = false;
        on_ours = false;
        for (const auto& [idx, si] : slices_) {
            if (si.client != bound_handle_ || !si.tx) continue;
            any_tx = true;
            if (si.pan == pan_id_) { on_ours = true; break; }
        }
        if (!any_tx) on_ours = true;
    }
    if (on_ours == tx_on_our_pan_) return;
    tx_on_our_pan_ = on_ours;
    if (!cfg_.tx_enabled) return;
    if (!on_ours) {
        fprintf(stderr, "[Flex] receive only: SmartSDR's TX slice is not on the panadapter "
                        "this instance streams (the radio has one transmitter - the instance "
                        "on the TX-slice panadapter owns it)\n");
        if (ptt_) setPtt(false);
    } else {
        fprintf(stderr, "[Flex] TX available: SmartSDR's TX slice is on this instance's panadapter\n");
    }
}

void FlexRadioDevice::openRxAudio() {
    // The radio's own demodulated audio of the driven slice (its filter + AGC,
    // what SmartSDR's DAX would give WSJT-X). Uses the slice's DAX channel if
    // SmartSDR already set one, else assigns ours and clears it on close.
    if (!cfg_.radio_audio || slice_ < 0) return;
    // Same helper as the roamer below: it only takes a DAX channel no other
    // slice holds and no other DAX client streams. This used to be a second
    // copy of that logic whose fallback grabbed cfg_.dax_channel unchecked,
    // which moved ch1 off SmartSDR's slice A and silenced WS (2026-10-04).
    rx_audio_stream_ = openDaxRx(slice_, cfg_.dax_channel, set_slice_dax_, -1);
    if (!rx_audio_stream_) return;   // openDaxRx logged why; the bridge demodulates
    audio_open_ms_ = audio_clock_->elapsed();
    audio_last_ms_ = -1; audio_nz_ms_ = -1;
    audio_rs_ = std::make_unique<Resampler>(24000, 48000);
}

bool FlexRadioDevice::createIqStream(int idx, int ch, QString& msg) {
    const int err = commandSync(QStringLiteral("stream create type=dax_iq daxiq_channel=%1").arg(ch), &msg);
    if (err != 0) {
        last_error_ = QStringLiteral("DAX IQ stream create failed (0x%1 %2)")
                          .arg(static_cast<uint32_t>(err), 8, 16, QLatin1Char('0')).arg(msg);
        return false;
    }
    iq_[idx].id       = parseHex(msg);   // the radio omits the 0x here
    iq_[idx].daxiq_ch = ch;
    if (idx == 0) our_iq_seq_ = ++iq_seq_;

    // A second capture must land on the rate the DSP chain was already built
    // for: the receive path drops packets whose rate is not cfg_.sample_rate,
    // so stepping this one down would simply stream into nothing. Ask for the
    // established rate and fail loudly rather than negotiating a different one.
    if (idx != 0) {
        if (commandSync(QStringLiteral("stream set %1 daxiq_rate=%2")
                            .arg(hexId(iq_[idx].id)).arg(cfg_.sample_rate)) != 0) {
            msg = QStringLiteral("the radio will not give a second DAX IQ stream %1 Hz")
                      .arg(cfg_.sample_rate);
            commandSync(QStringLiteral("stream remove %1").arg(hexId(iq_[idx].id)), nullptr, 1000);
            iq_[idx].id = 0;
            return false;
        }
        iq_[idx].rate = cfg_.sample_rate;
        return true;
    }

    // Not every model takes every rate: the FLEX-6400 (fw 4.3.15) answers
    // 192000 with 0x50000067 "Invalid DAX IQ rate" and keeps streaming 48 kHz,
    // which the DSP chain (sized for 192k) would drop entirely. Step down
    // until the radio accepts; open() runs before main sizes the DSP, so
    // actualSampleRate() reports the rate actually in use.
    for (int rate : {cfg_.sample_rate, 96000, 48000}) {
        if (rate > cfg_.sample_rate) continue;
        if (commandSync(QStringLiteral("stream set %1 daxiq_rate=%2")
                            .arg(hexId(iq_[idx].id)).arg(rate)) == 0) {
            if (rate != cfg_.sample_rate)
                fprintf(stderr, "[Flex] %s does not take %d Hz DAX IQ - using %d Hz\n",
                        hwName().c_str(), cfg_.sample_rate, rate);
            cfg_.sample_rate = rate;
            return true;
        }
    }
    cfg_.sample_rate = 48000;   // the radio's own default
    return true;
}

bool FlexRadioDevice::daxIqChannelBusy() const {
    for (const auto& [id, s] : dax_iq_streams_)
        if (id != iq_[0].id && s.ch == cfg_.daxiq_channel && s.seq > our_iq_seq_
            && (!s.pan || !pan_id_ || s.pan == pan_id_))
            return true;
    return false;
}

bool FlexRadioDevice::reopenIq() {
    if (!open_ || !pan_id_) return false;      // a SmartSDR re-attach builds it anew
    if (iq_[0].id) {
        const uint32_t old = iq_[0].id;
        iq_[0].id = 0;                          // ours: not "removed by the radio"
        dax_iq_streams_.erase(old);
        commandSync(QStringLiteral("stream remove %1").arg(hexId(old)), nullptr, 1000);
    }
    QString msg;
    if (!createIqStream(0, cfg_.daxiq_channel, msg)) {
        fprintf(stderr, "[Flex] DAX IQ ch%d: could not reopen (%s)\n", cfg_.daxiq_channel,
                last_error_.toUtf8().constData());
        return false;
    }
    fprintf(stderr, "[Flex] DAX IQ ch%d reopened\n", cfg_.daxiq_channel);
    return true;
}

int FlexRadioDevice::freeDaxIqChannel() const {
    // A DAX IQ channel belongs to one panadapter, so anything a pan reports is
    // taken -- including SmartSDR's own and our first capture's.
    for (int ch = 1; ch <= 4; ++ch) {
        bool busy = false;
        for (const auto& [id, pi] : pans_)
            if (pi.daxiq == ch) { busy = true; break; }
        for (const IqStream& st : iq_)
            if (st.daxiq_ch == ch) busy = true;
        if (!busy) return ch;
    }
    return 0;
}

bool FlexRadioDevice::openSecondCapture(uint32_t pan, uint64_t slice_freq_hz,
                                       bool pan_is_ours, QString& msg) {
    if (!open_)  { msg = QStringLiteral("radio not open"); return false; }
    if (!pan)    { msg = QStringLiteral("no panadapter given"); return false; }
    if (iq_[1].id && iq_[1].pan_id == pan) return true;      // already running there
    if (iq_[1].id) closeSecondCapture();                     // moving to another pan
    if (pan == pan_id_) {
        msg = QStringLiteral("that is the first capture's panadapter");
        return false;
    }
    const int ch = freeDaxIqChannel();
    if (ch <= 0) {
        msg = QStringLiteral("no free DAX IQ channel (the radio has 4)");
        return false;
    }
    // Claim the channel on that pan, then create the stream for it. Order
    // matters: the radio ties the stream to whatever pan holds the channel.
    commandSync(QStringLiteral("display pan set %1 daxiq_channel=%2").arg(hexId(pan)).arg(ch));
    if (!createIqStream(1, ch, msg)) {
        commandSync(QStringLiteral("display pan set %1 daxiq_channel=0").arg(hexId(pan)), nullptr, 1000);
        return false;
    }
    iq_[1].pan_id     = pan;
    iq_[1].pan_ours   = pan_is_ours;
    iq_[1].last_count = -1;

    // A slice on that panadapter, or the antenna never gets switched in.
    // The Antenna Genius follows SLICES, not panadapters: a pan carrying
    // rxant=ANT2 with no slice on it leaves the AG port at band=0 with no
    // antenna selected, and the capture then hears a radio input with nothing
    // connected (measured 2026-10-09 -- it looked exactly like a dead band).
    // Adopt one if the pan already has it, else make our own and clean it up.
    {
        QString ant;
        const auto pit = pans_.find(pan);
        if (pit != pans_.end()) ant = pit->second.rxant;
        // Adopt a slice already on that pan -- but only one that is actually
        // inside what this capture receives. SmartSDR puts a slice on every new
        // panadapter at its own default (seen: 14.100 on a pan centred 7.074),
        // and adopting that would hand the AG a 20 m slice on the 40 m antenna,
        // which it answers by inhibiting the port. A slice outside the window is
        // no use to this capture anyway, so make our own instead.
        const double half = cfg_.sample_rate / 2.0;
        // Iterate a SNAPSHOT: commandSync() below pumps the socket while it
        // waits, the radio's "slice ... in_use=0" lands in the status handler,
        // and that erases from slices_ -- invalidating the iterator we are
        // standing on. Same crash as the own_slices_ one fixed 2026-10-04;
        // seen here as 0xc0000005 at this exact point, which also took the
        // Antenna Genius down with it because the bridge died holding the
        // radio's only GUI client.
        pumpFor(400);   // let the restored slice report in before we decide
        const auto slices_snapshot = slices_;
        for (const auto& [idx, si] : slices_snapshot) {
            if (si.pan != pan || !si.freq) continue;
            // OURS, on a panadapter WE created: band persistence put it there
            // with whatever frequency, mode and TX antenna it remembered.
            // Retune it onto this capture instead of asking the radio for
            // another of its four shared slices. This runs whether or not it
            // landed inside the window: measured 2026-10-31, the restored 20 m
            // slice came back at 14.100 USB with txant=ANT1 on an ANT2
            // panadapter - 26 kHz off, so the in-window branch below used to
            // take it untouched, which left WS off the FT8 dial and made the
            // AG see two slices claiming ANT1 on different bands.
            if (pan_is_ours && si.client == handle_ && idx != slice_) {
                fprintf(stderr, "[Flex] second capture: retuning our restored slice "
                                "%d from %.6f MHz (%s, txant=%s) to %.6f MHz\n",
                        idx, si.freq / 1e6, si.mode.toUtf8().constData(),
                        si.txant.toUtf8().constData(), slice_freq_hz / 1e6);
                retuneSlice(idx, slice_freq_hz, ant);
                if (!cfg_.designate_tx)              // a restored slice can come back as TX
                    commandSync(QStringLiteral("slice set %1 tx=0").arg(idx));
                iq_[1].slice = idx; iq_[1].slice_ours = true;
                break;
            }
            if (std::abs(static_cast<double>(si.freq) - static_cast<double>(slice_freq_hz)) > half) {
                // A slice on a panadapter WE created, sitting on another
                // band, cannot stay: a second slice on this antenna on
                // another band makes the Antenna Genius route the wrong
                // antenna to the wrong port and inhibit the other one
                // (measured: port 1 took the 40 m Vertical, port 2 inhibited).
                // Not ours to retune (handled above), so remove it.
                if (pan_is_ours) {
                    fprintf(stderr, "[Flex] second capture: removing the radio's default "
                                    "slice %d at %.6f MHz from our panadapter\n",
                            idx, si.freq / 1e6);
                    commandSync(QStringLiteral("slice remove %1").arg(idx), nullptr, 1000);
                    continue;
                }
                fprintf(stderr, "[Flex] second capture: slice %d on that pan is at %.6f MHz, "
                                "outside the captured window - leaving it alone\n",
                        idx, si.freq / 1e6);
                continue;
            }
            iq_[1].slice = idx; iq_[1].slice_ours = false;
            break;
        }
        if (iq_[1].slice < 0) {
            iq2_want_hz_  = slice_freq_hz;
            iq2_want_ant_ = ant;
            tryCreateSecondSlice();
        }
    }
    const auto it = pans_.find(pan);
    fprintf(stderr, "[Flex] second capture: pan %s @ %.6f MHz, DAX IQ ch%d stream %s @ %d Hz\n",
            hexId(pan).toUtf8().constData(),
            it != pans_.end() ? it->second.center / 1e6 : 0.0,
            ch, hexId(iq_[1].id).toUtf8().constData(), cfg_.sample_rate);
    return true;
}

// The radio's four slices are shared with every client, so a create can fail
// purely because a MultiFlex peer holds them -- and a capture without a slice
// gets no antenna switched to its SCU, so it hears nothing. Both of these are
// split out of the open path so they can be retried when a slice frees up.
void FlexRadioDevice::tryCreatePrimarySlice()
{
    if (!open_ || attached_ || !pan_id_ || slice_ >= 0 || !cfg_.freq_hz) return;
    // Band persistence may have left one of ours on the panadapter after all
    // (it can report in long after the create). Taking that cannot be
    // refused, so try it before asking for another slice.
    const int restored = ourSliceOnPan(pan_id_);
    if (restored >= 0) { adoptPrimarySlice(restored); return; }
    const QString ant = sliceAntArgs(cfg_.rx_ant);
    QString msg;
    const int err = commandSync(QStringLiteral("slice create pan=%1 freq=%2 mode=DIGU%3")
                                    .arg(hexId(pan_id_))
                                    .arg(cfg_.freq_hz / 1e6, 0, 'f', 6).arg(ant), &msg);
    if (err != 0) return;                      // still none free; we stay pending
    bool num = false;
    const int made = msg.trimmed().toInt(&num);
    if (!num) {
        // toInt() turns anything unparseable into 0, which is a real slice
        // index -- possibly someone else's. The second capture's path has
        // guarded this since 2026-10-10; this one now runs on every retry,
        // so it needs the same guard.
        fprintf(stderr, "[Flex] slice create returned %s - not usable\n",
                msg.trimmed().isEmpty() ? "(nothing)" : msg.trimmed().toUtf8().constData());
        return;
    }
    slice_ = made;
    owns_slice_ = true;
    slice_freq_ = cfg_.freq_hz;
    slice_pending_ = false;
    if (!cfg_.rx_ant.isEmpty()) setSliceAntenna(slice_, cfg_.rx_ant);
    commandSync(QStringLiteral("slice set %1 tx=%2").arg(slice_).arg(cfg_.designate_tx ? 1 : 0));
    fprintf(stderr, "[Flex] slice %d created on retry - the AG can follow again\n", slice_);
}

// Same, for the second capture's own slice.
void FlexRadioDevice::tryCreateSecondSlice()
{
    if (!open_ || !iq_[1].pan_id || iq_[1].slice >= 0 || !iq2_want_hz_) return;
    const QString ant = iq2_want_ant_;
    const double centre_mhz = iq2_want_hz_ / 1e6;
    QString sm;
    fprintf(stderr, "[Flex] second capture: creating slice on %s at %.6f MHz%s\n",
            hexId(iq_[1].pan_id).toUtf8().constData(), centre_mhz,
            ant.isEmpty() ? " (pan's antenna)" : (" " + ant).toUtf8().constData());
    const int serr = commandSync(
        QStringLiteral("slice create pan=%1 freq=%2 mode=DIGU%3")
            .arg(hexId(iq_[1].pan_id)).arg(centre_mhz, 0, 'f', 6)
            .arg(sliceAntArgs(ant)),
        &sm);
    bool num = false;
    const int made = sm.trimmed().toInt(&num);
    if (serr == 0 && num && made != slice_) {
        iq_[1].slice = made;
        iq_[1].slice_ours = true;
        if (!cfg_.designate_tx) commandSync(QStringLiteral("slice set %1 tx=0").arg(made));
        iq2_slice_pending_ = false;
        // Belt and braces: create now passes ant=/txant= (sliceAntArgs), but
        // re-assert both so older firmware - and any path where the create
        // argument is ignored - still ends up with txant matching rxant,
        // which is what the AG follows. See setSliceAntenna().
        if (!ant.isEmpty()) setSliceAntenna(made, ant);
        // The slice can arrive long after start-up, so open its audio now.
        openSecondCaptureAudio();
    } else if (serr == 0) {
        // The radio answered, but not with a slice index we can trust.
        // toInt() turns anything unparseable into 0 -- which is the FIRST
        // capture's slice, so keying this capture would have transmitted on
        // the other band's frequency. Refuse instead.
        fprintf(stderr, "[Flex] second capture: slice create returned %s - "
                        "not usable, this capture cannot transmit\n",
                sm.trimmed().isEmpty() ? "(nothing)" : sm.trimmed().toUtf8().constData());
    } else {
        // 0x50000003 is the radio's four slices all taken, which a MultiFlex
        // peer disconnecting will undo. Keep wanting one and retry then.
        iq2_slice_pending_ = true;
        fprintf(stderr, "[Flex] second capture: slice create failed (%s) - no "
                        "antenna on that SCU; will retry when a slice frees up\n",
                sm.toUtf8().constData());
    }
}

uint32_t FlexRadioDevice::createPanadapter(uint64_t center_hz, const QString& ant) {
    if (!open_ || !center_hz) return 0;
    QString msg;
    // Born on the right frequency - see the freq= note in open().
    if (commandSync(QStringLiteral("display panafall create x=100 y=100 freq=%1")
                        .arg(center_hz / 1e6, 0, 'f', 6), &msg) != 0) {
        fprintf(stderr, "[Flex] could not create a second panadapter: %s\n",
                msg.toUtf8().constData());
        return 0;
    }
    const QStringList ids = msg.split(QLatin1Char(','));
    const uint32_t pan = parseHex(ids.value(0));
    if (!pan) return 0;
    commandSync(QStringLiteral("display pan set %1 center=%2 bandwidth=%3")
                    .arg(hexId(pan))
                    .arg(center_hz / 1e6, 0, 'f', 6)
                    .arg(cfg_.sample_rate / 1e6, 0, 'f', 6));
    if (!ant.isEmpty()) {
        commandSync(QStringLiteral("display pan set %1 rxant=%2").arg(hexId(pan)).arg(ant));
        // The center once more, on its own: N1AV's FLEX-6600 (fw 3.10.15,
        // 2 m transverter) showed this panadapter at 144.100 MHz with the
        // first one at 144.125 (2026-11-08).
        commandSync(QStringLiteral("display pan set %1 center=%2")
                        .arg(hexId(pan)).arg(center_hz / 1e6, 0, 'f', 6));
    }
    pumpFor(300);   // its status (centre, antenna) comes back
    fprintf(stderr, "[Flex] created panadapter %s at %.6f MHz on %s\n",
            hexId(pan).toUtf8().constData(), center_hz / 1e6,
            ant.isEmpty() ? "the default antenna" : ant.toUtf8().constData());
    return pan;
}

void FlexRadioDevice::claimLocalPtt() {
    if (!open_) return;
    if (attached_) {
        // We are a bound non-GUI client (like DAX or CAT); the radio only
        // tracks local PTT for GUI clients, so there is nothing to claim.
        fprintf(stderr, "[Flex] local PTT: not claimable while attached to another station\n");
        return;
    }
    command(QStringLiteral("client set local_ptt=1"));
}

QString FlexRadioDevice::txHolderStation() const {
    if (!tx_client_ || tx_client_ == handle_) return {};   // nobody, or us
    const auto it = gui_clients_.find(tx_client_);
    if (it == gui_clients_.end())
        return QStringLiteral("another client");
    const QString n = it->second.station.isEmpty() ? it->second.program : it->second.station;
    return n.isEmpty() ? QStringLiteral("another client") : n;
}

void FlexRadioDevice::updateLocalPtt() {
    bool ours = false;
    QString holder;
    for (const auto& [h, gc] : gui_clients_) {
        if (!gc.local_ptt) continue;
        if (h == handle_) ours = true;
        if (holder.isEmpty())
            holder = gc.station.isEmpty() ? gc.program : gc.station;
    }
    if (ours == local_ptt_ours_ && holder == local_ptt_holder_) return;
    local_ptt_ours_   = ours;
    local_ptt_holder_ = holder;
    fprintf(stderr, "[Flex] local PTT: %s\n",
            ours ? "this bridge"
                 : holder.isEmpty() ? "nobody"
                                    : holder.toUtf8().constData());
    if (open_) emit localPttChanged(ours, holder);
}

void FlexRadioDevice::setSecondCaptureSliceFreq(uint64_t hz) {
    if (!open_ || iq_[1].slice < 0 || !hz) return;
    // autopan=0 for the same reason as the first capture's setSliceFrequency():
    // the panadapter centre IS this capture's LO, so a tune must not drag it.
    // The caller parks it deliberately with setSecondCapturePanCenter() and
    // tells the second Linrad server where it went. Letting the radio move it
    // instead left WS-MAP #2 decoding the new band under the old dial.
    // Non-blocking: this runs on WS #2's TCI connection, which must not stall.
    command(QStringLiteral("slice tune %1 %2 autopan=0")
                .arg(iq_[1].slice).arg(hz / 1e6, 0, 'f', 6));
}

bool FlexRadioDevice::openSecondCaptureAudio() {
    if (!open_ || rx_audio_stream3_) return rx_audio_stream3_ != 0;
    if (iq_[1].slice < 0 || iq_[1].slice == slice_) {
        fprintf(stderr, "[Flex] second capture has no slice of its own - no RX audio for WS #2\n");
        return false;
    }
    // Keep off the channels the first capture's slice and the roamer hold: a
    // DAX channel belongs to ONE slice, so claiming a busy one silences them.
    const int ch_a = slices_.count(slice_) ? slices_[slice_].dax : cfg_.dax_channel;
    rx_audio_stream3_ = openDaxRx(iq_[1].slice, cfg_.dax_channel3, set_slice3_dax_, ch_a);
    audio3_open_ms_ = audio_clock_->elapsed();
    audio3_last_ms_ = -1; audio3_nz_ms_ = -1;
    if (rx_audio_stream3_) {
        audio_rs3_ = std::make_unique<Resampler>(24000, 48000);
        fprintf(stderr, "[Flex] second capture RX audio on slice %d -> WS #2\n", iq_[1].slice);
    }
    return rx_audio_stream3_ != 0;
}

bool FlexRadioDevice::setSecondCapturePanCenter(uint64_t hz) {
    if (!open_ || !hz || !iq_[1].pan_id) return false;
    // Attached, that panadapter is SmartSDR's: leave it where its operator put it.
    if (!iq_[1].pan_ours) return false;
    command(QStringLiteral("display pan set %1 center=%2")
                .arg(hexId(iq_[1].pan_id)).arg(hz / 1e6, 0, 'f', 6));
    return true;
}

bool FlexRadioDevice::moveSecondCapturePan(uint64_t hz) {
    if (!open_ || !hz || !iq_[1].pan_id) return false;
    QString msg;
    if (commandSync(QStringLiteral("display pan set %1 center=%2")
                        .arg(hexId(iq_[1].pan_id)).arg(hz / 1e6, 0, 'f', 6), &msg) != 0)
        return false;
    auto it = pans_.find(iq_[1].pan_id);
    if (it != pans_.end()) it->second.center = hz;
    return true;
}

bool FlexRadioDevice::captureSlice(int cap, int& idx, uint64_t& hz, bool& tx) const {
    const uint32_t pan = cap == 0 ? pan_id_ : cap == 1 ? iq_[1].pan_id : 0;
    if (!open_ || !pan) return false;
    const uint32_t owner = attached_ ? bound_handle_ : handle_;
    for (const auto& [i, si] : slices_) {           // std::map: lowest index first
        if (si.pan != pan || (owner && si.client && si.client != owner)) continue;
        idx = i; hz = si.freq; tx = si.tx;
        return true;
    }
    return false;
}

bool FlexRadioDevice::tuneSliceOnPan(int idx, uint64_t hz) {
    if (!open_ || idx < 0 || !hz) return false;
    if (commandSync(QStringLiteral("slice tune %1 %2 autopan=0")
                        .arg(idx).arg(hz / 1e6, 0, 'f', 6)) != 0)
        return false;
    auto it = slices_.find(idx);
    if (it != slices_.end()) it->second.freq = hz;
    return true;
}

bool FlexRadioDevice::setSecondCaptureAntenna(const QString& ant) {
    if (!open_ || ant.isEmpty() || !iq_[1].pan_id) return false;
    command(QStringLiteral("display pan set %1 rxant=%2").arg(hexId(iq_[1].pan_id), ant));
    if (iq_[1].pan_ours && iq_[1].slice >= 0) setSliceAntenna(iq_[1].slice, ant);
    return true;
}

bool FlexRadioDevice::captureRfGain(int idx, int& db) const {
    const uint32_t pan = idx == 0 ? pan_id_ : idx == 1 ? iq_[1].pan_id : 0;
    const auto it = pans_.find(pan);
    if (!pan || it == pans_.end()) return false;
    db = it->second.rfgain;
    return true;
}

bool FlexRadioDevice::setCaptureRfGain(int idx, int db) {
    if (idx == 0) return setRfGainDb(db);
    if (idx != 1 || !open_ || !iq_[1].pan_id || !iq_[1].pan_ours) return false;
    command(QStringLiteral("display pan set %1 rfgain=%2").arg(hexId(iq_[1].pan_id)).arg(db));
    return true;
}

bool FlexRadioDevice::captureRfGainRange(int idx, int& lo, int& hi, int& step) {
    const uint32_t pan = idx == 0 ? pan_id_ : idx == 1 ? iq_[1].pan_id : 0;
    if (!open_ || !pan) return false;
    auto it = rfgain_range_.find(pan);
    if (it == rfgain_range_.end()) {
        // FlexLib's Panadapter does the same: "low,high,step".
        QString msg;
        if (commandSync(QStringLiteral("display pan rfgain_info %1").arg(hexId(pan)), &msg, 1500) != 0) return false;
        const QStringList v = msg.trimmed().split(QLatin1Char(','));
        if (v.size() < 3) return false;
        it = rfgain_range_.emplace(pan, std::array<int, 3>{v[0].toInt(), v[1].toInt(), v[2].toInt()}).first;
    }
    lo = it->second[0]; hi = it->second[1]; step = it->second[2];
    return step > 0 && hi >= lo;
}

void FlexRadioDevice::closeSecondCapture() {
    if (!iq_[1].id && !iq_[1].pan_id) return;
    if (rx_audio_stream3_) {
        commandSync(QStringLiteral("stream remove %1").arg(hexId(rx_audio_stream3_)), nullptr, 1000);
        // Only hand the channel back if WE claimed it; a slice that already had
        // one keeps it (it may be SmartSDR's).
        if (set_slice3_dax_ && iq_[1].slice >= 0 && !iq_[1].slice_ours)
            commandSync(QStringLiteral("slice set %1 dax=0").arg(iq_[1].slice), nullptr, 1000);
        rx_audio_stream3_ = 0; set_slice3_dax_ = false; audio_rs3_.reset();
    }
    if (iq_[1].id)
        commandSync(QStringLiteral("stream remove %1").arg(hexId(iq_[1].id)), nullptr, 1000);
    // Hand the channel back, or the pan keeps streaming to nobody.
    if (iq_[1].pan_id)
        commandSync(QStringLiteral("display pan set %1 daxiq_channel=0").arg(hexId(iq_[1].pan_id)),
                    nullptr, 1000);
    fprintf(stderr, "[Flex] second capture closed\n");
    if (iq_[1].slice_ours && iq_[1].slice >= 0)
        commandSync(QStringLiteral("slice remove %1").arg(iq_[1].slice), nullptr, 1000);
    iq_[1].id = 0; iq_[1].pan_id = 0; iq_[1].daxiq_ch = 0;
    iq_[1].rate = 0; iq_[1].last_count = -1;
    iq_[1].slice = -1; iq_[1].slice_ours = false; iq_[1].pan_ours = false;
}

void FlexRadioDevice::readInfo() {
    QString msg;
    if (commandSync(QStringLiteral("info"), &msg) == 0) {
        const auto kv = parseKv(QString(msg).replace(',', ' ').remove('"'));
        if (info_.model.isEmpty())    info_.model    = kv.value("model");
        if (info_.nickname.isEmpty()) info_.nickname = kv.value("name");
        if (info_.serial.isEmpty())   info_.serial   = kv.value("chassis_serial");
        if (info_.version.isEmpty())  info_.version  = kv.value("software_ver");
        // num_scu is the radio saying how many Spectral Capture Units it has:
        // 2 on the 6600/6700/8600, 1 on the rest. It gates the second capture,
        // and it is better than guessing from the model name, which goes stale
        // as FlexRadio adds platforms.
        if (kv.contains("num_scu")) scu_count_ = kv.value("num_scu").toInt();
    }
}

void FlexRadioDevice::close() {
    rx_streaming_ = false;
    if (ping_) { ping_->stop(); delete ping_; ping_ = nullptr; }
    if (tcp_ && tcp_->state() == QAbstractSocket::ConnectedState && handle_ != 0) {
        disconnect(tcp_, nullptr, this, nullptr);
        if (ptt_) { commandSync(QStringLiteral("xmit 0"), nullptr, 1000); ptt_ = false; }
        if (tx_stream_)
            commandSync(QStringLiteral("stream remove %1").arg(hexId(tx_stream_)), nullptr, 1000);
        if (set_tx_dax_ && tx_dax_prev_ >= 0 && tx_dax_prev_ != 1)
            commandSync(QStringLiteral("transmit set dax=%1").arg(tx_dax_prev_), nullptr, 1000);
        if (rx_audio_stream_)
            commandSync(QStringLiteral("stream remove %1").arg(hexId(rx_audio_stream_)), nullptr, 1000);
        if (rx_audio_stream2_)
            commandSync(QStringLiteral("stream remove %1").arg(hexId(rx_audio_stream2_)), nullptr, 1000);
        if (rx_audio_stream3_)
            commandSync(QStringLiteral("stream remove %1").arg(hexId(rx_audio_stream3_)), nullptr, 1000);
        if (slice2_ >= 0 && owns_slice2_)
            commandSync(QStringLiteral("slice remove %1").arg(slice2_), nullptr, 1000);
        else if (slice2_ >= 0 && set_slice2_dax_)
            commandSync(QStringLiteral("slice set %1 dax=0").arg(slice2_), nullptr, 1000);
        if (slice_ >= 0 && set_slice_dax_ && !owns_slice_)
            commandSync(QStringLiteral("slice set %1 dax=0").arg(slice_), nullptr, 1000);
        if (slice_ >= 0 && owns_slice_) commandSync(QStringLiteral("slice remove %1").arg(slice_), nullptr, 1000);
        for (IqStream& st : iq_)
            if (st.id) commandSync(QStringLiteral("stream remove %1").arg(hexId(st.id)), nullptr, 1000);
        if (pan_id_ && attached_) {
            if (set_daxiq_)
                commandSync(QStringLiteral("display pan set %1 daxiq_channel=0").arg(hexId(pan_id_)), nullptr, 1000);
        } else if (pan_id_) {
            commandSync(QStringLiteral("display pan set %1 daxiq_channel=0").arg(hexId(pan_id_)), nullptr, 1000);
            commandSync(QStringLiteral("display pan remove %1").arg(hexId(pan_id_)), nullptr, 1000);
        }
        tcp_->flush();
        tcp_->disconnectFromHost();
        if (tcp_->state() != QAbstractSocket::UnconnectedState) tcp_->waitForDisconnected(500);
        fprintf(stderr, attached_ ? "[Flex] detached from SmartSDR (our stream removed)\n"
                                  : "[Flex] disconnected (stream and panadapter removed)\n");
    }
    if (tcp_) { tcp_->deleteLater(); tcp_ = nullptr; }
    if (udp_) { udp_->close(); udp_->deleteLater(); udp_ = nullptr; }
    open_ = false;
    center_cmd_seq_ = 0;
    handle_ = pan_id_ = wf_id_ = 0;
    for (IqStream& st : iq_) { st.id = 0; st.pan_id = 0; st.rate = 0; }
    slice_ = -1;
    owns_slice_ = false;
    slice_freq_ = 0;
    pans_.clear();
    slices_.clear();
    gui_clients_.clear();
    dax_rx_streams_.clear();
    dax_iq_streams_.clear();
    attached_ = false;
    bound_handle_ = 0;
    local_ptt_ours_ = false; local_ptt_holder_.clear();
    tx_client_ = 0;
    bound_station_.clear();
    set_daxiq_ = false;
    tx_on_our_pan_ = true;
    rx_audio_stream_ = 0;
    set_slice_dax_ = false;
    audio_rs_.reset();
    slice2_ = -1; owns_slice2_ = false; slice2_freq_ = 0;
    rx_audio_stream2_ = 0; set_slice2_dax_ = false; audio_rs2_.reset();
    rx_audio_stream3_ = 0; set_slice3_dax_ = false; audio_rs3_.reset();
    if (tx_timer_) { tx_timer_->stop(); delete tx_timer_; tx_timer_ = nullptr; }
    delete tx_clock_; tx_clock_ = nullptr;
    tx_stream_ = 0; tx_dax_prev_ = tx_dax_cur_ = -1; set_tx_dax_ = false;
    tx_allowed_ = false; ptt_ = false; tx_rs_.reset(); tx_fifo_.clear();
    tcp_buf_.clear();
    replies_.clear();
    for (IqStream& st : iq_) st.last_count = -1;
}

void FlexRadioDevice::onTcpDisconnected() {
    if (!open_) return;
    open_ = false;
    rx_streaming_ = false;
    if (ping_) ping_->stop();
    fprintf(stderr, "[Flex] connection to the radio lost\n");
    emit connectionLost(QStringLiteral("The radio closed the connection."));
}

bool FlexRadioDevice::startRx() {
    if (!open_) return false;
    rx_streaming_ = true;
    return true;
}

void FlexRadioDevice::stopRx() { rx_streaming_ = false; }

// ── Commands ────────────────────────────────────────────────────────────

int FlexRadioDevice::commandSync(const QString& cmd, QString* msg, int timeout_ms) {
    if (!tcp_) return -1;
    const int seq = ++seq_;
    sync_seq_ = seq;
    tcp_->write(QStringLiteral("C%1|%2\n").arg(seq).arg(cmd).toLatin1());
    tcp_->flush();
    QElapsedTimer t; t.start();
    while (t.elapsed() < timeout_ms) {
        auto it = replies_.find(seq);
        if (it != replies_.end()) {
            const auto r = it->second;
            replies_.erase(it);
            sync_seq_ = 0;
            if (msg) *msg = r.second;
            if (r.first != 0)
                fprintf(stderr, "[Flex] '%s' -> error 0x%08X %s\n", cmd.toUtf8().constData(),
                        static_cast<uint32_t>(r.first), r.second.toUtf8().constData());
            return r.first;
        }
        if (tcp_->bytesAvailable() > 0 || tcp_->waitForReadyRead(50)) onTcpReadyRead();
    }
    sync_seq_ = 0;
    fprintf(stderr, "[Flex] '%s' -> no reply\n", cmd.toUtf8().constData());
    return -1;
}

void FlexRadioDevice::command(const QString& cmd) {
    if (!tcp_ || tcp_->state() != QAbstractSocket::ConnectedState) return;
    const int seq = ++seq_;
    if (cmd != QLatin1String("ping"))
        fprintf(stderr, "[Flex] C%d|%s\n", seq, cmd.toUtf8().constData());
    tcp_->write(QStringLiteral("C%1|%2\n").arg(seq).arg(cmd).toLatin1());
}

void FlexRadioDevice::onTcpReadyRead() {
    if (!tcp_) return;
    tcp_buf_ += tcp_->readAll();
    int nl;
    while ((nl = tcp_buf_.indexOf('\n')) >= 0) {
        const QString line = QString::fromLatin1(tcp_buf_.left(nl)).trimmed();
        tcp_buf_.remove(0, nl + 1);
        if (!line.isEmpty()) handleLine(line);
    }
}

void FlexRadioDevice::handleLine(const QString& line) {
    switch (line.at(0).toLatin1()) {
    case 'V':   // API protocol version, e.g. V1.4.0.0
        break;
    case 'H':
        handle_ = parseHex(line.mid(1));
        break;
    case 'R': {
        const QStringList p = line.mid(1).split(QLatin1Char('|'));
        const int seq = p.value(0).toInt();
        const int err = static_cast<int>(parseHex(p.value(1)));
        if (seq == center_cmd_seq_) center_cmd_seq_ = 0;   // our centre is the radio's now
        if (seq == sync_seq_) {
            replies_[seq] = {err, p.value(2)};
        } else if (err != 0) {   // runtime (fire-and-forget) failures
            fprintf(stderr, "[Flex] R%d error 0x%08X %s\n", seq,
                    static_cast<uint32_t>(err), p.value(2).toUtf8().constData());
        }
        break;
    }
    case 'S': {
        const int bar = line.indexOf(QLatin1Char('|'));
        if (bar > 0) handleStatus(line.mid(bar + 1));
        break;
    }
    case 'M':
        fprintf(stderr, "[Flex] message: %s\n", line.toUtf8().constData());
        break;
    default:
        break;
    }
}

void FlexRadioDevice::handleStatus(const QString& body) {
    // "display pan 0x40000001 key=value ..."
    // "meter 7.src=TX-#7.num=1#7.nam=FWDPWR#7.unit=dBm#..."
    if (body.startsWith(QLatin1String("meter "))) {
        for (const QString& tok : body.mid(6).split(QLatin1Char('#'), kSkipEmpty)) {
            const int dot = tok.indexOf(QLatin1Char('.')), eq = tok.indexOf(QLatin1Char('='));
            if (dot <= 0 || eq <= dot) continue;
            bool ok = false;
            const int id = tok.left(dot).toInt(&ok);
            if (!ok) continue;
            const QString key = tok.mid(dot + 1, eq - dot - 1), val = tok.mid(eq + 1);
            MeterDef& md = meters_[id];
            if (key == QLatin1String("src"))  md.src  = val;
            if (key == QLatin1String("nam"))  md.nam  = val;
            if (key == QLatin1String("unit")) md.unit = val;
            if (key == QLatin1String("num"))  md.num  = val;
            if (md.src.startsWith(QLatin1String("TX")) && md.nam == QLatin1String("FWDPWR")) m_fwd_ = id;
            if (md.src.startsWith(QLatin1String("TX")) && md.nam == QLatin1String("SWR"))    m_swr_ = id;
            meter_kind_[id] = meterKind(md);
        }
        return;
    }
    // "amplifier 0x44CA24AD ip=... model=PowerGeniusXL ant=ANT1:PORTA,ANT2:NONE state=IDLE"
    // "amplifier 0x75D67997 ... model=TunerGeniusXL operate=1 bypass=0 tuning=0 ant=ANT1 ..."
    // The Tuner Genius reports through the amplifier API (FlexLib notes the same).
    if (body.startsWith(QLatin1String("amplifier "))) {
        const QString rest = body.mid(10);
        const int sp = rest.indexOf(QLatin1Char(' '));
        const QString handle = sp < 0 ? rest : rest.left(sp);
        const auto kv = parseKv(sp < 0 ? QString() : rest.mid(sp + 1));
        if (kv.value("model").contains(QLatin1String("Tuner")) || (!handle.isEmpty() && handle == tuner_.handle)) {
            TunerInfo t = tuner_;
            t.present = true; t.handle = handle;
            if (kv.contains("model"))   t.model   = kv.value("model");
            if (kv.contains("ant"))     t.ant     = kv.value("ant");
            if (kv.contains("operate")) t.operate = kv.value("operate") == QLatin1String("1");
            if (kv.contains("bypass"))  t.bypass  = kv.value("bypass")  == QLatin1String("1");
            if (kv.contains("tuning"))  t.tuning  = kv.value("tuning")  == QLatin1String("1");
            tuner_ = t;
            if (open_) emit tunerChanged(t);
        } else {
            AmpInfo a = amp_;
            const QString prev_handle = amp_.handle, prev_state = amp_.state;
            a.present = true; a.handle = handle;
            if (kv.contains("model")) a.model = kv.value("model");
            if (kv.contains("ant"))   a.ant   = kv.value("ant");
            if (kv.contains("state")) a.state = kv.value("state");
            const QString now = QDateTime::currentDateTimeUtc().toString(QStringLiteral("HH:mm:ss"));
            if (!prev_handle.isEmpty() && handle != prev_handle) {
                // The amplifier re-registered with the radio (its own reboot, a
                // network drop): it comes back in FAULT, then IDLE, and is not in
                // the keying chain until Operate is sent again.
                a.reconnects = amp_.reconnects + 1;
                amp_reassert_pending_ = amp_operate_wanted_;
                fprintf(stderr, "[Flex] %s PG-XL re-registered (%s -> %s, %d so far)%s\n",
                        now.toUtf8().constData(), prev_handle.toUtf8().constData(),
                        handle.toUtf8().constData(), a.reconnects,
                        amp_reassert_pending_ ? ", Operate will be re-asserted" : "");
            }
            if (a.state != prev_state)
                fprintf(stderr, "[Flex] %s PG-XL %s -> %s\n", now.toUtf8().constData(),
                        prev_state.isEmpty() ? "(new)" : prev_state.toUtf8().constData(),
                        a.state.toUtf8().constData());
            amp_ = a;
            if (amp_reassert_pending_ && open_ && a.state == QLatin1String("IDLE")) {
                amp_reassert_pending_ = false;
                command(QStringLiteral("amplifier set %1 operate=1").arg(handle));
                fprintf(stderr, "[Flex] %s PG-XL: Operate re-asserted after its reconnect\n", now.toUtf8().constData());
            }
            if (open_) emit amplifierChanged(a);
        }
        return;
    }
    // "transmit ... dax=1 rfpower=10" / "interlock ... state=TRANSMITTING tx_allowed=1"
    // "transmit band 5 band_name=20 rfpower=10 tunepower=15 ...": the radio's
    // per-band TX settings, one line per band. Not the current settings -
    // read as such, the last band listed set the power shown (100 %).
    if (body.startsWith(QLatin1String("transmit band "))) {
        const QStringList w = body.split(QLatin1Char(' '));
        bool ok = false;
        const int id = w.value(2).toInt(&ok);
        if (!ok) return;
        if (body.contains(QLatin1String(" removed"))) { tx_bands_.erase(id); return; }
        const auto kv = parseKv(body.section(QLatin1Char(' '), 3));
        TxBand& b = tx_bands_[id];
        if (kv.contains("band_name")) b.name = kv.value("band_name");
        if (kv.contains("rfpower"))   b.rfpower = kv.value("rfpower").toInt();
        if (kv.contains("tunepower")) b.tunepower = kv.value("tunepower").toInt();
        return;
    }
    if (body.startsWith(QLatin1String("transmit "))) {
        const auto kv = parseKv(body.mid(9));
        if (kv.contains("dax")) {
            tx_dax_cur_ = kv.value("dax").toInt();
            if (tx_dax_prev_ < 0 && !set_tx_dax_) tx_dax_prev_ = tx_dax_cur_;
        }
        TxInfo t = tx_info_;
        if (kv.contains("rfpower"))         t.rfpower   = kv.value("rfpower").toInt();
        if (kv.contains("tunepower"))       t.tunepower = kv.value("tunepower").toInt();
        if (kv.contains("max_power_level")) t.max_power = kv.value("max_power_level").toInt();
        if (kv.contains("tune"))            t.tune      = kv.value("tune") == QLatin1String("1");
        if (kv.contains("inhibit"))         t.inhibit   = kv.value("inhibit") == QLatin1String("1");
        if (kv.contains("tx_rf_power_changes_allowed"))
            t.power_changes_allowed = kv.value("tx_rf_power_changes_allowed") == QLatin1String("1");
        if (t.rfpower != tx_info_.rfpower || t.tunepower != tx_info_.tunepower || t.max_power != tx_info_.max_power
            || t.tune != tx_info_.tune || t.inhibit != tx_info_.inhibit
            || t.power_changes_allowed != tx_info_.power_changes_allowed) {
            tx_info_ = t;
            if (open_) emit txInfoChanged(t);
        }
        return;
    }
    if (body.startsWith(QLatin1String("interlock "))) {
        const auto kv = parseKv(body.mid(10));
        if (kv.contains("tx_allowed")) tx_allowed_ = kv.value("tx_allowed") == QLatin1String("1");
        if (kv.contains("state")) {
            const QString st = kv.value("state");
            if (st != interlock_state_) {
                const bool was_tx = interlock_state_ == QLatin1String("TRANSMITTING");
                interlock_state_ = st;
                const bool is_tx = st == QLatin1String("TRANSMITTING");
                if (open_) fprintf(stderr, "[Flex] interlock %s%s\n", st.toUtf8().constData(),
                                   kv.contains("reason") && !kv.value("reason").isEmpty()
                                       ? (QStringLiteral(" (") + kv.value("reason") + ")").toUtf8().constData() : "");
                if (was_tx != is_tx) emit txStateChanged(is_tx);
            }
        }
        if (kv.contains("tx_client_handle")) tx_client_ = parseHex(kv.value("tx_client_handle"));
        InterlockInfo il = interlock_info_;
        il.state = interlock_state_;
        il.tx_allowed = tx_allowed_;
        il.tx_client = tx_client_;
        if (kv.contains("reason")) il.reason = kv.value("reason");
        if (il.state != interlock_info_.state || il.reason != interlock_info_.reason
            || il.tx_allowed != interlock_info_.tx_allowed
            || il.tx_client != interlock_info_.tx_client) {
            interlock_info_ = il;
            if (open_) emit interlockChanged(il);
        }
        return;
    }
    // "client 0x389CD01C connected local_ptt=1 client_id=... station=..."
    if (body.startsWith(QLatin1String("client 0x"))) {
        const QStringList w = body.split(QLatin1Char(' '), kSkipEmpty);
        const uint32_t h = parseHex(w.value(1));
        const auto kv = parseKv(body);
        if (w.value(2) == QLatin1String("disconnected")) {
            gui_clients_.erase(h);
            // Their slices went with them: if we are still owed one, ask again.
            // Deferred so the command does not run inside status parsing.
            if (slice_pending_ || iq2_slice_pending_)
                QTimer::singleShot(500, this, [this]() {
                    tryCreatePrimarySlice(); tryCreateSecondSlice(); });
            if (open_ && attached_ && h == bound_handle_) {
                // Their station is gone: its panadapter, slices and our DAX
                // streams on it with it. Stay connected to the radio and
                // re-attach when the station is back (SmartSDR restarted) -
                // this used to need a bridge restart (N6NU 2026-10-09).
                rebind_pending_ = true;
                for (IqStream& st : iq_) st.id = 0;
                rx_audio_stream_ = 0; rx_audio_stream2_ = 0; rx_audio_stream3_ = 0; tx_stream_ = 0;
                slice_ = -1; pan_id_ = 0; set_daxiq_ = false;
                fprintf(stderr, "[Flex] SmartSDR station \"%s\" disconnected - waiting for it to come back\n",
                        bound_station_.toUtf8().constData());
                emit connectionLost(QStringLiteral("SmartSDR disconnected from the radio; "
                                                   "the bridge re-attaches when it is back."));
            }
        } else if (kv.contains("client_id")) {   // GUI clients carry a client_id
            GuiClient& gc = gui_clients_[h];
            gc.client_id = kv.value("client_id");
            if (kv.contains("local_ptt")) gc.local_ptt = kv.value("local_ptt") == QLatin1String("1");
            if (kv.contains("station")) gc.station = QString(kv.value("station")).replace(QChar(0x7F), ' ');
            if (kv.contains("program")) gc.program = kv.value("program");
            if (open_ && attached_ && rebind_pending_ && !gc.client_id.isEmpty()
                && (cfg_.attach_station.isEmpty()
                    || gc.station.compare(cfg_.attach_station, Qt::CaseInsensitive) == 0
                    || gc.station.compare(bound_station_, Qt::CaseInsensitive) == 0)) {
                rebind_pending_ = false;
                // Give SmartSDR a moment to restore its panadapters and slices.
                QTimer::singleShot(2500, this, [this, h]() { reattach(h); });
            }
        }
        updateLocalPtt();
        return;
    }
    // "slice 2 in_use=1 ... client_handle=0x.." / "slice 2 pan=0x40000001 tx=1"
    if (body.startsWith(QLatin1String("slice "))) {
        const QString rest = body.mid(6);
        const int sp = rest.indexOf(QLatin1Char(' '));
        if (sp < 0) return;
        bool ok = false;
        const int idx = rest.left(sp).toInt(&ok);
        if (!ok) return;
        const auto kv = parseKv(rest.mid(sp + 1));
        if (kv.value("in_use") == QLatin1String("0")) {
            slices_.erase(idx);
            if (slice_pending_ || iq2_slice_pending_)
                QTimer::singleShot(500, this, [this]() {
                    tryCreatePrimarySlice(); tryCreateSecondSlice(); });
            if (open_ && attached_) updateTxOwnership();
            noteFollowedSlice();
            return;
        }
        SliceInfo& si = slices_[idx];
        if (kv.contains("client_handle")) si.client = parseHex(kv.value("client_handle"));
        if (kv.contains("pan")) si.pan = parseHex(kv.value("pan"));
        if (kv.contains("tx"))  si.tx  = kv.value("tx") == QLatin1String("1");
        if (kv.contains("dax")) si.dax = kv.value("dax").toInt();
        if (kv.contains("sample_rate")) si.sample_rate = kv.value("sample_rate").toInt();
        if (kv.contains("filter_lo")) si.filter_lo = kv.value("filter_lo").toInt();
        if (kv.contains("filter_hi")) si.filter_hi = kv.value("filter_hi").toInt();
        if (kv.contains("index_letter")) si.letter = kv.value("index_letter");
        if (kv.contains("mode")) {
            const QString m = kv.value("mode");
            if (m != si.mode) {
                si.mode = m;
                if (open_ && idx == slice_) emit sliceModeChanged(m);
            }
        }
        if (kv.contains("txant")) si.txant = kv.value("txant");
        if (kv.contains("rxant")) si.rxant = kv.value("rxant");
        if (kv.contains("tx_ant_list"))
            si.txants = kv.value("tx_ant_list").split(QLatin1Char(','), kSkipEmpty);
        if (kv.contains("txant") || kv.contains("tx_ant_list") || kv.contains("tx")) updateTxAntenna();
        // SmartSDR moved its TX designation (band change, other panadapter):
        // re-check whether this instance still owns TX.
        if (open_ && attached_ && (kv.contains("tx") || kv.contains("pan") ||
                                   kv.contains("client_handle")))
            updateTxOwnership();
        if (kv.contains("RF_frequency")) {
            si.freq = static_cast<uint64_t>(std::llround(kv.value("RF_frequency").toDouble() * 1e6));
            if (open_ && idx == slice_ && si.freq && si.freq != slice_freq_) {
                slice_freq_ = si.freq;   // tuned on the radio side: tell WS
                emit sliceFrequencyChanged(si.freq);
            }
            if (open_ && idx == slice2_ && si.freq && si.freq != slice2_freq_) {
                slice2_freq_ = si.freq;
                emit roamerFrequencyChanged(si.freq);
            }
        }
        noteFollowedSlice();
        return;
    }
    if (body.startsWith(QLatin1String("display pan "))) {
        const QString rest = body.mid(12);
        const int sp = rest.indexOf(QLatin1Char(' '));
        if (sp < 0) return;
        const uint32_t id = parseHex(rest.left(sp));
        const QString tail = rest.mid(sp + 1);
        if (tail.startsWith(QLatin1String("removed"))) {
            pans_.erase(id);
            if (open_ && attached_ && id == pan_id_)
                emit connectionLost(QStringLiteral("SmartSDR closed the panadapter the bridge was streaming."));
            return;
        }
        const auto kv = parseKv(tail);
        PanInfo& pi = pans_[id];
        if (kv.contains("client_handle")) pi.client = parseHex(kv.value("client_handle"));
        if (kv.contains("daxiq_channel")) pi.daxiq  = kv.value("daxiq_channel").toInt();
        if (kv.contains("rxant"))  pi.rxant  = kv.value("rxant");
        if (kv.contains("xvtr"))   pi.xvtr   = kv.value("xvtr");
        if (kv.contains("rfgain")) pi.rfgain = kv.value("rfgain").toInt();
        if (kv.contains("ant_list")) pi.ants = kv.value("ant_list").split(QLatin1Char(','), kSkipEmpty);
        if (kv.contains("center"))
            pi.center = static_cast<uint64_t>(std::llround(kv.value("center").toDouble() * 1e6));
        if (!pan_id_ || id != pan_id_) return;
        if (kv.contains("ant_list"))
            ant_list_ = kv.value("ant_list").split(QLatin1Char(','), kSkipEmpty);
        if (kv.contains("rxant"))  rx_ant_  = kv.value("rxant");
        if (kv.contains("rfgain")) rf_gain_ = kv.value("rfgain").toInt();
        if (kv.contains("center")) {
            const uint64_t hz = static_cast<uint64_t>(std::llround(kv.value("center").toDouble() * 1e6));
            if (hz != 0 && hz != cfg_.freq_hz && center_cmd_seq_) {
                // Our own `center=` is still on its way, and the radio answers
                // commands in order: this status is from a move before ours
                // (WS's slice tune dragging the panadapter, 2026-11-26), and
                // ours, never echoed to us, lands after it. Taking it would
                // label the IQ 22 kHz off for good.
                fprintf(stderr, "[Flex] panadapter centre %.6f MHz ignored: our move to %.6f MHz comes after it\n",
                        hz / 1e6, cfg_.freq_hz / 1e6);
                pi.center = cfg_.freq_hz;
            } else if (hz != 0 && hz != cfg_.freq_hz) {
                // Only an external move: our own `center=` set updates cfg_ first.
                cfg_.freq_hz = hz;
                fprintf(stderr, "[Flex] panadapter centre moved by the radio -> %.6f MHz\n", hz / 1e6);
                emit panCenterChanged(hz);
            }
        }
        return;
    }
    if (body.startsWith(QLatin1String("stream "))) {
        const QString rest = body.mid(7);
        const int sp = rest.indexOf(QLatin1Char(' '));
        if (sp < 0) return;
        const uint32_t id = parseHex(rest.left(sp));
        // The radio removes our DAX RX stream when another DAX client takes
        // that channel - SmartSDR's DAX app started with SmartSDR (2026-10-04,
        // WS went silent). Don't fight it for the channel: drop to the
        // bridge's own demodulator for that slice (main checks
        // hasRadioAudio() / hasRoamerAudio() on every IQ block).
        if (rest.mid(sp + 1).startsWith(QLatin1String("removed"))) {
            dax_rx_streams_.erase(id);
            dax_iq_streams_.erase(id);
            if (id && id == rx_audio_stream_) {
                rx_audio_stream_ = 0;
                fprintf(stderr, "[Flex] DAX RX stream of slice %d removed by the radio (another DAX client, "
                        "e.g. SmartSDR's DAX app, took the channel) - bridge demodulator takes over\n", slice_);
            } else if (id && id == rx_audio_stream3_) {
                rx_audio_stream3_ = 0;
            } else if (id && id == rx_audio_stream2_) {
                rx_audio_stream2_ = 0;
                fprintf(stderr, "[Flex] DAX RX stream of the roamer slice removed by the radio - "
                        "bridge demodulator takes over\n");
            } else if (id && id == iq_[0].id) {
                fprintf(stderr, "[Flex] DAX IQ stream removed by the radio (another DAX IQ client, "
                                "or the SmartSDR station went away)\n");
                iq_[0].id = 0;
            }
            return;
        }
        {
            const auto skv = parseKv(rest.mid(sp + 1));
            if (skv.value("type") == QLatin1String("dax_rx")) {
                const uint32_t client = parseHex(skv.value("client_handle"));
                const uint32_t gui = parseHex(skv.value("client_gui_handle"));
                dax_rx_streams_[id] = {skv.value("dax_channel").toInt(), client, gui ? gui : client};
            }
            if (skv.value("type") == QLatin1String("dax_iq")) {
                auto it = dax_iq_streams_.find(id);
                if (it == dax_iq_streams_.end())
                    it = dax_iq_streams_.emplace(id, DaxIq{0, 0, ++iq_seq_}).first;
                if (skv.contains("daxiq_channel")) it->second.ch = skv.value("daxiq_channel").toInt();
                if (skv.contains("pan")) it->second.pan = parseHex(skv.value("pan"));
            }
        }
        if (!iq_[0].id || id != iq_[0].id) return;
        const auto kv = parseKv(rest.mid(sp + 1));
        if (kv.contains("daxiq_rate")) {
            iq_[0].rate = kv.value("daxiq_rate").toInt();
            fprintf(stderr, "[Flex] DAX IQ stream rate %d Hz\n", iq_[0].rate);
        }
    }
}

// ── Live controls ───────────────────────────────────────────────────────

// The TX-designated slice, or the slice with the configured letter. Letters
// count per client: attached, the bound station's; standalone, anyone's but
// ours (we hold none when following).
bool FlexRadioDevice::isFollowed(const SliceInfo& si) const {
    // A program that keeps its slices off TX (designate_tx off: EME65) with
    // panadapters of its own: its own slice on the first capture.
    if (cfg_.follow_slice.isEmpty() && !cfg_.designate_tx && !attached_)
        return si.client == handle_ && pan_id_ && si.pan == pan_id_;
    // WS's rig: the slice on its own panadapter, or its station's TX slice -
    // another client's (or a removed one's) TX flag is not ours to follow.
    if (cfg_.follow_slice.isEmpty() && !cfg_.iq)
        return attached_ ? si.tx && si.client == bound_handle_
                         : si.client == handle_ && pan_id_ && si.pan == pan_id_;
    if (cfg_.follow_slice.isEmpty()) return si.tx;
    if (attached_ ? si.client != bound_handle_ : si.client == handle_) return false;
    return si.letter.compare(cfg_.follow_slice, Qt::CaseInsensitive) == 0;
}

std::vector<FlexRadioDevice::GuiSlice> FlexRadioDevice::guiClientSlices() const {
    std::vector<GuiSlice> out;
    for (const auto& [idx, si] : slices_) {
        if (!si.client || si.client == handle_) continue;
        const auto gc = gui_clients_.find(si.client);
        if (gc == gui_clients_.end()) continue;           // not a GUI client's
        GuiSlice g;
        g.station = gc->second.station; g.letter = si.letter; g.mode = si.mode; g.rxant = si.rxant; g.pan = si.pan;
        g.freq = si.freq; g.tx = si.tx;
        out.push_back(g);
    }
    std::sort(out.begin(), out.end(), [](const GuiSlice& a, const GuiSlice& b) {
        return a.station != b.station ? a.station < b.station : a.letter < b.letter; });
    return out;
}

FlexRadioDevice::FollowedSlice FlexRadioDevice::followedSlice() const {
    FollowedSlice f;
    for (const auto& [idx, si] : slices_) {
        if (si.tx && (!attached_ || si.client == bound_handle_)) f.tx_letter = si.letter;
        if (f.valid || !si.freq || !isFollowed(si)) continue;
        f.valid = true;
        f.letter = si.letter; f.mode = si.mode; f.rxant = si.rxant; f.txant = si.txant;
        f.txants = si.txants; f.freq = si.freq; f.tx = si.tx;
        f.filter_lo = si.filter_lo; f.filter_hi = si.filter_hi;
    }
    if (f.tx) f.tx_letter.clear();                  // only named when it is another slice
    return f;
}

void FlexRadioDevice::noteFollowedSlice() {
    uint64_t hz = 0;
    QString ant;
    for (const auto& [idx, si] : slices_)
        if (si.freq && isFollowed(si)) { hz = si.freq; ant = si.rxant; break; }
    if (hz == followed_hz_ && ant == followed_ant_) return;
    followed_hz_ = hz;
    followed_ant_ = ant;
    emit followedSliceChanged(hz, ant);
}

bool FlexRadioDevice::setFrequency(uint64_t operating_hz) {
    if (operating_hz == 0) return false;
    if (attached_) {
        // SmartSDR owns the panadapter: the LO stays where it is. Tell the
        // caller the real centre so its park / slice offsets follow it.
        // With "Follow WS band" on, a new park moves their panadapter instead -
        // WS-MAP then follows WS's band as in standalone mode. The caller
        // (flex_park) only asks for a new park when the dial left the stream,
        // so re-parks inside the band never move it.
        if (!(follow_ws_band_ && open_ && pan_id_ && operating_hz != cfg_.freq_hz)) {
            if (operating_hz != cfg_.freq_hz)
                QTimer::singleShot(0, this, [this]() { emit panCenterChanged(cfg_.freq_hz); });
            return false;
        }
        fprintf(stderr, "[Flex] follow WS band: SmartSDR's panadapter %s -> %.6f MHz\n",
                hexId(pan_id_).toUtf8().constData(), operating_hz / 1e6);
    }
    cfg_.freq_hz = operating_hz;
    if (open_ && pan_id_) {
        command(QStringLiteral("display pan set %1 center=%2")
                    .arg(hexId(pan_id_)).arg(operating_hz / 1e6, 0, 'f', 6));
        center_cmd_seq_ = seq_;   // until its reply: older centre statuses are stale
    }
    return true;
}

int FlexRadioDevice::ourSliceOnPan(uint32_t pan) const {
    if (!pan) return -1;
    for (const auto& [idx, si] : slices_)
        if (si.client == handle_ && si.pan == pan) return idx;
    return -1;
}

void FlexRadioDevice::retuneSlice(int idx, uint64_t hz, const QString& ant) {
    if (idx < 0 || !hz) return;
    // autopan=0 for the same reason as setSliceFrequency(): our panadapter is
    // the LO and the IQ center, so the slice moves to it, never it to the
    // slice.
    commandSync(QStringLiteral("slice tune %1 %2 autopan=0")
                    .arg(idx).arg(hz / 1e6, 0, 'f', 6));
    commandSync(QStringLiteral("slice set %1 mode=DIGU").arg(idx));
    noteOwnSliceChange(idx, hz, QStringLiteral("DIGU"));
    if (!ant.isEmpty()) {
        // Deliberately NOT setSliceAntenna(): that one is gated on open_,
        // which is still false while openStandalone() runs -- and the adopted
        // slice would then keep whatever antenna band persistence gave it,
        // which is the stranded-AG case all over again. The create path used
        // to cover this with ant=/txant= on the command itself.
        // BOTH antennas, for the reason setSliceAntenna() documents.
        commandSync(QStringLiteral("slice set %1 rxant=%2").arg(idx).arg(ant));
        commandSync(QStringLiteral("slice set %1 txant=%2").arg(idx).arg(ant));
    }
}

void FlexRadioDevice::adoptPrimarySlice(int idx) {
    if (idx < 0) return;
    slice_         = idx;
    owns_slice_    = true;      // ours now, so it goes on the way out
    slice_freq_    = cfg_.freq_hz;
    slice_pending_ = false;
    retuneSlice(idx, cfg_.freq_hz, cfg_.rx_ant);
    // A restored slice can come back as the TX slice: say which it is.
    commandSync(QStringLiteral("slice set %1 tx=%2").arg(idx).arg(cfg_.designate_tx ? 1 : 0));
    fprintf(stderr, "[Flex] adopted the restored slice %d on our panadapter at "
                    "%.6f MHz instead of creating a second one\n",
            idx, cfg_.freq_hz / 1e6);
}

void FlexRadioDevice::setSliceAntenna(int idx, const QString& ant) {
    if (!open_ || idx < 0 || ant.isEmpty()) return;
    // BOTH antennas, deliberately. The Antenna Genius maps its ports by the
    // slice's TX antenna, not its RX antenna. A second-capture slice on ANT2
    // left at the radio's default txant=ANT1 makes two slices claim ANT1: the
    // AG then collides both of its ports onto that one antenna and inhibits
    // the loser, so the 20 m port ends up on the 40 m vertical and that
    // capture goes deaf. Measured on the air 2026-10-11 - changing only this
    // field moved the AG from deadlocked to correct in one poll. It also stops
    // the slice keying the wrong band's antenna if it ever takes the
    // transmitter.
    command(QStringLiteral("slice set %1 rxant=%2").arg(idx).arg(ant));
    command(QStringLiteral("slice set %1 txant=%2").arg(idx).arg(ant));
}

bool FlexRadioDevice::setRxAntenna(const QString& ant) {
    cfg_.rx_ant = ant;
    // WS's FlexRadio rig (attached, no IQ) drives one SmartSDR slice: its
    // antennas are WS's to set as much as SmartSDR's - RX and TX alike (the AG
    // follows the TX antenna). The radio moves the panadapter with the slice.
    if (attached_ && !cfg_.iq) {
        if (!open_ || slice_ < 0 || ant.isEmpty()) return false;
        setSliceAntenna(slice_, ant);
        const auto it = slices_.find(slice_);           // no echo of our own change
        if (it != slices_.end()) { it->second.rxant = ant; it->second.txant = ant; }
        rx_ant_ = ant;
        return true;
    }
    if (attached_) return false;   // SmartSDR's panadapter (QMAP / WS-MAP IQ): its antenna is SmartSDR's
    if (!open_ || !pan_id_ || ant.isEmpty()) return false;
    command(QStringLiteral("display pan set %1 rxant=%2").arg(hexId(pan_id_), ant));
    if (slice_ >= 0) setSliceAntenna(slice_, ant);
    return true;
}

void FlexRadioDevice::setSliceFrequency(uint64_t hz) {
    if (!open_ || slice_ < 0 || hz == 0 || hz == slice_freq_) return;
    slice_freq_ = hz;
    // autopan=0: the panadapter (= the IQ centre / QMAP LO) must not follow.
    // Standalone: our panadapter is the LO and stays put.
    // Attached: the panadapter is SmartSDR's, but a tune WE issue must still
    // not drag it. With Doppler tracking (CFOM) retuning the slice every few
    // seconds, an autopan tune would walk SmartSDR's centre - and with it
    // QMAP's window - across the band for the whole pass. Only our own tunes
    // are pinned; what the operator does in SmartSDR is untouched.
    // Opt out with flex/hold_pan=false if the panadapter should follow.
    command(cfg_.hold_pan
        ? QStringLiteral("slice tune %1 %2 autopan=0").arg(slice_).arg(hz / 1e6, 0, 'f', 6)
        : QStringLiteral("slice tune %1 %2").arg(slice_).arg(hz / 1e6, 0, 'f', 6));
    noteOwnSliceChange(slice_, hz, QString());
}

// The radio does not echo a client's own slice changes back to it (seen on a
// FLEX-6400, fw 4.4.3: `slice tune` moved the slice and the panadapter, but
// no RF_frequency status came back to us). Keep our slice table right
// ourselves, or followedSlice() goes on reporting where the slice was.
void FlexRadioDevice::noteOwnSliceChange(int idx, uint64_t hz, const QString& mode) {
    const auto it = slices_.find(idx);
    if (it == slices_.end()) return;
    if (hz) it->second.freq = hz;
    if (!mode.isEmpty()) it->second.mode = mode;
}

void FlexRadioDevice::setSliceMode(const QString& flex_mode) {
    if (!open_ || slice_ < 0 || flex_mode.isEmpty()) return;
    // The radio keeps a filter per mode and reports the new mode's: until
    // then the old one is not this slice's any more.
    const auto it = slices_.find(slice_);
    if (it != slices_.end() && it->second.mode != flex_mode) it->second.filter_lo = it->second.filter_hi = 0;
    command(QStringLiteral("slice set %1 mode=%2").arg(slice_).arg(flex_mode));
    noteOwnSliceChange(slice_, 0, flex_mode);
}

void FlexRadioDevice::setSliceFilter(int lo, int hi) {
    if (!open_ || slice_ < 0 || lo >= hi) return;
    command(QStringLiteral("filt %1 %2 %3").arg(slice_).arg(lo).arg(hi));
    const auto it = slices_.find(slice_);          // our own change is not echoed to us
    if (it != slices_.end()) { it->second.filter_lo = lo; it->second.filter_hi = hi; }
}

void FlexRadioDevice::pumpFor(int ms) {
    QElapsedTimer t; t.start();
    while (tcp_ && t.elapsed() < ms) {
        if (tcp_->bytesAvailable() > 0 || tcp_->waitForReadyRead(50)) onTcpReadyRead();
    }
}

bool FlexRadioDevice::setRfGainDb(int db) {
    cfg_.rf_gain_db = db;
    cfg_.rf_gain_set = true;
    if (attached_ || !open_ || !pan_id_) return false;
    command(QStringLiteral("display pan set %1 rfgain=%2").arg(hexId(pan_id_)).arg(db));
    return true;
}

bool FlexRadioDevice::setSampleRate(int hz) {
    // Changing the rate re-sizes the whole DSP chain downstream: takes effect
    // on the next launch (the GainPanel says so), like the sound-card bridge.
    cfg_.sample_rate = validRate(hz);
    return true;
}

// ── VITA data ───────────────────────────────────────────────────────────

void FlexRadioDevice::onUdpReadyRead() {
    while (udp_ && udp_->hasPendingDatagrams()) {
        const qint64 n = udp_->pendingDatagramSize();
        QByteArray b(static_cast<int>(std::max<qint64>(n, 0)), Qt::Uninitialized);
        const qint64 got = udp_->readDatagram(b.data(), b.size());
        if (got > 0) handleIqPacket(b.constData(), static_cast<int>(got));
    }
}

void FlexRadioDevice::handleIqPacket(const char* d, int len) {
    VitaHdr h;
    if (!parseVita(d, len, h)) return;
    if (h.pcc == 0x8002) {   // meters
        handleMeterPacket(d + h.payload_off, h.payload_len);
        return;
    }
    if (rx_audio_stream_ && h.stream_id == rx_audio_stream_) {
        audio_last_ms_ = audio_clock_->elapsed();
        handleAudioPacket(d, len, h.payload_off, h.payload_len, h.pcc);
        return;
    }
    if (rx_audio_stream2_ && h.stream_id == rx_audio_stream2_) {
        audio2_last_ms_ = audio_clock_->elapsed();
        handleAudioPacket(d, len, h.payload_off, h.payload_len, h.pcc, &audio_rs2_, &audio_cb2_,
                          &audio2_nz_ms_);
        return;
    }
    if (rx_audio_stream3_ && h.stream_id == rx_audio_stream3_) {
        audio3_last_ms_ = audio_clock_->elapsed();
        handleAudioPacket(d, len, h.payload_off, h.payload_len, h.pcc, &audio_rs3_, &audio_cb3_,
                          &audio3_nz_ms_);
        return;
    }
    if (h.type != 1 || h.oui != kOurOui || h.pcc < kPccIq24k || h.pcc > kPccIq192k) return;
    // Which capture is this? On a 2-SCU radio two DAX IQ streams arrive on the
    // same socket and are told apart only by stream id, exactly as the two DAX
    // audio streams above already are.
    IqStream* cap = nullptr;
    for (IqStream& st : iq_)
        if (st.id && h.stream_id == st.id) { cap = &st; break; }
    if (!cap) return;
    IqStream& st = *cap;

    // The stream starts at 48 kHz and switches a moment after `daxiq_rate`;
    // packets at any other rate than the one the DSP chain was built for are
    // dropped so QMAP never sees mis-rated samples.
    if (rateForPcc(h.pcc) != cfg_.sample_rate) return;

    const int n_floats = h.payload_len / 4;
    const size_t n_pairs = static_cast<size_t>(n_floats / 2);
    if (n_pairs == 0) return;
    st.pairs_per_packet = static_cast<int>(n_pairs);

    // Lost packets (4-bit VITA counter): fill with silence so the sample
    // clock QMAP sees stays continuous. Counted per capture, so one stream
    // falling behind does not look like a fault on the other.
    if (st.last_count >= 0) {
        const int gap = (h.count - st.last_count - 1) & 0xF;
        if (gap > 0) {
            st.lost.fetch_add(static_cast<uint64_t>(gap), std::memory_order_relaxed);
            st.zeros.assign(n_pairs * 2 * static_cast<size_t>(gap), 0);
            st.ts_sample = -1;   // filler: no time of its own
            deliver(st, st.zeros.data(), n_pairs * static_cast<size_t>(gap));
        }
    }
    // The radio stamps every DAX IQ packet with UTC seconds plus a fraction:
    // picoseconds on a FLEX-8600 (fw 4.4.0), the sample count within the
    // second on a FLEX-6400 (fw 4.3.15). Both captures come off one clock,
    // so this puts them on one sample scale (iqDeliveryTime()) -- to within
    // a few samples on the 8600, a few hundred on the 6400.
    const int rate = rateForPcc(h.pcc);
    if (h.tsi && h.tsf == 2)
        st.ts_sample = static_cast<int64_t>(h.ts_int) * rate
                     + static_cast<int64_t>(std::llround(static_cast<double>(h.ts_frac) * 1e-12 * rate));
    else if (h.tsi && h.tsf == 1)
        st.ts_sample = static_cast<int64_t>(h.ts_int) * rate + static_cast<int64_t>(h.ts_frac);
    else if (h.tsf == 1)
        st.ts_sample = static_cast<int64_t>(h.ts_frac);
    else
        st.ts_sample = -1;
    st.last_count = h.count;

    // float32 little-endian I,Q in int16 units -> int16.
    st.conv.resize(static_cast<size_t>(n_floats));
    const char* p = d + h.payload_off;
    const float g = cfg_.iq_gain;
    for (int i = 0; i < n_floats; ++i) {
        float f;
        const quint32 raw = qFromLittleEndian<quint32>(p + 4 * i);
        std::memcpy(&f, &raw, 4);
        const float v = std::nearbyint(f * g);
        st.conv[static_cast<size_t>(i)] =
            static_cast<int16_t>(std::clamp(v, -32768.0f, 32767.0f));
    }
    deliver(st, st.conv.data(), n_pairs);
}

void FlexRadioDevice::handleAudioPacket(const char* d, int /*len*/, int off, int plen, quint16 pcc,
                                        std::unique_ptr<Resampler>* rs, const AudioCallback* cb, qint64* nz_ms) {
    if (!rs) rs = &audio_rs_;
    if (!cb) cb = &audio_cb_;
    if (!nz_ms) nz_ms = &audio_nz_ms_;
    if (!*cb || !*rs || !rx_streaming_.load(std::memory_order_relaxed)) return;
    const char* p = d + off;
    size_t n = 0;
    // DAX RX comes at the slice's rate: 24 kHz up to firmware 4.3, and from 4.4
    // also 48 or 96 kHz ("exempt from decimation", FlexLib 4.4.0), each rate its
    // own class: float 0x03E3/E4/E5, reduced-BW int16 0x0123/24/25.
    const bool isFloat = pcc == 0x03E3 || pcc == 0x03E4 || pcc == 0x03E5;
    const bool isInt16 = pcc == 0x0123 || pcc == 0x0124 || pcc == 0x0125;
    if (!isFloat && !isInt16) return;
    const int rate = (pcc & 0x000F) == 0x5 ? 96000 : (pcc & 0x000F) == 0x4 ? 48000 : 24000;
    if ((*rs)->inputRate() != rate) {   // the slice rate changed: resample from the new one
        fprintf(stderr, "[Flex] DAX RX audio %d -> %d Hz (class 0x%04X)\n", (*rs)->inputRate(), rate, pcc);
        rs->reset(new Resampler(rate, 48000));
    }
    if (isFloat) {                  // float32 big-endian stereo
        n = static_cast<size_t>(plen / 8);
        audio_in_.resize(n);
        for (size_t i = 0; i < n; ++i) {
            float l, r;
            const quint32 lr = qFromBigEndian<quint32>(p + 8 * i);
            const quint32 rr = qFromBigEndian<quint32>(p + 8 * i + 4);
            std::memcpy(&l, &lr, 4);
            std::memcpy(&r, &rr, 4);
            audio_in_[i] = 0.5f * (l + r);   // L/R differ slightly (slice pan)
        }
    } else {                        // reduced-BW: int16 big-endian mono
        n = static_cast<size_t>(plen / 2);
        audio_in_.resize(n);
        for (size_t i = 0; i < n; ++i)
            audio_in_[i] = static_cast<float>(qFromBigEndian<qint16>(p + 2 * i)) / 32768.0f;
    }
    // Note when the slice last carried actual audio (see audioLive).
    bool nonzero = false;
    for (size_t i = 0; i < n; ++i)
        if (audio_in_[i] != 0.0f) { nonzero = true; *nz_ms = audio_clock_->elapsed(); break; }
    // Do NOT forward digital silence. Once audioLive() reports this stream
    // dead the caller demodulates the IQ itself, and pushing these zeroed
    // packets as well interleaved silence with that audio -- WS saw a solid
    // noise floor with no signals in it and decoded nothing.
    if (!nonzero && (*nz_ms < 0 || audio_clock_->elapsed() - *nz_ms >= 2000))
        return;   // same window audioLive() uses to declare the stream silent
    audio_out_.resize(n * 2 + 256);
    const size_t m = (*rs)->process(audio_in_.data(), n, audio_out_.data(), audio_out_.size());
    if (m) (*cb)(audio_out_.data(), m);
}

void FlexRadioDevice::deliver(IqStream& st, const int16_t* iq, size_t n_pairs) {
    if (rx_streaming_.load(std::memory_order_relaxed) && st.cb) st.cb(iq, n_pairs);
}

// ── TX ──────────────────────────────────────────────────────────────────

void FlexRadioDevice::openTx() {
    if (!cfg_.tx_enabled || slice_ < 0) return;
    // Nothing on the radio's TX side is touched until WS keys through the
    // bridge: an operator who runs WSJT-X on SmartSDR's own DAX app (N1AV)
    // must not lose DAX TX ownership or the mic just because the bridge
    // runs. claimTx() does the DAX TX stream at the first key-up.
    commandSync(QStringLiteral("sub tx all"));
    pumpFor(300);   // transmit / interlock status -> tx_dax_prev_, tx_allowed_
    // transmit dax=1 (TX audio from DAX instead of the mic) is set at the
    // first key-up, not here: attached to SmartSDR it is the operator's DAX
    // button, and switching it at startup would silence the mic for SSB
    // until the bridge exits.
    if (!attached_ && cfg_.tx_power >= 0)
        commandSync(QStringLiteral("transmit set rfpower=%1").arg(std::clamp(cfg_.tx_power, 0, 100)));
    if (!tx_on_our_pan_) {
        // The subscriptions above still run (tx_allowed / transmit status), so
        // TX comes up by itself if the operator moves the TX slice onto this
        // panadapter later.
        fprintf(stderr, "[Flex] TX held: the TX slice is on another panadapter, this instance "
                        "is receive-only until it moves here\n");
        return;
    }
    fprintf(stderr, "[Flex] TX ready (DAX TX stream at first key-up): slice %d%s, tx_allowed=%d%s\n",
            slice_,
            tx_dax_cur_ == 1 ? ", transmit dax already 1" : ", transmit dax=1 at first key-up", tx_allowed_ ? 1 : 0,
            attached_ ? " (power: SmartSDR's)" : QStringLiteral(", rfpower %1").arg(cfg_.tx_power).toUtf8().constData());
}

bool FlexRadioDevice::claimTx() {
    if (!tx_stream_) {
        QString msg;
        if (commandSync(QStringLiteral("stream create type=dax_tx"), &msg, 1500) != 0) return false;
        tx_stream_ = parseHex(msg);   // without 0x, like the other streams
        fprintf(stderr, "[Flex] DAX TX stream %s\n", hexId(tx_stream_).toUtf8().constData());
    }
    // DAX TX ownership (multiFLEX / SmartSDR's DAX app may hold it).
    command(QStringLiteral("stream set %1 tx=1").arg(hexId(tx_stream_)));
    return true;
}

bool FlexRadioDevice::setPtt(int capture_idx, bool on) {
    // SO2R arbitration. The radio will not transmit twice at once, but it has
    // no idea which client *should* have the transmitter -- it simply obeys the
    // last `slice tx=1`. So refuse the second claimant rather than let it take
    // the transmitter mid-transmission, and make the winner own the TX slice
    // BEFORE keying, never during.
    if (on) {
        if (tx_owner_ >= 0 && tx_owner_ != capture_idx) {
            fprintf(stderr, "[Flex] PTT refused: capture %d holds the transmitter\n",
                    tx_owner_);
            return false;
        }
        // A MultiFlex peer (SmartSDR, a second bridge) keying is invisible to
        // the capture arbitration above: both our captures share one client
        // handle, and the radio reports the owner per CLIENT. Without this,
        // WS keys into a transmitter it does not have and logs a QSO that
        // never went out.
        const QString holder = txHolderStation();
        if (!holder.isEmpty()) {
            fprintf(stderr, "[Flex] PTT refused: %s holds the transmitter\n",
                    holder.toUtf8().constData());
            return false;
        }
        // The radio's own per-client TX inhibit. Same reasoning: say no rather
        // than let WS transmit into nothing.
        if (interlock_info_.reason == QLatin1String("CLIENT_TX_INHIBIT")) {
            fprintf(stderr, "[Flex] PTT refused: the radio inhibits TX for this client\n");
            return false;
        }
        const int want = (capture_idx == 0) ? slice_ : iq_[1].slice;
        if (capture_idx != 0 && want == slice_) {
            fprintf(stderr, "[Flex] PTT refused: capture 1 has no slice of its own\n");
            return false;
        }
        if (want < 0) {
            fprintf(stderr, "[Flex] PTT refused: capture %d has no slice\n", capture_idx);
            return false;
        }
        // Hand the transmitter to this capture's slice. Setting tx=1 clears it
        // on the others, and the radio applies that band's TX row, antenna and
        // amplifier state at the key-down that follows.
        // Non-blocking: the radio handles commands in order, so this lands
        // before the xmit below without putting a synchronous round-trip in
        // the key-down path (the same reason `transmit set dax=1` is sent with
        // command(), not commandSync()). WS-MAP / EME65 with a single capture:
        // the slice is already the TX slice, skipped entirely after the first.
        if (!cfg_.iq) {
            // WS's rig: other WS instances on SmartSDR's slices, or SmartSDR
            // itself, move the TX flag between our key-ups, so a remembered
            // TX slice goes stale and RF went out on another instance's slice
            // (N8HRZ). Claim it at every key-up; nobody else holds the
            // transmitter (checked above), and the radio does not echo our own
            // slice changes, so update the table as claimTxSlice() does.
            command(QStringLiteral("slice set %1 tx=1").arg(want));
            tx_slice_cur_ = want;
            const auto me = slices_.find(want);
            if (me != slices_.end()) {
                const uint32_t owner = me->second.client;
                for (auto& [idx, si] : slices_)
                    if (si.client == owner) si.tx = (idx == want);
            }
        } else if (tx_slice_cur_ != want) {
            command(QStringLiteral("slice set %1 tx=1").arg(want));
            tx_slice_cur_ = want;
        }
    } else if (tx_owner_ >= 0 && tx_owner_ != capture_idx) {
        return true;    // not yours to release
    }
    const int keyed = (capture_idx == 0) ? slice_ : iq_[1].slice;
    const bool ok = setPttInternal(on, keyed);
    if (on && ok)  tx_owner_ = capture_idx;
    if (!on)       tx_owner_ = -1;
    return ok;
}

bool FlexRadioDevice::setPttInternal(bool on, int slice_idx) {
    if (on == ptt_) return true;
    if (!on) {
        ptt_ = false;
        if (tx_timer_) tx_timer_->stop();
        command(QStringLiteral("xmit 0"));
        // Attached: hand DAX TX back, so SmartSDR's DAX app (WSJT-X on
        // SmartSDR) transmits normally between the bridge's key-ups.
        if (attached_ && tx_stream_)
            command(QStringLiteral("stream set %1 tx=0").arg(hexId(tx_stream_)));
        fprintf(stderr, "[Flex] PTT off (%llu lead-in packets before WSJT-X's first audio, "
                        "%llu underflowed after); forward avg %.1f W, peak %.1f W, SWR %.2f\n",
                static_cast<unsigned long long>(tx_lead_packets_),
                static_cast<unsigned long long>(tx_underflows_),
                tx_n_w_ ? tx_sum_w_ / tx_n_w_ : 0.0, tx_peak_w_, tx_peak_swr_);
        return true;
    }
    if (!txReady()) {
        fprintf(stderr, "[Flex] PTT refused: no DAX TX stream / TX slice\n");
        return false;
    }
    if (!tx_allowed_) {
        fprintf(stderr, "[Flex] PTT refused: radio interlock tx_allowed=0 (%s)\n",
                interlock_state_.toUtf8().constData());
        return false;
    }
    if (!claimTx()) {
        fprintf(stderr, "[Flex] PTT refused: no DAX TX stream\n");
        return false;
    }
    const int rate = slices_.count(slice_idx) ? slices_[slice_idx].sample_rate : 24000;
    // A new resampler at every key-down: the old one still holds the last
    // ~0.5 ms of the previous transmission, at its Pwr level, and would send
    // it first. After Halt Tx / Tune off with Pwr lowered that was a burst
    // at the old drive (24 and 96 kHz slices; KC8YDS/N8HRZ).
    tx_rate_ = (rate == 48000 || rate == 96000) ? rate : 24000;
    tx_rs_ = std::make_unique<Resampler>(48000, tx_rate_);
    tx_fifo_.clear();
    tx_sent_ = 0;
    tx_underflows_ = 0;
    tx_lead_packets_ = 0;
    tx_audio_started_ = false;
    if (!tx_clock_) tx_clock_ = new QElapsedTimer;
    tx_clock_->start();
    if (!tx_timer_) {
        tx_timer_ = new QTimer(this);
        tx_timer_->setTimerType(Qt::PreciseTimer);
        tx_timer_->setInterval(5);
        connect(tx_timer_, &QTimer::timeout, this, &FlexRadioDevice::onTxTick);
    }
    // The radio takes TX audio from DAX only with transmit dax=1, else it
    // keys up on the mic and silently drops our packets. Sent just before
    // xmit (the radio handles commands in order); restored on close.
    if (tx_dax_cur_ != 1) {
        command(QStringLiteral("transmit set dax=1"));
        tx_dax_cur_ = 1;
        set_tx_dax_ = true;
    }
    ptt_ = true;
    tx_peak_w_ = 0.0f;
    tx_peak_swr_ = 1.0f;
    tx_sum_w_ = 0.0;
    tx_n_w_ = 0;
    command(QStringLiteral("xmit 1"));
    tx_timer_->start();
    fprintf(stderr, "[Flex] PTT on: slice %d @ %.6f MHz, DAX TX %d Hz\n",
            slice_, slice_freq_ / 1e6, tx_rate_);
    return true;
}

void FlexRadioDevice::onTxTick() {
    if (!ptt_ || !tx_clock_) return;
    const double t = static_cast<double>(tx_clock_->nsecsElapsed()) / 1e9;
    if (t > cfg_.tx_timeout_s) {
        fprintf(stderr, "[Flex] TX timeout after %d s - unkeying\n", cfg_.tx_timeout_s);
        setPtt(false);
        return;
    }
    constexpr int N = 128;                       // samples per DAX TX packet
    const int lead = tx_rate_ / 20;              // keep ~50 ms queued at the radio
    const uint64_t due = static_cast<uint64_t>(t * tx_rate_) + static_cast<uint64_t>(lead);
    while (tx_sent_ + N <= due) {
        // Top up the slice-rate FIFO from the 48 kHz source.
        while (tx_fifo_.size() < static_cast<size_t>(N)) {
            const size_t avail = tx_avail_ ? tx_avail_() : 0;
            if (avail == 0 || !tx_pull_) break;
            tx_in48_.resize(std::min<size_t>(avail, 2048));
            const size_t got = tx_pull_(tx_in48_.data(), tx_in48_.size());
            if (got == 0) break;
            tx_out_.resize(got + 256);
            const size_t m = tx_rs_->process(tx_in48_.data(), got, tx_out_.data(), tx_out_.size());
            tx_fifo_.insert(tx_fifo_.end(), tx_out_.begin(), tx_out_.begin() + static_cast<long>(m));
        }
        if (tx_fifo_.size() < static_cast<size_t>(N)) {
            // Source ran dry: keep the radio fed with silence so its timing
            // holds. Before the first audio this is NORMAL and not a fault:
            // WSJT-X / WS key PTT ahead of the transmission and send silence
            // until the slot actually starts (Modulator m_silentFrames, 500 ms
            // for FT8 and Q65, 300 ms for FT4), so the first samples arrive
            // 200-450 ms after key-up depending on where in the second PTT
            // fell. Counting those as underflows made every normal cycle look
            // broken (N1AV 2026-10-05), so they are counted apart from a real
            // dry spell once the audio is flowing.
            if (tx_audio_started_) ++tx_underflows_;
            else                   ++tx_lead_packets_;
            tx_fifo_.resize(N, 0.0f);
        } else {
            tx_audio_started_ = true;
        }
        sendTxPacket(tx_fifo_.data(), N);
        tx_fifo_.erase(tx_fifo_.begin(), tx_fifo_.begin() + N);
        tx_sent_ += N;
    }
}

void FlexRadioDevice::sendTxPacket(const float* s, int n) {
    // VITA-49 IFDataWithStream, class id 0x00001C2D/0x534C<pcc>, TSI=Other,
    // TSF=SampleCount, no trailer; reduced-BW int16 big-endian mono
    // (FlexLib DAXTXAudioStream.AddTXData). 7 header words + n/2 payload words.
    if (!udp_ || !tx_stream_) return;
    const quint16 pcc = tx_rate_ == 48000 ? 0x0124 : tx_rate_ == 96000 ? 0x0125 : 0x0123;
    const int words = 7 + n / 2;
    QByteArray pkt(words * 4, '\0');
    char* p = pkt.data();
    const quint32 w0 = (1u << 28) | (1u << 27) | (3u << 22) | (1u << 20) |
                       (static_cast<quint32>(tx_count_ & 0xF) << 16) | static_cast<quint32>(words);
    qToBigEndian<quint32>(w0, p);
    qToBigEndian<quint32>(tx_stream_, p + 4);
    qToBigEndian<quint32>(0x00001C2Du, p + 8);
    qToBigEndian<quint32>((0x534Cu << 16) | pcc, p + 12);
    // p + 16 .. p + 27: integer + fractional timestamps, zero
    for (int i = 0; i < n; ++i) {
        const float v = std::clamp(s[i], -1.0f, 1.0f);
        qToBigEndian<qint16>(static_cast<qint16>(v * 32767.0f), p + 28 + 2 * i);
    }
    udp_->writeDatagram(pkt, radio_addr_, 4991);
    tx_count_ = (tx_count_ + 1) & 0xF;
}

void FlexRadioDevice::handleMeterPacket(const char* p, int len) {
    bool changed = false, ui_changed = false;
    for (int i = 0; i + 4 <= len; i += 4) {
        const int id = qFromBigEndian<quint16>(p + i);
        const int raw = qFromBigEndian<qint16>(p + i + 2);
        if (id == m_fwd_) {
            const float dbm = raw / 128.0f;
            fwd_w_ = std::pow(10.0f, (dbm - 30.0f) / 10.0f);
            if (fwd_w_ < 0.05f) fwd_w_ = 0.0f;
            changed = true;
        } else if (id == m_swr_) {
            swr_ = std::max(1.0f, raw / 128.0f);
            changed = true;
        } else {
            const auto it = meter_kind_.find(id);
            if (it != meter_kind_.end() && it->second != MeterKind::None) {
                applyMeter(id, it->second, raw);
                ui_changed = true;
            }
        }
    }
    // The radio panel: every mapped meter, RX and TX, at most 4/s. UI only -
    // the TCI text frames below stay PTT-only (their cooldown mutes RX audio).
    if (changed || ui_changed) {
        meters_now_.fwd_w = fwd_w_;
        meters_now_.swr   = swr_;
        const qint64 now_ui = audio_clock_ ? audio_clock_->elapsed() : 0;
        if (open_ && now_ui - meters_emit_ms_ >= 250) {
            meters_emit_ms_ = now_ui;
            emit metersChanged(meters_now_);
        }
    }
    if (!changed) return;
    if (ptt_) {
        tx_peak_w_ = std::max(tx_peak_w_, fwd_w_);
        if (tx_clock_ && tx_clock_->elapsed() > 500 && fwd_w_ > 0.5f) { tx_sum_w_ += fwd_w_; ++tx_n_w_; }
        if (fwd_w_ > 1.0f) tx_peak_swr_ = std::max(tx_peak_swr_, swr_);
    }
    // To WS only while transmitting and at most 4/s: every TCI text frame
    // starts the server's 150 ms text cooldown, which drops RX audio - meter
    // packets at ~10/s in RX kept slice A's audio to WS muted for good
    // (2026-10-04, "no audio reaching WS").
    if (!ptt_) return;
    static qint64 last_emit = -1000;
    const qint64 now = audio_clock_ ? audio_clock_->elapsed() : 0;
    if (now - last_emit < 250) return;
    last_emit = now;
    emit txMeters(fwd_w_, swr_);
}

// ── Roamer (slice B) ────────────────────────────────────────────────────

uint32_t FlexRadioDevice::openDaxRx(int slice, int fallback_ch, bool& set_dax, int avoid_ch) {
    int ch = slices_.count(slice) ? slices_[slice].dax : 0;
    if (ch > 0 && daxChannelBusy(ch, slice)) {
        fprintf(stderr, "[Flex] DAX ch%d is in use by another DAX client - the bridge demodulates slice %d itself\n",
                ch, slice);
        return 0;
    }
    if (ch <= 0) {
        // Only a channel no other slice holds and no other DAX client streams.
        // Never take one off another slice: that silences its listener (another
        // bridge instance, or SmartSDR's own DAX app feeding WS).
        auto free_ch = [this, slice, avoid_ch](int c) {
            return c != avoid_ch && !daxChannelBusy(c, slice);
        };
        ch = 0;
        for (int i = 0, c = std::clamp(fallback_ch, 1, 8); i < 8; ++i, c = c % 8 + 1)
            if (free_ch(c)) { ch = c; break; }
        if (ch <= 0) {
            fprintf(stderr, "[Flex] no free DAX channel for slice %d (all taken by other slices "
                            "or DAX clients) - the bridge demodulates it itself\n", slice);
            return 0;
        }
        commandSync(QStringLiteral("slice set %1 dax=%2").arg(slice).arg(ch));
        set_dax = true;
    }
    QString msg;
    if (commandSync(QStringLiteral("stream create type=dax_rx dax_channel=%1").arg(ch), &msg) != 0) {
        if (set_dax) { commandSync(QStringLiteral("slice set %1 dax=0").arg(slice)); set_dax = false; }
        return 0;
    }
    fprintf(stderr, "[Flex] DAX RX audio: slice %d, DAX ch%d%s, stream %s\n", slice, ch,
            set_dax ? " (assigned by the bridge)" : "", hexId(parseHex(msg)).toUtf8().constData());
    return parseHex(msg);
}

void FlexRadioDevice::openRoamer() {
    if (!cfg_.roamer_slice || !cfg_.radio_audio || slice_ < 0 || !pan_id_) return;
    // Start where WS #2 last was if that is inside the IQ, else on slice A.
    const double half = cfg_.sample_rate / 2.0 - 5000.0;
    uint64_t f = cfg_.roamer_freq_hz;
    if (!f || std::abs(static_cast<double>(f) - static_cast<double>(cfg_.freq_hz)) > half)
        f = slice_freq_ ? slice_freq_ : cfg_.freq_hz;
    if (attached_) {
        for (const auto& [idx, si] : slices_)
            if (si.client == bound_handle_ && si.pan == pan_id_ && idx != slice_) { slice2_ = idx; break; }
    }
    if (slice2_ >= 0) {
        owns_slice2_ = false;
        slice2_freq_ = slices_[slice2_].freq;
    } else {
        QString msg;
        const QString ant = attached_ ? QString() : sliceAntArgs(cfg_.rx_ant);
        if (commandSync(QStringLiteral("slice create pan=%1 freq=%2 mode=DIGU%3")
                            .arg(hexId(pan_id_)).arg(f / 1e6, 0, 'f', 6).arg(ant), &msg) != 0) {
            fprintf(stderr, "[Flex] no free radio slice for the roamer - the bridge demodulates it (R)\n");
            return;
        }
        bool r_num = false;
        const int r_made = msg.trimmed().toInt(&r_num);
        if (!r_num) {
            // Same guard as slice A: 0 is a real slice, not "none".
            fprintf(stderr, "[Flex] roamer slice create returned %s - not usable, "
                            "the bridge demodulates it (R)\n",
                    msg.trimmed().isEmpty() ? "(nothing)" : msg.trimmed().toUtf8().constData());
            return;
        }
        slice2_ = r_made;
        owns_slice2_ = true;
        slice2_freq_ = f;
        if (!cfg_.rx_ant.isEmpty() && !attached_) setSliceAntenna(slice2_, cfg_.rx_ant);
        pumpFor(200);   // its status (letter, dax) arrives
    }
    const int ch_a = slices_.count(slice_) ? slices_[slice_].dax : cfg_.dax_channel;
    rx_audio_stream2_ = openDaxRx(slice2_, cfg_.dax_channel2, set_slice2_dax_, ch_a);
    audio2_open_ms_ = audio_clock_->elapsed();
    audio2_last_ms_ = -1; audio2_nz_ms_ = -1;
    if (rx_audio_stream2_) audio_rs2_ = std::make_unique<Resampler>(24000, 48000);
    fprintf(stderr, "[Flex] roamer = radio slice %d (%s) @ %.6f MHz%s\n", slice2_,
            roamerLetter().toUtf8().constData(), slice2_freq_ / 1e6,
            owns_slice2_ ? ", created by the bridge" : ", SmartSDR's own slice");
}

void FlexRadioDevice::setRoamerFrequency(uint64_t hz) {
    if (!open_ || slice2_ < 0 || hz == 0 || hz == slice2_freq_) return;
    slice2_freq_ = hz;
    command(QStringLiteral("slice tune %1 %2 autopan=0").arg(slice2_).arg(hz / 1e6, 0, 'f', 6));
}

void FlexRadioDevice::setRoamerMode(const QString& flex_mode) {
    if (!open_ || slice2_ < 0 || flex_mode.isEmpty()) return;
    command(QStringLiteral("slice set %1 mode=%2").arg(slice2_).arg(flex_mode));
}

bool FlexRadioDevice::daxChannelBusy(int ch, int except_slice) const {
    // DAX channels count per GUI client (verified 2026-11-03): SmartSDR's ch1
    // and WS's own client's ch1 are two channels. Only the GUI client the
    // slice belongs to counts - else WS's own slice found ch1 "busy" with
    // SmartSDR's slice A on it and got no audio at all (2026-11-26).
    const auto me = slices_.find(except_slice);
    const uint32_t owner = me != slices_.end() && me->second.client ? me->second.client
                         : attached_ ? bound_handle_ : handle_;
    // Another DAX client streaming it for that GUI client (SmartSDR's DAX app) ...
    for (const auto& [id, s] : dax_rx_streams_)
        if (s.ch == ch && s.client != handle_ && s.gui == owner) return true;
    // ... or another slice of that GUI client already assigned to it. A DAX
    // channel belongs to one slice: taking it moves it off that slice and
    // silences whoever was listening (observed 2026-10-04 - claiming ch1 for a
    // second instance's slice dropped DAX audio of SmartSDR's slice A, and
    // with it WS).
    for (const auto& [idx, si] : slices_)
        if (idx != except_slice && si.dax == ch && si.client == owner) return true;
    return false;
}

// ── Radio panel ─────────────────────────────────────────────────────────────

FlexRadioDevice::MeterKind FlexRadioDevice::meterKind(const MeterDef& md) const {
    const QString& n = md.nam;
    if (md.src.startsWith(QLatin1String("TX"))) {
        if (n == QLatin1String("REFPWR"))   return MeterKind::RefPwr;
        if (n == QLatin1String("PATEMP"))   return MeterKind::PaTemp;
        if (n == QLatin1String("ALC"))      return MeterKind::Alc;
        if (n == QLatin1String("COMPPEAK")) return MeterKind::CompPeak;
        return MeterKind::None;
    }
    if (md.src.startsWith(QLatin1String("RAD"))) {
        if (n == QLatin1String("+13.8A"))    return MeterKind::VoltsA;
        if (n == QLatin1String("+13.8B"))    return MeterKind::VoltsB;
        if (n == QLatin1String("PACURRENT")) return MeterKind::PaAmps;
        return MeterKind::None;
    }
    if (md.src.startsWith(QLatin1String("COD"))) {
        return n == QLatin1String("MICPEAK") ? MeterKind::MicPeak : MeterKind::None;
    }
    if (md.src.startsWith(QLatin1String("AMP"))) {
        MeterKind k = MeterKind::None;
        if      (n == QLatin1String("FWD"))  k = MeterKind::AmpFwd;
        else if (n == QLatin1String("RL"))   k = MeterKind::AmpRl;
        else if (n == QLatin1String("DRV"))  k = MeterKind::AmpDrv;
        else if (n == QLatin1String("ID"))   k = MeterKind::AmpId;
        else if (n == QLatin1String("TEMP")) k = MeterKind::AmpTemp;
        return k;
    }
    return MeterKind::None;
}

void FlexRadioDevice::applyMeter(int id, MeterKind k, int raw) {
    // Scaling as FlexLib's Meter.cs: dBm/dBFS/dB/SWR raw/128, Volts/Amps raw/256, degC raw/64.
    const float dbm   = raw / 128.0f;
    const auto  watts = [](float d) { return std::pow(10.0f, (d - 30.0f) / 10.0f); };
    const auto  swrFromRl = [](float rl) {   // return loss (dB) -> SWR
        if (rl <= 0.1f) return 99.0f;
        const float r = std::pow(10.0f, -rl / 20.0f);
        return r >= 0.999f ? 99.0f : (1.0f + r) / (1.0f - r);
    };
    Meters& m = meters_now_;
    // The Tuner Genius reports FWD / RL under src=AMP too: route by handle.
    if (k == MeterKind::AmpFwd || k == MeterKind::AmpRl) {
        const auto it = meters_.find(id);
        const QString num = it != meters_.end() ? it->second.num : QString();
        if (tuner_.present && !num.isEmpty() && num.compare(tuner_.handle, Qt::CaseInsensitive) == 0) {
            m.tuner = true;
            if (k == MeterKind::AmpFwd) { m.tuner_fwd_w = watts(dbm); if (m.tuner_fwd_w < 2.0f) m.tuner_fwd_w = 0.0f; }
            else                          m.tuner_swr = swrFromRl(raw / 128.0f);
            return;
        }
    }
    switch (k) {
    case MeterKind::RefPwr:   m.ref_w = watts(dbm); break;
    case MeterKind::PaTemp:   m.pa_temp_c = raw / 64.0f; break;
    case MeterKind::VoltsA:   m.volts_a = raw / 256.0f; break;
    case MeterKind::VoltsB:   m.volts_b = raw / 256.0f; break;
    case MeterKind::PaAmps:   m.pa_amps = raw / 256.0f; break;
    case MeterKind::MicPeak:  m.mic_peak_dbfs = dbm; break;
    case MeterKind::Alc:      m.alc_dbfs = dbm; break;
    case MeterKind::CompPeak: m.comp_peak_dbfs = dbm; break;
    case MeterKind::AmpFwd:   m.amp = true; m.amp_fwd_w = watts(dbm); if (m.amp_fwd_w < 2.0f) m.amp_fwd_w = 0.0f; break;
    case MeterKind::AmpRl:    m.amp = true; m.amp_swr = swrFromRl(raw / 128.0f); break;
    case MeterKind::AmpDrv:   m.amp = true; m.amp_drv_w = watts(dbm); break;
    case MeterKind::AmpId:    m.amp = true; m.amp_id_a = raw / 256.0f; break;
    case MeterKind::AmpTemp:  m.amp = true; m.amp_temp_c = raw / 64.0f; break;
    case MeterKind::None:     break;
    }
}

QString FlexRadioDevice::txSliceRxAntenna() const {
    const int idx = txSliceIndex();
    if (idx >= 0 && slices_.count(idx) && !slices_.at(idx).rxant.isEmpty()) return slices_.at(idx).rxant;
    return rx_ant_;
}

int FlexRadioDevice::txSliceIndex() const {
    if (slice_ >= 0 && slices_.count(slice_) && slices_.at(slice_).tx) return slice_;
    for (const auto& [idx, si] : slices_) if (si.tx) return idx;
    return slice_;
}

void FlexRadioDevice::updateTxAntenna() {
    const int idx = txSliceIndex();
    if (idx < 0 || !slices_.count(idx)) return;
    const SliceInfo& si = slices_.at(idx);
    if (si.txant == tx_ant_ && si.txants == tx_ant_list_) return;
    tx_ant_ = si.txant;
    tx_ant_list_ = si.txants;
    emit txAntennaChanged(tx_ant_, tx_ant_list_);
}

void FlexRadioDevice::setRfPower(int pct) {
    if (!open_) return;
    cfg_.tx_power = std::clamp(pct, 0, 100);
    // The radio keys up with the band's own power: set that one (FlexLib
    // TxBandSettings.PowerLevel), the plain setting only when the band is unknown.
    const int band = txBandId();
    if (band >= 0) {
        command(QStringLiteral("transmit bandset %1 rfpower=%2").arg(band).arg(cfg_.tx_power));
        tx_bands_[band].rfpower = cfg_.tx_power;
    } else {
        command(QStringLiteral("transmit set rfpower=%1").arg(cfg_.tx_power));
    }
    tx_info_.rfpower = cfg_.tx_power;   // not echoed to the client that set it (noteOwnSliceChange)
}

int FlexRadioDevice::txBandId() const {
    // The TX slice's band, by frequency, then the radio's id for it: Flex
    // names its HF/6 m bands in metres without the unit ("20", "6").
    uint64_t hz = 0;
    for (const auto& [idx, si] : slices_)
        if (si.tx && (!attached_ || si.client == bound_handle_)) { hz = si.freq; break; }
    if (!hz) hz = slice_freq_;
    const flexbands::Band* b = flexbands::bandFor(hz);
    if (!b) return -1;
    QString name = QString::fromLatin1(b->name);
    if (name.endsWith(QLatin1Char('m'))) name.chop(1);
    for (const auto& [id, tb] : tx_bands_)
        if (tb.name.compare(name, Qt::CaseInsensitive) == 0) return id;
    return -1;
}

bool FlexRadioDevice::bandPower(int& rfpower, int& tunepower) const {
    const int id = txBandId();
    if (id < 0) return false;
    const auto it = tx_bands_.find(id);
    if (it == tx_bands_.end() || it->second.rfpower < 0) return false;
    rfpower = it->second.rfpower;
    tunepower = it->second.tunepower;
    return true;
}

void FlexRadioDevice::refreshTxStatus() {
    // The radio applies a band's transmit settings when our own slice tunes
    // there, and tells the other clients, not us: ask for the status again.
    if (open_) command(QStringLiteral("sub tx all"));
}

void FlexRadioDevice::setTunePower(int pct) {
    if (!open_) return;
    const int band = txBandId();
    if (band >= 0) {
        command(QStringLiteral("transmit bandset %1 tunepower=%2").arg(band).arg(std::clamp(pct, 0, 100)));
        tx_bands_[band].tunepower = std::clamp(pct, 0, 100);
    } else {
        command(QStringLiteral("transmit set tunepower=%1").arg(std::clamp(pct, 0, 100)));
    }
    tx_info_.tunepower = std::clamp(pct, 0, 100);
}

void FlexRadioDevice::setTune(bool on) {
    if (!open_) return;
    command(QStringLiteral("transmit tune %1").arg(on ? 1 : 0));
    tx_info_.tune = on;
}

void FlexRadioDevice::claimTxSlice() {
    const auto me = slices_.find(slice_);
    if (!open_ || slice_ < 0 || me == slices_.end() || me->second.tx) return;
    command(QStringLiteral("slice set %1 tx=1").arg(slice_));
    // the radio does not echo our own slice changes: one TX slice per client
    const uint32_t owner = me->second.client;
    for (auto& [idx, si] : slices_)
        if (si.client == owner) si.tx = (idx == slice_);
    tx_slice_cur_ = slice_;
    fprintf(stderr, "[Flex] slice %s is the TX slice\n", me->second.letter.toUtf8().constData());
}

void FlexRadioDevice::setTxInhibit(bool on) {
    if (!open_) return;
    command(QStringLiteral("transmit set inhibit=%1").arg(on ? 1 : 0));
}

void FlexRadioDevice::setTxAntenna(const QString& ant) {
    const int idx = txSliceIndex();
    if (!open_ || idx < 0 || ant.isEmpty()) return;
    command(QStringLiteral("slice set %1 txant=%2").arg(idx).arg(ant));
}

void FlexRadioDevice::forceUnkey() {
    if (!open_) return;
    if (ptt_) setPtt(false);
    else command(QStringLiteral("xmit 0"));     // keyed by SmartSDR / another client: still ours to stop
    if (tx_info_.tune) command(QStringLiteral("transmit tune 0"));
    fprintf(stderr, "[Flex] TX OFF from the panel\n");
}

void FlexRadioDevice::setAmplifierOperate(bool on) {
    amp_operate_wanted_ = on;
    if (!open_ || !amp_.present) return;
    command(QStringLiteral("amplifier set %1 operate=%2").arg(amp_.handle).arg(on ? 1 : 0));
}

void FlexRadioDevice::setTunerOperate(bool on) {
    if (!open_ || !tuner_.present) return;
    command(QStringLiteral("tgxl set handle=%1 mode=%2").arg(tuner_.handle).arg(on ? 1 : 0));
}

void FlexRadioDevice::setTunerBypass(bool on) {
    if (!open_ || !tuner_.present) return;
    command(QStringLiteral("tgxl set handle=%1 bypass=%2").arg(tuner_.handle).arg(on ? 1 : 0));
}

void FlexRadioDevice::tunerAutotune() {
    if (!open_ || !tuner_.present) return;
    command(QStringLiteral("tgxl autotune handle=%1").arg(tuner_.handle));
}

void FlexRadioDevice::noteStreamMismatch(bool outside, uint64_t dial_hz)
{
    if (outside == stream_mismatch_) return;   // transitions only
    stream_mismatch_ = outside;
    emit streamMismatchChanged(outside,
                               static_cast<quint64>(dial_hz),
                               static_cast<quint64>(cfg_.freq_hz));
}
