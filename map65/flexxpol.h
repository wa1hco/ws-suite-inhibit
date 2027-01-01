// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// EME65's built-in FlexRadio input, made for dual polarization on a radio with
// two SCUs (FLEX-6600 / 6700 / 8600): receiver 1 on the H antenna, receiver 2
// on the V antenna, both on the same frequency, each its own panadapter and
// DAX IQ stream. The two streams are lined up sample for sample by the
// radio's VITA timestamps and leave here as the Linrad datagrams EME65 has
// always read for two polarizations (nrx=+2: X I, X Q, Y I, Y Q per sample,
// int16) -- so Xpol, the polarization search and dPhi work exactly as with a
// Linrad source. Without a V antenna it is one receiver, nrx=+1.
//
// Two ways to share the radio:
//  - own panadapters: EME65 registers as a GUI client of its own ("EME65",
//    one of the radio's client slots) and opens both panadapters on the Wide
//    Graph's center frequency; it removes them when it closes;
//  - attached to SmartSDR: EME65 streams the two panadapters SmartSDR has
//    open (H on the H antenna, V on the V antenna, same center) and follows
//    SmartSDR's tuning. It never keys anything either way.
// The driver is the shared ../flexradio (the Flex bridge's FlexRadioDevice),
// compiled as C++17, which is why this header stays free of it.
#ifndef FLEXXPOL_H
#define FLEXXPOL_H

#include <QObject>
#include <QString>

#include "FlexPanelState.h"

class QByteArray;
class QHostAddress;

class FlexXpolInput : public QObject
{
  Q_OBJECT
public:
  // One radio as its UDP 4992 discovery broadcast describes it, for the
  // Settings radio list.
  struct Radio {
    QString ip;            // address to connect to
    QString label;         // 'FLEX-6400 "N6NU-6400"  192.168.0.168  (in use by: RYZEN)'
    bool    smartSdr;      // a GUI client is on it -- SmartSDR, or a bridge -- to attach to
    bool    freeSlot;      // a GUI client slot is free (own panadapters)
  };
  // False when the datagram is not a FlexRadio discovery broadcast.
  static bool parseDiscovery(const QByteArray& datagram, const QHostAddress& sender, Radio& out);
  // H and V on two ports of ONE SCU of a two-SCU radio (RX_A + XVTA, or
  // RX_B + XVTB): its one converter hears one of them at a time. The warning
  // for Settings and the panel, or empty when the two can be heard at once.
  static QString sameScuWarning(const QString& antH, const QString& antV);

  explicit FlexXpolInput(QObject* parent = nullptr);
  ~FlexXpolInput() override;

  // Stream from the radio at `host` (empty = the first one found) at `rateHz`
  // (96000 or 192000), both receivers centered on `centerHz`. `antH` is
  // receiver 1's antenna (ANT1, ANT2, RX_A, XVTA, ...), `antV` receiver 2's;
  // empty `antV` = one polarization. Returns at once and keeps retrying
  // every 5 s while the radio cannot be had.
  // `attach`: SmartSDR's panadapters instead of our own; `centerHz` then
  // only picks them (the nearest within 2 MHz) and SmartSDR does the tuning.
  void start(const QString& host, int rateHz, quint64 centerHz,
             const QString& antH, const QString& antV, bool attach = false);

  // Any thread: move both receivers to a new center frequency.
  void setCenter(quint64 hz);

  // Any thread: calibrate H against V again after every retune (default
  // on). A retune turns the phase between the two receivers; off, dPhi has
  // to be found again after each one. The calibration at start always runs.
  void setCalibrateOnTune(bool on);

  // Any thread, attached: move SmartSDR's V panadapter onto H's center
  // whenever they differ (default on). Off, V is left out until the
  // operator puts both panadapters on one center.
  void setVFollowsH(bool on);

  // Any thread: line H and V up again now (the Radio panel's button).
  void calibrateNow();

  // Any thread: a receiver's RF gain (0 = H, 1 = V), in dB -- with
  // panadapters of our own; attached, SmartSDR's stay as they are.
  void setGain(int receiver, int db);

  // Any thread: copy the oldest pending Linrad datagram (1416 bytes) into buf
  // and return its size, or 0 when none is waiting.
  int pop(char* buf, int maxBytes);

signals:
  void status(const QString& text);   // one line for the status bar / log
  // Four times a second, from the driver thread: what the Radio panel shows.
  void panelState(const FlexPanelState& state);
  // From the driver thread, on each change: the radio transmits (any client
  // keyed it, or it tunes). EME65 hears its own transmitter then and mutes
  // its receiver, as it does for WS's PTT (N1AV, 2026-11-22).
  void radioKeyed(bool keyed);

private:
  struct Impl;
  Impl* d;
};

#endif // FLEXXPOL_H
