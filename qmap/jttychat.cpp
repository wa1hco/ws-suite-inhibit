#include "jttychat.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QSplitter>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "SettingsGroup.hpp"

namespace {
  constexpr double kChannelHz = 150.0;      // a channel's half width
  constexpr int    kKeepMsgs  = 1000;
  constexpr int    kShowMsgs  = 300;        // rendered per rebuild
  constexpr qint64 kStationMs = 15 * 60 * 1000;   // stations listed while heard within

  QString mhz(double rfHz) { return QString::number(rfHz / 1e6, 'f', 4); }
}

JttyChat::JttyChat(QString const& settings_filename, QString const& mode, QWidget* parent)
  : QDialog(parent), m_settings_filename(settings_filename), m_mode(mode)
{
  updateWindowTitle();
  setWindowFlags(Qt::WindowCloseButtonHint | Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint);
  setAttribute(Qt::WA_QuitOnClose, false);   // as the Band Map: never keeps the app alive
  resize(760, 420);

  auto* top = new QHBoxLayout;
  top->addWidget(new QLabel("Channel:"));
  m_channelCombo = new QComboBox(this);
  m_channelCombo->setMinimumWidth(150);
  top->addWidget(m_channelCombo);
  m_followCheck = new QCheckBox("Follow clicks", this);
  m_followCheck->setToolTip(QString("<html><head/><body><p>A click on a %1 station (label, Band Map, station list) selects its channel here.</p></body></html>").arg(m_mode));
  top->addWidget(m_followCheck);
  top->addStretch();
  // RTTY only: the skimmer's detection threshold (rttyskim --threshold), dB
  // over the noise per bin; WS has its own in the main window (Uwe d9a90bb).
  if (m_mode == "RTTY") {
    m_squelchLabel = new QLabel("Squelch:", this);
    top->addWidget(m_squelchLabel);
    m_squelchSpin = new QDoubleSpinBox(this);
    m_squelchSpin->setRange(0.0, 30.0);   // whole dB, 0 = Off as in WS (Uwe 2026-11-17)
    m_squelchSpin->setDecimals(0);
    m_squelchSpin->setSingleStep(1.0);
    m_squelchSpin->setSpecialValueText("Off");
    m_squelchSpin->setSuffix(" dB");
    m_squelchSpin->setKeyboardTracking(false);
    m_squelchSpin->setToolTip("<html><head/><body><p>How far both tones of a new signal must stand above the noise before it is decoded.<br/>"
                              "Higher: less junk, weak stations lost. Off: the decoder's lowest threshold (3 dB).</p></body></html>");
    top->addWidget(m_squelchSpin);
    top->addSpacing(10);
  }
  m_clearButton = new QPushButton("Clear", this);
  m_clearButton->setToolTip("Clear the text and the station list (the band change does this as well).");
  top->addWidget(m_clearButton);
  top->addSpacing(12);
  top->addWidget(new QLabel("Font:"));
  m_fontCombo = new QComboBox(this);
  for (int s : {10, 11, 12, 14, 16, 18, 20}) m_fontCombo->addItem(QString::number(s), s);
  top->addWidget(m_fontCombo);

  auto* split = new QSplitter(Qt::Horizontal, this);
  m_text = new QTextEdit(split);
  m_text->setReadOnly(true);
  m_text->setLineWrapMode(QTextEdit::WidgetWidth);
  m_stations = new QListWidget(split);
  m_stations->setMinimumWidth(230);
  m_stations->setToolTip("<html><head/><body><p>Stations heard on the channel in the last 15 minutes: messages, last heard. Click to work one.</p></body></html>");
  split->addWidget(m_text);
  split->addWidget(m_stations);
  split->setStretchFactor(0, 3);
  split->setStretchFactor(1, 1);

  m_status = new QLabel(this);

  auto* lay = new QVBoxLayout(this);
  lay->addLayout(top);
  lay->addWidget(split, 1);
  lay->addWidget(m_status);

  loadSettings();
  m_followCheck->setChecked(m_follow);
  if (m_squelchSpin) m_squelchSpin->setValue(m_squelch);
  m_fontCombo->setCurrentIndex(std::max(0, m_fontCombo->findData(m_fontSize)));
  {
    QFont f = m_text->font();
    f.setPointSize(m_fontSize);
    m_text->setFont(f);
    m_stations->setFont(f);
  }
  rebuildChannelCombo();

  connect(m_channelCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int i) {
    if (m_rebuilding || i < 0) return;
    m_channelHz = m_channelCombo->itemData(i).toDouble();
    if (m_channelHz <= 0.0) saveSettings();
    rebuildText(); rebuildStations();
  });
  connect(m_followCheck, &QCheckBox::toggled, this, [this](bool on) { m_follow = on; saveSettings(); });
  if (m_squelchSpin)
    connect(m_squelchSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double db) {
      m_squelch = db;
      saveSettings();
      emit squelchChanged(db);
    });
  connect(m_clearButton, &QPushButton::clicked, this, [this] {
    m_msgs.clear(); m_live.clear();
    rebuildText(); rebuildStations();
  });
  connect(m_fontCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int i) {
    if (i < 0) return;
    m_fontSize = m_fontCombo->itemData(i).toInt();
    QFont f = m_text->font();
    f.setPointSize(m_fontSize);
    m_text->setFont(f);
    m_stations->setFont(f);
    saveSettings();
  });
  connect(m_stations, &QListWidget::itemClicked, this, [this](QListWidgetItem* it) {
    if (!it) return;
    emit stationClicked(it->data(Qt::UserRole).toString(), it->data(Qt::UserRole + 1).toDouble());
  });

  m_geometrySaveTimer = new QTimer(this);
  m_geometrySaveTimer->setSingleShot(true);
  m_geometrySaveTimer->setInterval(1000);
  connect(m_geometrySaveTimer, &QTimer::timeout, this, &JttyChat::saveSettings);
  m_refreshTimer = new QTimer(this);
  connect(m_refreshTimer, &QTimer::timeout, this, [this] { if (isVisible()) rebuildStations(); });
  m_refreshTimer->start(5000);

  if (m_wasOpen) show();
}

