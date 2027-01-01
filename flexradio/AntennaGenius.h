// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <array>
#include <map>

class QTcpSocket;
class QTimer;

/// From n6nu/sdr-bridges bridge-core (same author); in WSJTXI for the radio panel.
/// Client for the 4O3A Antenna Genius (8x2) TCP API on port 9007. Same line
/// protocol family as the Flex: `C<seq>|cmd`, replies `R<seq>|<code>|text`
/// (list replies repeat the seq and end with an empty text), pushes `S0|text`.
/// State is read from subscriptions (`sub port all`); the only writes are an
/// antenna select (`port set N rxant=A [txant=A]`) and a release (`rxant=0`).
/// Band and source are never sent: the owner keeps the ports in AUTO, and the
/// AG refuses `band=` there (err 20). Verified against the N6NU unit, firmware
/// 4.1.19, probe of 2026-10-04.
class AntennaGenius : public QObject {
    Q_OBJECT
public:
    struct Antenna { int n = 0; QString name; unsigned txMask = 0, rxMask = 0; };
    struct Port {
        bool    known = false;
        int     number = 0;
        bool    autoMode = false;     // auto=1
        QString source;               // FLEX / AUTO / MANUAL
        QString nickname;             // the radio on this port (absent when none)
        int     band = 0;             // AG band id (0 = none)
        double  freqMHz = 0.0;
        int     rxant = 0, txant = 0; // 1..8, 0 = none
        bool    tx = false, inhibit = false;
        int     inhibitReason = 0;
    };

    explicit AntennaGenius(QObject* parent = nullptr);
    ~AntennaGenius() override;

    /// "host" or "host:port"; empty disables the client.
    void setAddress(const QString& address);
    QString address() const { return address_; }
    void start();
    void stop();

    bool isUp() const { return up_; }
    QString info() const { return info_; }                  // "AG 8x2 v4.1.19"
    const QVector<Antenna>& antennas() const { return antennas_; }
    const Port& port(int n) const { return ports_[(n == 2) ? 1 : 0]; }
    QString bandName(int id) const { auto it = bands_.find(id); return it == bands_.end() ? QString() : it->second; }
    QString antennaName(int n) const;

    /// Select antenna `ant` (1..8) on port 1|2 as RX, and as TX too when
    /// `txToo`. Refused (false, `why`) while that port transmits or the antenna
    /// is on the other port: the AG never shares an antenna, it would inhibit
    /// the other port instead.
    bool selectAntenna(int port, int ant, bool txToo, QString* why = nullptr);
    /// Give the port's antenna back to the AG's own choice (rxant=0).
    bool releaseAntenna(int port, QString* why = nullptr);

signals:
    void connectedChanged(bool up);
    void stateChanged();                 // antennas, bands or a port changed
    void commandFailed(const QString& command, int code, const QString& text);

private:
    void connectNow();
    void onConnected();
    void onDisconnected();
    void onReadyRead();
    void handleLine(const QString& line);
    void handleBody(const QString& body);   // text of a reply or push
    int  send(const QString& command);
    void scheduleReconnect();

    QString address_;
    QString host_;
    quint16 tcpPort_ = 9007;
    QTcpSocket* sock_ = nullptr;
    QTimer* ping_ = nullptr;
    QTimer* idle_ = nullptr;
    QTimer* reconnect_ = nullptr;
    QByteArray buf_;
    int  seq_ = 0;
    bool up_ = false;
    bool enabled_ = false;
    int  backoffMs_ = 1000;
    std::map<int, QString> pending_;       // seq -> command (for error reports)

    QString info_;
    QVector<Antenna> antennas_;
    std::map<int, QString> bands_;
    std::array<Port, 2> ports_{};
};
