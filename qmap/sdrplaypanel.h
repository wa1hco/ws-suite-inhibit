// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// WS-MAP's Radio panel for the built-in SDRplay input (View > Radio panel):
// the RSP, where it listens, its gain (LNA state, IF gain reduction, IF AGC)
// applied at once, the level of the stream and the API's overload flag. In
// the Radio window in place of the FlexRadio panel, styled like it.
// C++11 header: WS-MAP's own sources include it.
#ifndef SDRPLAYPANEL_H
#define SDRPLAYPANEL_H

#include <QString>
#include <QWidget>

class QCheckBox;
class QLabel;
class QProgressBar;
class QSpinBox;
class QTimer;
class SdrplayInput;

class SdrplayPanel : public QWidget
{
  Q_OBJECT
public:
  explicit SdrplayPanel(SdrplayInput* input, QWidget* parent = nullptr);

  // WS-MAP's dial and the frequency the RSP is tuned for it: the same, or
  // dial - Fadd behind a transverter.
  void setTuning(qint64 dialHz, qint64 sdrHz);
  // The gain WS-MAP starts with (before the RSP reports its own).
  void setGain(bool agc, int ifGainReductionDb, int lnaState);

signals:
  // A control changed: apply and keep (sdrplay_agc / _gr / _lna).
  void gainRequested(bool agc, int ifGainReductionDb, int lnaState);

protected:
  void changeEvent(QEvent* e) override;
  void showEvent(QShowEvent* e) override;

private:
  void restyle();
  void onDevice(const QString& name);
  void onStatus(const QString& text);
  void onTuned(quint64 windowCentreHz, quint64 loHz);
  void onGainApplied(bool agc, int grDb, int lnaState, int lnaStates);
  void showGain(bool agc, int grDb, int lnaState);
  void poll();
  void request();
  void updateWindowLine();
  void setChip(const char* kind, const QString& text);

  SdrplayInput* m_input;
  QLabel* m_title;
  QLabel* m_chip;
  QLabel* m_freq;
  QLabel* m_window;
  QSpinBox* m_lna;
  QLabel* m_lnaInfo;
  QSpinBox* m_gr;
  QCheckBox* m_agc;
  QLabel* m_gain;
  QProgressBar* m_bar;
  QLabel* m_level;
  QLabel* m_status;
  QTimer* m_poll;
  bool m_restyling = false;
  bool m_open = false;
  bool m_agcOn = false;
  int m_wantLna = 0;   // the LNA state chosen; the box shows the one the band allows
  qint64 m_dialHz = 0;
  qint64 m_sdrHz = 0;
  quint64 m_windowHz = 0;
  quint64 m_loHz = 0;
  qint64 m_overloadUntilMs = 0;
  double m_peakHold = -200.0;
  qint64 m_peakHoldMs = 0;
};

#endif // SDRPLAYPANEL_H