JttyChat::~JttyChat() { saveSettings(); }

void JttyChat::loadSettings()
{
  QSettings settings(m_settings_filename, QSettings::IniFormat);
  SettingsGroup g(&settings, settingsGroup());
  restoreGeometry(settings.value("geometry").toByteArray());
  m_wasOpen  = settings.value("WasOpen", false).toBool();
  m_follow   = settings.value("FollowClicks", true).toBool();
  m_fontSize = settings.value("FontSize", 12).toInt();
  // Squelch2, default off: the old Squelch (12 dB) was set for the old decoder and
  // loses weak signals with the new one (Uwe 2026-11-17).
  m_squelch  = settings.value("Squelch2", 0.0).toDouble();
  // The all-channels view comes back (a single channel does not: its station may be gone).
  m_channelHz = settings.value("ByFrequency", false).toBool() ? kByFrequency : 0.0;
}

void JttyChat::saveSettings()
{
  QSettings settings(m_settings_filename, QSettings::IniFormat);
  SettingsGroup g(&settings, settingsGroup());
  settings.setValue("geometry", saveGeometry());
  settings.setValue("WasOpen", m_wasOpen);
  settings.setValue("FollowClicks", m_follow);
  settings.setValue("FontSize", m_fontSize);
  if (m_squelchSpin) settings.setValue("Squelch2", m_squelch);
  if (m_channelHz <= 0.0) settings.setValue("ByFrequency", m_channelHz == kByFrequency);   // a single channel keeps the last view
}

void JttyChat::showEvent(QShowEvent* e) { m_wasOpen = true; QDialog::showEvent(e); rebuildText(); rebuildStations(); }
void JttyChat::closeEvent(QCloseEvent* e) { if (!m_shuttingDown) m_wasOpen = false; saveSettings(); QDialog::closeEvent(e); }
void JttyChat::moveEvent(QMoveEvent* e) { QDialog::moveEvent(e); if (m_geometrySaveTimer && isVisible()) m_geometrySaveTimer->start(); }
void JttyChat::resizeEvent(QResizeEvent* e) { QDialog::resizeEvent(e); if (m_geometrySaveTimer && isVisible()) m_geometrySaveTimer->start(); }

bool JttyChat::inChannel(double rfHz) const
{
  return m_channelHz <= 0.0 || std::fabs(rfHz - m_channelHz) <= kChannelHz;   // 0 or kByFrequency: all
}

void JttyChat::addMessage(double rfHz, qint64 msgMs, const QString& sender, const QString& text, bool is_cq)
{
  Msg m; m.rfHz = rfHz; m.msgMs = msgMs; m.sender = sender; m.text = text; m.is_cq = is_cq;
  m_msgs.append(m);
  if (m_msgs.size() > kKeepMsgs) m_msgs.removeFirst();
  if (isVisible() && inChannel(rfHz)) { rebuildText(); rebuildStations(); }
}

