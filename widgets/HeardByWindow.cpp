// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "HeardByWindow.h"

#include <cmath>

#include <QCloseEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QSet>
#include <QSettings>
#include <QShowEvent>
#include <QTableWidgetItem>
#include <QTimer>
#include <QUrl>

#include "Radio.hpp"
#include "SettingsGroup.hpp"
#include "ui_HeardByWindow.h"
#include "moc_HeardByWindow.cpp"

namespace
{
  int const kMaxRows = 5000;
  qint64 const kKeepS = 6 * 3600;
  double const kPi = 3.14159265358979323846;
  double const kEarthKm = 6371.0;
  double const kKmPerMile = 1.609344;

  enum Column {ColUtc, ColReceiver, ColLocator, ColCountry, ColDistance, ColAz, ColSnr, ColBand, ColMode, ColReports, ColCount};

  // Maidenhead locator (4 to 10 characters) -> the centre of its square
  bool locator_to_latlon (QString loc, double& lat, double& lon)
  {
    loc = loc.trimmed ().toUpper ();
    if (loc.size () < 4 || loc.size () % 2) return false;
    if (loc[0] < 'A' || loc[0] > 'R' || loc[1] < 'A' || loc[1] > 'R'
        || !loc[2].isDigit () || !loc[3].isDigit ()) return false;
    lon = (loc[0].unicode () - 'A') * 20.0 - 180.0 + (loc[2].unicode () - '0') * 2.0;
    lat = (loc[1].unicode () - 'A') * 10.0 - 90.0 + (loc[3].unicode () - '0') * 1.0;
    double w = 2.0, h = 1.0;
    for (int i = 4; i + 1 < loc.size (); i += 2)
      {
        bool const letters = (i / 2) % 2 == 0;   // 5th/6th: letters, 7th/8th: digits, ...
        int const steps = letters ? 24 : 10;
        int const a = letters ? loc[i].unicode () - 'A' : loc[i].unicode () - '0';
        int const b = letters ? loc[i + 1].unicode () - 'A' : loc[i + 1].unicode () - '0';
        if (a < 0 || a >= steps || b < 0 || b >= steps) break;
        w /= steps; h /= steps;
        lon += a * w;
        lat += b * h;
      }
    lon += w / 2.0;
    lat += h / 2.0;
    return true;
  }

  void distance_bearing (double lat1, double lon1, double lat2, double lon2, double& km, int& az)
  {
    double const p1 = lat1 * kPi / 180.0, p2 = lat2 * kPi / 180.0;
    double const dl = (lon2 - lon1) * kPi / 180.0;
    double const a = std::sin ((p2 - p1) / 2) * std::sin ((p2 - p1) / 2)
      + std::cos (p1) * std::cos (p2) * std::sin (dl / 2) * std::sin (dl / 2);
    km = 2 * kEarthKm * std::atan2 (std::sqrt (a), std::sqrt (1 - a));
    double b = std::atan2 (std::sin (dl) * std::cos (p2),
                           std::cos (p1) * std::sin (p2) - std::sin (p1) * std::cos (p2) * std::cos (dl));
    az = int (std::lround (std::fmod (b * 180.0 / kPi + 360.0, 360.0)));
  }

  QTableWidgetItem * number_item (double value, QString const& text)
  {
    auto * item = new QTableWidgetItem;
    item->setData (Qt::DisplayRole, value);   // sorts as a number
    if (!text.isNull ()) item->setData (Qt::DisplayRole, text);
    item->setTextAlignment (Qt::AlignRight | Qt::AlignVCenter);
    return item;
  }

  // 160m < 80m < ... < 70cm, for the band list
  double band_order (QString const& band)
  {
    QString b = band.toLower ();
    double scale = 1.0;
    if (b.endsWith ("cm")) {b.chop (2); scale = 0.01;}
    else if (b.endsWith ("mm")) {b.chop (2); scale = 0.001;}
    else if (b.endsWith ('m')) b.chop (1);
    bool ok = false;
    double const v = b.toDouble (&ok);
    return ok ? -v * scale : 0.0;
  }
}

