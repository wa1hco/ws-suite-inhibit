// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// Dial link for WS: one WS instance follows the dial of another (V follows H).
//
// For H/V EME with two WS instances on two receivers (two slices of one
// Flex, two radios, two transverters): only the H instance runs Doppler
// tracking, and the V receiver has to sit on the same frequency. Without
// this the operator tunes both by hand at every QSY (N1AV 2026-12-28: turns
// Doppler off on H, A=B on the Maestro, retunes, Doppler on again).
//
// Decode > "Send my dial to other WS instances" makes a WS announce the Rx
// dial its rig reports (Doppler correction included), on every change and
// every 2 s. Decode > "Follow the dial of another WS instance" makes a WS
// set its own rig to the dial of the instance picked there. A follower never
// sends, so two instances cannot chase each other.
//
// Local multicast like TxLink (same group, own port so the bridges never see
// it), TTL 1:
//     "N6NU-DIALLINK/1 <id> DIAL <Hz> <name>"
#ifndef WS_DIAL_LINK_HPP__
#define WS_DIAL_LINK_HPP__

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

class QTimer;
class QUdpSocket;

class WsDialLink final
  : public QObject
{
public:
  explicit WsDialLink (QString const& name, QObject * parent = nullptr);

  bool start ();                          // bind + join the group; false = not available
  void setSending (bool on);              // announce our dial
  void setDial (quint64 hz);              // our rig's Rx dial now (sent if sending)
  QStringList senders ();                 // names heard sending in the last 10 s
  QString name () const {return name_;}

  // A sender announced its dial (who = its name, spaces as '_').
  std::function<void (QString const& who, quint64 hz)> onDial;

private:
  void announce ();
  void readPending ();

  QString name_;
  QString id_;                            // unique per process: our own messages are ignored
  QUdpSocket * sock_ {nullptr};
  QTimer * tick_ {nullptr};
  bool sending_ {false};
  quint64 dial_ {0};
  QHash<QString, QElapsedTimer> heard_;   // sender name -> last heard
};

#endif