void JttyChat::liveText(const QString& key, double rfHz, const QString& text)
{
  Live& l = m_live[key];
  if (l.sinceMs == 0) l.sinceMs = QDateTime::currentMSecsSinceEpoch();
  l.rfHz = rfHz; l.text = text;
  if (isVisible() && inChannel(rfHz)) rebuildText();
}

void JttyChat::liveDone(const QString& key)
{
  if (m_live.remove(key) && isVisible()) rebuildText();
}

void JttyChat::setChannels(const QList<Channel>& channels)
{
  m_channels = channels;
  rebuildChannelCombo();
}

void JttyChat::followChannel(double rfHz)
{
  if (!m_follow) return;
  // Snap to the known channel nearest the click, else the click itself.
  double best = rfHz;
  for (const Channel& c : m_channels)
    if (std::fabs(c.rfHz - rfHz) <= kChannelHz) { best = c.rfHz; break; }
  selectChannel(best);
}

void JttyChat::selectChannel(double rfHz)
{
  m_channelHz = rfHz;
  rebuildChannelCombo();
  rebuildText(); rebuildStations();
}

void JttyChat::setBand(const QString& band)
{
  if (band == m_band) return;
  m_band = band;
  updateWindowTitle();
}

void JttyChat::updateWindowTitle()
{
  // Band first -- see WideGraph::updateWindowTitle().
  setWindowTitle(m_band.isEmpty() ? m_mode + " Chat"
                                  : m_band + " \xe2\x80\x94 " + m_mode + " Chat");   // em-dash
}

void JttyChat::clearAll()
{
  m_msgs.clear(); m_live.clear(); m_channels.clear();
  if (m_channelHz > 0.0) m_channelHz = 0.0;   // a channel is gone with the band, the all-channels view stays
  rebuildChannelCombo(); rebuildText(); rebuildStations();
}

void JttyChat::rebuildChannelCombo()
{
  m_rebuilding = true;
  m_channelCombo->clear();
  m_channelCombo->addItem("All channels, by time", 0.0);
  m_channelCombo->addItem("All channels, by frequency (QSO flow)", kByFrequency);
  int current = m_channelHz == kByFrequency ? 1 : 0;
  QList<Channel> byFreq = m_channels;      // the list in frequency order, not by newest evidence
  std::sort(byFreq.begin(), byFreq.end(), [](const Channel& a, const Channel& b) { return a.rfHz < b.rfHz; });
  for (const Channel& c : byFreq) {
    m_channelCombo->addItem(QString("%1  %2").arg(mhz(c.rfHz)).arg(c.calls.join(' ')), c.rfHz);
    if (m_channelHz > 0.0 && std::fabs(c.rfHz - m_channelHz) <= kChannelHz) current = m_channelCombo->count() - 1;
  }
  // A followed click on a frequency without a confirmed channel yet.
  if (m_channelHz > 0.0 && current <= 1) {
    m_channelCombo->addItem(mhz(m_channelHz), m_channelHz);
    current = m_channelCombo->count() - 1;
  }
  m_channelCombo->setCurrentIndex(current);
  m_rebuilding = false;
}

void JttyChat::rebuildText()
{
  if (m_channelHz == kByFrequency) { rebuildTextByFrequency(); return; }
  const bool all = m_channelHz <= 0.0;
  QString html;
  html.reserve(64 * 1024);
  int shown = 0;
  const int first = std::max(0, m_msgs.size() - kShowMsgs);
  for (int i = first; i < m_msgs.size(); ++i) {
    const Msg& m = m_msgs[i];
    if (!inChannel(m.rfHz)) continue;
    const QString utc = QDateTime::fromMSecsSinceEpoch(m.msgMs, Qt::UTC).toString("HH:mm:ss");
    QString line = "<span style=\"color:#777\">" + utc + "</span>  ";
    if (all) line += "<span style=\"color:#777\">" + mhz(m.rfHz) + "</span>  ";
    if (!m.sender.isEmpty())
      line += QString("<b style=\"color:%1\">%2</b>: ").arg(m.is_cq ? "#0a7d0a" : "#1a3fa0").arg(m.sender.toHtmlEscaped());
    line += m.text.toHtmlEscaped();
    html += line + "<br>";
    ++shown;
  }
  // The messages still coming in, after everything complete.
  for (auto it = m_live.cbegin(); it != m_live.cend(); ++it) {
    if (!inChannel(it->rfHz)) continue;
    QString line = "<span style=\"color:#999\"><i>";
    if (all) line += mhz(it->rfHz) + "  ";
    line += it->text.toHtmlEscaped() + " &#9646;</i></span>";
    html += line + "<br>";
  }
  m_text->setHtml(html);
  m_text->verticalScrollBar()->setValue(m_text->verticalScrollBar()->maximum());
  m_status->setText(all ? QString("%1 messages, all channels").arg(shown)
                        : QString("%1 messages on %2 MHz").arg(shown).arg(mhz(m_channelHz)));
}