HeardByWindow::HeardByWindow (QSettings * settings, QWidget * parent)
  : QWidget {parent, Qt::Window}
  , ui_ {new Ui::HeardByWindow}
  , settings_ {settings}
  , refresh_timer_ {new QTimer {this}}
{
  ui_->setupUi (this);
  setAttribute (Qt::WA_QuitOnClose, false);
  setWindowTitle (tr ("Heard by"));

  // Calling N7V | reporting | heard me | responding | observed: one field each,
  // lit when it is true. Shown while DX Call holds a call.
  bar_ = new QWidget {this};
  auto * bar_layout = new QHBoxLayout {bar_};
  bar_layout->setContentsMargins (0, 0, 0, 0);
  bar_layout->setSpacing (4);
  auto const field = [this, bar_layout] (QString const& tip) {
    auto * l = new QLabel {bar_};
    l->setAlignment (Qt::AlignCenter);
    l->setToolTip (tip);
    bar_layout->addWidget (l, 1);
    return l;
  };
  bar_call_ = field (tr ("<html><head/><body><p>The station in DX Call.</p></body></html>"));
  bar_reporting_ = field (tr ("<html><head/><body><p><b>reporting</b>: this station sends its decodes to PSK Reporter "
                              "(it reported someone in the last 10 minutes). If it does not, \"heard me\" can never light up, "
                              "and that says nothing about whether it hears you.</p></body></html>"));
  bar_heard_ = field (tr ("<html><head/><body><p><b>heard me</b>: this station reported decoding you on PSK Reporter "
                          "in the last 10 minutes.</p></body></html>"));
  bar_responding_ = field (tr ("<html><head/><body><p><b>responding</b>: WS decoded this station sending a message to you "
                               "in the last 2 minutes.</p></body></html>"));
  bar_observed_ = field (tr ("<html><head/><body><p><b>observed</b>: other stations report this station on the air "
                             "(last 5 minutes), but WS has not decoded it sending to you. It may be answering you and you "
                             "do not copy it yet: be patient and keep calling.</p>"
                             "<p>PSK Reporter carries no message text, so this shows the station is transmitting, not to whom. "
                             "Reports can reach PSK Reporter a few minutes late.</p></body></html>"));
  bar_->setVisible (false);
  ui_->verticalLayout->insertWidget (1, bar_);

  ui_->table->setColumnCount (ColCount);
  ui_->table->setHorizontalHeaderLabels ({tr ("UTC"), tr ("Receiver"), tr ("Locator"), tr ("Country"),
        tr ("km"), tr ("Az"), tr ("SNR"), tr ("Band"), tr ("Mode"), tr ("Reports")});
  ui_->table->verticalHeader ()->setVisible (false);
  // Columns are sized when rows are added (refresh), not by ResizeToContents:
  // that re-measured every row for every cell set, and with a few dozen rows
  // and country names one refresh took longer than the next one was due --
  // the GUI never got back to its event loop (2026-11-26).
  ui_->table->horizontalHeader ()->setSectionResizeMode (QHeaderView::Interactive);
  ui_->table->horizontalHeader ()->setSectionResizeMode (ColCountry, QHeaderView::Stretch);
  ui_->table->sortByColumn (ColUtc, Qt::DescendingOrder);
  ui_->table->resizeColumnsToContents ();   // the headers, until rows come in

  ui_->cbBand->addItem (tr ("All"), QString {});
  ui_->cbMode->addItem (tr ("All"), QString {});
  ui_->cbAge->addItem (tr ("15 min"), 15 * 60);
  ui_->cbAge->addItem (tr ("1 h"), 3600);
  ui_->cbAge->addItem (tr ("3 h"), 3 * 3600);
  ui_->cbAge->addItem (tr ("6 h"), 6 * 3600);

  {
    SettingsGroup g {settings_, "HeardBy"};
    restoreGeometry (settings_->value ("geometry").toByteArray ());
    ui_->cbAge->setCurrentIndex (qBound (0, settings_->value ("age", 1).toInt (), ui_->cbAge->count () - 1));
    ui_->sbMinDist->setValue (settings_->value ("minDistance", 0).toInt ());
    ui_->cbMini->setChecked (settings_->value ("mini", false).toBool ());
  }
  set_mini (ui_->cbMini->isChecked ());
  connect (ui_->cbMini, &QCheckBox::toggled, this, [this] (bool on) {set_mini (on); save_settings ();});

  refresh_timer_->setSingleShot (true);
  refresh_timer_->setInterval (700);   // a burst of reports: one redraw
  connect (refresh_timer_, &QTimer::timeout, this, &HeardByWindow::refresh);
  auto * bar_tick = new QTimer {this}; // the bar's ages
  bar_tick->setInterval (5000);
  connect (bar_tick, &QTimer::timeout, this, &HeardByWindow::update_dx_bar);
  bar_tick->start ();
  auto * tick = new QTimer {this};     // ages go by without reports too
  tick->setInterval (30000);
  connect (tick, &QTimer::timeout, this, &HeardByWindow::schedule_refresh);
  tick->start ();

  connect (&feed_, &PskrMqtt::report, this, &HeardByWindow::add);
  connect (&feed_, &PskrMqtt::status, this, [this] (QString const& text, bool ok) {
      ui_->labStatus->setText (text);
      ui_->labStatus->setStyleSheet (ok ? QString {} : QString {"color: #c62828;"});
    });
  auto const changed = [this] {schedule_refresh (); save_settings ();};
  connect (ui_->cbBand, QOverload<int>::of (&QComboBox::currentIndexChanged), this, changed);
  connect (ui_->cbMode, QOverload<int>::of (&QComboBox::currentIndexChanged), this, changed);
  connect (ui_->cbAge, QOverload<int>::of (&QComboBox::currentIndexChanged), this, changed);
  connect (ui_->sbMinDist, QOverload<int>::of (&QSpinBox::valueChanged), this, changed);
  // PSK Reporter's map of my call, last hour (Uwe's preset)
  connect (ui_->pbMap, &QPushButton::clicked, this, [this] {
      if (call_.isEmpty ()) return;
      QDesktopServices::openUrl (QUrl {"https://pskreporter.info/pskmap?preset&callsign="
            + QString::fromLatin1 (QUrl::toPercentEncoding (call_))
            + "&timerange=3600&sparktime=9999&hideunrec=1&hidepink=1&showsnr=1&hidestats=1"});
    });
  connect (ui_->pbClear, &QPushButton::clicked, this, [this] {rows_.clear (); sized_rows_ = 0; refresh ();});
  refresh ();
}

