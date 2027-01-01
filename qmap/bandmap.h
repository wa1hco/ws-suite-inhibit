#ifndef BANDMAP_H
#define BANDMAP_H

#include <QDialog>
#include <QList>
#include <QColor>
#include <QWidget>
#include "decode_label.h"

class QComboBox;
class QLabel;
class QPushButton;
class QTimer;
class BandMapPlot;

// Phase 5 of qmap/MULTI_INSTANCE_DESIGN.md: a vertical, frequency-axis
// view of recently-decoded stations, retained for a configurable window
// (10/15/30 min) rather than just the current-minute sticky overlay
// WideGraph already shows. Independent feature -- built on the same
// DecodeLabel data shape and the same callsignClicked signal contract
// as CPlotter/WideGraph, but keeps its own longer-retention list rather
// than reusing WideGraph's (which is deliberately short-lived, tied to
// the waterfall's own TRperiod-based aging).
class BandMap : public QDialog
{
  Q_OBJECT
public:
  explicit BandMap(QString const& settings_filename, QWidget* parent = nullptr);
  ~BandMap();

  // Same parameter shape as WideGraph::addDecodeLabel so MainWindow can
  // feed both from the same call sites with the same arguments.
  void addEntry(double freq_khz, const QString& callsign, bool is_cq = false,
                const QString& grid = QString{}, bool is_active = false,
                const QString& mode = QString{}, int even_period = -1,
                double fsked_khz = -1.0, bool is_fox = false);
  void ageEntries();
  void clearEntries();
  // The band the stream is on, shown first in the title bar so this window
  // is identifiable at a glance alongside the other per-instance windows.
  void setBand(const QString& band);
  void saveSettings();
  // Columns (View menu): 1 = single, 2 = FT8 | FT4, 3 = FT8 | FT4 | DX/JTTY,
  // 4 = one column per mode present (no DX column).
  int  columns() const { return m_columns; }
  void setColumns(int n);
  // The band's FT8 DXpedition segment(s), kHz in the entries' frame (from
  // WideGraph, on each band change): FT8 decodes there go to the DX column.
  void setDxRanges(const QList<QPair<double, double>>& ranges);
  // Entry colors (Settings > Colors tab, [Colors] in wsmap.ini): FOX, CQ
  // and every other station; entries fade toward gray as they age.
  void setEntryColors(QColor const& fox, QColor const& cq, QColor const& other);
  // Called from MainWindow::closeEvent before shutdown proceeds: Qt6 (unlike
  // Qt5) also delivers closeEvent to secondary windows while the application
  // quits, which would clear m_wasOpen as if the user had closed the window.
  void markShutdown() { m_shuttingDown = true; }
protected:
  // Keep m_wasOpen tracking the USER's intent (shown = open, X = closed):
  // saveSettings() persists this member, because the destructor saves once
  // more during teardown when isVisible() is already false and would
  // otherwise overwrite the state captured at closeEvent time (the Astro
  // window documents the same trap in MainWindow::closeEvent).
  void showEvent(QShowEvent* e) override;
  // The columns that fit follow the window width (never the other way round).
  void resizeEvent(QResizeEvent* e) override;
  // Size and position are saved a second after the user moves or resizes the
  // window, not only on close, so a crash does not lose them.
  void moveEvent(QMoveEvent* e) override;
  void closeEvent(QCloseEvent* e) override;
private:

signals:
  // Mirrors CPlotter::callsignClicked exactly -- MainWindow connects
  // this straight to the same handleCallsignClick slot it already uses
  // for the waterfall overlay and decoded-text list.
  void callsignClicked(const QString& call, double freq_khz,
                       const QString& grid, const QString& mode, int even_period,
                       double fsked_khz, bool start_qso);

private slots:
  void onRetentionChanged(int index);

private:
  void loadSettings();
  void updateCountLabel();
  // Split m_entries into the columns and push each its share.
  void refresh();
  // The columns of one layout: what goes where and what each is called.
  void splitColumns(int columns, QList<QList<DecodeLabel>>& share, QStringList& names) const;
  // One more header + plot + scroll area at the right (columns are made on demand).
  void addColumn();
  // Width a column needs for the stations in it: its widest row, the tick
  // and its scroll bar.
  int  columnWidth(const QList<DecodeLabel>& entries) const;

