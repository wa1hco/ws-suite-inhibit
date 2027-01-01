#ifndef WORKWED_BEFORE_HPP_
#define WORKWED_BEFORE_HPP_

#include <QObject>
#include <QSet>
#include <QDate>
#include "AD1CCty.hpp"
#include "pimpl_h.hpp"

class Configuration;
class CountryDat;
class QString;
class QByteArray;

class WorkedBefore final
  : public QObject
{
  Q_OBJECT

public:
  using Continent = AD1CCty::Continent;

  explicit WorkedBefore (Configuration const *);
  ~WorkedBefore ();

  Q_SLOT void reload ();
  Q_SLOT bool add (QString const& call
                   , QString const& grid
                   , QString const& band
                   , QString const& mode
                   , QByteArray const& ADIF_record);
  Q_SLOT void updateLogPath ();

  QString path () const;
  AD1CCty const * countries () const;
  bool country_worked (QString const& call, QString const& mode, QString const& band) const;
  bool grid_worked (QString const& grid, QString const& mode, QString const& band) const;
  bool call_worked (QString const& call, QString const& mode, QString const& band) const;
  // As call_worked, counting only QSOs made on one of days (their QSO_DATE,
  // UTC); an empty set counts every QSO.
  bool call_worked_on_days (QString const& call, QString const& mode, QString const& band,
                            QSet<QDate> const& days) const;
  // Number of different calls worked on band (any band if empty), any mode,
  // counting only QSOs made on one of days when the set is not empty.
  int calls_worked_on_days (QString const& band, QSet<QDate> const& days) const;
  bool continent_worked (Continent continent, QString const& mode, QString const& band) const;
  bool CQ_zone_worked (int CQ_zone, QString const& mode, QString const& band) const;
  bool ITU_zone_worked (int ITU_zone, QString const& mode, QString const& band) const;
  bool state_worked (QString const& state, QString const& mode, QString const& band) const;
  QString cty_version () const;

  Q_SIGNAL void finished_loading (int worked_before_record_count, QString const, QString const& error) const;

private:
  class impl;
  pimpl<impl> m_;
};

#endif
