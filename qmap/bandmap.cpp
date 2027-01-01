#include "bandmap.h"

#include <QComboBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollArea>
#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>
#include <QResizeEvent>
#include <algorithm>
#include <cmath>

#include "SettingsGroup.hpp"

//----------------------------------------------------------- BandMap
BandMap::BandMap(QString const& settings_filename, QWidget* parent)
  : QDialog(parent),
    m_settings_filename(settings_filename)
{
  updateWindowTitle();
  setWindowFlags(Qt::WindowCloseButtonHint | Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint);
  // Being left open must never keep the app running by itself -- without
  // this, closing the main window while Band Map is still open leaves a
  // zombie qmap.exe with only this dialog visible, since Qt's default
  // quitOnLastWindowClosed policy counts it as a top-level window.
  setAttribute(Qt::WA_QuitOnClose, false);
  resize(260, 600);

  auto* topRow = new QHBoxLayout;
  topRow->addWidget(new QLabel("Retain:"));
  m_retentionCombo = new QComboBox(this);
  m_retentionCombo->addItem("10 min", 10);
  m_retentionCombo->addItem("15 min", 15);
  m_retentionCombo->addItem("30 min", 30);
  topRow->addWidget(m_retentionCombo);
  // Erase the list without waiting for the retention window or a band change
  // (N6NU). Same action a band change already performs internally.
  m_clearButton = new QPushButton("Clear", this);
  m_clearButton->setToolTip("Erase every station from the Band Map now.");
  connect(m_clearButton, &QPushButton::clicked, this, &BandMap::clearEntries);
  topRow->addWidget(m_clearButton);
  topRow->addStretch();
  m_countLabel = new QLabel("0 stations", this);
  // A growing count must not widen the window: the user sizes it.
  m_countLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  m_countLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  topRow->addWidget(m_countLabel, 1);

  // Columns side by side (FT8 | FT4 | DX/JTTY, or one per mode), each its
  // own plot with its own frequency axis and its own scroll area, so a short
  // FT4 list is not spread over the height of a long FT8 one. Columns
  // without stations are hidden; more are added as a layout needs them.
  auto* colLayout = new QHBoxLayout;
  m_colLayout = colLayout;
  colLayout->setSpacing(2);
  for (int i = 0; i < 3; ++i) addColumn();

  auto* mainLayout = new QVBoxLayout(this);
  mainLayout->addLayout(topRow);
  mainLayout->addLayout(colLayout, 1);
  refresh();

  loadSettings();
  int idx = m_retentionCombo->findData(m_retentionMinutes);
  if (idx < 0) idx = 0;
  m_retentionCombo->setCurrentIndex(idx);
  connect(m_retentionCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
          this, &BandMap::onRetentionChanged);

  m_ageTimer = new QTimer(this);
  connect(m_ageTimer, &QTimer::timeout, this, &BandMap::ageEntries);
  m_ageTimer->start(1000);

  m_geometrySaveTimer = new QTimer(this);
  m_geometrySaveTimer->setSingleShot(true);
  m_geometrySaveTimer->setInterval(1000);
  connect(m_geometrySaveTimer, &QTimer::timeout, this, &BandMap::saveSettings);

  // Reopen at the same position/size if it was left open last session.
  if (m_wasOpen) show();
}

void BandMap::addColumn()
{
  {
    auto* box = new QWidget(this);
    auto* boxLayout = new QVBoxLayout(box);
    boxLayout->setContentsMargins(0, 0, 0, 0);
    boxLayout->setSpacing(2);
    auto* header = new QLabel(box);
    header->setAlignment(Qt::AlignCenter);
    boxLayout->addWidget(header);
    auto* plot = new BandMapPlot(box);
    plot->setEntryColors(m_foxColor, m_cqColor, m_otherColor);
    connect(plot, &BandMapPlot::callsignClicked, this, &BandMap::callsignClicked);
    // In a scroll area: with many stations (FT8/FT4-wide: 50+) the rows run
    // past the bottom; the plot then grows to one row per station (setEntries).
    auto* scroll = new QScrollArea(box);
    scroll->setWidget(plot);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    // A plain, always-visible bar: the Windows 11 style draws it as a 2 px line
    // until hovered, which nobody sees next to the black plot (Uwe).
    scroll->setStyleSheet("QScrollArea { background: black; }"
                          "QScrollBar:vertical { background: #202020; width: 12px; margin: 0; }"
                          "QScrollBar::handle:vertical { background: #8a8a8a; min-height: 24px; border-radius: 4px; margin: 1px 2px; }"
                          "QScrollBar::handle:vertical:hover { background: #b0b0b0; }"
                          "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
                          "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }");
    boxLayout->addWidget(scroll, 1);
    m_colLayout->addWidget(box, 1);
    box->setVisible(false);
    m_plots.append(plot);
    m_headers.append(header);
    m_boxes.append(box);
  }
}

