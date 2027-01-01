#include "LogBookWindow.hpp"
#include "ui_LogBookWindow.h"
#include "ui_LogBookFields.h"
#include "ui_LogBookStats.h"

#include <algorithm>

#include <QAbstractTableModel>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDate>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFont>
#include <QHash>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QLockFile>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QStringList>
#include <QTableView>
#include <QTableWidget>
#include <QTime>
#include <QTimer>
#include <QUrl>

namespace
{
  struct Column
  {
    char const * field;
    char const * title;
  };

  // the columns of the table; every other field of a QSO is under "All fields"
  Column const columns[] {
    {"QSO_DATE", QT_TRANSLATE_NOOP ("LogBookWindow", "Date")},
    {"TIME_ON", QT_TRANSLATE_NOOP ("LogBookWindow", "On")},
    {"TIME_OFF", QT_TRANSLATE_NOOP ("LogBookWindow", "Off")},
    {"CALL", QT_TRANSLATE_NOOP ("LogBookWindow", "Call")},
    {"GRIDSQUARE", QT_TRANSLATE_NOOP ("LogBookWindow", "Grid")},
    {"BAND", QT_TRANSLATE_NOOP ("LogBookWindow", "Band")},
    {"FREQ", QT_TRANSLATE_NOOP ("LogBookWindow", "Freq (MHz)")},
    {"MODE", QT_TRANSLATE_NOOP ("LogBookWindow", "Mode")},
    {"SUBMODE", QT_TRANSLATE_NOOP ("LogBookWindow", "Submode")},
    {"RST_SENT", QT_TRANSLATE_NOOP ("LogBookWindow", "Sent")},
    {"RST_RCVD", QT_TRANSLATE_NOOP ("LogBookWindow", "Rcvd")},
    {"NAME", QT_TRANSLATE_NOOP ("LogBookWindow", "Name")},
    {"COMMENT", QT_TRANSLATE_NOOP ("LogBookWindow", "Comment")},
    {"PROP_MODE", QT_TRANSLATE_NOOP ("LogBookWindow", "Prop")},
    {"TX_PWR", QT_TRANSLATE_NOOP ("LogBookWindow", "Power")},
    {"STATION_CALLSIGN", QT_TRANSLATE_NOOP ("LogBookWindow", "Station")},
    {"MY_GRIDSQUARE", QT_TRANSLATE_NOOP ("LogBookWindow", "My grid")},
    {"OPERATOR", QT_TRANSLATE_NOOP ("LogBookWindow", "Operator")},
  };
  int const kColumns = sizeof columns / sizeof columns[0];

  int columnOf (char const * field)
  {
    for (int i = 0; i < kColumns; ++i)
      if (qstrcmp (columns[i].field, field) == 0) return i;
    return -1;
  }

  int const dateColumn = columnOf ("QSO_DATE");
  int const timeColumn = columnOf ("TIME_ON");
  int const freqColumn = columnOf ("FREQ");
  int const callColumn = columnOf ("CALL");
  int const gridColumn = columnOf ("GRIDSQUARE");
  int const bandColumn = columnOf ("BAND");
  int const modeColumn = columnOf ("MODE");
  int const submodeColumn = columnOf ("SUBMODE");

  QString translated (char const * text)
  {
    return QCoreApplication::translate ("LogBookWindow", text);
  }

  // 20261220 -> 2026-12-20, 101500 -> 10:15:00, 1015 -> 10:15
  QString shown (QString const& field, QString const& value)
  {
    if ((field == "QSO_DATE" || field == "QSO_DATE_OFF") && value.size () == 8)
      return value.left (4) + '-' + value.mid (4, 2) + '-' + value.mid (6);
    if ((field == "TIME_ON" || field == "TIME_OFF") && (value.size () == 4 || value.size () == 6))
      {
        auto text = value.left (2) + ':' + value.mid (2, 2);
        if (value.size () == 6) text += ':' + value.mid (4);
        return text;
      }
    return value;
  }

  // the frequency as the log has it (18.1, written by older versions), with
  // 3 decimals at least: 18.100; more digits stay
  QString shownFreq (QString const& value)
  {
    bool ok = false;
    double const mhz = value.toDouble (&ok);
    int const dot = value.indexOf ('.');
    int const decimals = dot < 0 ? 0 : value.size () - dot - 1;
    return ok && decimals < 3 ? QString::number (mhz, 'f', 3) : value;
  }

  bool allDigits (QString const& text)
  {
    return !text.isEmpty () && std::all_of (text.begin (), text.end (), [] (QChar c) {return c.isDigit ();});
  }

  // A typed value as it goes into the log, or an error text
  QString normalized (QString const& field, QString value, QString * error)
  {
    value = value.trimmed ();
    bool const required = field == "CALL" || field == "QSO_DATE" || field == "TIME_ON";
    if (value.isEmpty ())
      {
        if (required) *error = translated (QT_TRANSLATE_NOOP ("LogBookWindow", "%1 cannot be empty.")).arg (field);
        return value;
      }
    if (field == "QSO_DATE" || field == "QSO_DATE_OFF")
      {
        value.remove ('-');
        if (value.size () != 8 || !allDigits (value) || !QDate::fromString (value, "yyyyMMdd").isValid ())
          *error = translated (QT_TRANSLATE_NOOP ("LogBookWindow", "A date is written 2026-12-20 or 20261220."));
        return value;
      }
    if (field == "TIME_ON" || field == "TIME_OFF")
      {
        value.remove (':');
        if (!allDigits (value) || (value.size () != 4 && value.size () != 6)
            || !QTime::fromString (value.leftJustified (6, '0'), "HHmmss").isValid ())
          *error = translated (QT_TRANSLATE_NOOP ("LogBookWindow", "A time (UTC) is written 10:15, 10:15:30 or 101530."));
        return value;
      }
    if (field == "FREQ")
      {
        bool ok = false;
        value.replace (',', '.');
        value.toDouble (&ok);
        if (!ok) *error = translated (QT_TRANSLATE_NOOP ("LogBookWindow", "The frequency is in MHz, for example 14.074."));
        return value;
      }
    if (field == "CALL" || field == "STATION_CALLSIGN" || field == "OPERATOR")
      {
        value = value.toUpper ();
        if (value.contains (' ')) *error = translated (QT_TRANSLATE_NOOP ("LogBookWindow", "A call has no spaces."));
        return value;
      }
    if (field == "BAND") return value.toLower ();
    if (field == "GRIDSQUARE" || field == "MY_GRIDSQUARE" || field == "MODE"
        || field == "SUBMODE" || field == "PROP_MODE")
      return value.toUpper ();
    return value;
  }