HeardByWindow::~HeardByWindow ()
{
  feed_.stop ();
  delete ui_;
}

void HeardByWindow::setStation (QString const& call, QString const& grid, bool miles)
{
  bool const call_changed = call.trimmed ().toUpper () != call_;
  call_ = call.trimmed ().toUpper ();
  grid_ = grid.trimmed ();
  miles_ = miles;
  have_grid_ = locator_to_latlon (grid_, my_lat_, my_lon_);
  ui_->sbMinDist->setSuffix (miles_ ? tr (" mi") : tr (" km"));
  if (auto * header = ui_->table->horizontalHeaderItem (ColDistance)) header->setText (miles_ ? tr ("mi") : tr ("km"));
  setWindowTitle (call_.isEmpty () ? tr ("Heard by") : tr ("Heard by - %1").arg (call_));
  ui_->pbMap->setEnabled (!call_.isEmpty ());
  if (call_changed)
    {
      rows_.clear ();
      if (isVisible ()) feed_.start (call_);
    }
  schedule_refresh ();
}

void HeardByWindow::setDxCall (QString const& call)
{
  auto const base = Radio::base_callsign (call.trimmed ().toUpper ());
  if (base == dx_base_) return;
  dx_base_ = base;
  logged_ = false;
  restart_dx_watch ();
}

