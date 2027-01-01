#ifndef WSJTX_WIDGETS_LOG_BOOK_WINDOW_HPP
#define WSJTX_WIDGETS_LOG_BOOK_WINDOW_HPP

#include <functional>

#include <QByteArray>
#include <QString>
#include <QWidget>

#include "logbook/AdifLog.hpp"

class QCloseEvent;
class QEvent;
class QFileSystemWatcher;
class QSettings;
class QTimer;
class LogBookModel;
class LogBookFilter;

namespace Ui
{
  class LogBookWindow;
}

//! View > Logbook: the QSOs of the ADIF log (wsjtx_log.adi) in a table, to
//! browse, find, edit, delete, import and export them.
//!
//! Changes are kept in the window until Save. Save takes the "Share
//! logbook" lock, keeps QSOs that were logged meanwhile, makes a backup copy
//! of the file the first time, and writes only the edited QSOs anew; all
//! other bytes of the file stay as they were.
class LogBookWindow final
  : public QWidget
{
  Q_OBJECT

public:
  LogBookWindow (QSettings *, std::function<QString ()> logPath, std::function<bool ()> shareLog,
                 QString const& programVersion,
                 std::function<QString (QString const& call)> countryOf = {},   //!< DXCC entity, for Stats
                 QWidget * parent = nullptr);
  ~LogBookWindow ();

  //! Show the window; reads the log again if its path changed.
  void showLog ();
  //! WS is closing: offer to save unsaved changes (no Cancel), then close.
  void closeForQuit ();

  //! The log file was written: WS reads it again for "worked before".
  Q_SIGNAL void logSaved ();

protected:
  bool eventFilter (QObject *, QEvent *) override;
  void closeEvent (QCloseEvent *) override;

private:
  enum class AskMode {WithCancel, NoCancel};
  bool maybeSave (AskMode);
  bool load ();
  bool save ();
  void fileChanged ();
  bool takeAppended (QByteArray const& current);
  void setDirty (bool);
  void updateFilters ();
  void updateCount ();
  void showStats ();
  void status (QString const&);
  QList<int> selectedRows () const;
  QList<int> rowsToExport () const;
  void deleteSelected ();
  void editAllFields ();
  void importAdif ();
  void exportLog ();

  QSettings * settings_;
  std::function<QString ()> logPath_;
  std::function<bool ()> shareLog_;
  QString programVersion_;
  std::function<QString (QString const&)> countryOf_;

  AdifLog::Log log_;
  QString path_;
  QByteArray loaded_;           //!< the file as last read or written here
  bool dirty_ {false};
  bool quitting_ {false};       //!< WS is closing: keep "WasOpen"
  bool backedUp_ {false};
  bool changedOutside_ {false};
  bool fitColumns_ {false};     //!< first time: columns as wide as their contents
  QString countDay_;            //!< the UTC date "today" was counted for

  Ui::LogBookWindow * ui_;     //!< LogBookWindow.ui
  LogBookModel * model_;
  LogBookFilter * filter_;
  QFileSystemWatcher * watcher_;
  QTimer * changeTimer_;
};

#endif
