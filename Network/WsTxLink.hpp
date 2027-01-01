// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// TxLink for WS: "one Tx at a time" between WS instances, and WS's own Tx
// state for the N6NU SDR bridges.
//
// Two WS instances that key one radio (H and V pol for EME, VK2CMP 12-26)
// both transmit when Enable Tx is on in both: the operator moves to the
// other WS and forgets the first. With Decode > "One Tx at a time with other
// WS instances" ticked, turning Enable Tx on here sends ARM, and every other
// WS with the item ticked turns its own Enable Tx off. A transmission that is
// already running finishes; nothing is cut off mid-message. And while any
// other TxLink sender (WS or bridge) reports TX, this WS starts no new
// transmission: without that, a WS armed in the middle of the other one's
// transmission makes a late start and both key the radio until the period
// ends (tested 12-27 on the FLEX-6400, where the radio refused the second).
//
// Same multicast group and message format as the bridges' TxLink
// (bridge-core/TxLink.cpp in n6nu/sdr-bridges), TTL 1:
//     "N6NU-TXLINK/1 <id> TX|RX|ARM <name>"
// Bridges act on TX / RX only and ignore ARM. While WS transmits it repeats
// TX every second, so a bridge with "Pause RX when another bridge transmits"
// pauses on WS's own keying too, without the WSJT-X UDP status.
#ifndef WS_TX_LINK_HPP__
#define WS_TX_LINK_HPP__

#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QString>

#include <functional>

class QTimer;
class QUdpSocket;

class WsTxLink final
  : public QObject
{
public:
  explicit WsTxLink (QString const& name, QObject * parent = nullptr);
  ~WsTxLink () override;

  bool start ();                  // bind + join the group; false = not available
  void setLocalTx (bool on);      // WS transmitting now
  void arm ();                    // Enable Tx was turned on here
  QString keyedPeer ();           // name of another sender now in TX, empty = none

  // Another WS turned its Enable Tx on (who = its name).
  std::function<void (QString const& who)> onPeerArmed;

private:
  void announce (QByteArray const& state);
  void readPending ();

  QString name_;
  QString id_;                    // unique per process: our own messages are ignored
  QUdpSocket * sock_ {nullptr};
  QTimer * tick_ {nullptr};
  bool local_tx_ {false};
  QHash<QString, QElapsedTimer> keyed_;   // other senders in TX -> last heard
  QHash<QString, QString> keyed_names_;
};

#endif