void HeardByWindow::qsoLogged (QString const& call)
{
  if (logged_ || dx_base_.isEmpty () || Radio::base_callsign (call.trimmed ().toUpper ()) != dx_base_) return;
  logged_ = true;
  restart_dx_watch ();
}

void HeardByWindow::setCq (bool on, QString const& text, bool calling)
{
  if (on == cq_ && text == cq_text_ && calling == calling_) return;
  calling_ = calling;
  bool const changed = on != cq_;
  cq_ = on;
  cq_text_ = text;
  if (changed) restart_dx_watch (); else update_dx_bar ();
}

// The followed call changed (DX Call, or CQ on/off): start over
void HeardByWindow::restart_dx_watch ()
{
  dx_since_ = QDateTime::currentSecsSinceEpoch ();
  dx_reported_ = dx_observed_ = dx_responded_ = 0;
  dx_reported_n_ = 0;
  dx_observers_.clear ();
  feed_.watch (dx ());
  update_dx_bar ();
  schedule_refresh ();
}

void HeardByWindow::dxResponded (QString const& call)
{
  if (dx ().isEmpty () || Radio::base_callsign (call.trimmed ().toUpper ()) != dx ()) return;
  dx_responded_ = QDateTime::currentSecsSinceEpoch ();
  update_dx_bar ();
}

// The subscriptions of my call and of the DX as receiver overlap (the DX
// reporting me): the broker may deliver such a report twice.
bool HeardByWindow::duplicate (PskrReport const& r)
{
  qint64 const now = QDateTime::currentSecsSinceEpoch ();
  if (seen_.size () > 2000)
    {
      for (auto it = seen_.begin (); it != seen_.end (); )
        if (now - it.value () > 600) it = seen_.erase (it); else ++it;
    }
  QString const key = r.sender + '|' + r.receiver + '|' + QString::number (r.time) + '|' + QString::number (r.frequency);
  if (seen_.contains (key)) return true;
  seen_.insert (key, now);
  return false;
}

void HeardByWindow::update_dx_bar ()
{
  bool const cq = cq_ && !cq_text_.isEmpty ();
  bar_->setVisible (cq || !dx ().isEmpty ());
  for (auto * l : {bar_reporting_, bar_heard_, bar_responding_, bar_observed_}) l->setVisible (!cq);
  if (cq)
    {
      bar_call_->setText (cq_text_);
      bar_call_->setStyleSheet ("QLabel {background: #e0e0e0; color: black; border: 1px solid #555; border-radius: 3px; padding: 2px 6px; font-weight: bold;}");
      return;
    }
  if (dx ().isEmpty ()) return;
  qint64 const now = QDateTime::currentSecsSinceEpoch ();
  auto const ago = [now] (qint64 t) {
    qint64 const age = qMax<qint64> (0, now - t);
    return age < 60 ? tr ("%1 s").arg (age) : age < 3600 ? tr ("%1 min").arg (age / 60) : tr ("%1 h").arg (age / 3600);
  };
  // lit: a color and bold dark text; dim: gray text in a light frame
  auto const show = [] (QLabel * l, QString const& text, char const * color) {
    l->setText (text);
    l->setStyleSheet (color
                      ? QString {"QLabel {background: %1; color: black; border: 1px solid #555; border-radius: 3px; padding: 2px 6px; font-weight: bold;}"}.arg (color)
                      : QString {"QLabel {color: gray; border: 1px solid #bbb; border-radius: 3px; padding: 2px 6px;}"});
  };
  show (bar_call_, (calling_ ? tr ("Calling %1") : tr ("Working %1")).arg (dx_base_), "#e0e0e0");

  if (dx_reported_ && now - dx_reported_ <= 600)
    show (bar_reporting_, tr ("reporting (%1)").arg (dx_reported_n_), "#b3d4fc");
  else
    show (bar_reporting_, now - dx_since_ < 600 ? tr ("reporting ?") : tr ("not reporting"), nullptr);

  Row const * heard = nullptr;
  for (auto const& row : rows_)
    if (Radio::base_callsign (row.receiver) == dx_base_ && (!heard || row.last > heard->last)) heard = &row;
  if (heard && now - heard->last <= 600)
    show (bar_heard_, tr ("heard me %1 dB, %2").arg (heard->snr).arg (ago (heard->last)), "#b9efb9");
  else
    show (bar_heard_, heard ? tr ("heard me %1 ago").arg (ago (heard->last)) : tr ("heard me"), nullptr);

  bool const responding = dx_responded_ && now - dx_responded_ <= 120;
  if (responding)
    show (bar_responding_, tr ("responding %1").arg (ago (dx_responded_)), "#3cc93c");
  else
    show (bar_responding_, dx_responded_ ? tr ("responded %1 ago").arg (ago (dx_responded_)) : tr ("responding"), nullptr);

  if (!responding && dx_observed_ && now - dx_observed_ <= 300)
    show (bar_observed_, tr ("observed %1, %2 stn").arg (ago (dx_observed_)).arg (dx_observers_.size ()), "#ffd54f");
  else
    show (bar_observed_, tr ("observed"), nullptr);
}