  QString m_settings_filename;
  QList<BandMapPlot*> m_plots;         // one per column, the first is the single view
  QList<QLabel*> m_headers;            // mode and count above each column
  QList<QWidget*> m_boxes;             // header + scroll area of each column
  int m_columns {1};
  class QHBoxLayout* m_colLayout {nullptr};
  QList<QPair<double, double>> m_dxRanges;
  QColor m_foxColor   {QColor(255,150,30)};   // [Colors] band_fox
  QColor m_cqColor    {QColor(80,220,80)};    // [Colors] band_cq
  QColor m_otherColor {QColor(230,230,230)};  // [Colors] band_other
  QComboBox* m_retentionCombo;
  QLabel* m_countLabel;
  QPushButton* m_clearButton {nullptr};
  QString m_band;
  void    updateWindowTitle();
  int m_retentionMinutes {10};
  // Whether the window was open (visible) last session -- read by
  // loadSettings() at construction time, acted on once the dialog is
  // otherwise fully built (see the ctor body).
  bool m_wasOpen {false};
  bool m_shuttingDown {false};
  // BandMap owns the long-retention model; BandMapPlot only renders
  // whatever's pushed to it via setEntries(). Kept separate from
  // WideGraph::m_decodeLabels, which is intentionally short-lived
  // (tied to TRperiod-based aging for the waterfall overlay).
  QList<DecodeLabel> m_entries;
  // Self-contained 1 Hz aging sweep -- BandMap doesn't rely on
  // MainWindow's guiUpdate or WideGraph's own timer for this, so it
  // keeps working correctly even if shown/hidden independently.
  QTimer* m_ageTimer;
  QTimer* m_geometrySaveTimer {nullptr};
};

// The custom-painted vertical frequency axis. Kept as its own QWidget
// (rather than folding into BandMap) so hit-testing/paint logic stays
// separate from the dialog chrome, mirroring how CPlotter is its own
// widget inside WideGraph.
class BandMapPlot : public QWidget
{
  Q_OBJECT
public:
  explicit BandMapPlot(QWidget* parent = nullptr);
  void setEntries(const QList<DecodeLabel>& entries, int retentionMinutes);
  void setEntryColors(QColor const& fox, QColor const& cq, QColor const& other);

signals:
  void callsignClicked(const QString& call, double freq_khz,
                       const QString& grid, const QString& mode, int even_period,
                       double fsked_khz, bool start_qso);

protected:
  void paintEvent(QPaintEvent*) override;
  void mousePressEvent(QMouseEvent*) override;
  void mouseDoubleClickEvent(QMouseEvent*) override;
  void resizeEvent(QResizeEvent*) override;

private:
  // Pick the row layout for the room there is: frequency-true (blank lines
  // as the frequencies dictate) while every row fits the viewport, else a
  // compact list with at most two blank rows between blocks, and set the
  // height the scroll area must offer.
  void relayout();
  int yForFreq(double freq_khz) const;
  int yForFreq(double freq_khz, int h) const;   // at plot height h
  // Row of the next station below one at prevY/prevFreq: its frequency
  // position, but at least one row lower, plus blank rows for a gap.
  int nextRowY(double freq_khz, double prevFreq, int prevY, int h, int rowH) const;
  bool hitTest(const QPoint& pt, DecodeLabel& out) const;

  QList<DecodeLabel> m_entries;
  int m_retentionMinutes {10};
  QColor m_foxColor   {QColor(255,150,30)};
  QColor m_cqColor    {QColor(80,220,80)};
  QColor m_otherColor {QColor(230,230,230)};
  bool m_compact {false};              // see relayout()
  double m_minFreq {0.0};
  double m_maxFreq {1.0};
  // Rebuilt every paint; consumed by the two click handlers, matching
  // CPlotter's m_decodeLabelHitRects pattern.
  QList<QPair<QRect, DecodeLabel>> m_hitRects;
};

#endif // BANDMAP_H
