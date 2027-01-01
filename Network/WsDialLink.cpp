// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "WsDialLink.hpp"

#include <QAbstractSocket>
#include <QByteArray>
#include <QCoreApplication>
#include <QHostAddress>
#include <QList>
#include <QNetworkInterface>
#include <QTimer>
#include <QUdpSocket>
#include <QUuid>
#include <QVariant>

#include <cstdio>

namespace
{
  QHostAddress const kGroup {QStringLiteral ("239.255.27.37")};
  quint16 const kPort {52738};
  int const kRepeatMs {2000};             // a sender repeats its dial
  qint64 const kHeardMs {10000};          // senders() lists those heard this recently
  QByteArray const kMagic {"N6NU-DIALLINK/1"};
}

WsDialLink::WsDialLink (QString const& name, QObject * parent)
  : QObject {parent}
  , name_ {name.isEmpty () ? QCoreApplication::applicationName () : name}
  , id_ {QUuid::createUuid ().toString (QUuid::Id128).left (12)}
{
  name_.replace (' ', '_');
  tick_ = new QTimer {this};
  tick_->setInterval (kRepeatMs);
  connect (tick_, &QTimer::timeout, this, [this] {
      if (sending_) announce ();
    });
}

bool WsDialLink::start ()
{
  if (sock_) return true;
  sock_ = new QUdpSocket {this};
  if (!sock_->bind (QHostAddress::AnyIPv4, kPort,
                    QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint))
    {
      std::fprintf (stderr, "[DialLink] bind UDP %u failed: %s\n", unsigned (kPort),
                    sock_->errorString ().toUtf8 ().constData ());
      delete sock_;
      sock_ = nullptr;
      return false;
    }
  sock_->setSocketOption (QAbstractSocket::MulticastTtlOption, 1);
  sock_->setSocketOption (QAbstractSocket::MulticastLoopbackOption, 1);
  int joined = sock_->joinMulticastGroup (kGroup) ? 1 : 0;
  for (QNetworkInterface const& ifc : QNetworkInterface::allInterfaces ())
    {
      auto const f = ifc.flags ();
      if (!(f & QNetworkInterface::IsUp) || !(f & QNetworkInterface::IsRunning)
          || !(f & QNetworkInterface::CanMulticast))
        continue;
      if (sock_->joinMulticastGroup (kGroup, ifc)) ++joined;
    }
  connect (sock_, &QUdpSocket::readyRead, this, [this] { readPending (); });
  tick_->start ();
  std::fprintf (stderr, "[DialLink] %s on %s:%u (%d interface%s)\n", name_.toUtf8 ().constData (),
                kGroup.toString ().toUtf8 ().constData (), unsigned (kPort), joined,
                joined == 1 ? "" : "s");
  return true;
}

void WsDialLink::setSending (bool on)
{
  sending_ = on;
  if (on) announce ();
}

void WsDialLink::setDial (quint64 hz)
{
  if (hz == dial_) return;
  dial_ = hz;
  if (sending_) announce ();
}

QStringList WsDialLink::senders ()
{
  QStringList out;
  for (auto it = heard_.begin (); it != heard_.end ();)
    {
      if (it.value ().elapsed () > kHeardMs)
        {
          it = heard_.erase (it);
        }
      else
        {
          out << it.key ();
          ++it;
        }
    }
  out.sort ();
  return out;
}

void WsDialLink::announce ()
{
  if (!sock_ || !dial_) return;
  QByteArray const msg = kMagic + ' ' + id_.toLatin1 () + " DIAL "
    + QByteArray::number (dial_) + ' ' + name_.toUtf8 ();
  sock_->writeDatagram (msg, kGroup, kPort);
}

void WsDialLink::readPending ()
{
  while (sock_ && sock_->hasPendingDatagrams ())
    {
      QByteArray buf;
      buf.resize (int (sock_->pendingDatagramSize ()));
      sock_->readDatagram (buf.data (), buf.size ());
      QList<QByteArray> const p = buf.split (' ');
      if (p.size () < 5 || p[0] != kMagic || p[2] != "DIAL") continue;
      if (QString::fromLatin1 (p[1]) == id_) continue;   // our own, looped back
      bool ok = false;
      quint64 const hz = p[3].toULongLong (&ok);
      if (!ok || !hz) continue;
      QString const who = QString::fromUtf8 (p[4]);
      heard_[who].start ();
      if (onDial) onDial (who, hz);
    }
}
