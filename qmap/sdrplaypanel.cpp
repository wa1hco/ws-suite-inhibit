// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "sdrplaypanel.h"

#include <QCheckBox>
#include <QDateTime>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "FlexPanelWidget.h"
#include "sdrplayinput.h"
#include "sdrwindow.h"

namespace {

constexpr double kFloorDbfs = -100.0;   // the bar's left end

void repolish(QWidget* w)
{
  w->style()->unpolish(w);
  w->style()->polish(w);
}

// WS's dial format: 144.125 000
QString wsFrequency(qint64 hz)
{
  if (hz <= 0) return QStringLiteral("-");
  return QString("%1.%2 %3").arg(hz / 1000000).arg((hz / 1000) % 1000, 3, 10, QChar('0'))
                            .arg(hz % 1000, 3, 10, QChar('0'));
}

QString mhz3(double hz) { return QString::number(hz / 1e6, 'f', 3); }

QLabel* muted(const QString& text = QString())
{
  auto* l = new QLabel(text);
  l->setProperty("role", "muted");
  return l;
}

}  // namespace

SdrplayPanel::SdrplayPanel(SdrplayInput* input, QWidget* parent)
  : QWidget {parent}
  , m_input {input}
{
  setObjectName("SdrplayPanel");
  setAttribute(Qt::WA_StyledBackground, true);

  auto* outer = new QVBoxLayout {this};
  outer->setContentsMargins(12, 10, 12, 12);
  outer->setSpacing(6);

  // The RSP and whether it streams.
  auto* head = new QHBoxLayout;
  m_title = new QLabel(tr("SDRplay"));
  m_title->setProperty("role", "title");
  m_chip = new QLabel;
  m_chip->setProperty("chip", "neutral");
  head->addWidget(m_title);
  head->addStretch(1);
  head->addWidget(m_chip);
  outer->addLayout(head);

  // Where it listens.
  m_freq = new QLabel(QStringLiteral("-"));
  m_freq->setProperty("role", "freq");
  m_freq->setToolTip(tr("WS-MAP's dial (Frequency menu, or WS's with Follow WS)"));
  outer->addWidget(m_freq);
  m_window = muted();
  m_window->setWordWrap(true);   // behind a transverter it names both frequencies
  m_window->setToolTip(tr("<html><head/><body><p>The 192 kHz decode window, and the RSP's own LO (zero-IF, below the window so its DC "
                          "spike stays out)</p></body></html>"));
  outer->addWidget(m_window);

  // Gain.
  auto* gainBox = new QGroupBox(tr("Gain"));
  auto* grid = new QGridLayout {gainBox};
  grid->setHorizontalSpacing(8);
  grid->setVerticalSpacing(6);
  m_lna = new QSpinBox;
  m_lna->setRange(0, 27);
  m_lna->setKeyboardTracking(false);
  m_lna->setToolTip(tr("<html><head/><body><p>Front-end gain step: 0 = most gain. How many steps there are depends on the RSP and the "
                       "frequency; a higher one is lowered to the highest the band has.</p></body></html>"));
  m_lnaInfo = muted();
  m_gr = new QSpinBox;
  m_gr->setRange(20, 59);
  m_gr->setSuffix(tr(" dB"));
  m_gr->setKeyboardTracking(false);
  m_gr->setToolTip(tr("IF gain reduction while the AGC is off: 20 dB = most gain, 59 dB = least"));
  m_agc = new QCheckBox(tr("IF AGC"));
  m_agc->setToolTip(tr("<html><head/><body><p>The API's IF AGC (50 Hz). Best off for FT8: every period starts with all stations keying "
                       "up, the AGC backs off and the noise floor jumps each period.</p></body></html>"));
  m_gain = muted();
  m_gain->setToolTip(tr("The total gain the SDRplay API reports for these settings"));
  grid->addWidget(new QLabel(tr("LNA state")), 0, 0);
  grid->addWidget(m_lna, 0, 1);
  grid->addWidget(m_lnaInfo, 0, 2, 1, 2);
  grid->addWidget(new QLabel(tr("IF gain reduction")), 1, 0);
  grid->addWidget(m_gr, 1, 1);
  grid->addWidget(m_agc, 1, 2);
  grid->addWidget(new QLabel(tr("System gain")), 2, 0);
  grid->addWidget(m_gain, 2, 1, 1, 3);
  grid->setColumnStretch(3, 1);
  outer->addWidget(gainBox);

  // Level.
  auto* levelBox = new QGroupBox(tr("Level"));
  auto* lv = new QVBoxLayout {levelBox};
  lv->setSpacing(6);
  m_bar = new QProgressBar;
  m_bar->setRange(0, int(-kFloorDbfs));
  m_bar->setTextVisible(false);
  m_bar->setToolTip(tr("RMS level of the RSP's whole stream (960 kHz), in dB below full scale"));
  m_level = new QLabel(QStringLiteral("-"));
  auto* hint = muted(tr("Raise the gain until the band noise lifts the waterfall floor a few dB; more only costs "
                        "headroom. On an overload, raise the IF gain reduction or the LNA state."));
  hint->setWordWrap(true);
  lv->addWidget(m_bar);
  lv->addWidget(m_level);
  lv->addWidget(hint);
  outer->addWidget(levelBox);

  m_status = muted();
  m_status->setWordWrap(true);
  outer->addWidget(m_status);
  setFixedWidth(400);   // the window does not jump as the readings change

  // A band with fewer LNA states lowers the one shown, not the one chosen:
  // only the LNA box itself changes that.
  connect(m_lna, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) { m_wantLna = v; request(); });
  connect(m_gr, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) { request(); });
  connect(m_agc, &QCheckBox::toggled, this, [this](bool on) { m_gr->setEnabled(!on); request(); });

  if (m_input) {
    connect(m_input, &SdrplayInput::deviceChanged, this, &SdrplayPanel::onDevice);
    connect(m_input, &SdrplayInput::status, this, &SdrplayPanel::onStatus);
    connect(m_input, &SdrplayInput::tuned, this, &SdrplayPanel::onTuned);
    connect(m_input, &SdrplayInput::gainApplied, this, &SdrplayPanel::onGainApplied);
  }
  m_poll = new QTimer {this};
  m_poll->setInterval(250);
  connect(m_poll, &QTimer::timeout, this, &SdrplayPanel::poll);
  m_poll->start();

  setChip("neutral", tr("Not open"));
  restyle();
}