void HeardByWindow::showEvent (QShowEvent * e)
{
  feed_.start (call_);   // listens only while the window is open
  QWidget::showEvent (e);
}

void HeardByWindow::closeEvent (QCloseEvent * e)
{
  feed_.stop ();
  ui_->labStatus->setText (tr ("Not listening (window closed)"));
  save_settings ();
  QWidget::closeEvent (e);
}

void HeardByWindow::save_settings ()
{
  SettingsGroup g {settings_, "HeardBy"};
  settings_->setValue ("geometry", saveGeometry ());
  settings_->setValue ("age", ui_->cbAge->currentIndex ());
  settings_->setValue ("minDistance", ui_->sbMinDist->value ());
  settings_->setValue ("mini", ui_->cbMini->isChecked ());
}

// Mini: the counts only. The window shrinks to the filter row, the counts
// and the status line, and gets its list height back when unticked.
void HeardByWindow::set_mini (bool on)
{
  bool const list_shown = ui_->table->isVisibleTo (this);
  if (on != list_shown) return;   // already that way
  if (on)
    {
      full_height_ = height ();
      ui_->table->setVisible (false);
      adjustSize ();
      resize (width (), minimumSizeHint ().height ());
    }
  else
    {
      ui_->table->setVisible (true);
      resize (width (), qMax (full_height_, 300));
    }
}

void HeardByWindow::add (PskrReport const& r)
{
  if (duplicate (r)) return;
  if (!dx ().isEmpty ())
    {
      if (Radio::base_callsign (r.receiver) == dx_base_ && r.time >= dx_since_ - 300)   // the DX reports someone
        {
          dx_reported_ = qMax (dx_reported_, r.time);
          ++dx_reported_n_;
        }
      if (Radio::base_callsign (r.sender) == dx_base_)   // someone hears the DX
        {
          dx_observed_ = qMax (dx_observed_, r.time);
          dx_observers_.insert (r.receiver);
        }
    }
  // Only the reports of my own signal go into the list
  if (!r.sender.isEmpty () && Radio::base_callsign (r.sender) != Radio::base_callsign (call_))
    {
      update_dx_bar ();
      return;
    }
  QString const key = r.receiver + '|' + r.band + '|' + r.mode;
  auto it = rows_.find (key);
  if (it == rows_.end ())
    {
      if (rows_.size () >= kMaxRows) return;
      Row row;
      row.receiver = r.receiver;
      row.band = r.band;
      row.mode = r.mode;
      if (country_) row.country = country_ (r.receiver);
      it = rows_.insert (key, row);
    }
  Row& row = it.value ();
  if (!r.receiver_locator.isEmpty () && r.receiver_locator.size () >= row.locator.size ())
    {
      row.locator = r.receiver_locator;
      double lat, lon;
      if (have_grid_ && locator_to_latlon (row.locator, lat, lon))
        {
          distance_bearing (my_lat_, my_lon_, lat, lon, row.km, row.azimuth);
        }
    }
  if (r.time >= row.last)
    {
      row.last = r.time;
      row.snr = r.snr;
      row.frequency = r.frequency;
    }
  row.best_snr = qMax (row.best_snr, r.snr);
  ++row.reports;
  schedule_refresh ();
  if (!dx ().isEmpty () && Radio::base_callsign (r.receiver) == dx_base_) update_dx_bar ();
}