  // bands in frequency order for the band filter
  QStringList const bandOrder {
    "2190m", "630m", "560m", "160m", "80m", "60m", "40m", "30m", "20m", "17m", "15m", "12m",
    "10m", "8m", "6m", "5m", "4m", "2m", "1.25m", "70cm", "33cm", "23cm", "13cm", "9cm",
    "6cm", "3cm", "1.25cm", "6mm", "4mm", "2.5mm", "2mm", "1mm", "submm"};

  // bands in frequency order, others after them
  bool bandBefore (QString const& a, QString const& b)
  {
    int const ia = bandOrder.indexOf (a);
    int const ib = bandOrder.indexOf (b);
    if (ia >= 0 && ib >= 0) return ia < ib;
    if (ia >= 0 || ib >= 0) return ia >= 0;
    return a < b;
  }
}

//
// The log as a table: one row per QSO, in file order
//
class LogBookModel final
  : public QAbstractTableModel
{
public:
  LogBookModel (AdifLog::Log * log, std::function<void (QString const&)> reject, QObject * parent)
    : QAbstractTableModel {parent}
    , log_ {log}
    , reject_ {reject}
  {
  }

  int rowCount (QModelIndex const& parent = {}) const override
  {
    return parent.isValid () ? 0 : cells_.size ();
  }

  int columnCount (QModelIndex const& parent = {}) const override
  {
    return parent.isValid () ? 0 : kColumns;
  }

  QVariant headerData (int section, Qt::Orientation orientation, int role) const override
  {
    if (orientation == Qt::Horizontal && section < kColumns)
      {
        if (role == Qt::DisplayRole) return translated (columns[section].title);
        if (role == Qt::ToolTipRole) return QString::fromLatin1 (columns[section].field);
      }
    return QAbstractTableModel::headerData (section, orientation, role);
  }

  QVariant data (QModelIndex const& index, int role) const override
  {
    if (!index.isValid () || index.row () >= cells_.size ()) return {};
    auto const& value = cells_[index.row ()][index.column ()];
    switch (role)
      {
      case Qt::DisplayRole:
        // the editor gets the frequency as it is: no change by just opening it
        return index.column () == freqColumn ? shownFreq (value) : shown (columns[index.column ()].field, value);
      case Qt::EditRole: return shown (columns[index.column ()].field, value);
      case Qt::UserRole: return value;
      default: return {};
      }
  }

  Qt::ItemFlags flags (QModelIndex const& index) const override
  {
    return QAbstractTableModel::flags (index) | Qt::ItemIsEditable;
  }

  bool setData (QModelIndex const& index, QVariant const& value, int role) override
  {
    if (role != Qt::EditRole || !index.isValid ()) return false;
    QString const field = QString::fromLatin1 (columns[index.column ()].field);
    QString error;
    auto const text = normalized (field, value.toString (), &error);
    if (!error.isEmpty ())
      {
        reject_ (error);
        return false;
      }
    auto& record = log_->records[index.row ()];
    if (record.value (field) == text) return false;
    record.setValue (field, text);
    recordChanged (index.row ());
    return true;
  }

  void reset ()
  {
    beginResetModel ();
    cells_.clear ();
    search_.clear ();
    for (int row = 0; row < log_->records.size (); ++row) cache (row);
    endResetModel ();
  }

  void recordChanged (int row)
  {
    cells_.remove (row);
    search_.remove (row);
    cache (row, true);
    Q_EMIT dataChanged (index (row, 0), index (row, kColumns - 1));
  }

  void appended (int count)
  {
    int const first = cells_.size ();
    beginInsertRows ({}, first, first + count - 1);
    for (int row = first; row < first + count; ++row) cache (row);
    endInsertRows ();
  }

  void removeRecords (QList<int> rows)
  {
    std::sort (rows.begin (), rows.end (), std::greater<int> ());
    for (int row : rows)
      {
        beginRemoveRows ({}, row, row);
        log_->records.remove (row);
        cells_.remove (row);
        search_.remove (row);
        endRemoveRows ();
      }
  }

  QString const& cell (int row, int column) const {return cells_[row][column];}
  QString const& searchText (int row) const {return search_[row];}

private:
  void cache (int row, bool insert = false)
  {
    auto const& record = log_->records[row];
    QStringList cells;
    for (auto const& column : columns) cells << record.value (QString::fromLatin1 (column.field));
    QString search;
    for (auto const& field : record.fields) search += AdifLog::decode (field.value) + '\x1f';
    if (insert)
      {
        cells_.insert (row, cells);
        search_.insert (row, search.toLower ());
      }
    else
      {
        cells_.append (cells);
        search_.append (search.toLower ());
      }
  }

  AdifLog::Log * log_;
  std::function<void (QString const&)> reject_;
  QVector<QStringList> cells_;          // the columns' values of each QSO
  QVector<QString> search_;             // all its values, lower case, for Find
};