void SdrplayPanel::setTuning(qint64 dialHz, qint64 sdrHz)
{
  m_dialHz = dialHz;
  m_sdrHz = sdrHz;
  m_freq->setText(wsFrequency(dialHz) + QStringLiteral(" MHz"));
  updateWindowLine();
}

void SdrplayPanel::setGain(bool agc, int ifGainReductionDb, int lnaState)
{
  m_wantLna = lnaState;
  showGain(agc, ifGainReductionDb, lnaState);
}

void SdrplayPanel::showGain(bool agc, int ifGainReductionDb, int lnaState)
{
  QSignalBlocker b1 {m_lna}, b2 {m_gr}, b3 {m_agc};
  m_agc->setChecked(agc);
  m_agcOn = agc;
  m_gr->setValue(ifGainReductionDb);
  m_gr->setEnabled(!agc);
  m_lna->setValue(lnaState);
}

void SdrplayPanel::request()
{
  m_agcOn = m_agc->isChecked();
  emit gainRequested(m_agcOn, m_gr->value(), m_wantLna);
}

void SdrplayPanel::onDevice(const QString& name)
{
  m_open = !name.isEmpty();
  m_title->setText(m_open ? name : tr("SDRplay"));
  if (!m_open) {
    setChip("neutral", tr("Not open"));
    m_bar->setValue(0);
    m_level->setText(QStringLiteral("-"));
    m_gain->clear();
  }
}

void SdrplayPanel::onStatus(const QString& text)
{
  QString t = text;
  if (t.startsWith(QLatin1String("SDRplay: "))) t = t.mid(9);
  // The panel shows these itself; keep the line for what it does not.
  if (t.startsWith(QLatin1String("window ")) || t.startsWith(QLatin1String("streaming "))) t.clear();
  m_status->setText(t);
}

