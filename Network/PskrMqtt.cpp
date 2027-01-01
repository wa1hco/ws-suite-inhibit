// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "PskrMqtt.hpp"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QSslSocket>
#include <QTimer>

#include "moc_PskrMqtt.cpp"

namespace
{
  char const * const kHost = "mqtt.pskreporter.info";
  quint16 const kPortTls = 1884;
  quint16 const kPortPlain = 1883;
  int const kKeepAliveS = 60;
  int const kPingMs = 30000;
  int const kSilentMs = 95000;        // no PINGRESP or report for this long: reconnect
  int const kBackoffMaxS = 300;

  QByteArray mqtt_string (QString const& s)
  {
    QByteArray const utf8 = s.toUtf8 ();
    QByteArray out;
    out.append (char ((utf8.size () >> 8) & 0xff));
    out.append (char (utf8.size () & 0xff));
    out.append (utf8);
    return out;
  }

  QByteArray remaining_length (int n)
  {
    QByteArray out;
    do
      {
        quint8 b = n % 128;
        n /= 128;
        if (n) b |= 0x80;
        out.append (char (b));
      }
    while (n);
    return out;
  }
}

PskrMqtt::PskrMqtt (QObject * parent)
  : QObject {parent}
  , socket_ {new QSslSocket {this}}
  , ping_timer_ {new QTimer {this}}
  , watchdog_ {new QTimer {this}}
  , reconnect_timer_ {new QTimer {this}}
  , running_ {false}
  , closing_ {false}
  , tls_ {QSslSocket::supportsSsl ()}
  , backoff_s_ {10}
  , last_rx_ms_ {0}
{
  ping_timer_->setInterval (kPingMs);
  connect (ping_timer_, &QTimer::timeout, this, [this] {send (0xC0, QByteArray {});});   // PINGREQ
  watchdog_->setInterval (5000);
  connect (watchdog_, &QTimer::timeout, this, [this] {
      if (last_rx_ms_ && QDateTime::currentMSecsSinceEpoch () - last_rx_ms_ > kSilentMs)
        {
          schedule_reconnect (tr ("the feed went silent"));
        }
    });
  reconnect_timer_->setSingleShot (true);
  connect (reconnect_timer_, &QTimer::timeout, this, &PskrMqtt::open_connection);

  connect (socket_, &QSslSocket::connected, this, [this] {if (!tls_) on_connected ();});
  connect (socket_, &QSslSocket::encrypted, this, &PskrMqtt::on_connected);
  connect (socket_, &QSslSocket::readyRead, this, &PskrMqtt::on_ready_read);
  connect (socket_, &QSslSocket::disconnected, this, [this] {
      if (running_ && !closing_) schedule_reconnect (tr ("disconnected"));
    });
#if QT_VERSION >= QT_VERSION_CHECK (5, 15, 0)
  connect (socket_, &QAbstractSocket::errorOccurred, this, [this] (QAbstractSocket::SocketError) {
#else
  connect (socket_, static_cast<void (QAbstractSocket::*) (QAbstractSocket::SocketError)> (&QAbstractSocket::error),
           this, [this] (QAbstractSocket::SocketError) {
#endif
      if (running_ && !closing_) schedule_reconnect (socket_->errorString ());
    });
}

PskrMqtt::~PskrMqtt ()
{
  stop ();
}

void PskrMqtt::start (QString const& callsign)
{
  QString const call = callsign.trimmed ().toUpper ();
  if (running_ && call == call_) return;
  stop ();
  call_ = call;
  if (call_.isEmpty ())
    {
      Q_EMIT status (tr ("No callsign (File > Settings > General)"), false);
      return;
    }
  running_ = true;
  backoff_s_ = 10;
  open_connection ();
}

namespace
{
  // A level of the topic cannot hold a '/': a compound call goes by its longer part
  QString topic_call (QString call)
  {
    if (call.contains ('/'))
      {
        auto const parts = call.split ('/');
        call = parts.value (0).size () >= parts.value (1).size () ? parts.value (0) : parts.value (1);
      }
    return call;
  }
}

void PskrMqtt::watch (QString const& callsign)
{
  QString const call = topic_call (callsign.trimmed ().toUpper ());
  if (call == watch_) return;
  if (connected_) subscribe_watch (false);
  watch_ = call;
  if (connected_) subscribe_watch (true);
}

// pskr/filter/v2/<band>/<mode>/<sender>/<receiver>/...: the watched call as
// sender (who hears it) and as receiver (whom it reports)
void PskrMqtt::subscribe_watch (bool on)
{
  if (watch_.isEmpty ()) return;
  if (++packet_id_ < 2) packet_id_ = 2;   // 1 is the subscription of our call
  QByteArray body;
  body.append (char (packet_id_ >> 8));
  body.append (char (packet_id_ & 0xff));
  body.append (mqtt_string (QString {"pskr/filter/v2/+/+/%1/#"}.arg (watch_)));
  if (on) body.append (char (0));         // QoS 0
  body.append (mqtt_string (QString {"pskr/filter/v2/+/+/+/%1/#"}.arg (watch_)));
  if (on) body.append (char (0));
  send (on ? 0x82 : 0xA2, body);          // SUBSCRIBE / UNSUBSCRIBE
}

void PskrMqtt::stop ()
{
  running_ = false;
  reconnect_timer_->stop ();
  close_connection ();
}

void PskrMqtt::open_connection ()
{
  if (!running_) return;
  close_connection ();
  buffer_.clear ();
  Q_EMIT status (tr ("Connecting to %1 ...").arg (kHost), true);
  if (tls_)
    {
      socket_->connectToHostEncrypted (kHost, kPortTls);
    }
  else
    {
      socket_->connectToHost (kHost, kPortPlain);
    }
}

void PskrMqtt::close_connection ()
{
  connected_ = false;
  ping_timer_->stop ();
  watchdog_->stop ();
  last_rx_ms_ = 0;
  if (socket_->state () != QAbstractSocket::UnconnectedState)
    {
      closing_ = true;   // our own abort is not a dropped connection
      if (socket_->state () == QAbstractSocket::ConnectedState)
        {
          send (0xE0, QByteArray {});   // DISCONNECT
          socket_->flush ();
        }
      socket_->abort ();
      closing_ = false;
    }
}

void PskrMqtt::schedule_reconnect (QString const& why)
{
  if (!running_ || reconnect_timer_->isActive ()) return;
  reconnect_timer_->start (backoff_s_ * 1000);
  close_connection ();
  Q_EMIT status (tr ("Feed: %1 - trying again in %2 s").arg (why).arg (backoff_s_), false);
  backoff_s_ = qMin (backoff_s_ * 2, kBackoffMaxS);
}

void PskrMqtt::on_connected ()
{
  // CONNECT: MQTT 3.1.1, clean session, keep alive
  QString const client_id = QString {"WS-%1"}.arg (QRandomGenerator::global ()->bounded (100000000), 8, 10, QChar {'0'});
  QByteArray body = mqtt_string ("MQTT");
  body.append (char (4));          // protocol level 3.1.1
  body.append (char (0x02));       // clean session
  body.append (char ((kKeepAliveS >> 8) & 0xff));
  body.append (char (kKeepAliveS & 0xff));
  body.append (mqtt_string (client_id));
  send (0x10, body);

  // SUBSCRIBE pskr/filter/v2/<band>/<mode>/<sender>/#: every report of our call.
  // A level of the topic cannot hold a '/', so a compound call subscribes as
  // its base call.
  QString const sender = topic_call (call_);
  QByteArray sub;
  sub.append (char (0));
  sub.append (char (1));           // packet id 1
  sub.append (mqtt_string (QString {"pskr/filter/v2/+/+/%1/#"}.arg (sender)));
  sub.append (char (0));           // QoS 0
  send (0x82, sub);
  connected_ = true;
  subscribe_watch (true);

  last_rx_ms_ = QDateTime::currentMSecsSinceEpoch ();
  ping_timer_->start ();
  watchdog_->start ();
}

void PskrMqtt::send (quint8 header, QByteArray const& body)
{
  if (socket_->state () != QAbstractSocket::ConnectedState) return;
  QByteArray packet;
  packet.append (char (header));
  packet.append (remaining_length (body.size ()));
  packet.append (body);
  socket_->write (packet);
}

void PskrMqtt::on_ready_read ()
{
  buffer_.append (socket_->readAll ());
  last_rx_ms_ = QDateTime::currentMSecsSinceEpoch ();
  for (;;)
    {
      if (buffer_.size () < 2) return;
      int length = 0;
      int multiplier = 1;
      int i = 1;
      for (;;)
        {
          if (i >= buffer_.size ()) return;   // the length is not all here yet
          quint8 const b = quint8 (buffer_.at (i++));
          length += (b & 0x7f) * multiplier;
          multiplier *= 128;
          if (!(b & 0x80)) break;
          if (i > 4) {schedule_reconnect (tr ("bad packet")); return;}
        }
      if (buffer_.size () < i + length) return;
      quint8 const header = quint8 (buffer_.at (0));
      QByteArray const body = buffer_.mid (i, length);
      buffer_.remove (0, i + length);
      handle_packet (header, body);
    }
}

void PskrMqtt::handle_packet (quint8 header, QByteArray const& body)
{
  switch (header >> 4)
    {
    case 2:                                    // CONNACK
      if (body.size () >= 2 && body.at (1) != 0)
        {
          schedule_reconnect (tr ("refused (code %1)").arg (int (body.at (1))));
        }
      break;
    case 9:                                    // SUBACK
      if (body.size () >= 2 && ((quint8 (body.at (0)) << 8) | quint8 (body.at (1))) != 1) break;   // a watch
      backoff_s_ = 10;
      Q_EMIT status (tr ("Listening for reports of %1 (%2)").arg (call_, tls_ ? tr ("TLS") : tr ("plain")), true);
      break;
    case 3:                                    // PUBLISH
      handle_publish (body);
      break;
    default:                                   // PINGRESP and the rest
      break;
    }
}

void PskrMqtt::handle_publish (QByteArray const& body)
{
  if (body.size () < 2) return;
  int const topic_length = (quint8 (body.at (0)) << 8) | quint8 (body.at (1));
  if (body.size () < 2 + topic_length) return;
  QJsonParseError error;
  auto const doc = QJsonDocument::fromJson (body.mid (2 + topic_length), &error);   // QoS 0: no packet id
  if (error.error != QJsonParseError::NoError || !doc.isObject ()) return;
  auto const o = doc.object ();
  PskrReport r;
  r.sender = o.value ("sc").toString ().toUpper ();
  r.receiver = o.value ("rc").toString ().toUpper ();
  r.receiver_locator = o.value ("rl").toString ();
  r.sender_locator = o.value ("sl").toString ();
  r.band = o.value ("b").toString ();
  r.mode = o.value ("md").toString ();
  r.frequency = qint64 (o.value ("f").toDouble ());
  r.snr = o.value ("rp").toInt ();
  r.time = qint64 (o.value ("t").toDouble ());
  r.receiver_dxcc = o.value ("ra").toInt ();
  if (r.receiver.isEmpty ()) return;
  if (!r.time) r.time = QDateTime::currentSecsSinceEpoch ();
  Q_EMIT report (r);
}