//
// Find, band and mode filters; sorting by date and time
//
class LogBookFilter final
  : public QSortFilterProxyModel
{
public:
  explicit LogBookFilter (QObject * parent)
    : QSortFilterProxyModel {parent}
  {
  }

  void set (QString const& text, QString const& band, QString const& mode)
  {
    words_.clear ();
    for (auto const& word : text.toLower ().split (' '))
      if (!word.isEmpty ()) words_ << word;
    band_ = band;
    mode_ = mode;
    invalidateFilter ();
  }

protected:
  bool filterAcceptsRow (int row, QModelIndex const&) const override
  {
    auto const * model = static_cast<LogBookModel const *> (sourceModel ());
    if (!band_.isEmpty () && model->cell (row, bandColumn).toLower () != band_) return false;
    if (!mode_.isEmpty ())
      {
        auto const& submode = model->cell (row, submodeColumn);
        if ((submode.isEmpty () ? model->cell (row, modeColumn) : submode).toUpper () != mode_) return false;
      }
    auto const& text = model->searchText (row);
    for (auto const& word : words_)
      if (!text.contains (word)) return false;
    return true;
  }

  bool lessThan (QModelIndex const& left, QModelIndex const& right) const override
  {
    auto const * model = static_cast<LogBookModel const *> (sourceModel ());
    int const column = left.column ();
    auto const value = [model] (QModelIndex const& index, int column) {
        return model->cell (index.row (), column);
      };
    if (column == dateColumn)
      {
        auto const a = value (left, dateColumn) + value (left, timeColumn).leftJustified (6, '0');
        auto const b = value (right, dateColumn) + value (right, timeColumn).leftJustified (6, '0');
        return a < b;
      }
    if (column == freqColumn) return value (left, column).toDouble () < value (right, column).toDouble ();
    if (column == timeColumn)
      return value (left, column).leftJustified (6, '0') < value (right, column).leftJustified (6, '0');
    return value (left, column).compare (value (right, column), Qt::CaseInsensitive) < 0;
  }

private:
  QStringList words_;
  QString band_;
  QString mode_;
};

LogBookWindow::LogBookWindow (QSettings * settings, std::function<QString ()> logPath,
                              std::function<bool ()> shareLog, QString const& programVersion,
                              std::function<QString (QString const&)> countryOf, QWidget * parent)
  : QWidget {parent}
  , settings_ {settings}
  , logPath_ {logPath}
  , shareLog_ {shareLog}
  , programVersion_ {programVersion}
  , countryOf_ {countryOf}
  , ui_ {new Ui::LogBookWindow}
  , model_ {new LogBookModel {&log_, [this] (QString const& error) {status (error);}, this}}
  , filter_ {new LogBookFilter {this}}
  , watcher_ {new QFileSystemWatcher {this}}
  , changeTimer_ {new QTimer {this}}
{
  ui_->setupUi (this);
  QCoreApplication::instance ()->installEventFilter (this);   // see eventFilter ()
  setWindowTitle (QApplication::applicationName () + " - " + tr ("Logbook") + "[*]");
  setWindowFlags (Qt::Window);

  // file and folder
  connect (ui_->btnOpenFolder, &QPushButton::clicked, this, [this] {
      QDesktopServices::openUrl (QUrl::fromLocalFile (QFileInfo {path_}.absolutePath ()));
    });

  // find
  auto const refilter = [this] {
      filter_->set (ui_->leFind->text (), ui_->cbBand->currentData ().toString (), ui_->cbMode->currentData ().toString ());
      updateCount ();
    };
  connect (ui_->leFind, &QLineEdit::textChanged, this, refilter);
  connect (ui_->cbBand, static_cast<void (QComboBox::*) (int)> (&QComboBox::currentIndexChanged), this, refilter);
  connect (ui_->cbMode, static_cast<void (QComboBox::*) (int)> (&QComboBox::currentIndexChanged), this, refilter);

  // the table
  filter_->setSourceModel (model_);
  filter_->setSortRole (Qt::UserRole);
  ui_->table->setModel (filter_);
  ui_->table->setSortingEnabled (true);
  ui_->table->sortByColumn (dateColumn, Qt::DescendingOrder);
  ui_->table->verticalHeader ()->setDefaultSectionSize (ui_->table->fontMetrics ().height () + 6);
  ui_->table->horizontalHeader ()->setSectionsMovable (true);
  connect (model_, &QAbstractItemModel::dataChanged, this, [this] {setDirty (true); updateFilters ();});

  // columns on and off
  ui_->table->horizontalHeader ()->setContextMenuPolicy (Qt::CustomContextMenu);
  connect (ui_->table->horizontalHeader (), &QWidget::customContextMenuRequested, this, [this] (QPoint const& pos) {
      QMenu menu;
      for (int column = 0; column < kColumns; ++column)
        {
          auto * action = menu.addAction (translated (columns[column].title));
          action->setCheckable (true);
          action->setChecked (!ui_->table->isColumnHidden (column));
          connect (action, &QAction::toggled, this, [this, column] (bool on) {ui_->table->setColumnHidden (column, !on);});
        }
      menu.exec (ui_->table->horizontalHeader ()->mapToGlobal (pos));
    });

  // QSO menu
  auto * fieldsAction = new QAction {tr ("All fields..."), this};
  auto * deleteAction = new QAction {tr ("Delete"), this};
  deleteAction->setShortcut (QKeySequence::Delete);
  deleteAction->setShortcutContext (Qt::WidgetShortcut);
  ui_->table->addAction (deleteAction);
  connect (fieldsAction, &QAction::triggered, this, &LogBookWindow::editAllFields);
  connect (deleteAction, &QAction::triggered, this, &LogBookWindow::deleteSelected);
  ui_->table->setContextMenuPolicy (Qt::CustomContextMenu);
  connect (ui_->table, &QWidget::customContextMenuRequested, this, [this, fieldsAction, deleteAction] (QPoint const& pos) {
      auto const rows = selectedRows ();
      if (rows.isEmpty ()) return;
      fieldsAction->setEnabled (rows.size () == 1);
      QMenu menu;
      menu.addAction (fieldsAction);
      menu.addAction (deleteAction);
      menu.exec (ui_->table->viewport ()->mapToGlobal (pos));
    });

  // buttons
  settings_->beginGroup ("LogBook");
  ui_->cbSkipDuplicates->setChecked (settings_->value ("skipDuplicates", true).toBool ());
  settings_->endGroup ();
  connect (ui_->cbSkipDuplicates, &QCheckBox::toggled, this, [this] (bool on) {
      settings_->beginGroup ("LogBook");
      settings_->setValue ("skipDuplicates", on);
      settings_->endGroup ();
    });
  connect (ui_->btnFields, &QPushButton::clicked, this, &LogBookWindow::editAllFields);
  connect (ui_->btnDelete, &QPushButton::clicked, this, &LogBookWindow::deleteSelected);
  connect (ui_->btnImport, &QPushButton::clicked, this, &LogBookWindow::importAdif);
  connect (ui_->btnExport, &QPushButton::clicked, this, &LogBookWindow::exportLog);
  connect (ui_->btnReload, &QPushButton::clicked, this, [this] {
      if (dirty_ && QMessageBox::question (this, tr ("Logbook"), tr ("Read the log file again and lose the changes made here?"))
          != QMessageBox::Yes) return;
      load ();
    });
  connect (ui_->btnSave, &QPushButton::clicked, this, &LogBookWindow::save);
  connect (ui_->btnStats, &QPushButton::clicked, this, &LogBookWindow::showStats);

  // "today" in the QSO count starts again at 00:00 UTC
  auto * dayTimer = new QTimer {this};
  dayTimer->setInterval (30 * 1000);
  connect (dayTimer, &QTimer::timeout, this, [this] {
      if (QDateTime::currentDateTimeUtc ().date ().toString ("yyyyMMdd") != countDay_) updateCount ();
    });
  dayTimer->start ();

  // the file is read again when it changes and nothing was edited here; QSOs
  // logged meanwhile are added to the table otherwise
  changeTimer_->setSingleShot (true);
  changeTimer_->setInterval (500);  // WS writes a QSO in pieces
  connect (watcher_, &QFileSystemWatcher::fileChanged, changeTimer_, static_cast<void (QTimer::*) ()> (&QTimer::start));
  connect (changeTimer_, &QTimer::timeout, this, &LogBookWindow::fileChanged);

  settings_->beginGroup ("LogBook");
  restoreGeometry (settings_->value ("geometry").toByteArray ());
  auto const header = settings_->value ("header").toByteArray ();
  settings_->endGroup ();
  if (header.isEmpty ())
    {
      fitColumns_ = true;
      for (auto const * field : {"TIME_OFF", "TX_PWR", "STATION_CALLSIGN", "MY_GRIDSQUARE", "OPERATOR"})
        ui_->table->setColumnHidden (columnOf (field), true);
    }
  else ui_->table->horizontalHeader ()->restoreState (header);
  setDirty (false);
}