void HeardByWindow::schedule_refresh ()
{
  if (!refresh_timer_->isActive ()) refresh_timer_->start ();
}

bool HeardByWindow::passes (Row const& row, qint64 now) const
{
  auto const band = ui_->cbBand->currentData ().toString ();
  auto const mode = ui_->cbMode->currentData ().toString ();
  if (!band.isEmpty () && row.band != band) return false;
  if (!mode.isEmpty () && row.mode != mode) return false;
  if (now - row.last > ui_->cbAge->currentData ().toLongLong ()) return false;
  if (ui_->sbMinDist->value () > 0)
    {
      double const d = miles_ ? row.km / kKmPerMile : row.km;
      if (row.km < 0 || d < ui_->sbMinDist->value ()) return false;
    }
  return true;
}

void HeardByWindow::update_choices ()
{
  QSet<QString> bands, modes;
  for (auto const& row : rows_) {bands.insert (row.band); modes.insert (row.mode);}
  auto const fill = [] (QComboBox * box, QSet<QString> const& values, bool by_band) {
    QStringList list;                     // no iterator-range constructor before Qt 5.14
    for (auto const& v : values) list << v;
    std::sort (list.begin (), list.end (), [by_band] (QString const& a, QString const& b) {
        return by_band ? band_order (a) < band_order (b) : a < b;
      });
    for (auto const& v : list)
      if (!v.isEmpty () && box->findData (v) < 0) box->addItem (v, v);
  };
  fill (ui_->cbBand, bands, true);
  fill (ui_->cbMode, modes, false);
}

