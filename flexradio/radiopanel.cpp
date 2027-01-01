// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "radiopanel.h"
#include "FlexBands.h"

#include <QCoreApplication>
#include <QEvent>
#include <QUdpSocket>
#include <QDateTime>
#include <QHostAddress>

#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>

#include "AntennaGenius.h"
#include "FlexPanelWidget.h"
#include "SettingsGroup.hpp"

RadioPanel::RadioPanel(QString const& settings_filename, QWidget* parent)
  : QDialog {parent}
  , m_settings_filename {settings_filename}
{
  setWindowTitle(tr("Radio"));
  setWindowFlags(Qt::WindowCloseButtonHint | Qt::WindowMinimizeButtonHint);
  setAttribute(Qt::WA_QuitOnClose, false);   // as the Band Map: never keeps the app alive
  QCoreApplication::instance()->installEventFilter(this);   // see eventFilter()
  auto* layout = new QVBoxLayout {this};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSizeConstraint(QLayout::SetFixedSize);   // the window is the size of the form shown
  m_panel = new FlexPanelWidget {this};
  layout->addWidget(m_panel);
  connect(m_panel, &FlexPanelWidget::frequencyRequested, this, &RadioPanel::frequencyRequested);
  connect(m_panel, &FlexPanelWidget::calibrateRequested, this, &RadioPanel::calibrateRequested);
  connect(m_panel, &FlexPanelWidget::gainRequested, this, &RadioPanel::gainRequested);
  connect(m_panel, &FlexPanelWidget::antennaRequested, this, &RadioPanel::antennaRequested);
  connect(m_panel, &FlexPanelWidget::filterRequested, this, &RadioPanel::filterRequested);
  connect(m_panel, &FlexPanelWidget::rfPowerRequested, this, &RadioPanel::rfPowerRequested);
  connect(m_panel, &FlexPanelWidget::tunePowerRequested, this, &RadioPanel::tunePowerRequested);
  connect(m_panel, &FlexPanelWidget::tuneRequested, this, &RadioPanel::tuneRequested);
  connect(m_panel, &FlexPanelWidget::ampOperateRequested, this, &RadioPanel::ampOperateRequested);
  connect(m_panel, &FlexPanelWidget::tunerBypassRequested, this, &RadioPanel::tunerBypassRequested);
  connect(m_panel, &FlexPanelWidget::tunerAutotuneRequested, this, &RadioPanel::tunerAutotuneRequested);
  connect(m_panel, &FlexPanelWidget::sliceChoiceRequested, this, &RadioPanel::sliceChoiceRequested);
  connect(m_panel, &FlexPanelWidget::createOwnSliceRequested, this, &RadioPanel::createOwnSliceRequested);
  connect(m_panel, &FlexPanelWidget::makeTxRequested, this, &RadioPanel::makeTxRequested);
  // The view picked in the panel's top row
  connect(m_panel, &FlexPanelWidget::viewRequested, this, [this](int view) {
    if (view == 2) setMini(); else setCompact(view == 1);
  });
  // The AG antenna: this window owns the AG connection, so it does it itself
  connect(m_panel, &FlexPanelWidget::agAntennaRequested, this, [this](const QString& name) {
    QString why;
    bool ok = false;
    if (m_ag && m_ag->isUp() && m_agPort)
      for (auto const& a : m_ag->antennas())
        if (m_ag->antennaName(a.n) == name) { ok = m_ag->selectAntenna(m_agPort, a.n, true, &why); break; }
    m_agNotice = ok ? tr("AG port %1: %2").arg(m_agPort).arg(name)
                    : tr("AG antenna not changed%1").arg(why.isEmpty() ? QString() : QStringLiteral(": ") + why);
    m_agNoticeRefused = !ok;
    m_agNoticeMs = QDateTime::currentMSecsSinceEpoch();
    setState(m_state);
  });

  loadSettings();
  m_panel->setCompact(m_compact);
  if (m_mini) m_panel->setMini();

  m_geometrySaveTimer = new QTimer {this};
  m_geometrySaveTimer->setSingleShot(true);
  m_geometrySaveTimer->setInterval(1000);
  connect(m_geometrySaveTimer, &QTimer::timeout, this, &RadioPanel::saveSettings);

  if (m_wasOpen) show();
}