LogBookWindow::~LogBookWindow ()
{
  delete ui_;
}

void LogBookWindow::showLog ()
{
  if (path_ != logPath_ () && maybeSave (AskMode::WithCancel)) load ();
  showNormal ();
  raise ();
  activateWindow ();
}

// Quit (macOS Cmd+Q, log out) closes every window before WS's own close:
// that close is not the user's, so "WasOpen" survives it. A refused quit
// clears the flag again at the next event loop pass.
bool LogBookWindow::eventFilter (QObject * watched, QEvent * event)
{
  if (watched == QCoreApplication::instance () && event->type () == QEvent::Quit && !quitting_)
    {
      quitting_ = true;
      QTimer::singleShot (0, this, [this] {quitting_ = false;});
    }
  return QWidget::eventFilter (watched, event);
}

void LogBookWindow::closeForQuit ()
{
  quitting_ = true;
  maybeSave (AskMode::NoCancel);
  setDirty (false);
  close ();
}

void LogBookWindow::closeEvent (QCloseEvent * event)
{
  if (!maybeSave (AskMode::WithCancel))
    {
      event->ignore ();
      return;
    }
  settings_->beginGroup ("LogBook");
  settings_->setValue ("geometry", saveGeometry ());
  settings_->setValue ("header", ui_->table->horizontalHeader ()->saveState ());
  // open again at the next start if WS closes with the window open
  if (isVisible ()) settings_->setValue ("WasOpen", quitting_);
  settings_->endGroup ();
  // read again when opened next time: the file may change meanwhile
  setDirty (false);
  path_.clear ();
  QWidget::closeEvent (event);
}

// true: go on (saved, discarded or nothing to save)
bool LogBookWindow::maybeSave (AskMode mode)
{
  if (!dirty_) return true;
  auto buttons = QMessageBox::Save | QMessageBox::Discard;
  if (mode == AskMode::WithCancel) buttons |= QMessageBox::Cancel;
  switch (QMessageBox::question (this, tr ("Logbook"), tr ("Save the changes made to the log?"), buttons))
    {
    case QMessageBox::Save: return save () || mode == AskMode::NoCancel;
    case QMessageBox::Discard: return true;
    default: return false;
    }
}

bool LogBookWindow::load ()
{
  if (!watcher_->files ().isEmpty ()) watcher_->removePaths (watcher_->files ());
  path_ = logPath_ ();
  ui_->labPath->setText (QDir::toNativeSeparators (path_));
  QFile file {path_};
  loaded_.clear ();
  bool ok = true;
  if (file.exists ())
    {
      ok = file.open (QIODevice::ReadOnly);
      if (ok) loaded_ = file.readAll ();
      watcher_->addPath (path_);
    }
  int const scroll = ui_->table->verticalScrollBar ()->value ();
  log_ = AdifLog::parse (loaded_);
  model_->reset ();
  if (fitColumns_ && model_->rowCount ())
    {
      fitColumns_ = false;
      ui_->table->horizontalHeader ()->setResizeContentsPrecision (500);   // rows looked at
      ui_->table->resizeColumnsToContents ();
      for (int column = 0; column < kColumns; ++column)
        ui_->table->setColumnWidth (column, qMin (ui_->table->columnWidth (column), 260));
    }
  ui_->table->verticalScrollBar ()->setValue (scroll);
  setDirty (false);
  changedOutside_ = false;
  updateFilters ();
  if (!ok) status (tr ("Cannot read the log file: %1").arg (file.errorString ()));
  else if (!file.exists ()) status (tr ("No QSO has been logged yet: the file does not exist."));
  else status ({});
  return ok;
}

