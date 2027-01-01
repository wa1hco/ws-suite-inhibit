// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// WS's FlexRadio rig runs its driver on the transceiver thread, deep inside
// the rig control; the Radio window lives on the GUI thread. This one
// process-wide object carries the panel snapshots between them, so neither
// the rig factory nor Configuration has to know about the panel.
// C++11, no driver types.
#ifndef FLEXPANELRELAY_H
#define FLEXPANELRELAY_H

#include <atomic>

#include <QObject>
#include <QString>
#include <QVariant>

#include "FlexPanelState.h"

class FlexPanelRelay : public QObject
{
  Q_OBJECT
public:
  static FlexPanelRelay* instance();

  // Any thread: the rig's latest snapshot / that there is no radio (rig
  // closed, or it could not open: why).
  void publish(const FlexPanelState& state) { emit state_changed(state); }
  void publishNoRadio(const QString& why) { emit no_radio(why); }
  // GUI thread: an operator's request from the panel, for the rig.
  // what: "antenna", "filter", "rfpower", "tunepower", "tune", "amp_operate",
  // "tuner_bypass", "tuner_autotune".
  void request(const QString& what, const QVariant& value = QVariant()) { emit requested(what, value); }
  // GUI thread sets, transceiver thread reads: the rig frequency WS's own
  // slice starts on when the rig opens (WS's last dial). 0 = the driver's
  // default, 14.074 MHz.
  void setStartHz(quint64 hz) { start_hz_.store(hz); }
  quint64 startHz() const { return start_hz_.load(); }
  // The same for the slice's receive filter: its upper edge in Hz.
  void setFilterHz(int hz) { filter_hz_.store(hz); }
  int filterHz() const { return filter_hz_.load(); }

signals:
  void state_changed(const FlexPanelState& state);
  void no_radio(const QString& why);
  void requested(const QString& what, const QVariant& value);

private:
  FlexPanelRelay();
  std::atomic<quint64> start_hz_ {0};
  std::atomic<int> filter_hz_ {3100};
};

#endif // FLEXPANELRELAY_H
