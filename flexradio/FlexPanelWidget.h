// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// The FlexRadio panel: the radio, the followed slice, its antenna, transmit
// state and meters, Power Genius XL / Tuner Genius XL. Two forms of the same
// panel, full (FlexPanelFull.ui) and compact (FlexPanelCompact.ui), switched
// with setCompact(), and mini (setMini(): the header and the TX state only).
// The operator picks one in the panel's own top row (Full / Compact / Mini). Every state is a chip: a QLabel whose dynamic property
// "chip" (good / accent / warn / danger / neutral) the panel's own style sheet
// colours, light or dark after the palette - no per-widget style sheets.
// Step 1 (docs/design-radio-control-panel.md): read-only, every control off.
// C++11 header: WS-MAP's own sources include it.
#ifndef FLEXPANELWIDGET_H
#define FLEXPANELWIDGET_H

#include <QString>
#include <QStringList>
#include <QWidget>

#include "FlexPanelState.h"

class FlexPanelWidget : public QWidget
{
  Q_OBJECT
public:
  explicit FlexPanelWidget(QWidget* parent = nullptr);
  ~FlexPanelWidget() override;

  void setCompact(bool compact);
  bool isCompact() const;
  // Mini: radio, slice, TX slice and the TX state - nothing to set.
  // setCompact() leaves it.
  void setMini();
  bool isMini() const;

  void setInstanceLabel(const QString& text);   // "WS-MAP 1"
  void setState(const FlexPanelState& state);
  // The application's input is not a FlexRadio: one line instead of a form.
  void setNoRadio(const QString& why);
  // The Antenna Genius port this radio is on (read-only in step 1); hidden
  // when there is no AG. `mode` is how the port picks its band/antenna as
  // shown ("Follows Flex", "Manual", with " · auto" when the AG chooses the
  // antenna), `antenna` the port's current antenna name.
  // `autoMode`: the port picks its antenna itself (AG AUTO) - no choice here.
  void setAntennaGenius(bool shown, int port, const QString& mode, const QString& antenna,
                        const QStringList& antennas, bool autoMode = false);

  // The panel's style sheet, light or dark, for another radio's panel in the
  // same window (WS-MAP's SDRplay panel) to look the same.
  static QString styleSheetFor(bool dark);

  // Whether the application as a whole is dark: WS styles it dark with an
  // application style sheet (qdarkstyle), WS-MAP with a palette. Never ask a
  // widget's own palette for this: a widget that styles itself wins over both
  // there, so it would keep seeing its own colours instead of the program's.
  static bool applicationIsDark();

signals:
  // Step 2, where the input allows it (FlexPanelState::dialEditable,
  // canCalibrate): a new dial typed into the Frequency field, Enter; and
  // the Calibrate H/V button.
  void frequencyRequested(quint64 hz);
  void calibrateRequested();
  // A receiver's RF gain changed in the panel: 0 = H, 1 = V.
  void gainRequested(int receiver, int db);
  // Step 2 controls (FlexPanelState::controlsEditable): what the operator
  // changed in the panel. State updates from the radio never emit these.
  void antennaRequested(const QString& antenna);   // RX + TX of the slice
  void filterRequested(int hz);                    // receive filter: 0 to hz
  void rfPowerRequested(int percent);
  void tunePowerRequested(int percent);
  void tuneRequested(bool on);
  void ampOperateRequested(bool operate);           // PG XL operate / standby
  void tunerBypassRequested(bool bypass);           // TG XL bypass / operate
  void tunerAutotuneRequested();
  void agAntennaRequested(const QString& antenna);  // the Antenna Genius port's antenna
  void sliceChoiceRequested(const QString& key);     // FlexPanelState::sliceChoiceKeys
  void createOwnSliceRequested();                    // "Create WS slice"
  void makeTxRequested();                            // "Make TX": the driven slice takes the TX flag
  void viewRequested(int view);                      // the top row's box: 0 full, 1 compact, 2 mini

protected:
  void changeEvent(QEvent* e) override;         // palette/style change: restyle light/dark
  void showEvent(QShowEvent* e) override;       // opening the panel: double-check the theme

private:
  struct Impl;
  Impl* d;
};

#endif // FLEXPANELWIDGET_H