// The file now holds `current`. If that is what was read here plus records
// added at its end (QSOs logged meanwhile), take those into the table.
bool LogBookWindow::takeAppended (QByteArray const& current)
{
  if (current.size () < loaded_.size () || !current.startsWith (loaded_)) return false;
  auto const more = AdifLog::parse ("<eoh>\n" + log_.trailing + current.mid (loaded_.size ()));
  log_.trailing = more.trailing;
  for (auto const& record : more.records) log_.records.append (record);
  if (!more.records.isEmpty ())
    {
      model_->appended (more.records.size ());
      updateFilters ();
      status (tr ("%n QSO(s) logged meanwhile added.", "", more.records.size ()));
    }
  loaded_ = current;
  return true;
}

void LogBookWindow::fileChanged ()
{
  if (path_.isEmpty ()) return;
  // a file replaced as a whole drops out of the watch
  if (QFileInfo::exists (path_) && !watcher_->files ().contains (path_)) watcher_->addPath (path_);
  QFile file {path_};
  QByteArray current;
  if (file.open (QIODevice::ReadOnly)) current = file.readAll ();
  if (current == loaded_) return;
  if (!dirty_)
    {
      if (!takeAppended (current))
        {
          load ();
          status (tr ("The log file was changed by another program and has been read again."));
        }
      return;
    }
  if (!takeAppended (current))
    {
      changedOutside_ = true;
      status (tr ("The log file was changed by another program. Save will ask what to keep."));
    }
}

bool LogBookWindow::save ()
{
  if (!dirty_) return true;
  // the lock other WS instances take to log to a shared log
  QLockFile lock {path_ + ".lock"};
  lock.setStaleLockTime (30000);
  if (!lock.tryLock (3000) && shareLog_ ())
    {
      status (tr ("The shared log is in use by another WS instance. Try again."));
      return false;
    }
  QFile file {path_};
  QByteArray current;
  if (file.exists ())
    {
      if (!file.open (QIODevice::ReadOnly))
        {
          status (tr ("Cannot read the log file: %1").arg (file.errorString ()));
          return false;
        }
      current = file.readAll ();
      file.close ();
    }
  if (current != loaded_ && !takeAppended (current))
    {
      QMessageBox box {QMessageBox::Warning, tr ("Logbook"),
          tr ("The log file was changed by another program since it was read here."),
          QMessageBox::NoButton, this};
      box.setInformativeText (tr ("Overwrite it with the log shown here, or read it again and lose the changes made here?"));
      auto * overwrite = box.addButton (tr ("Overwrite"), QMessageBox::DestructiveRole);
      auto * reload = box.addButton (tr ("Read again"), QMessageBox::AcceptRole);
      box.addButton (QMessageBox::Cancel);
      box.exec ();
      if (box.clickedButton () == reload)
        {
          load ();
          return false;
        }
      if (box.clickedButton () != overwrite) return false;
    }

  // a backup of the file as it was, once per window
  if (!backedUp_ && !current.isEmpty ())
    {
      QFile backup {path_ + '.' + QDateTime::currentDateTime ().toString ("yyyyMMdd-HHmmss") + ".bak"};
      if (!backup.open (QIODevice::WriteOnly) || backup.write (current) != current.size ())
        {
          status (tr ("Cannot write the backup copy %1: %2 - nothing saved.")
                  .arg (QDir::toNativeSeparators (backup.fileName ()), backup.errorString ()));
          return false;
        }
      backedUp_ = true;
    }

  if (log_.header.isEmpty () && !log_.records.isEmpty () && current.isEmpty ())
    log_.header = AdifLog::newHeader (programVersion_, log_.eol);
  auto const bytes = AdifLog::serialize (log_);
  QSaveFile out {path_};
  bool written = out.open (QIODevice::WriteOnly) && out.write (bytes) == bytes.size () && out.commit ();
  if (!written)
    {
      // replacing the file fails while another program holds it open
      // (Windows); write into it instead, the backup is there
      QFile direct {path_};
      written = direct.open (QIODevice::WriteOnly | QIODevice::Truncate) && direct.write (bytes) == bytes.size ();
      if (!written)
        {
          status (tr ("Cannot write the log file: %1").arg (direct.errorString ()));
          return false;
        }
    }
  loaded_ = bytes;
  int const scroll = ui_->table->verticalScrollBar ()->value ();
  log_ = AdifLog::parse (bytes);     // every record as it is in the file now
  model_->reset ();
  ui_->table->verticalScrollBar ()->setValue (scroll);
  if (!watcher_->files ().contains (path_)) watcher_->addPath (path_);
  setDirty (false);
  changedOutside_ = false;
  updateFilters ();
  status (tr ("Saved: %n QSO(s) in the log.", "", log_.records.size ()));
  Q_EMIT logSaved ();
  return true;
}

void LogBookWindow::setDirty (bool dirty)
{
  dirty_ = dirty;
  setWindowModified (dirty);
  ui_->btnSave->setEnabled (dirty);
}

// band and mode lists from the log, keeping the current choice
void LogBookWindow::updateFilters ()
{
  QSet<QString> bands;
  QSet<QString> modes;
  for (int row = 0; row < model_->rowCount (); ++row)
    {
      auto const band = model_->cell (row, bandColumn).toLower ();
      if (!band.isEmpty ()) bands << band;
      auto const& submode = model_->cell (row, submodeColumn);
      auto const mode = (submode.isEmpty () ? model_->cell (row, modeColumn) : submode).toUpper ();
      if (!mode.isEmpty ()) modes << mode;
    }
  auto sortedBands = bands.values ();
  std::sort (sortedBands.begin (), sortedBands.end (), bandBefore);
  auto sortedModes = modes.values ();
  std::sort (sortedModes.begin (), sortedModes.end ());
  auto const fill = [] (QComboBox * box, QString const& all, QStringList const& items) {
      auto const current = box->currentData ().toString ();
      QSignalBlocker blocker {box};
      box->clear ();
      box->addItem (all, QString {});
      for (auto const& item : items) box->addItem (item, item);
      box->setCurrentIndex (qMax (0, box->findData (current)));
    };
  fill (ui_->cbBand, tr ("All bands"), sortedBands);
  fill (ui_->cbMode, tr ("All modes"), sortedModes);
  filter_->set (ui_->leFind->text (), ui_->cbBand->currentData ().toString (), ui_->cbMode->currentData ().toString ());
  updateCount ();
}

