// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU

#include "AntennaGenius.h"

// QString::split's skip flag: Qt::SkipEmptyParts only from Qt 5.14.
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
static const auto kAgSkipEmpty = Qt::SkipEmptyParts;
#else
static const auto kAgSkipEmpty = QString::SkipEmptyParts;
#endif

#include <QHostAddress>
#include <QTcpSocket>
#include <QTimer>

#include <algorithm>
#include <cstdio>

namespace {
// "port 1 auto=1 source=FLEX band=5 freq=14.074000 nickname=Garage rxant=1 ..."
std::map<QString, QString> keyValues(const QString& s) {
    std::map<QString, QString> kv;
    for (const QString& tok : s.split(QLatin1Char(' '), kAgSkipEmpty)) {
        const int eq = tok.indexOf(QLatin1Char('='));
        if (eq > 0) kv[tok.left(eq)] = tok.mid(eq + 1);
    }
    return kv;
}
}  // namespace

AntennaGenius::AntennaGenius(QObject* parent) : QObject(parent)
{
    sock_ = new QTcpSocket(this);
    connect(sock_, &QTcpSocket::connected, this, &AntennaGenius::onConnected);
    connect(sock_, &QTcpSocket::disconnected, this, &AntennaGenius::onDisconnected);
    connect(sock_, &QTcpSocket::readyRead, this, &AntennaGenius::onReadyRead);
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
    connect(sock_, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
#else   // errorOccurred() came in Qt 5.15; before, the signal was the overloaded error()
    connect(sock_, QOverload<QAbstractSocket::SocketError>::of(&QAbstractSocket::error), this,
            [this](QAbstractSocket::SocketError) {
#endif
        if (!enabled_) return;
        fprintf(stderr, "[AG] %s\n", sock_->errorString().toUtf8().constData());
        if (sock_->state() != QAbstractSocket::ConnectedState) scheduleReconnect();
    });
    // Keepalive: the AG answers `ping` with an empty reply; the N6NU plugin
    // pings every 5 s and calls the link dead after 15 s of silence.
    ping_ = new QTimer(this);
    ping_->setInterval(5000);
    connect(ping_, &QTimer::timeout, this, [this]() { if (up_) send(QStringLiteral("ping")); });
    idle_ = new QTimer(this);
    idle_->setSingleShot(true);
    idle_->setInterval(15000);
    connect(idle_, &QTimer::timeout, this, [this]() {
        if (!up_) return;
        fprintf(stderr, "[AG] no reply for 15 s - reconnecting\n");
        sock_->abort();
        onDisconnected();
    });
    reconnect_ = new QTimer(this);
    reconnect_->setSingleShot(true);
    connect(reconnect_, &QTimer::timeout, this, &AntennaGenius::connectNow);
}

AntennaGenius::~AntennaGenius() { stop(); }

void AntennaGenius::setAddress(const QString& address)
{
    address_ = address.trimmed();
    host_ = address_;
    tcpPort_ = 9007;
    const int colon = address_.lastIndexOf(QLatin1Char(':'));
    if (colon > 0) {
        bool ok = false;
        const int p = address_.mid(colon + 1).toInt(&ok);
        if (ok && p > 0 && p < 65536) { tcpPort_ = static_cast<quint16>(p); host_ = address_.left(colon); }
    }
}

void AntennaGenius::start()
{
    if (host_.isEmpty()) return;
    enabled_ = true;
    backoffMs_ = 1000;
    connectNow();
}

void AntennaGenius::stop()
{
    enabled_ = false;
    reconnect_->stop();
    ping_->stop();
    idle_->stop();
    if (sock_->state() != QAbstractSocket::UnconnectedState) sock_->abort();
    if (up_) { up_ = false; emit connectedChanged(false); }
}

void AntennaGenius::connectNow()
{
    if (!enabled_ || sock_->state() != QAbstractSocket::UnconnectedState) return;
    buf_.clear();
    sock_->connectToHost(host_, tcpPort_);
}

void AntennaGenius::scheduleReconnect()
{
    if (!enabled_ || reconnect_->isActive()) return;
    reconnect_->start(backoffMs_);
    backoffMs_ = std::min(backoffMs_ * 2, 15000);
}

void AntennaGenius::onConnected()
{
    // The greeting ("V4.1.19 AG") arrives first; everything we need is then
    // asked once, and the subscriptions keep the ports current.
    backoffMs_ = 1000;
    seq_ = 0;
    pending_.clear();
    for (const char* c : {"info get", "antenna list", "band list", "port get 1", "port get 2",
                          "sub port all"})
        send(QString::fromLatin1(c));
    ping_->start();
    idle_->start();
}

void AntennaGenius::onDisconnected()
{
    ping_->stop();
    idle_->stop();
    for (auto& p : ports_) p.known = false;
    if (up_) {
        up_ = false;
        fprintf(stderr, "[AG] disconnected\n");
        emit connectedChanged(false);
        emit stateChanged();
    }
    scheduleReconnect();
}

int AntennaGenius::send(const QString& command)
{
    if (sock_->state() != QAbstractSocket::ConnectedState) return -1;
    seq_ = (seq_ % 255) + 1;              // 1..255, like SmartSDR clients
    pending_[seq_] = command;
    sock_->write(QStringLiteral("C%1|%2\n").arg(seq_).arg(command).toUtf8());
    return seq_;
}

void AntennaGenius::onReadyRead()
{
    buf_ += sock_->readAll();
    int nl;
    while ((nl = buf_.indexOf('\n')) >= 0) {
        QByteArray line = buf_.left(nl);
        buf_.remove(0, nl + 1);
        if (line.endsWith('\r')) line.chop(1);
        if (!line.isEmpty()) handleLine(QString::fromUtf8(line));
    }
}

void AntennaGenius::handleLine(const QString& line)
{
    idle_->start();                       // anything counts as alive
    if (line.startsWith(QLatin1Char('V')) && !up_) {
        // greeting "V4.1.19 AG" (" AUTH" at the end would mean a code is needed)
        up_ = true;
        fprintf(stderr, "[AG] connected to %s:%u (%s)\n", host_.toUtf8().constData(), tcpPort_,
                line.toUtf8().constData());
        emit connectedChanged(true);
        return;
    }
    if (line.startsWith(QLatin1Char('R'))) {
        // R<seq>|<code>|<text>
        const int p1 = line.indexOf(QLatin1Char('|'));
        const int p2 = p1 < 0 ? -1 : line.indexOf(QLatin1Char('|'), p1 + 1);
        if (p1 < 0 || p2 < 0) return;
        const int seq = line.mid(1, p1 - 1).toInt();
        const int code = line.mid(p1 + 1, p2 - p1 - 1).toInt();
        const QString text = line.mid(p2 + 1);
        if (code != 0) {
            const QString cmd = pending_.count(seq) ? pending_[seq] : QString();
            fprintf(stderr, "[AG] '%s' refused: code %d %s\n", cmd.toUtf8().constData(), code,
                    text.toUtf8().constData());
            emit commandFailed(cmd, code, text);
            pending_.erase(seq);
            return;
        }
        if (text.isEmpty()) { pending_.erase(seq); return; }   // end of a list / plain OK
        handleBody(text);
        return;
    }
    if (line.startsWith(QLatin1String("S0|"))) { handleBody(line.mid(3)); return; }
}

void AntennaGenius::handleBody(const QString& body)
{
    if (body.startsWith(QLatin1String("info "))) {
        const auto kv = keyValues(body.mid(5));
        info_ = QStringLiteral("AG %1x%2 v%3").arg(kv.count("antennas") ? kv.at("antennas") : QStringLiteral("?"),
                                                   kv.count("ports") ? kv.at("ports") : QStringLiteral("?"),
                                                   kv.count("v") ? kv.at("v") : QStringLiteral("?"));
        emit stateChanged();
        return;
    }
    if (body.startsWith(QLatin1String("antenna "))) {
        // "antenna 1 name=SteppIR tx=07E0 rx=07E1 inband=0000 hotkey=0"; masks: bit n = band id n
        const QString rest = body.mid(8);
        const int sp = rest.indexOf(QLatin1Char(' '));
        if (sp <= 0) return;
        Antenna a;
        a.n = rest.left(sp).toInt();
        const auto kv = keyValues(rest.mid(sp + 1));
        a.name = kv.count("name") ? QString(kv.at("name")).replace(QLatin1Char('_'), QLatin1Char(' ')) : QString();
        a.txMask = kv.count("tx") ? kv.at("tx").toUInt(nullptr, 16) : 0;
        a.rxMask = kv.count("rx") ? kv.at("rx").toUInt(nullptr, 16) : 0;
        auto it = std::find_if(antennas_.begin(), antennas_.end(), [&](const Antenna& x) { return x.n == a.n; });
        if (it == antennas_.end()) antennas_.push_back(a); else *it = a;
        std::sort(antennas_.begin(), antennas_.end(), [](const Antenna& x, const Antenna& y) { return x.n < y.n; });
        emit stateChanged();
        return;
    }
    if (body.startsWith(QLatin1String("band "))) {
        const QString rest = body.mid(5);
        const int sp = rest.indexOf(QLatin1Char(' '));
        if (sp <= 0) return;
        const auto kv = keyValues(rest.mid(sp + 1));
        bands_[rest.left(sp).toInt()] = kv.count("name") ? kv.at("name") : QString();
        return;
    }
    if (body.startsWith(QLatin1String("port "))) {
        // "port 2 auto=1 source=AUTO band=0 rxant=2 txant=0 inband=0 tx=0 inhibit=0 inhibit_reason=0"
        const QString rest = body.mid(5);
        const int sp = rest.indexOf(QLatin1Char(' '));
        if (sp <= 0) return;
        const int n = rest.left(sp).toInt();
        if (n != 1 && n != 2) return;
        Port& p = ports_[n - 1];
        const auto kv = keyValues(rest.mid(sp + 1));
        p.known = true;
        p.number = n;
        if (kv.count("auto"))     p.autoMode = kv.at("auto") == QLatin1String("1");
        if (kv.count("source"))   p.source = kv.at("source");
        p.nickname = kv.count("nickname") ? QString(kv.at("nickname")).replace(QLatin1Char('_'), QLatin1Char(' ')) : QString();
        if (kv.count("band"))     p.band = kv.at("band").toInt();
        p.freqMHz = kv.count("freq") ? kv.at("freq").toDouble() : 0.0;
        if (kv.count("rxant"))    p.rxant = kv.at("rxant").toInt();
        if (kv.count("txant"))    p.txant = kv.at("txant").toInt();
        if (kv.count("tx"))       p.tx = kv.at("tx") == QLatin1String("1");
        if (kv.count("inhibit"))  p.inhibit = kv.at("inhibit") != QLatin1String("0");
        if (kv.count("inhibit_reason")) p.inhibitReason = kv.at("inhibit_reason").toInt();
        emit stateChanged();
        return;
    }
    // "relay ..." and anything else: informational
}

QString AntennaGenius::antennaName(int n) const
{
    for (const Antenna& a : antennas_)
        if (a.n == n) return a.name.isEmpty() ? QStringLiteral("Antenna %1").arg(n) : a.name;
    return n > 0 ? QStringLiteral("Antenna %1").arg(n) : QString();
}

bool AntennaGenius::selectAntenna(int port, int ant, bool txToo, QString* why)
{
    auto fail = [&](const QString& w) { if (why) *why = w; return false; };
    if (!up_) return fail(QStringLiteral("Antenna Genius not connected"));
    if (port != 1 && port != 2) return fail(QStringLiteral("no such port"));
    if (ant < 1 || ant > 8) return fail(QStringLiteral("no such antenna"));
    const Port& me = ports_[port - 1];
    if (!me.known) return fail(QStringLiteral("port %1 status not known yet").arg(port));
    if (me.tx) return fail(QStringLiteral("port %1 is transmitting").arg(port));
    const Port& other = ports_[port == 1 ? 1 : 0];
    if (other.known && (other.rxant == ant || other.txant == ant))
        return fail(QStringLiteral("%1 is in use on port %2").arg(antennaName(ant)).arg(other.number));
    const QString set = txToo ? QStringLiteral("rxant=%1 txant=%1").arg(ant) : QStringLiteral("rxant=%1").arg(ant);
    send(QStringLiteral("port set %1 %2").arg(port).arg(set));
    send(QStringLiteral("port get %1").arg(port));   // the push should come; this makes sure
    return true;
}

bool AntennaGenius::releaseAntenna(int port, QString* why)
{
    auto fail = [&](const QString& w) { if (why) *why = w; return false; };
    if (!up_) return fail(QStringLiteral("Antenna Genius not connected"));
    if (port != 1 && port != 2) return fail(QStringLiteral("no such port"));
    const Port& me = ports_[port - 1];
    if (me.known && me.tx) return fail(QStringLiteral("port %1 is transmitting").arg(port));
    send(QStringLiteral("port set %1 rxant=0").arg(port));
    send(QStringLiteral("port get %1").arg(port));
    return true;
}