BandMap::~BandMap()
{
  saveSettings();
}

void BandMap::loadSettings()
{
  QSettings settings(m_settings_filename, QSettings::IniFormat);
  {
    SettingsGroup g(&settings, "BandMap");
    m_retentionMinutes = settings.value("RetentionMinutes", 10).toInt();
    if (m_retentionMinutes != 10 && m_retentionMinutes != 15 && m_retentionMinutes != 30) {
      m_retentionMinutes = 10;
    }
    restoreGeometry(settings.value("geometry").toByteArray());
    m_wasOpen = settings.value("WasOpen", false).toBool();
    m_columns = std::max(1, std::min(4, settings.value("Columns", 1).toInt()));
  }
  {
    // Entry colors live in their own section, shared with the Settings >
    // Colors tab. Defaults are the colors hard-coded before it existed.
    SettingsGroup colors(&settings, "Colors");
    const QColor fox   {settings.value("band_fox",  "#FF961E").toString()};
    const QColor cq    {settings.value("band_cq",   "#50DC50").toString()};
    const QColor other {settings.value("band_other","#E6E6E6").toString()};
    m_foxColor   = fox.isValid()   ? fox   : QColor(255,150,30);
    m_cqColor    = cq.isValid()    ? cq    : QColor(80,220,80);
    m_otherColor = other.isValid() ? other : QColor(230,230,230);
  }
  for (BandMapPlot* plot : m_plots) plot->setEntryColors(m_foxColor, m_cqColor, m_otherColor);
}

void BandMap::saveSettings()
{
  QSettings settings(m_settings_filename, QSettings::IniFormat);
  SettingsGroup g(&settings, "BandMap");
  settings.setValue("RetentionMinutes", m_retentionMinutes);
  settings.setValue("geometry", saveGeometry());
  settings.setValue("WasOpen", m_wasOpen);
  settings.setValue("Columns", m_columns);
}

void BandMap::setEntryColors(QColor const& fox, QColor const& cq, QColor const& other)
{
  m_foxColor = fox; m_cqColor = cq; m_otherColor = other;
  for (BandMapPlot* plot : m_plots) plot->setEntryColors(fox, cq, other);
}

void BandMap::setColumns(int n)
{
  n = std::max(1, std::min(4, n));
  if (n == m_columns) return;
  m_columns = n;
  saveSettings();
  refresh();
}

void BandMap::setDxRanges(const QList<QPair<double, double>>& ranges)
{
  m_dxRanges = ranges;
  refresh();
}

int BandMap::columnWidth(const QList<DecodeLabel>& entries) const
{
  QFont font = m_plots[0]->font();
  font.setPointSize(9);                        // BandMapPlot's row font
  QFontMetrics const fm(font);
  int text = fm.horizontalAdvance("99.9 W1AW");   // an empty column still needs a little
  for (const auto& e : entries)
    text = std::max(text, fm.horizontalAdvance(QString("%1 %2").arg(e.freq_khz, 0, 'f', 1).arg(e.callsign)));
  return text + 8 + 2 + 12 + 2;                // tick (label at x = 8), right pad, scroll bar, gap
}

void BandMap::resizeEvent(QResizeEvent* e)
{
  QDialog::resizeEvent(e);
  refresh();
  updateCountLabel();
  if (m_geometrySaveTimer && isVisible()) m_geometrySaveTimer->start();
}

void BandMap::moveEvent(QMoveEvent* e)
{
  QDialog::moveEvent(e);
  if (m_geometrySaveTimer && isVisible()) m_geometrySaveTimer->start();
}

