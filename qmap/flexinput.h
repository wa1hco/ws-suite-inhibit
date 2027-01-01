// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// WS-MAP's built-in FlexRadio input, in one of two ways:
//  - Follow SmartSDR: attach to the SmartSDR (or Maestro) station - never a GUI
//    client of its own, so it takes no slot and touches no slice, antenna or
//    power - and stream the panadapter holding the followed slice as DAX IQ;
//  - Own panadapter: register as a GUI client "WS-MAP" (one of the radio's
//    client slots), open a panadapter of its own with no slice, and place it by
//    the band table (../flexradio/FlexBands.h) on the band of the followed
//    slice, on that slice's RX antenna.
// The followed slice is the TX-designated one, or a letter: two WS + two
// WS-MAP run as pairs, WS #2 on slice C and its WS-MAP following C.
// Either way the IQ becomes exactly the Linrad datagrams the Flex bridge sends:
// SoundInThread takes them in-process instead of from a UDP socket. The driver
// is the shared ../flexradio (the bridge's own FlexRadioDevice), compiled as
// C++20, which is why this header stays free of it.
#ifndef FLEXINPUT_H
#define FLEXINPUT_H

#include <QHash>
#include <QObject>
#include <QString>

#include "FlexPanelState.h"

class QByteArray;
class QHostAddress;

class FlexInput : public QObject
{
  Q_OBJECT
public:
  // One radio as its UDP 4992 discovery broadcast describes it, for the
  // Setup dialog's input list.
  struct Radio {
    QString ip;            // address to attach to
    QString label;         // "FLEX-8600 "Garage"  192.168.0.155  (SmartSDR: RYZEN)"
    bool    usable;        // a SmartSDR station is connected to it (Follow SmartSDR)
    QString reason;        // why not, when unusable
    bool    freeSlot;      // a GUI client slot is free (Own panadapter)
  };
  // False when the datagram is not a FlexRadio discovery broadcast.
  static bool parseDiscovery(const QByteArray& datagram, const QHostAddress& sender, Radio& out);

  explicit FlexInput(QObject* parent = nullptr);
  ~FlexInput() override;

  enum class Panadapter { FollowSmartSDR, Own };

  // Stream from the radio at `host` (empty = the first one found) at `rateHz`
  // (96000 or 192000). Returns at once; keeps retrying every 5 s while the
  // radio cannot be had (no SmartSDR station to follow, no free client slot),
  // and re-attaches after SmartSDR restarts. `centres` are the user's manual
  // panadapter centres per band name ("20m" -> Hz) for Own; others are Auto.
  // `slice` is the slice letter to follow ("A".."H"), empty = the TX slice.
  void start(const QString& host, int rateHz,
             Panadapter pan = Panadapter::FollowSmartSDR,
             const QHash<QString, quint64>& centres = {},
             const QString& slice = QString());

  // Own panadapter only: put it, and the slice we own, on `hz` - the dial the
  // user picked from WS-MAP's Frequency menu. Standalone there is nothing else
  // to take the band from: no SmartSDR station and no WS. Following SmartSDR's
  // panadapter this does nothing, because then the Flex does have its own dial.
  // Safe before start(): the dial is remembered and applied when the radio opens.
  void setDial(quint64 hz);

  // The slice WS works, "<letter>@<station>" as WS hands it over ("A@RYZEN",
  // WS's own "A@WS"). Following SmartSDR without a slice letter of our own we
  // attach to that station and stream that slice's panadapter, and move with
  // it when WS switches slices. Empty (no WS, no Flex rig, WS waiting) keeps
  // what we have. GUI thread, cheap on every tick: only a change does work.
  void setWsSlice(const QString& letterAtStation);

  // Any thread: copy the oldest pending Linrad datagram into buf and return its
  // size in bytes, or 0 when none is waiting.
  int pop(char* buf, int maxBytes);

signals:
  void status(const QString& text);   // one line for the status bar / log
  // The radio streamed from, e.g. 'FLEX-8600 "Garage"' (empty while not attached).
  void radioChanged(const QString& name);
  // Four times a second, from the driver thread: what the Radio panel shows.
  void panelState(const FlexPanelState& state);
  // The radio would not stream `requestedHz` and sends `actualHz` instead
  // (the FLEX-6400 refuses 192 kHz DAX IQ). WS-MAP sized its DSP for the
  // requested rate before the radio was asked, so it has to restart.
  void rateRefused(int requestedHz, int actualHz);

private:
  struct Impl;
  Impl* d;
};

#endif // FLEXINPUT_H
