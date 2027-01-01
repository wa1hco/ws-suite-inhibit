// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// The PSK Reporter live feed (mqtt.pskreporter.info, run by M0LTE): the
// reports of the stations that hear one callsign, as they come in. A small
// MQTT 3.1.1 client of its own, subscribe-only at QoS 0, no MQTT library:
// TLS on 1884 when Qt has OpenSSL, else plain 1883. Pings every 30 s, and
// reconnects (10 s, doubling to 5 min) when the connection drops or goes
// silent.
//
// Only the live feed: PSK Reporter asks programs not to use its query
// interface. Spots from before the subscription are not available.
#ifndef PSKR_MQTT_HPP__
#define PSKR_MQTT_HPP__

#include <QByteArray>
#include <QObject>
#include <QString>

class QSslSocket;
class QTimer;

struct PskrReport
{
  QString sender;             // sc
  QString receiver;           // rc
  QString receiver_locator;   // rl
  QString sender_locator;     // sl
  QString band;               // b, "20m"
  QString mode;               // md
  qint64 frequency {0};       // f, Hz
  int snr {0};                // rp, dB
  qint64 time {0};            // t, Unix seconds
  int receiver_dxcc {0};      // ra, ADIF entity code
};

class PskrMqtt : public QObject
{
  Q_OBJECT

public:
  explicit PskrMqtt (QObject * parent = nullptr);
  ~PskrMqtt ();

  void start (QString const& callsign);   // (re)subscribe to the reports of this sender
  // Also the reports of another call, as sender and as receiver (the station
  // I am calling: is it on the air, does it report at all). Empty = none.
  void watch (QString const& callsign);
  void stop ();
  bool running () const {return running_;}
  QString callsign () const {return call_;}

  Q_SIGNAL void report (PskrReport const&);
  Q_SIGNAL void status (QString const& text, bool ok);

private:
  void open_connection ();
  void close_connection ();
  void schedule_reconnect (QString const& why);
  void on_connected ();
  void on_ready_read ();
  void handle_packet (quint8 header, QByteArray const& body);
  void handle_publish (QByteArray const& body);
  void send (quint8 header, QByteArray const& body);
  void subscribe_watch (bool on);

  QSslSocket * socket_;
  QTimer * ping_timer_;
  QTimer * watchdog_;
  QTimer * reconnect_timer_;
  QByteArray buffer_;
  QString call_;
  QString watch_;             // topic form (base call), empty = none
  bool connected_ {false};    // CONNECT sent: (un)subscribe on this connection
  quint16 packet_id_ {1};
  bool running_;
  bool closing_;
  bool tls_;
  int backoff_s_;
  qint64 last_rx_ms_;
};

#endif