void BandMap::splitColumns(int columns, QList<QList<DecodeLabel>>& share, QStringList& names) const
{
  share.clear();
  names.clear();
  if (columns >= 4) {
    // One column per mode present: FT8, FT4, FT2, JTTY, Q65 in that order,
    // anything else after them as it came. No DX column.
    QStringList modes;
    for (const QString& m : {QStringLiteral("FT8"), QStringLiteral("FT4"), QStringLiteral("FT2"),
                             QStringLiteral("JTTY"), QStringLiteral("RTTY"), QStringLiteral("Q65")})
      for (const auto& e : m_entries) if (e.mode == m) { modes << m; break; }
    for (const auto& e : m_entries) if (!modes.contains(e.mode)) modes << e.mode;
    if (modes.isEmpty()) modes << QStringLiteral("FT8");
    for (const QString& m : modes) {
      names << (m.isEmpty() ? QStringLiteral("?") : m);
      share.append(QList<DecodeLabel> {});
    }
    for (const auto& e : m_entries) share[modes.indexOf(e.mode)].append(e);
    return;
  }
  for (int i = 0; i < columns; ++i) share.append(QList<DecodeLabel> {});
  for (const auto& e : m_entries) {
    int col = 0;                                                    // FT8, Q65 and anything else
    if (columns >= 3 && e.mode == "JTTY") col = 2;                   // the DX/JTTY column
    else if (columns >= 2 && (e.mode == "FT4" || e.mode == "FT2" || e.mode == "JTTY" || e.mode == "RTTY")) col = 1;   // RTTY with FT2 (Uwe)
    else if (columns >= 3 && e.mode == "FT8") {
      for (const auto& r : m_dxRanges)
        if (e.freq_khz >= r.first && e.freq_khz <= r.second) { col = 2; break; }
    }
    share[col].append(e);
  }
  // Names: the first column after its non-FT8 content, the second after the
  // modes in it, the third DX, JTTY or both.
  QString first = "FT8";
  for (const auto& e : share[0])
    if (e.mode != "FT8") { first = e.mode.isEmpty() ? QString {} : (e.mode == "FT4" ? "FT4" : "Q65"); break; }
  names << first;
  if (columns >= 2) {
    QStringList second;
    for (const QString& m : {QStringLiteral("FT4"), QStringLiteral("FT2"), QStringLiteral("RTTY"), QStringLiteral("JTTY")})
      for (const auto& e : share[1]) if (e.mode == m) { second << m; break; }
    names << (second.isEmpty() ? QStringLiteral("FT4") : second.join('/'));
  }
  if (columns >= 3) {
    bool dx = false, jtty = false;
    for (const auto& e : share[2]) { if (e.mode == "JTTY") jtty = true; else dx = true; }
    names << (dx && jtty ? QStringLiteral("DX/JTTY") : jtty ? QStringLiteral("JTTY") : QStringLiteral("DX"));
  }
}

void BandMap::refresh()
{
  // As many of the chosen columns as the window is wide enough for, judged
  // by the calls actually in them (a long compound call needs more room); a
  // column that does not fit folds back into the first one. The window size
  // is the user's: nothing here may make it grow, so no minimum widths --
  // the columns share the width in proportion to what each needs.
  auto const* lay = layout();
  int const avail = width() - (lay ? lay->contentsMargins().left() + lay->contentsMargins().right() : 0);
  QList<QList<DecodeLabel>> share;
  QStringList names;
  splitColumns(m_columns, share, names);
  QList<int> need;
  for (;;) {
    need.clear();
    int total = 0;
    for (int i = 0; i < share.size(); ++i) {
      need << ((i == 0 || !share[i].isEmpty()) ? columnWidth(share[i]) : 0);
      total += need.last();
    }
    if (total <= avail || share.size() == 1) break;
    // Too wide: the last column folds into the first (the plot sorts by frequency).
    share[0] += share.takeLast();
    names.removeLast();
  }
  while (m_boxes.size() < share.size()) addColumn();
  // A column without stations is hidden; the first one always shows.
  int shown = 0;
  for (int i = 0; i < m_boxes.size(); ++i) {
    bool const show = i < share.size() && need[i] > 0;
    m_boxes[i]->setVisible(show);
    m_plots[i]->setEntries(show ? share[i] : QList<DecodeLabel> {}, m_retentionMinutes);
    if (m_colLayout) m_colLayout->setStretch(i, show ? std::max(1, need[i]) : 0);
    if (show) ++shown;
  }
  // Headers only when there is more than one column to tell apart.
  for (auto* header : m_headers) header->setVisible(shown > 1);
  if (shown > 1) {
    for (int i = 0; i < share.size(); ++i)
      m_headers[i]->setText(QString("%1  %2").arg(names[i]).arg(share[i].size()));
  }
}