void LogBookWindow::updateCount ()
{
  int const shown = filter_->rowCount ();
  int const all = model_->rowCount ();
  // QSOs of the whole log with today's UTC date, as the dates in the log
  countDay_ = QDateTime::currentDateTimeUtc ().date ().toString ("yyyyMMdd");
  int today {0};
  for (int row = 0; row < all; ++row)
    if (model_->cell (row, dateColumn) == countDay_) ++today;
  auto const qsos = shown == all ? tr ("%n QSO(s)", "", all) : tr ("%1 of %n QSO(s)", "", all).arg (shown);
  ui_->labCount->setText (tr ("%1, %n today", "QSOs logged today (UTC date)", today).arg (qsos));
}

void LogBookWindow::status (QString const& text)
{
  ui_->labStatus->setText (text);
  ui_->labStatus->setVisible (!text.isEmpty ());
}

QList<int> LogBookWindow::selectedRows () const
{
  QList<int> rows;
  for (auto const& index : ui_->table->selectionModel ()->selectedRows ())
    rows << filter_->mapToSource (index).row ();
  return rows;
}

QList<int> LogBookWindow::rowsToExport () const
{
  auto rows = selectedRows ();
  if (rows.size () > 1)
    {
      // in the order shown
      QSet<int> selected;                 // (no range constructor in Qt 5.12)
      for (int row : rows) selected << row;
      QList<int> ordered;
      for (int i = 0; i < filter_->rowCount (); ++i)
        {
          int const row = filter_->mapToSource (filter_->index (i, 0)).row ();
          if (selected.contains (row)) ordered << row;
        }
      return ordered;
    }
  rows.clear ();
  for (int i = 0; i < filter_->rowCount (); ++i) rows << filter_->mapToSource (filter_->index (i, 0)).row ();
  return rows;
}

void LogBookWindow::deleteSelected ()
{
  auto const rows = selectedRows ();
  if (rows.isEmpty ()) return;
  QString what;
  if (rows.size () == 1)
    {
      int const row = rows.first ();
      what = tr ("Delete the QSO with %1 on %2?").arg (model_->cell (row, columnOf ("CALL")),
                                                     shown ("QSO_DATE", model_->cell (row, dateColumn)));
    }
  else what = tr ("Delete %n QSO(s)?", "", rows.size ());
  if (QMessageBox::question (this, tr ("Logbook"), what + "\n\n" + tr ("They leave the log file when you save."))
      != QMessageBox::Yes) return;
  model_->removeRecords (rows);
  setDirty (true);
  updateFilters ();
  status (tr ("%n QSO(s) deleted. Save writes the change to the log file.", "", rows.size ()));
}

void LogBookWindow::editAllFields ()
{
  auto const rows = selectedRows ();
  if (rows.size () != 1)
    {
      status (tr ("Select one QSO to see all its fields."));
      return;
    }
  int const row = rows.first ();
  auto& record = log_.records[row];

  QDialog dialog {this};
  Ui::LogBookFields form;
  form.setupUi (&dialog);
  dialog.setWindowTitle (tr ("All fields: %1").arg (record.value ("CALL")));
  auto * table = form.table;
  table->setRowCount (record.fields.size ());
  for (int i = 0; i < record.fields.size (); ++i)
    {
      table->setItem (i, 0, new QTableWidgetItem {QString::fromLatin1 (record.fields[i].name).toUpper ()});
      table->setItem (i, 1, new QTableWidgetItem {AdifLog::decode (record.fields[i].value)});
    }
  table->resizeColumnToContents (0);
  connect (form.btnAddField, &QPushButton::clicked, &dialog, [table] {
      int const i = table->rowCount ();
      table->insertRow (i);
      table->setItem (i, 0, new QTableWidgetItem);
      table->setItem (i, 1, new QTableWidgetItem);
      table->setCurrentCell (i, 0);
      table->editItem (table->item (i, 0));
    });
  connect (form.btnRemoveField, &QPushButton::clicked, &dialog, [table] {
      if (table->currentRow () >= 0) table->removeRow (table->currentRow ());
    });
  if (dialog.exec () != QDialog::Accepted) return;

  // the fields as entered; values not changed keep their bytes
  QVector<AdifLog::Field> fields;
  for (int i = 0; i < table->rowCount (); ++i)
    {
      auto const name = table->item (i, 0) ? table->item (i, 0)->text ().trimmed ().toUpper () : QString {};
      auto const text = table->item (i, 1) ? table->item (i, 1)->text () : QString {};
      if (name.isEmpty () || text.isEmpty ()) continue;
      bool nameOk = true;
      for (auto const& c : name)
        if (!(c.isLetterOrNumber () && c.unicode () < 128) && c != '_') nameOk = false;
      if (!nameOk)
        {
          status (tr ("A field name has only letters, digits and _: %1").arg (name));
          return;
        }
      QString error;
      auto const value = columnOf (name.toLatin1 ().constData ()) >= 0 ? normalized (name, text, &error) : text;
      if (!error.isEmpty ())
        {
          status (error);
          return;
        }
      AdifLog::Field field {name.toLower ().toLatin1 (), value.toUtf8 (), {}};
      for (auto const& old : record.fields)
        if (QString::fromLatin1 (old.name).compare (name, Qt::CaseInsensitive) == 0
            && AdifLog::decode (old.value) == value)
          field = old;
      fields.append (field);
    }
  bool same = fields.size () == record.fields.size ();
  for (int i = 0; same && i < fields.size (); ++i)
    same = fields[i].name == record.fields[i].name && fields[i].value == record.fields[i].value;
  if (same) return;
  record.fields = fields;
  record.raw.clear ();
  model_->recordChanged (row);
}

