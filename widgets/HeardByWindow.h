// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// View > Heard by: the stations that report hearing you on PSK Reporter,
// live (Network/PskrMqtt). One row per receiver, band and mode, sortable;
// filters for band, mode, time window and a minimum distance; counts,
// farthest station and best SNR above the table. Listens only while the
// window is open.
#ifndef HEARD_BY_WINDOW_H
#define HEARD_BY_WINDOW_H

#include <functional>

#include <QHash>
#include <QSet>
#include <QPointer>
#include <QString>
#include <QWidget>

#include "Network/PskrMqtt.hpp"

class QLabel;
class QSettings;
class QTimer;

namespace Ui {
  class HeardByWindow;
}

class HeardByWindow : public QWidget
{
  Q_OBJECT

public:
  using CountryLookup = std::function<QString (QString const& call)>;

  explicit HeardByWindow (QSettings * settings, QWidget * parent = nullptr);
  ~HeardByWindow ();

  // My call and locator, km or miles; country names from the call (cty.dat)
  void setStation (QString const& call, QString const& grid, bool miles);
  void setCountryLookup (CountryLookup lookup) {country_ = lookup;}
  // The station I am calling or working (DX Call): its rows are green, and
  // the bar above the list shows Calling | reporting | heard me | responding | observed
  void setDxCall (QString const& call);
  // WS decoded a message from this station addressed to me
  void dxResponded (QString const& call);
  // Tx6 (CQ) is the next message: the bar shows its text instead of the DX
  // calling: Tx1 is next ("Calling N7V"), else "Working N7V"
  void setCq (bool on, QString const& text, bool calling = true);
  // A QSO with this call was logged: done with it until DX Call changes
  void qsoLogged (QString const& call);

protected:
  void showEvent (QShowEvent *) override;
  void closeEvent (QCloseEvent *) override;

private:
  struct Row
  {
    QString receiver, locator, country, band, mode;
    qint64 frequency {0};
    qint64 last {0};          // Unix seconds of the latest report
    int snr {0};              // the latest report's
    int best_snr {-99};
    int reports {0};
    double km {-1};           // -1 = no locator
    int azimuth {-1};
  };

  void add (PskrReport const&);
  void refresh ();
  void schedule_refresh ();
  void update_choices ();
  void save_settings ();
  bool passes (Row const&, qint64 now) const;
  void set_mini (bool on);
  void update_dx_bar ();
  bool duplicate (PskrReport const&);
  void restart_dx_watch ();
  QString dx () const {return cq_ || logged_ ? QString {} : dx_base_;}   // the call the bar follows

  Ui::HeardByWindow * ui_;
  QSettings * settings_;
  PskrMqtt feed_;
  QTimer * refresh_timer_;
  QHash<QString, Row> rows_;   // receiver|band|mode
  CountryLookup country_;
  QString call_, grid_;
  QString dx_base_;            // base call of DX Call, empty = none
  bool cq_ {false};            // calling CQ (Tx6): no DX
  bool logged_ {false};        // the DX in DX Call is logged: no DX
  QString cq_text_;
  bool calling_ {true};
  qint64 dx_since_ {0};        // watching the DX since (Unix s)
  qint64 dx_reported_ {0};     // the DX last reported anyone (report time)
  int dx_reported_n_ {0};
  qint64 dx_observed_ {0};     // others last heard the DX (report time)
  QSet<QString> dx_observers_; // who, since the DX Call was set
  qint64 dx_responded_ {0};    // WS last decoded the DX sending to me
  QHash<QString, qint64> seen_;   // report key -> time: overlapping subscriptions
  QWidget * bar_ {nullptr};
  QLabel * bar_call_ {nullptr};
  QLabel * bar_reporting_ {nullptr};
  QLabel * bar_heard_ {nullptr};
  QLabel * bar_responding_ {nullptr};
  QLabel * bar_observed_ {nullptr};
  bool miles_ {false};
  double my_lat_ {0}, my_lon_ {0};
  bool have_grid_ {false};
  int sized_rows_ {0};         // rows when the columns were last fitted
  int full_height_ {460};      // the window's height with the list
};

#endif