RadioPanel::~RadioPanel()
{
  saveSettings();
  // The Antenna Genius client says "disconnected" as it is destroyed, and that
  // updates m_panel. Children go in creation order, m_panel first, so left to
  // the QObject teardown that update lands on a deleted widget: WS-MAP crashed
  // on every exit with an Antenna Genius connected. Let it go while m_panel is
  // still here.
  if (m_ag) {
    m_ag->disconnect(this);
    delete m_ag;
    m_ag = nullptr;
  }
}

void RadioPanel::setState(const FlexPanelState& state)
{
  bool const moved = state.sliceHz != m_state.sliceHz || state.nickname != m_state.nickname;
  m_state = state;
  FlexPanelState shown = state;
  if (!m_agOther.isEmpty()) shown.otherReceivers << m_agOther;   // the other AG port
  if (!m_agNotice.isEmpty() && QDateTime::currentMSecsSinceEpoch() - m_agNoticeMs < 6000 && shown.notice.isEmpty()) {
    shown.notice = m_agNotice;
    shown.noticeRefused = m_agNoticeRefused;
  }
  m_panel->setState(shown);
  if (moved) updateAntennaGenius();
}

void RadioPanel::setAntennaGeniusAddress(const QString& address)
{
  if (m_ag && m_ag->address() == address.trimmed()) return;
  delete m_ag;
  m_ag = nullptr;
  if (!address.trimmed().isEmpty()) {
    m_ag = new AntennaGenius {this};
    connect(m_ag, &AntennaGenius::stateChanged, this, &RadioPanel::updateAntennaGenius);
    connect(m_ag, &AntennaGenius::connectedChanged, this, &RadioPanel::updateAntennaGenius);
    m_ag->setAddress(address.trimmed());
    m_ag->start();
  }
  updateAntennaGenius();
}

void RadioPanel::findAntennaGenius()
{
  if (m_agDiscovery) return;
  m_agDiscovery = new QUdpSocket {this};
  connect(m_agDiscovery, &QUdpSocket::readyRead, this, [this] {
    while (m_agDiscovery && m_agDiscovery->hasPendingDatagrams()) {
      QByteArray d;
      d.resize(int(m_agDiscovery->pendingDatagramSize()));
      QHostAddress from;
      m_agDiscovery->readDatagram(d.data(), d.size(), &from);
      // "AG ip=192.168.0.135 port=9007 v=4.1.19 serial=... name=... ports=2 antennas=8 ..."
      QString const text = QString::fromLatin1(d).trimmed();
      if (!text.startsWith(QLatin1String("AG "))) continue;
      QString ip = from.toString(), port = QStringLiteral("9007");
      for (auto const& kv : text.split(QLatin1Char(' '))) {
        if (kv.startsWith(QLatin1String("ip="))) ip = kv.mid(3);
        else if (kv.startsWith(QLatin1String("port="))) port = kv.mid(5);
      }
      if (ip.startsWith(QLatin1String("::ffff:"))) ip = ip.mid(7);
      setAntennaGeniusAddress(ip + QLatin1Char(':') + port);
      m_agDiscovery->close();          // the first one heard; one AG per station
      m_agDiscovery->deleteLater();
      m_agDiscovery = nullptr;
      return;
    }
  });
  m_agDiscovery->bind(QHostAddress::AnyIPv4, 9007, QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint);
}