void BandMap::showEvent(QShowEvent* e)
{
  m_wasOpen = true;
  QDialog::showEvent(e);
}

void BandMap::closeEvent(QCloseEvent* e)
{
  if (!m_shuttingDown) m_wasOpen = false;   // user's X, not the app quitting
  saveSettings();
  QDialog::closeEvent(e);
}

void BandMap::onRetentionChanged(int index)
{
  m_retentionMinutes = m_retentionCombo->itemData(index).toInt();
  saveSettings();
  ageEntries();   // immediate sweep with the new window
}

void BandMap::updateCountLabel()
{
  QString const full = QString("%1 station%2").arg(m_entries.size())
                         .arg(m_entries.size() == 1 ? "" : "s");
  // In a narrow window the label is clipped: show the bare count rather than
  // a cut-off number.
  bool const fits = m_countLabel->fontMetrics().horizontalAdvance(full) <= m_countLabel->width();
  m_countLabel->setText(fits ? full : QString::number(m_entries.size()));
}

// Same two-pass dedupe/upsert logic as WideGraph::addDecodeLabel:
// refresh in place if the same call reappears near the same frequency,
// drop-and-re-add if it QSY'd, else append fresh. Deliberately a
// separate, longer-retention list from WideGraph's own m_decodeLabels.
void BandMap::addEntry(double freq_khz, const QString& callsign, bool is_cq,
                       const QString& grid, bool is_active, const QString& mode,
                       int even_period, double fsked_khz, bool is_fox)
{
  if (callsign.isEmpty()) return;
  const qint64 now_ms = QDateTime::currentMSecsSinceEpoch();

  auto it = m_entries.begin();
  while (it != m_entries.end()) {
    if (it->callsign == callsign) {
      if (std::abs(it->freq_khz - freq_khz) < 0.05) {
        it->last_seen_ms = now_ms;
        it->hits++;
        it->is_cq = is_cq;
        it->is_active = is_active;
        if (!grid.isEmpty()) it->grid = grid;
        if (!mode.isEmpty()) it->mode = mode;
        if (even_period >= 0) it->even_period = even_period;
        if (fsked_khz >= 0) it->fsked_khz = fsked_khz;
        it->is_fox = is_fox;
        refresh();
        updateCountLabel();
        return;
      }
      it = m_entries.erase(it);
    } else {
      ++it;
    }
  }
  m_entries.append(DecodeLabel(freq_khz, callsign, now_ms, 1, is_cq, grid,
                                is_active, mode, even_period, fsked_khz, is_fox));
  refresh();
  updateCountLabel();
}

void BandMap::ageEntries()
{
  const qint64 now_ms = QDateTime::currentMSecsSinceEpoch();
  const qint64 maxAge = static_cast<qint64>(m_retentionMinutes) * 60 * 1000;
  bool changed = false;
  auto it = m_entries.begin();
  while (it != m_entries.end()) {
    if (now_ms - it->last_seen_ms > maxAge) {
      it = m_entries.erase(it);
      changed = true;
    } else {
      ++it;
    }
  }
  if (changed) {
    refresh();
    updateCountLabel();
  }
}

void BandMap::setBand(const QString& band)
{
  if (band == m_band) return;
  m_band = band;
  updateWindowTitle();
}

void BandMap::updateWindowTitle()
{
  // Band first -- see WideGraph::updateWindowTitle().
  setWindowTitle(m_band.isEmpty() ? QStringLiteral("Band Map")
                                  : m_band + " \xe2\x80\x94 Band Map");   // em-dash
}

void BandMap::clearEntries()
{
  if (m_entries.isEmpty()) return;
  m_entries.clear();
  refresh();
  updateCountLabel();
}

//------------------------------------------------------- BandMapPlot
BandMapPlot::BandMapPlot(QWidget* parent)
  : QWidget(parent)
{
  setMinimumWidth(40);                       // the user sizes the window, not the data
  setMouseTracking(false);
}

// Blank rows between two neighbouring stations df kHz apart: FT8/FT4
// signals sit 0.05-0.1 kHz apart, so 0.3 kHz and more is a gap between blocks.
static int gapRows(double df_khz)
{
  return df_khz < 0.3 ? 0 : df_khz < 1.0 ? 1 : df_khz < 2.0 ? 2 : 3;
}

