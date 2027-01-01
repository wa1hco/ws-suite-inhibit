// -*- Mode: C++ -*-
#ifndef ARRL_DIGI_H_
#define ARRL_DIGI_H_

#include <QWidget>
#include <QMap>
#include <QSet>
#include <QDate>

class QSettings;
class QFont;

namespace Ui {
  class ActiveStations;
}

class ActiveStations
  : public QWidget
{
  Q_OBJECT

public:
  explicit ActiveStations(QSettings *, QFont const&, QWidget * parent = 0);
  ~ActiveStations();
  void displayRecentStations(QString mode, QString const&);
  void setupUi(QString display_mode);
  void changeFont (QFont const&);
  int  maxRecent();
  int  maxAge();
  void setClickOK(bool b);
  void erase();
  bool readyOnly();
  bool wantedOnly();
  // Days (UTC) whose QSOs count as worked for #, Wanted only and QSOs (Q65
  // and FT-wide lists); empty (= every QSO counts) when "on days" is off.
  QSet<QDate> wantedDays() const;
  // The chosen days whether or not "on days" is checked (the EME Cabrillo
  // export's first suggestion).
  QSet<QDate> chosenDays() const;
  void setRate(int n);
  void setBandChanges(int n);
  void setScore(int n);
  void clearStations();
  void addLine(QString);
  // LiveCQ reporting-site connectivity indicator (bottom of the window).
  // state: 0 = hidden (LiveCQ off / not applicable), 1 = connected (green),
  // 2 = no connection (red). detail: host + last-poll time, or error text.
  void setLiveCQStatus(int state, QString const& detail);
  // Stations whose Q65 "#" proves they decoded my previous transmission.
  void setHeardMeRf(QSet<QString> const& calls) {m_heardMeRf = calls;}

  bool m_clickOK=false;
  QSet<QString> m_heardMeRf;
  bool m_bReadyOnly;
  bool m_bWantedOnly;

private:
  void read_settings ();
  void write_settings ();
  Q_SIGNAL void callSandP(int nline);
  Q_SIGNAL void activeStationsDisplay();
  Q_SIGNAL void cursorPositionChanged();
  Q_SIGNAL void queueActiveWindowHound(QString text);

  Q_SLOT void on_cbReadyOnly_toggled(bool b);
  Q_SLOT void on_cbWantedOnly_toggled(bool b);
  Q_SLOT void on_textEdit_clicked();
  Q_SLOT void wantedDaysChanged();
  void chooseWantedDays();
  void showWantedDays();

  QSet<QDate> m_wantedDays;                     // chosen days, kept while unchecked
  QString m_mode="";
  QSettings * settings_;
  QString m_textbuffer="";                      // F/H mode band decodes
  QMap<int, QString> m_decodes_by_frequency;    // store decodes for F/H band awareness by frequency

  QScopedPointer<Ui::ActiveStations> ui;
};

#endif
