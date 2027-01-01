// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "WsTxLink.hpp"

#include <QAbstractSocket>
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
  quint16 const kPort {52737};
  int const kRepeatMs {1000};             // a keyed sender repeats TX
  qint64 const kExpireMs {3000};          // a sender silent this long counts as unkeyed
  QByteArray const kMagic {"N6NU-TXLINK/1"};
}

WsTxLink::WsTxLink (QString const& name, QObject * parent)
  : QObject {parent}
  , name_ {name.isEmpty () ? QCoreApplication::applicationName () : name}
  , id_ {QUuid::createUuid ().toString (QUuid::Id128).left (12)}
{
  name_.replace (' ', '_');
  tick_ = new QTimer {this};
  tick_->setInterval (kRepeatMs);
  connect (tick_, &QTimer::timeout, this, [this] {
      if (local_tx_) announce ("TX");
    });
}

WsTxLink::~WsTxLink ()
{
  // Closing while keyed: tell the bridges now instead of letting them wait
  // for the 3 s expiry.
  if (local_tx_)
    {
      announce ("RX");
      announce ("RX");
    }
}

bool WsTxLink::start ()
{
  if (sock_) return true;
  sock_ = new QUdpSocket {this};
  if (!sock_->bind (QHostAddress::AnyIPv4, kPort,
                    QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint))
    {
      std::fprintf (stderr, "[TxLink] bind UDP %u failed: %s\n", unsigned (kPort),
                    sock_->errorString ().toUtf8 ().constData ());
      delete sock_;
      sock_ = nullptr;
      return false;
    }
  sock_->setSocketOption (QAbstractSocket::MulticastTtlOption, 1);
  sock_->setSocketOption (QAbstractSocket::MulticastLoopbackOption, 1);
  // Join on every multicast-capable interface (Ethernet + Wi-Fi must not
  // depend on which one Windows calls default), and on the default one.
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
  std::fprintf (stderr, "[TxLink] %s on %s:%u (%d interface%s)\n", name_.toUtf8 ().constData (),
                kGroup.toString ().toUtf8 ().constData (), unsigned (kPort), joined,
                joined == 1 ? "" : "s");
  return true;
}

void WsTxLink::setLocalTx (bool on)
{
  if (on == local_tx_) return;
  local_tx_ = on;
  announce (on ? "TX" : "RX");
  if (!on) announce ("RX");       // a lost unkey would cost the bridges 3 s
}

void WsTxLink::arm ()
{
  announce ("ARM");
}

QString WsTxLink::keyedPeer ()
{
  for (auto it = keyed_.begin (); it != keyed_.end ();)
    {
      if (it.value ().elapsed () > kExpireMs)
        {
          keyed_names_.remove (it.key ());
          it = keyed_.erase (it);
        }
      else
        {
          return keyed_names_.value (it.key ());
        }
    }
  return QString {};
}

void WsTxLink::announce (QByteArray const& state)
{
  if (!sock_) return;
  QByteArray const msg = kMagic + ' ' + id_.toLatin1 () + ' ' + state + ' ' + name_.toUtf8 ();
  sock_->writeDatagram (msg, kGroup, kPort);
}

void WsTxLink::readPending ()
{
  while (sock_ && sock_->hasPendingDatagrams ())
    {
      QByteArray buf;
      buf.resize (int (sock_->pendingDatagramSize ()));
      sock_->readDatagram (buf.data (), buf.size ());
      QList<QByteArray> const p = buf.split (' ');
      if (p.size () < 3 || p[0] != kMagic) continue;
      if (QString::fromLatin1 (p[1]) == id_) continue;   // our own, looped back
      QString const id = QString::fromLatin1 (p[1]);
      QString const who = p.size () > 3 ? QString::fromUtf8 (p[3]) : id;
      if (p[2] == "TX")
        {
          keyed_[id].start ();
          keyed_names_[id] = who;
        }
      else if (p[2] == "RX")
        {
          keyed_.remove (id);
          keyed_names_.remove (id);
        }
      else if (p[2] == "ARM" && onPeerArmed)
        {
          onPeerArmed (who);
        }
    }
}