// The compact list (relayout): blank lines are fine while the list fits
// the window, but once it would need a scroll bar two are the most a gap
// gets (Andreas, 2026-10-07).
static int compactGapRows(double df_khz)
{
  return std::min(gapRows(df_khz), 2);
}

void BandMapPlot::setEntries(const QList<DecodeLabel>& entries, int retentionMinutes)
{
  m_entries = entries;
  m_retentionMinutes = retentionMinutes;
  if (m_entries.isEmpty()) {
    m_minFreq = 0.0;
    m_maxFreq = 1.0;
  } else {
    double lo = m_entries.first().freq_khz;
    double hi = lo;
    for (const auto& e : m_entries) {
      lo = std::min(lo, e.freq_khz);
      hi = std::max(hi, e.freq_khz);
    }
    // Pad 5% of span (minimum 0.2 kHz) on each side so edge entries
    // don't paint flush against the top/bottom border.
    const double span = std::max(hi - lo, 0.2);
    const double pad = std::max(span * 0.05, 0.2);
    m_minFreq = lo - pad;
    m_maxFreq = hi + pad;
  }
  relayout();
  update();
}

void BandMapPlot::resizeEvent(QResizeEvent* e)
{
  QWidget::resizeEvent(e);
  relayout();               // the viewport changed; the fit decision may too
}

void BandMapPlot::relayout()
{
  QFont font = this->font();
  font.setPointSize(9);
  const int rowH = QFontMetrics(font).height() + 2;
  // The room is the scroll area's viewport. Our own height() follows the
  // minimum set here, so it is no yardstick.
  const int vh = parentWidget() ? parentWidget()->height() : height();
  QList<double> f;
  for (const auto& e : m_entries) f.append(e.freq_khz);
  std::sort(f.begin(), f.end());
  bool compact = false;
  int h = 0;
  if (!f.isEmpty()) {
    // Frequency-true rows at the viewport height, the list lifted to the
    // top (as paintEvent draws it): good as long as the last row fits.
    int y = -1000, first = 0;
    for (int i = 0; i < f.size(); ++i) {
      y = nextRowY(f[i], i ? f[i-1] : 0.0, y, vh, rowH);
      if (!i) first = y;
    }
    const int lift = std::max(0, first - (rowH / 2 + 2));
    compact = y - lift + rowH / 2 > vh;
    if (compact) {
      // A plain list, one row per station, gaps capped: the plot grows
      // to this and the scroll area reaches every row.
      h = rowH + 2;
      for (int i = 1; i < f.size(); ++i) h += rowH * (1 + compactGapRows(f[i] - f[i-1]));
      h += rowH / 2 + 2;
    }
  }
  m_compact = compact;
  if (minimumHeight() != h) setMinimumHeight(h);
}

int BandMapPlot::nextRowY(double freq_khz, double prevFreq, int prevY, int h, int rowH) const
{
  const int y = yForFreq(freq_khz, h);
  if (prevY <= -1000) return y;
  return std::max(y, prevY + rowH * (1 + gapRows(freq_khz - prevFreq)));
}

int BandMapPlot::yForFreq(double freq_khz) const
{
  return yForFreq(freq_khz, height());
}

int BandMapPlot::yForFreq(double freq_khz, int h) const
{
  const double span = m_maxFreq - m_minFreq;
  if (span <= 0.0) return h / 2;
  const double frac = (freq_khz - m_minFreq) / span;
  return static_cast<int>(frac * h);
}

void BandMapPlot::setEntryColors(QColor const& fox, QColor const& cq, QColor const& other)
{
  m_foxColor = fox; m_cqColor = cq; m_otherColor = other;
  update();
}

