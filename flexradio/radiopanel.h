// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// The Radio window of WS-MAP and EME65 (View > Radio panel): the FlexRadio
// panel (FlexPanelWidget) in a window of its own, like the Band Map.
// Full, compact (the default) or mini, picked in the panel's own top row;
// position, view and "was open" kept in the [RadioPanel] settings group.
#ifndef RADIOPANEL_H
#define RADIOPANEL_H

#include <QDialog>
#include <QString>

#include "FlexPanelState.h"

class AntennaGenius;
class QUdpSocket;
class FlexPanelWidget;
class QTimer;

class RadioPanel : public QDialog
{
  Q_OBJECT
public:
  explicit RadioPanel(QString const& settings_filename, QWidget* parent = nullptr);
  ~RadioPanel() override;

  void setState(const FlexPanelState& state);
  void setNoRadio(const QString& why);         // the input is not a FlexRadio
  void setInstanceLabel(const QString& text);  // "WS-MAP 1", "EME65"
  void setCompact(bool compact);   // also leaves mini
  void setMini();
  // The Antenna Genius ("host" or "host:port", empty = none), read-only.
  void setAntennaGeniusAddress(const QString& address);
  // Find the Antenna Genius on the LAN (its UDP 9007 broadcast) and use the
  // first one heard; WS needs no setting for it.
  void findAntennaGenius();
  bool isCompact() const;
  // Another radio's panel (the SDRplay's) in place of the FlexRadio one. The
  // window owns it from here.
  void setRadioWidget(QWidget* panel);
  void saveSettings();
  void markShutdown() { m_shuttingDown = true; }

signals:
  void frequencyRequested(quint64 hz);   // from the panel (step 2)
  void calibrateRequested();
  void gainRequested(int receiver, int db);
  void antennaRequested(const QString& antenna);
  void filterRequested(int hz);
  void rfPowerRequested(int percent);
  void tunePowerRequested(int percent);
  void tuneRequested(bool on);
  void ampOperateRequested(bool operate);
  void tunerBypassRequested(bool bypass);
  void tunerAutotuneRequested();
  void sliceChoiceRequested(const QString& key);
  void createOwnSliceRequested();
  void makeTxRequested();

protected:
  bool eventFilter(QObject* watched, QEvent* e) override;
  void showEvent(QShowEvent* e) override;
  void closeEvent(QCloseEvent* e) override;
  void moveEvent(QMoveEvent* e) override;

private:
  void loadSettings();
  void updateAntennaGenius();

  QString m_settings_filename;
  FlexPanelWidget* m_panel = nullptr;
  AntennaGenius* m_ag = nullptr;
  FlexPanelState m_state;
  QUdpSocket* m_agDiscovery = nullptr;
  int m_agPort = 0;                  // the AG port this radio is on (0 = none)
  QString m_agOther;                 // the other AG port, for the "other receiver" line
  QString m_agNotice;                // the answer to the last AG request
  bool m_agNoticeRefused = false;
  qint64 m_agNoticeMs = 0;
  QTimer* m_geometrySaveTimer = nullptr;
  bool m_wasOpen = false;
  bool m_compact = true;
  bool m_mini = false;
  bool m_shuttingDown = false;
};

#endif // RADIOPANEL_H