// All channels grouped by frequency, lowest first: a group is every message
// within a channel width of the group's first (lowest) one, a header names the
// frequency and its stations, and the messages follow in time order -- each
// QSO reads as a whole instead of interleaved with all the others. The text
// keeps its scroll position, as a reader moves around in it.
void JttyChat::rebuildTextByFrequency()
{
  struct Line { double rfHz; qint64 msgMs; QString html; QString sender; };
  QList<Line> lines;
  const int first = std::max(0, m_msgs.size() - kShowMsgs);
  for (int i = first; i < m_msgs.size(); ++i) {
    const Msg& m = m_msgs[i];
    QString line = "<span style=\"color:#777\">"
                 + QDateTime::fromMSecsSinceEpoch(m.msgMs, Qt::UTC).toString("HH:mm:ss") + "</span>  ";
    if (!m.sender.isEmpty())
      line += QString("<b style=\"color:%1\">%2</b>: ").arg(m.is_cq ? "#0a7d0a" : "#1a3fa0").arg(m.sender.toHtmlEscaped());
    line += m.text.toHtmlEscaped();
    lines.append({m.rfHz, m.msgMs, line, m.sender});
  }
  // The messages still coming in, last in their group.
  const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
  for (auto it = m_live.cbegin(); it != m_live.cend(); ++it)
    lines.append({it->rfHz, nowMs, "<span style=\"color:#999\"><i>" + it->text.toHtmlEscaped() + " &#9646;</i></span>",
                  QString()});
  std::sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) { return a.rfHz < b.rfHz; });

  QString html;
  html.reserve(64 * 1024);
  int groups = 0;
  for (int i = 0; i < lines.size(); ) {
    int j = i;
    while (j < lines.size() && lines[j].rfHz - lines[i].rfHz <= kChannelHz) ++j;
    QList<Line> group = lines.mid(i, j - i);
    std::stable_sort(group.begin(), group.end(), [](const Line& a, const Line& b) { return a.msgMs < b.msgMs; });
    QStringList calls;
    for (const Line& l : group)
      if (!l.sender.isEmpty() && !calls.contains(l.sender)) calls << l.sender;
    html += QString("<div style=\"background:#e8eef8; margin-top:6px\"><b>%1</b>  <span style=\"color:#555\">%2</span></div>")
              .arg(mhz(group.first().rfHz)).arg(calls.join(' ').toHtmlEscaped());
    for (const Line& l : group) html += l.html + "<br>";
    ++groups;
    i = j;
  }
  const int pos = m_text->verticalScrollBar()->value();
  m_text->setHtml(html);
  m_text->verticalScrollBar()->setValue(pos);
  m_status->setText(QString("%1 messages on %2 frequencies, by frequency").arg(lines.size() - m_live.size()).arg(groups));
}

void JttyChat::rebuildStations()
{
  // Stations with a complete message on the channel in the last 15 minutes.
  struct S { QString call; int n = 0; qint64 lastMs = 0; double rfHz = 0.0; };
  QList<S> list;
  const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
  for (int i = m_msgs.size() - 1; i >= 0; --i) {
    const Msg& m = m_msgs[i];
    if (m.sender.isEmpty() || !inChannel(m.rfHz) || nowMs - m.msgMs > kStationMs) continue;
    bool found = false;
    for (S& s : list) if (s.call == m.sender) { s.n++; found = true; break; }
    if (!found) { S s; s.call = m.sender; s.n = 1; s.lastMs = m.msgMs; s.rfHz = m.rfHz; list.append(s); }
  }
  m_stations->clear();
  for (const S& s : list) {
    const int ago = int((nowMs - s.lastMs) / 1000);
    auto* it = new QListWidgetItem(QString("%1   %2 msg, %3 ago").arg(s.call).arg(s.n)
                                     .arg(ago < 60 ? QString("%1 s").arg(ago) : QString("%1 min").arg(ago / 60)));
    it->setData(Qt::UserRole, s.call);
    it->setData(Qt::UserRole + 1, s.rfHz);
    m_stations->addItem(it);
  }
}