void SdrplayPanel::onTuned(quint64 windowCentreHz, quint64 loHz)
{
  m_windowHz = windowCentreHz;
  m_loHz = loHz;
  updateWindowLine();
}

// The window in the dial's terms (a transverter's Fadd added back), the LO in
// the RSP's.
void SdrplayPanel::updateWindowLine()
{
  if (!m_windowHz) { m_window->clear(); return; }
  const double offset = (m_dialHz > 0 && m_sdrHz > 0) ? double(m_dialHz - m_sdrHz) : 0.0;
  const double half = SdrWindow::kOut / 2.0;
  QString t = tr("Window %1 - %2 MHz").arg(mhz3(m_windowHz + offset - half)).arg(mhz3(m_windowHz + offset + half));
  t += offset != 0.0 ? tr("\nRSP on %1 MHz, LO %2 MHz").arg(mhz3(m_windowHz)).arg(mhz3(m_loHz))
                     : tr("  ·  LO %1 MHz").arg(mhz3(m_loHz));
  m_window->setText(t);
}

void SdrplayPanel::onGainApplied(bool agc, int grDb, int lnaState, int lnaStates)
{
  {
    QSignalBlocker b {m_lna};
    m_lna->setMaximum(std::max(0, lnaStates - 1));
  }
  showGain(agc, grDb, lnaState);
  m_lnaInfo->setText(tr("0 - %1 here").arg(std::max(0, lnaStates - 1)));
}

void SdrplayPanel::poll()
{
  if (!m_input || !isVisible()) return;
  const SdrplayInput::Meter m = m_input->takeMeter();
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  if (m.overloadSeen) m_overloadUntilMs = now + 2000;   // long enough to be seen
  if (!m.streaming) {
    if (m_open) onDevice(QString());
    return;
  }
  if (now < m_overloadUntilMs) setChip("danger", tr("Overload"));
  else setChip("good", m_agcOn ? tr("Streaming · AGC") : tr("Streaming"));

  if (m.valid) {
    m_bar->setValue(int(std::lround(std::clamp(m.rmsDbfs - kFloorDbfs, 0.0, -kFloorDbfs))));
    if (m.peakDbfs > m_peakHold || now - m_peakHoldMs > 3000) { m_peakHold = m.peakDbfs; m_peakHoldMs = now; }
    m_level->setText(tr("RMS %1 dBFS  ·  peak %2 dBFS").arg(m.rmsDbfs, 0, 'f', 1).arg(m_peakHold, 0, 'f', 1));
  }
  QString lna = m_lnaInfo->text().section(QStringLiteral("  ·  "), 0, 0);
  if (m.lnaGrDb >= 0) lna += tr("  ·  LNA -%1 dB").arg(m.lnaGrDb);
  m_lnaInfo->setText(lna);
  if (m.grDb >= 0) {
    // With the AGC the IF gain reduction moves: shown here, while the box
    // keeps the fixed one that comes back with the AGC off.
    QString g = tr("%1 dB").arg(m.systemGainDb, 0, 'f', 1);
    if (m_agcOn) g += tr("  ·  AGC at IF -%1 dB").arg(m.grDb);
    m_gain->setText(g);
  }
}

void SdrplayPanel::setChip(const char* kind, const QString& text)
{
  if (m_chip->text() != text) m_chip->setText(text);
  if (m_chip->property("chip").toString() != QLatin1String(kind)) {
    m_chip->setProperty("chip", kind);
    repolish(m_chip);
  }
}

void SdrplayPanel::restyle()
{
  // Never our own palette: our own style sheet wins over the program's there.
  const bool dark = FlexPanelWidget::applicationIsDark();
  m_restyling = true;                       // setStyleSheet sends PaletteChange itself
  setStyleSheet(FlexPanelWidget::styleSheetFor(dark));
  m_restyling = false;
}

void SdrplayPanel::changeEvent(QEvent* e)
{
  QWidget::changeEvent(e);
  if ((e->type() == QEvent::PaletteChange || e->type() == QEvent::StyleChange)
      && !m_restyling) restyle();
}

void SdrplayPanel::showEvent(QShowEvent* e)
{
  QWidget::showEvent(e);
  restyle();
}