void BandMapPlot::paintEvent(QPaintEvent*)
{
  QPainter p(this);
  p.fillRect(rect(), Qt::black);
  m_hitRects.clear();

  if (m_entries.isEmpty()) {
    p.setPen(Qt::gray);
    p.drawText(rect(), Qt::AlignCenter, "No decodes yet");
    return;
  }

  const qint64 now_ms = QDateTime::currentMSecsSinceEpoch();
  const qint64 maxAge = static_cast<qint64>(m_retentionMinutes) * 60 * 1000;

  // Sort by frequency so overlapping labels stack predictably (denser
  // clusters push later entries a few px down rather than overprinting).
  QList<DecodeLabel> sorted = m_entries;
  std::sort(sorted.begin(), sorted.end(), [](const DecodeLabel& a, const DecodeLabel& b) {
    return a.freq_khz < b.freq_khz;
  });

  QFont font = p.font();
  font.setPointSize(9);
  p.setFont(font);
  const int rowH = QFontMetrics(font).height() + 2;

  // Row positions (see relayout): frequency-true with de-overlap while the
  // list fits, else the compact list whose ticks sit on the rows - that
  // axis is not frequency-true.
  QList<int> ys, ticks;
  if (m_compact) {
    int y = rowH + 2;
    double lastFreq = 0.0;
    for (int i = 0; i < sorted.size(); ++i) {
      if (i) y += rowH * (1 + compactGapRows(sorted[i].freq_khz - lastFreq));
      lastFreq = sorted[i].freq_khz;
      ys.append(y);
      ticks.append(y);
    }
  } else {
    // The list starts at the top: everything moves up by however far the
    // lowest frequency would sit below the first row, ticks included.
    const int lift = std::max(0, nextRowY(sorted.first().freq_khz, 0.0, -1000, height(), rowH) - (rowH / 2 + 2));
    int lastY = -1000;
    double lastFreq = 0.0;
    for (const auto& e : sorted) {
      const int yNat = nextRowY(e.freq_khz, lastFreq, lastY, height(), rowH);   // de-overlap, push down; blocks keep a gap
      lastY = yNat;
      lastFreq = e.freq_khz;
      ys.append(yNat - lift);
      ticks.append(std::max(0, yForFreq(e.freq_khz) - lift));
    }
  }
  for (int i = 0; i < sorted.size(); ++i) {
    const auto& e = sorted[i];
    const int y = ys[i];
    if (y > height()) break;   // off the bottom; rest would be too

    // Fade older entries toward gray as they approach the retention
    // limit, so the map reads as "recency at a glance" not just a
    // flat list.
    const qint64 age = now_ms - e.last_seen_ms;
    const double freshness = maxAge > 0 ? 1.0 - std::min(1.0, double(age) / double(maxAge)) : 1.0;
    QColor color = e.is_fox ? m_foxColor : e.is_cq ? m_cqColor : m_otherColor;
    color = QColor::fromRgbF(
        color.redF()   * freshness + 0.35 * (1.0 - freshness),
        color.greenF() * freshness + 0.35 * (1.0 - freshness),
        color.blueF()  * freshness + 0.35 * (1.0 - freshness));
    p.setPen(color);

    // Small tick at the true frequency position (or on the row in the
    // compact list), then the label at the (possibly de-overlapped) row.
    p.drawLine(0, ticks[i], 6, ticks[i]);

    QString label = QString("%1 %2").arg(e.freq_khz, 0, 'f', 1).arg(e.callsign);
    QRect labelRect(8, y - rowH / 2, width() - 10, rowH);
    p.drawText(labelRect, Qt::AlignVCenter | Qt::AlignLeft, label);
    m_hitRects.append(qMakePair(labelRect, e));
  }
}

bool BandMapPlot::hitTest(const QPoint& pt, DecodeLabel& out) const
{
  for (const auto& hr : m_hitRects) {
    if (hr.first.contains(pt)) {
      out = hr.second;
      return true;
    }
  }
  return false;
}

void BandMapPlot::mousePressEvent(QMouseEvent* event)
{
  if (event->button() != Qt::LeftButton) return;
  DecodeLabel hit;
  if (hitTest(event->pos(), hit)) {
    // Single click: transfer only (start_qso=false), matching
    // CPlotter's waterfall-overlay click semantics exactly.
    emit callsignClicked(hit.callsign, hit.freq_khz, hit.grid, hit.mode,
                         hit.even_period, hit.fsked_khz, false);
  }
}

void BandMapPlot::mouseDoubleClickEvent(QMouseEvent* event)
{
  if (event->button() != Qt::LeftButton) return;
  DecodeLabel hit;
  if (hitTest(event->pos(), hit)) {
    // Double click: transfer AND start the QSO (start_qso=true).
    emit callsignClicked(hit.callsign, hit.freq_khz, hit.grid, hit.mode,
                         hit.even_period, hit.fsked_khz, true);
  }
}