// The AG port this radio is on: the radio's nickname, and of two such ports
// (one radio on both, two SCUs) the one tuned nearest the followed slice.
void RadioPanel::updateAntennaGenius()
{
  if (!m_ag || !m_ag->isUp()) { m_panel->setAntennaGenius(false, 0, QString(), QString(), QStringList()); return; }
  int best = 0;
  double bestDiff = 1e12;
  for (int p = 1; p <= 2; ++p) {
    auto const& port = m_ag->port(p);
    if (!port.known || port.nickname.compare(m_state.nickname, Qt::CaseInsensitive)) continue;
    double const diff = qAbs(port.freqMHz - m_state.sliceHz / 1e6);
    if (diff < bestDiff) { bestDiff = diff; best = p; }
  }
  if (!best) {
    // No port names this radio (the AG's ports in MANUAL carry no nickname):
    // the port on the slice's band, by the AG's band names ("20m" / "20").
    auto const norm = [](QString n) {
      n = n.trimmed().toLower();
      if (n.endsWith(QLatin1Char('m'))) n.chop(1);
      return n;
    };
    if (auto const* band = flexbands::bandFor(m_state.sliceHz)) {
      QString const want = norm(QString::fromLatin1(band->name));
      for (int p = 1; p <= 2 && !best; ++p) {
        auto const& port = m_ag->port(p);
        if (port.known && port.band && norm(m_ag->bandName(port.band)) == want) best = p;
      }
    }
  }
  m_agPort = best;
  // the other port, shown only: its antenna and whether the AG picks it
  m_agOther.clear();
  for (int p = 1; p <= 2 && best; ++p) {
    if (p == best) continue;
    auto const& o = m_ag->port(p);
    if (!o.known) continue;
    int const a = o.txant ? o.txant : o.rxant;
    m_agOther = tr("AG port %1: %2%3").arg(p).arg(a ? m_ag->antennaName(a) : QStringLiteral("-"))
                  .arg(o.autoMode ? tr(" (auto)") : QString());
  }
  if (!best) { m_panel->setAntennaGenius(false, 0, QString(), QString(), QStringList()); return; }
  auto const& port = m_ag->port(best);
  QStringList names;
  for (auto const& a : m_ag->antennas()) names << m_ag->antennaName(a.n);
  int const ant = port.txant ? port.txant : port.rxant;
  // source: where the port's band comes from (FLEX = the radio); auto: the AG
  // picks the antenna from its band map.
  QString mode = port.source.compare("FLEX", Qt::CaseInsensitive) == 0 ? tr("Follows Flex")
               : port.source.isEmpty() ? tr("Manual")
               : port.source.left(1).toUpper() + port.source.mid(1).toLower();
  if (port.autoMode) mode += tr(" · auto");
  m_panel->setAntennaGenius(true, best, mode, ant ? m_ag->antennaName(ant) : QString(), names, port.autoMode);
}
void RadioPanel::setNoRadio(const QString& why) { m_panel->setNoRadio(why); }
void RadioPanel::setRadioWidget(QWidget* panel)
{
  if (!panel) return;
  m_panel->hide();
  panel->setParent(this);
  layout()->addWidget(panel);
  panel->show();
}
void RadioPanel::setInstanceLabel(const QString& text)
{
  m_panel->setInstanceLabel(text);
  setWindowTitle(tr("Radio - %1").arg(text));
}

void RadioPanel::setCompact(bool compact)
{
  m_compact = compact;
  m_mini = false;
  m_panel->setCompact(compact);
  saveSettings();
}

void RadioPanel::setMini()
{
  m_mini = true;
  m_panel->setMini();
  saveSettings();
}

bool RadioPanel::isCompact() const { return m_compact; }

void RadioPanel::loadSettings()
{
  QSettings settings(m_settings_filename, QSettings::IniFormat);
  SettingsGroup g(&settings, "RadioPanel");
  restoreGeometry(settings.value("geometry").toByteArray());
  m_wasOpen = settings.value("WasOpen", false).toBool();
  m_compact = settings.value("Compact", true).toBool();
  m_mini = settings.value("Mini", false).toBool();
}

void RadioPanel::saveSettings()
{
  QSettings settings(m_settings_filename, QSettings::IniFormat);
  SettingsGroup g(&settings, "RadioPanel");
  settings.setValue("geometry", saveGeometry());
  settings.setValue("WasOpen", m_wasOpen);
  settings.setValue("Compact", m_compact);
  settings.setValue("Mini", m_mini);
}

// Quit (macOS Cmd+Q, log out) closes every window before aboutToQuit: that
// close is not the user's, so "was open" survives it. If the quit is refused
// (a window stays open), the flag is cleared again at the next event loop pass.
bool RadioPanel::eventFilter(QObject* watched, QEvent* e)
{
  if (watched == QCoreApplication::instance() && e->type() == QEvent::Quit && !m_shuttingDown) {
    m_shuttingDown = true;
    QTimer::singleShot(0, this, [this] { m_shuttingDown = false; });
  }
  return QDialog::eventFilter(watched, e);
}

void RadioPanel::showEvent(QShowEvent* e) { m_wasOpen = true; QDialog::showEvent(e); }
void RadioPanel::closeEvent(QCloseEvent* e) { if (!m_shuttingDown) m_wasOpen = false; saveSettings(); QDialog::closeEvent(e); }
void RadioPanel::moveEvent(QMoveEvent* e) { QDialog::moveEvent(e); if (m_geometrySaveTimer && isVisible()) m_geometrySaveTimer->start(); }