void LogBookWindow::importAdif ()
{
  settings_->beginGroup ("LogBook");
  auto const folder = settings_->value ("importFolder", QFileInfo {path_}.absolutePath ()).toString ();
  settings_->endGroup ();
  auto const files = QFileDialog::getOpenFileNames (this, tr ("Import ADIF"), folder,
                                                    tr ("ADIF files (*.adi *.adif);;All files (*)"));
  if (files.isEmpty ()) return;
  settings_->beginGroup ("LogBook");
  settings_->setValue ("importFolder", QFileInfo {files.first ()}.absolutePath ());
  settings_->endGroup ();

  bool const skip = ui_->cbSkipDuplicates->isChecked ();
  QSet<QString> known;
  for (auto const& record : log_.records) known << record.duplicateKey ();
  int added = 0;
  int duplicates = 0;
  int noCall = 0;
  QStringList unreadable;
  for (auto const& name : files)
    {
      QFile file {name};
      if (!file.open (QIODevice::ReadOnly))
        {
          unreadable << QFileInfo {name}.fileName ();
          continue;
        }
      auto const imported = AdifLog::parse (file.readAll ());
      for (auto record : imported.records)
        {
          if (record.value ("CALL").trimmed ().isEmpty ())
            {
              ++noCall;
              continue;
            }
          auto const key = record.duplicateKey ();
          if (known.contains (key))
            {
              ++duplicates;
              if (skip) continue;
            }
          known << key;
          record.raw.clear ();          // written as WS writes a QSO
          log_.records.append (record);
          ++added;
        }
    }
  if (added)
    {
      model_->appended (added);
      setDirty (true);
      updateFilters ();
    }
  QStringList text;
  text << tr ("%n QSO(s) imported.", "", added);
  if (duplicates)
    text << (skip ? tr ("%n already in the log, skipped.", "", duplicates)
                  : tr ("%n of them already in the log (Skip duplicates is off).", "", duplicates));
  if (noCall) text << tr ("%n without a call, skipped.", "", noCall);
  if (!unreadable.isEmpty ()) text << tr ("Cannot read: %1.").arg (unreadable.join (", "));
  if (added) text << tr ("Save writes them to the log file.");
  status (text.join (' '));
}

void LogBookWindow::exportLog ()
{
  auto const rows = rowsToExport ();
  if (rows.isEmpty ())
    {
      status (tr ("No QSO to export."));
      return;
    }
  settings_->beginGroup ("LogBook");
  auto const folder = settings_->value ("exportFolder", QFileInfo {path_}.absolutePath ()).toString ();
  settings_->endGroup ();
  QString const adif {tr ("ADIF file (*.adi)")};
  QString const csv {tr ("CSV file for spreadsheets (*.csv)")};
  QString chosen;
  auto name = QFileDialog::getSaveFileName (this, tr ("Export %n QSO(s)", "", rows.size ()),
                                            QDir {folder}.absoluteFilePath ("export.adi"),
                                            adif + ";;" + csv, &chosen);
  if (name.isEmpty ()) return;
  settings_->beginGroup ("LogBook");
  settings_->setValue ("exportFolder", QFileInfo {name}.absolutePath ());
  settings_->endGroup ();
  bool const asCsv = chosen == csv || name.endsWith (".csv", Qt::CaseInsensitive);

  QByteArray bytes;
  if (asCsv)
    {
      auto const quoted = [] (QString text) {
          if (text.contains (',') || text.contains ('"') || text.contains ('\n'))
            text = '"' + text.replace ("\"", "\"\"") + '"';
          return text;
        };
      // the columns shown, in the order shown, as shown
      QList<int> order;
      auto const * header = ui_->table->horizontalHeader ();
      for (int visual = 0; visual < header->count (); ++visual)
        {
          int const column = header->logicalIndex (visual);
          if (!header->isSectionHidden (column)) order << column;
        }
      QStringList line;
      for (int column : order) line << quoted (translated (columns[column].title));
      bytes += "\xEF\xBB\xBF" + line.join (',').toUtf8 () + "\r\n";   // BOM: spreadsheets read UTF-8
      for (int row : rows)
        {
          line.clear ();
          for (int column : order) line << quoted (shown (columns[column].field, model_->cell (row, column)));
          bytes += line.join (',').toUtf8 () + "\r\n";
        }
    }
  else
    {
      bytes = AdifLog::newHeader (programVersion_, "\r\n");
      for (int row : rows) bytes += AdifLog::recordBytes (log_.records[row], "\r\n");
    }
  QSaveFile out {name};
  if (!out.open (QIODevice::WriteOnly) || out.write (bytes) != bytes.size () || !out.commit ())
    {
      status (tr ("Cannot write %1: %2").arg (QDir::toNativeSeparators (name), out.errorString ()));
      return;
    }
  status (tr ("%n QSO(s) exported to %1.", "", rows.size ()).arg (QDir::toNativeSeparators (name)));
}