void HeardByWindow::refresh ()
{
  qint64 const now = QDateTime::currentSecsSinceEpoch ();
  for (auto it = rows_.begin (); it != rows_.end (); )   // keep 6 h
    {
      if (now - it->last > kKeepS) it = rows_.erase (it); else ++it;
    }
  update_choices ();

  QList<Row const *> shown;
  for (auto const& row : rows_)
    if (passes (row, now)) shown << &row;

  auto * t = ui_->table;
  bool const sorting = t->isSortingEnabled ();
  t->setUpdatesEnabled (false);
  t->setSortingEnabled (false);
  t->setRowCount (shown.size ());
  int r = 0;
  for (auto const * row : shown)
    {
      auto const utc = QDateTime::fromSecsSinceEpoch (row->last, Qt::UTC);
      auto * time_item = new QTableWidgetItem {utc.toString ("hh:mm:ss")};
      time_item->setData (Qt::UserRole, row->last);
      time_item->setData (Qt::DisplayRole, utc.toString ("hh:mm:ss"));
      time_item->setToolTip (tr ("%1 UTC, %2 kHz").arg (utc.toString ("yyyy-MM-dd hh:mm:ss")).arg (row->frequency / 1000.0, 0, 'f', 1));
      t->setItem (r, ColUtc, time_item);
      t->setItem (r, ColReceiver, new QTableWidgetItem {row->receiver});
      t->setItem (r, ColLocator, new QTableWidgetItem {row->locator});
      t->setItem (r, ColCountry, new QTableWidgetItem {row->country});
      if (row->km >= 0)
        {
          t->setItem (r, ColDistance, number_item (std::lround (miles_ ? row->km / kKmPerMile : row->km), QString {}));
          t->setItem (r, ColAz, number_item (row->azimuth, QString {}));
        }
      else
        {
          t->setItem (r, ColDistance, new QTableWidgetItem);
          t->setItem (r, ColAz, new QTableWidgetItem);
        }
      auto * snr = number_item (row->snr, QString {});
      snr->setToolTip (tr ("Latest %1 dB, best %2 dB").arg (row->snr).arg (row->best_snr));
      t->setItem (r, ColSnr, snr);
      t->setItem (r, ColBand, new QTableWidgetItem {row->band});
      t->setItem (r, ColMode, new QTableWidgetItem {row->mode});
      t->setItem (r, ColReports, number_item (row->reports, QString {}));
      // The station I am calling or working heard me: green. It may still be
      // working someone else, but it has me.
      if (!dx ().isEmpty () && Radio::base_callsign (row->receiver) == dx_base_)
        {
          for (int c = 0; c < ColCount; ++c)
            if (auto * item = t->item (r, c))
              {
                item->setBackground (QColor {0x9c, 0xe6, 0x9c});
                item->setForeground (Qt::black);
                if (c == ColReceiver)
                  {
                    auto f = item->font ();
                    f.setBold (true);
                    item->setFont (f);
                  }
              }
        }
      ++r;
    }
  t->setSortingEnabled (sorting);
  if (shown.size () > sized_rows_)   // more rows than when last sized: fit once
    {
      t->resizeColumnsToContents ();
      sized_rows_ = shown.size ();
    }
  t->setUpdatesEnabled (true);

  // Counts over what is shown
  QSet<QString> receivers, countries;
  QHash<QString, QSet<QString>> per_band;
  int reports = 0;
  Row const * farthest = nullptr;
  Row const * best = nullptr;
  for (auto const * row : shown)
    {
      receivers.insert (row->receiver);
      if (!row->country.isEmpty ()) countries.insert (row->country);
      per_band[row->band].insert (row->receiver);
      reports += row->reports;
      if (row->km >= 0 && (!farthest || row->km > farthest->km)) farthest = row;
      if (!best || row->best_snr > best->best_snr) best = row;
    }
  if (shown.isEmpty ())
    {
      ui_->labStats->setText (rows_.isEmpty () ? tr ("No reports yet. Reports start when you transmit and someone "
                                                     "decodes you (usually within a minute).")
                                               : tr ("No reports pass the filters."));
      return;
    }
  QStringList bands = per_band.keys ();  // Qt 5.12 has no QStringList (keyBegin, keyEnd)
  std::sort (bands.begin (), bands.end (), [] (QString const& a, QString const& b) {return band_order (a) < band_order (b);});
  QStringList band_counts;
  for (auto const& b : bands) band_counts << QString {"%1 %2"}.arg (b).arg (per_band[b].size ());
  QString text = tr ("<b>%1</b> receivers, <b>%2</b> reports, <b>%3</b> countries").arg (receivers.size ()).arg (reports).arg (countries.size ());
  if (band_counts.size () > 1) text += QString {" &nbsp;(%1)"}.arg (band_counts.join (", "));
  if (farthest)
    {
      text += tr (" &nbsp;&middot;&nbsp; farthest <b>%1</b> %2 %3 (%4)")
        .arg (farthest->receiver)
        .arg (std::lround (miles_ ? farthest->km / kKmPerMile : farthest->km))
        .arg (miles_ ? tr ("mi") : tr ("km"))
        .arg (farthest->country.isEmpty () ? farthest->locator : farthest->country);
    }
  if (best) text += tr (" &nbsp;&middot;&nbsp; best SNR <b>%1</b> %2 dB").arg (best->receiver).arg (best->best_snr);
  ui_->labStats->setText (text);
}