// Stats: counts of the QSOs shown (Find, band and mode choose them)
void LogBookWindow::showStats ()
{
  QList<int> rows;
  for (int i = 0; i < filter_->rowCount (); ++i) rows << filter_->mapToSource (filter_->index (i, 0)).row ();
  int const all = model_->rowCount ();

  struct Counts
  {
    QHash<QString, int> modes;
    int qsos {0};
    QSet<QString> calls;
    QSet<QString> grids;
    QSet<QString> entities;
  };
  // today, this month, this year: UTC dates, as in the log
  QString const today = QDateTime::currentDateTimeUtc ().date ().toString ("yyyyMMdd");
  int qsosToday {0};
  int qsosMonth {0};
  int qsosYear {0};
  QHash<QString, int> perDay;
  QString first;
  QString last;
  QHash<QString, Counts> perBand;
  Counts total;
  QSet<QString> modeSet;
  QHash<QString, QString> entityOf;   // each call looked up once
  // without the country file (cty.dat) every lookup is empty: no DXCC count then
  bool const dxcc = countryOf_ && !countryOf_ ("K1ABC").isEmpty ();
  for (int row : rows)
    {
      auto const& date = model_->cell (row, dateColumn);
      if (date.size () == 8)
        {
          if (date == today) ++qsosToday;
          if (date.left (6) == today.left (6)) ++qsosMonth;
          if (date.left (4) == today.left (4)) ++qsosYear;
          ++perDay[date];
          if (first.isEmpty () || date < first) first = date;
          if (date > last) last = date;
        }
      auto const call = model_->cell (row, callColumn).toUpper ();
      auto const grid = model_->cell (row, gridColumn).left (4).toUpper ();
      QString entity;
      if (dxcc && !call.isEmpty ())
        {
          auto known = entityOf.find (call);
          if (known == entityOf.end ()) known = entityOf.insert (call, countryOf_ (call));
          entity = known.value ();
        }
      auto band = model_->cell (row, bandColumn).toLower ();
      if (band.isEmpty ()) band = "?";
      auto const& submode = model_->cell (row, submodeColumn);
      auto mode = (submode.isEmpty () ? model_->cell (row, modeColumn) : submode).toUpper ();
      if (mode.isEmpty ()) mode = "?";
      modeSet << mode;
      for (Counts * counts : {&perBand[band], &total})
        {
          ++counts->modes[mode];
          ++counts->qsos;
          if (!call.isEmpty ()) counts->calls << call;
          if (grid.size () == 4) counts->grids << grid;
          if (!entity.isEmpty ()) counts->entities << entity;
        }
    }
  QString bestDay;
  int bestCount {0};
  for (auto day = perDay.constBegin (); day != perDay.constEnd (); ++day)
    if (day.value () > bestCount || (day.value () == bestCount && day.key () > bestDay))
      {
        bestDay = day.key ();
        bestCount = day.value ();
      }

  QDialog dialog {this};
  Ui::LogBookStats stats;
  stats.setupUi (&dialog);
  dialog.setWindowTitle (QApplication::applicationName () + " - " + tr ("Logbook Stats"));
  stats.labScope->setText (rows.size () == all
                           ? tr ("All %n QSO(s) of the log.", "", all)
                           : tr ("The %1 QSOs shown, of %n in the log (Find, band and mode choose them).", "", all).arg (rows.size ()));

  auto const dateText = [] (QString const& date) {
      return date.isEmpty () ? QString {"-"} : date.left (4) + '-' + date.mid (4, 2) + '-' + date.mid (6);
    };
  auto const number = [] (int n) {return QString::number (n);};
  auto const line = [] (QString const& a, QString const& aValue, QString const& b, QString const& bValue) {
      return QString {"<tr><td>%1</td><td align=\"right\"><b>%2</b></td><td width=\"30\"></td>"
                      "<td>%3</td><td align=\"right\"><b>%4</b></td></tr>"}
        .arg (a.toHtmlEscaped (), aValue.toHtmlEscaped (), b.toHtmlEscaped (), bValue.toHtmlEscaped ());
    };
  QString html {"<table cellspacing=\"2\">"};
  html += line (tr ("Today (UTC)"), number (qsosToday), tr ("Different calls"), number (total.calls.size ()));
  html += line (tr ("This month"), number (qsosMonth), tr ("Grids"), number (total.grids.size ()));
  html += line (tr ("This year"), number (qsosYear), tr ("DXCC entities"),
                dxcc ? number (total.entities.size ()) : QString {"-"});
  html += line (tr ("First QSO"), dateText (first), tr ("Best day"),
                bestCount ? tr ("%1, %n QSO(s)", "", bestCount).arg (dateText (bestDay)) : QString {"-"});
  html += line (tr ("Last QSO"), dateText (last), tr ("Days with QSOs"), number (perDay.size ()));
  html += "</table>";
  stats.labSummary->setText (html);

  // QSOs per band and mode; per band also the calls, grids and DXCC entities
  auto bands = perBand.keys ();
  std::sort (bands.begin (), bands.end (), bandBefore);
  auto modes = modeSet.values ();
  std::sort (modes.begin (), modes.end ());
  QStringList titles = modes;
  titles << tr ("Total") << tr ("Calls") << tr ("Grids");
  if (dxcc) titles << tr ("DXCC");
  QStringList rowTitles = bands;
  rowTitles << tr ("Total");
  auto * table = stats.tableBands;
  table->setColumnCount (titles.size ());
  table->setRowCount (rowTitles.size ());
  table->setHorizontalHeaderLabels (titles);
  table->setVerticalHeaderLabels (rowTitles);
  QFont bold {table->font ()};
  bold.setBold (true);
  for (int r = 0; r < rowTitles.size (); ++r)
    {
      Counts const& counts = r < bands.size () ? *perBand.constFind (bands[r]) : total;
      QList<int> values;
      for (auto const& mode : modes) values << counts.modes.value (mode);
      values << counts.qsos << counts.calls.size () << counts.grids.size ();
      if (dxcc) values << counts.entities.size ();
      for (int c = 0; c < values.size (); ++c)
        {
          auto * item = new QTableWidgetItem {values[c] ? QString::number (values[c]) : QString {}};
          item->setTextAlignment (Qt::AlignRight | Qt::AlignVCenter);
          if (r == bands.size () || c == modes.size ()) item->setFont (bold);
          table->setItem (r, c, item);
        }
    }
  table->verticalHeader ()->setDefaultSectionSize (table->fontMetrics ().height () + 6);
  table->resizeColumnsToContents ();

  settings_->beginGroup ("LogBook");
  dialog.restoreGeometry (settings_->value ("statsGeometry").toByteArray ());
  settings_->endGroup ();
  dialog.exec ();
  settings_->beginGroup ("LogBook");
  settings_->setValue ("statsGeometry", dialog.saveGeometry ());
  settings_->endGroup ();
}
