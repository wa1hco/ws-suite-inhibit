#include "WorkedBefore.hpp"

#include <algorithm>
#include <functional>
#include <memory>
#include <stdexcept>
#include <boost/functional/hash.hpp>
#include <boost/multi_index_container.hpp>
#include <boost/multi_index/hashed_index.hpp>
#include <boost/multi_index/ordered_index.hpp>
#include <boost/multi_index/key_extractors.hpp>
#include <boost/range/iterator_range.hpp>
#include <QCoreApplication>
#include <QtConcurrent/QtConcurrentRun>
#include <QFuture>
#include <QFutureWatcher>
#include <QChar>
#include <QString>
#include <QByteArray>
#include <QCryptographicHash>
#include <QStandardPaths>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QBuffer>
#include <QLockFile>
#include <QTimer>
#include <QTextStream>
#include <QDateTime>
#include <QVector>
#include "Configuration.hpp"
#include "USStates.hpp"
#include "revision_utils.hpp"
#include "Logger.hpp"
#include "qt_helpers.hpp"
#include "pimpl_impl.hpp"
#include "commons.h"

#include "moc_WorkedBefore.cpp"

using namespace boost::multi_index;

// Parse ADIF STATE (used when appending log records; loader uses extractField in anonymous namespace).
static QString extract_adif_state (QString const& record)
{
  int fieldNameIndex = record.indexOf ("<STATE:", 0, Qt::CaseInsensitive);
  if (fieldNameIndex < 0) return {};
  int closingBracketIndex = record.indexOf ('>', fieldNameIndex);
  int fieldLengthIndex = record.indexOf (':', fieldNameIndex);
  if (fieldLengthIndex < 0 || closingBracketIndex < 0 || closingBracketIndex < fieldLengthIndex)
    return {};
  int dataTypeIndex = record.indexOf (':', fieldLengthIndex + 1);
  if (dataTypeIndex > closingBracketIndex)
    dataTypeIndex = -1;
  int fieldLengthCharCount = closingBracketIndex - fieldLengthIndex - 1;
  if (dataTypeIndex >= 0)
    fieldLengthCharCount -= 2;
  bool ok = false;
  int fieldLength = record.mid (fieldLengthIndex + 1, fieldLengthCharCount).toInt (&ok);
  if (!ok || fieldLength <= 0) return {};
  return record.mid (closingBracketIndex + 1, fieldLength).left (2).toUpper ();
}

// hash function for QString members in hashed indexes
inline
std::size_t hash_value (QString const& s)
{
  return std::hash<QString> {} (s);
}

//
// worked before set element
//
struct worked_entry
{
  explicit worked_entry (QString const& call, QString const& grid, QString const& band
                         , QString const& mode, QString const& country, AD1CCty::Continent continent
                         , int CQ_zone, int ITU_zone, QString const& state = {}
                         , QDate const& date = {})
    : call_ {call}
    , grid_ {grid}
    , band_ {band}
    , mode_ {mode}
    , country_ {country}
    , continent_ {continent}
    , CQ_zone_ {CQ_zone}
    , ITU_zone_ {ITU_zone}
    , state_ {state}
  {
    add_date (date);
  }

  // Note a QSO_DATE for this entry (invalid dates are ignored).
  void add_date (QDate const& date) const
  {
    if (!date.isValid ()) return;
    auto const pos = std::lower_bound (dates_.begin (), dates_.end (), date);
    if (pos == dates_.end () || *pos != date) dates_.insert (pos, date);
  }

  // Worked on one of days; an empty set means on any date.
  bool worked_on (QSet<QDate> const& days) const
  {
    if (days.isEmpty ()) return true;
    for (auto const& date : dates_)
      {
        if (days.contains (date)) return true;
      }
    return false;
  }

  QString call_;
  QString grid_;
  QString band_;
  QString mode_;
  QString country_;
  AD1CCty::Continent continent_;
  int CQ_zone_;
  int ITU_zone_;
  QString state_;

  // Every QSO_DATE seen for this entry, sorted, no repeats (empty if the
  // records had none). Not part of the entry's identity or of any index, so
  // it may be updated in place; see insert_worked().
  mutable QVector<QDate> dates_;
};

bool operator == (worked_entry const& lhs, worked_entry const& rhs)
{
  return
    lhs.continent_ == rhs.continent_  // check 1st as it is fast
    && lhs.CQ_zone_ == rhs.CQ_zone_   // ditto
    && lhs.ITU_zone_ == rhs.ITU_zone_ // ditto
    && lhs.call_ == rhs.call_         // check the rest in decreasing
    && lhs.grid_ == rhs.grid_         // domain size order to shortcut
    && lhs.country_ == rhs.country_   // differences as quickly as possible
    && lhs.band_ == rhs.band_
    && lhs.mode_ == rhs.mode_
    && lhs.state_ == rhs.state_;
}

std::size_t hash_value (worked_entry const& we)
{
  std::size_t seed {0};
  boost::hash_combine (seed, we.call_);
  boost::hash_combine (seed, we.grid_);
  boost::hash_combine (seed, we.band_);
  boost::hash_combine (seed, we.mode_);
  boost::hash_combine (seed, we.country_);
  boost::hash_combine (seed, we.continent_);
  boost::hash_combine (seed, we.CQ_zone_);
  boost::hash_combine (seed, we.ITU_zone_);
  boost::hash_combine (seed, we.state_);
  return seed;
}

#if !defined (QT_NO_DEBUG_STREAM)
QDebug operator << (QDebug dbg, worked_entry const& e)
{
  QDebugStateSaver saver {dbg};
  dbg.nospace () << "worked_entry("
                 << e.call_ << ", "
                 << e.grid_ << ", "
                 << e.band_ << ", "
                 << e.mode_ << ", "
                 << e.country_ << ", "
                 << e.continent_ << ", "
                 << e.CQ_zone_ << ", "
                 << e.ITU_zone_ << ", "
                 << e.state_ << ')';
  return dbg;
}
#endif

// less then predidate for the Continent enum class, needed for
// ordered indexes
struct Continent_less
{
  bool operator () (AD1CCty::Continent lhs, AD1CCty::Continent rhs) const
  {
    return static_cast<int> (lhs) < static_cast<int> (rhs);
  }
};

// index tags
struct call_mode_band {};
struct call_band {};
struct grid_mode_band {};
struct grid_band {};
struct entity_mode_band {};
struct entity_band {};
struct continent_mode_band {};
struct continent_band {};
struct CQ_zone_mode_band {};
struct CQ_zone_band {};
struct ITU_zone_mode_band {};
struct ITU_zone_band {};
struct state_mode_band {};
struct state_band {};

// set with multiple ordered unique indexes that allow for optimally
// efficient determination of various categories of worked before
// status
typedef multi_index_container<
  worked_entry,
  indexed_by<
    // basic unordered set constraint - we don't need duplicate worked entries
    hashed_unique<identity<worked_entry>>,

    //
    // The following indexes are used to discover worked before stuff.
    //
    // They are ordered so as to support partial lookups and
    // non-unique because container inserts must be valid for all
    // indexes.
    //

    // call+mode+band
    ordered_non_unique<tag<call_mode_band>,
                       composite_key<worked_entry,
                                     member<worked_entry, QString, &worked_entry::call_>,
                                     member<worked_entry, QString, &worked_entry::mode_>,
                                     member<worked_entry, QString, &worked_entry::band_> > >,
    // call+band
    ordered_non_unique<tag<call_band>,
                       composite_key<worked_entry,
                                     member<worked_entry, QString, &worked_entry::call_>,
                                     member<worked_entry, QString, &worked_entry::band_> > >,
    // grid+mode+band
    ordered_non_unique<tag<grid_mode_band>,
                       composite_key<worked_entry,
                                     member<worked_entry, QString, &worked_entry::grid_>,
                                     member<worked_entry, QString, &worked_entry::mode_>,
                                     member<worked_entry, QString, &worked_entry::band_> > >,
    // grid+band
    ordered_non_unique<tag<grid_band>,
                       composite_key<worked_entry,
                                     member<worked_entry, QString, &worked_entry::grid_>,
                                     member<worked_entry, QString, &worked_entry::band_> > >,
    // country+mode+band
    ordered_non_unique<tag<entity_mode_band>,
                       composite_key<worked_entry,
                                     member<worked_entry, QString, &worked_entry::country_>,
                                     member<worked_entry, QString, &worked_entry::mode_>,
                                     member<worked_entry, QString, &worked_entry::band_> > >,
    // country+band
    ordered_non_unique<tag<entity_band>,
                       composite_key<worked_entry,
                                     member<worked_entry, QString, &worked_entry::country_>,
                                     member<worked_entry, QString, &worked_entry::band_> > >,
    // continent+mode+band
    ordered_non_unique<tag<continent_mode_band>,
                       composite_key<worked_entry,
                                     member<worked_entry, AD1CCty::Continent, &worked_entry::continent_>,
                                     member<worked_entry, QString, &worked_entry::mode_>,
                                     member<worked_entry, QString, &worked_entry::band_> >,
                       composite_key_compare<Continent_less, std::less<QString>, std::less<QString> > >,
    // continent+band
    ordered_non_unique<tag<continent_band>,
                       composite_key<worked_entry,
                                     member<worked_entry, AD1CCty::Continent, &worked_entry::continent_>,
                                     member<worked_entry, QString, &worked_entry::band_> >,
                       composite_key_compare<Continent_less, std::less<QString> > >,
    // CQ-zone+mode+band
    ordered_non_unique<tag<CQ_zone_mode_band>,
                       composite_key<worked_entry,
                                     member<worked_entry, int, &worked_entry::CQ_zone_>,
                                     member<worked_entry, QString, &worked_entry::mode_>,
                                     member<worked_entry, QString, &worked_entry::band_> > >,
    // CQ-zone+band
    ordered_non_unique<tag<CQ_zone_band>,
                       composite_key<worked_entry,
                                     member<worked_entry, int, &worked_entry::CQ_zone_>,
                                     member<worked_entry, QString, &worked_entry::band_> > >,
    // ITU-zone+mode+band
    ordered_non_unique<tag<ITU_zone_mode_band>,
                       composite_key<worked_entry,
                                     member<worked_entry, int, &worked_entry::ITU_zone_>,
                                     member<worked_entry, QString, &worked_entry::mode_>,
                                     member<worked_entry, QString, &worked_entry::band_> > >,
    // ITU-zone+band
    ordered_non_unique<tag<ITU_zone_band>,
                       composite_key<worked_entry,
                                     member<worked_entry, int, &worked_entry::ITU_zone_>,
                                     member<worked_entry, QString, &worked_entry::band_> > >,
    // US state (ADIF STATE) + mode + band
    ordered_non_unique<tag<state_mode_band>,
                       composite_key<worked_entry,
                                     member<worked_entry, QString, &worked_entry::state_>,
                                     member<worked_entry, QString, &worked_entry::mode_>,
                                     member<worked_entry, QString, &worked_entry::band_> > >,
    // US state + band
    ordered_non_unique<tag<state_band>,
                       composite_key<worked_entry,
                                     member<worked_entry, QString, &worked_entry::state_>,
                                     member<worked_entry, QString, &worked_entry::band_> > > >
  > worked_before_database_type;

namespace
{
 // auto const logFileName = "wsjtx_log.adi"; //VCO

  // Insert an entry, or, if an equal entry is already there, add its QSO
  // dates to that one.
  void insert_worked (worked_before_database_type& worked, worked_entry const& entry)
  {
    auto const result = worked.insert (entry);
    if (!result.second)
      {
        for (auto const& date : entry.dates_) result.first->add_date (date);
      }
  }

  // Exception class suitable for using with QtConcurrent across
  // thread boundaries
  class LoaderException final
    : public QException
  {
  public:
    LoaderException (std::exception const& e) : error_ {e.what ()} {}
    QString error () const {return error_;}
    void raise () const override {throw *this;}
    LoaderException * clone () const override {return new LoaderException {*this};}
  private:
    QString error_;
  };

  QString extractField (QString const& record, QString const& fieldName)
  {
    int fieldNameIndex = record.indexOf ('<' + fieldName + ':', 0, Qt::CaseInsensitive);
    if (fieldNameIndex >=0)
      {
        int closingBracketIndex = record.indexOf('>',fieldNameIndex);
        int fieldLengthIndex = record.indexOf(':',fieldNameIndex);  // find the size delimiter
        int dataTypeIndex = -1;
        if (fieldLengthIndex >= 0)
          {
            dataTypeIndex = record.indexOf(':',fieldLengthIndex+1);  // check for a second : indicating there is a data type
            if (dataTypeIndex > closingBracketIndex)
              dataTypeIndex = -1; // second : was found but it was beyond the closing >
          }
        else
          {
            throw LoaderException (std::runtime_error {QCoreApplication::translate ("WorkedBefore", "Invalid ADIF field %0: %1").arg (fieldName).arg (record).toLocal8Bit ()});
          }

        if (closingBracketIndex > fieldNameIndex && fieldLengthIndex > fieldNameIndex && fieldLengthIndex < closingBracketIndex)
          {
            int fieldLengthCharCount = closingBracketIndex - fieldLengthIndex -1;
            if (dataTypeIndex >= 0)
              fieldLengthCharCount -= 2; // data type indicator is always a colon followed by a single character
            QString fieldLengthString = record.mid(fieldLengthIndex+1,fieldLengthCharCount);
            int fieldLength = fieldLengthString.toInt();
            if (fieldLength > 0)
              {
                return record.mid(closingBracketIndex+1,fieldLength);
              }
          }
        else
          {
            throw LoaderException (std::runtime_error {QCoreApplication::translate ("WorkedBefore", "Malformed ADIF field %0: %1").arg (fieldName).arg (record).toLocal8Bit ()});
          }
      }
    return QString {};
  }

  // data: parse these bytes (records another instance appended to a shared
  // log) instead of the file
  worked_before_database_type loader (QString const& path, AD1CCty const * prefixes
                                      , QByteArray const * data)
  {
    worked_before_database_type worked;
    QFile inputFile {path};
    QBuffer memory;
    QIODevice * device {&inputFile};
    if (data)
      {
        memory.setData (*data);
        device = &memory;
      }
    if (data || inputFile.exists ())
      {
        if (device->open (QIODevice::ReadOnly))
          {
            QTextStream in {device};
            QString buffer;
            bool pre_read {false};
            int end_position {-1};

            // skip optional header record
            do
              {
                buffer += in.readLine () + '\n';
                if (buffer.startsWith (QChar {'<'})) // denotes no header
                  {
                    pre_read = true;
                  }
                else
                  {
                    end_position = buffer.indexOf ("<EOH>", 0, Qt::CaseInsensitive);
                  }
              }
            while (!in.atEnd () && !pre_read && end_position < 0);
            if (!pre_read)            // found header
              {
                if (end_position < 0)
                  {
                    throw LoaderException (std::runtime_error {QCoreApplication::translate ("WorkedBefore", "Invalid ADIF header").toLocal8Bit ()});
                  }
                buffer.remove (0, end_position + 5);
              }
            while (!in.atEnd ())
              {
                end_position = buffer.indexOf ("<EOR>", 0, Qt::CaseInsensitive);
                do
                  {
                    if (!in.atEnd () && end_position < 0)
                      {
                        buffer += in.readLine () + '\n';
                      }
                  }
                while ((end_position = buffer.indexOf ("<EOR>", 0, Qt::CaseInsensitive)) < 0 && !in.atEnd ());
                if (end_position >= 0) // require valid ADIF record
                                       // with terminator
                  {
                    auto record = buffer.left (end_position + 5).trimmed ();
                    auto next_record = buffer.indexOf (QChar {'<'}, end_position + 5);
                    buffer.remove (0, next_record >=0 ? next_record : buffer.size ());
                    record = record.mid (record.indexOf (QChar {'<'}));
                    auto call = extractField (record, "CALL");
                    if (call.size ()) // require CALL field before we
                                      // will parse a record
                      {
                        auto const& entity = prefixes->lookup (call);
                        auto mode = extractField (record, "MODE").toUpper ();
                        if (!mode.size () || "MFSK" == mode)
                          {
                            mode = extractField (record, "SUBMODE").toUpper ();
                          }
                        auto grid = extractField (record, "GRIDSQUARE").left (4).toUpper ();
                        auto state = extractField (record, "STATE").left (2).toUpper ();
                        // Derive state from callsign database or grid when STATE field is missing
                        if (state.isEmpty () && entity.primary_prefix == "K")
                          {
                            state = USStates::callsignToState (call);
                            if (state.isEmpty () && grid.size () >= 4)
                              {
                                auto grid_st = prefixes->findState (grid);
                                if (grid_st.size () == 2 && grid_st != "**")
                                  {
                                    state = grid_st;
                                  }
                              }
                          }
                        // Only track the 50 US states (ignore territories like PR, VI, GU)
                        if (!USStates::allStates ().contains (state))
                          {
                            state.clear ();
                          }
                        insert_worked (worked, worked_entry {call.toUpper ()
                                        , grid // not interested in 6-digit grids
                                        , extractField (record, "BAND").toUpper ()
                                        , mode
                                        , entity.entity_name
                                        , entity.continent
                                        , entity.CQ_zone
                                        , entity.ITU_zone
                                        , state
                                        , QDate::fromString (extractField (record, "QSO_DATE"), "yyyyMMdd")});
                      }
                  }
              }
          }
        else
          {
            throw LoaderException (std::runtime_error {QCoreApplication::translate ("WorkedBefore", "Error opening ADIF log file for read: %0").arg (device->errorString ()).toLocal8Bit ()});
          }
      }
    return worked;
  }

  // "Share logbook": what another instance appended to the log since we
  // last read it (complete records only), or reload when it shrank or was
  // rewritten (View > Logbook saves edits).
  struct poll_result
  {
    qint64 known {-1};          // the size this check started from
    bool reload {false};
    bool unchanged {false};     // size and time stamp as before: not read
    QByteArray appended;        // whole records, ending at an <eor>
    QByteArray hash;            // of the log's first known + appended bytes
    QDateTime modified;         // the time stamp of the log read
  };

  QByteArray log_hash (QByteArray const& bytes)
  {
    return QCryptographicHash::hash (bytes, QCryptographicHash::Sha1);
  }

  struct log_baseline
  {
    qint64 size {0};
    QByteArray hash {log_hash ({})};
    QDateTime modified;
  };

  // Runs on a worker thread: a log on a slow network drive must not stall
  // the GUI every 2 s. Touches only the file. Every 2 s it only looks at the
  // size and time stamp; the file is read when they change, and the hash of
  // the part read before tells an append from a rewrite.
  poll_result check_log (QString const& path, qint64 known, qint64 hashed,
                         QByteArray const& hash, QDateTime const& modified)
  {
    poll_result result;
    result.known = known;
    QFileInfo const info {path};
    qint64 const size = info.exists () ? info.size () : 0;
    if (size < known)
      {
        result.reload = true;   // erased or rewritten
        return result;
      }
    result.modified = info.lastModified ();
    QFile file {path};
    if ((size == known && result.modified == modified) || !file.open (QIODevice::ReadOnly))
      {
        result.unchanged = true;
        return result;
      }
    auto const bytes = file.readAll ();
    if (bytes.size () < known || log_hash (bytes.left (hashed)) != hash)
      {
        result.reload = true;   // rewritten
        return result;
      }
    auto const added = bytes.mid (known);
    int end = added.toLower ().lastIndexOf ("<eor>");
    if (end >= 0)
      {
        end += 5;               // with the line end, as our own add () counts it
        while (end < added.size () && ('\r' == added[end] || '\n' == added[end])) ++end;
        result.appended = added.left (end);
      }
    result.hash = log_hash (bytes.left (known + result.appended.size ()));
    return result;
  }
}

class WorkedBefore::impl final
{
public:
  impl (Configuration const * configuration)
    : configuration_ {configuration}
    , prefixes_ {configuration}
  {
  }

  void reload ()
  {
    if (loader_watcher_.isRunning ()) loader_watcher_.waitForFinished ();
    prefixes_.reload (configuration_);
    // taken before the load: what is appended meanwhile is read by the next
    // check (twice at most, and insert_worked () merges duplicates)
    QFileInfo const info {current_path ()};
    known_size_ = info.exists () ? info.size () : 0;
    known_path_ = current_path ();
    // "Share logbook": the hash of the log as it is when loaded, taken on
    // the loader's thread just before it reads the log; the checks go on
    // from there
    auto const baseline = std::make_shared<log_baseline> ();
    baseline_ = baseline;
    auto const path = current_path ();
    auto const * prefixes = &prefixes_;
    async_loader_ = QtConcurrent::run ([path, prefixes, baseline] {
        QFile file {path};
        if (file.open (QIODevice::ReadOnly))
          {
            baseline->modified = QFileInfo {path}.lastModified ();
            auto const bytes = file.readAll ();
            baseline->size = bytes.size ();
            baseline->hash = log_hash (bytes);
          }
        return loader (path, prefixes, nullptr);
      });
    loader_watcher_.setFuture (async_loader_);
  }

  QString current_path () const
  {
    return QDir {log_directory}.absoluteFilePath (log_name);
  }

  Configuration const * configuration_;
  AD1CCty prefixes_;
  QFutureWatcher<worked_before_database_type> loader_watcher_;
  QFuture<worked_before_database_type> async_loader_;
  worked_before_database_type worked_;
  // "Share logbook": the log is checked every 2 s for other instances' QSOs
  QTimer poll_timer_;
  QFutureWatcher<poll_result> poll_watcher_;
  QString known_path_;
  qint64 known_size_ {0};       // bytes of the log already read or written by us
  std::shared_ptr<log_baseline> baseline_;
  qint64 hashed_size_ {0};      // the first bytes of the log that hash_ is of
  QByteArray hash_;
  QDateTime modified_;          // the log's time stamp when last read
};

WorkedBefore::WorkedBefore (Configuration const * configuration)
  : m_ {configuration}
{
  Q_ASSERT (configuration);
  connect (&m_->loader_watcher_, &QFutureWatcher<worked_before_database_type>::finished, [this] () {
      QString error;
      size_t n {0};
      try
        {
          m_->worked_ = m_->loader_watcher_.result ();
          if (m_->baseline_)
            {
              m_->hashed_size_ = m_->baseline_->size;
              m_->hash_ = m_->baseline_->hash;
              m_->modified_ = m_->baseline_->modified;
            }
          n = m_->worked_.size ();
        }
      catch (LoaderException const& e)
        {
          error = e.error ();
        }
      QString cty_ver = m_->prefixes_.version();
      LOG_DEBUG(QString{"WorkedBefore::reload: CTY.DAT version %1"}.arg (cty_ver));
      Q_EMIT finished_loading (n, cty_ver, error);
    });
  connect (&m_->poll_timer_, &QTimer::timeout, [this] () {
      if (!m_->configuration_->share_log () || m_->loader_watcher_.isRunning ()
          || m_->poll_watcher_.isRunning ()) return;
      auto const path = m_->current_path ();
      if (path != m_->known_path_) return; // reload () pending
      m_->poll_watcher_.setFuture (QtConcurrent::run (check_log, path, m_->known_size_, m_->hashed_size_, m_->hash_, m_->modified_));
    });
  connect (&m_->poll_watcher_, &QFutureWatcher<poll_result>::finished, [this] () {
      auto const result = m_->poll_watcher_.result ();
      // our own logging or a reload moved on meanwhile: the next check
      // starts from there
      if (result.known != m_->known_size_ || m_->current_path () != m_->known_path_
          || m_->loader_watcher_.isRunning ()) return;
      if (result.reload)
        {
          reload ();
          return;
        }
      if (result.unchanged) return;
      m_->hashed_size_ = result.known + result.appended.size ();
      m_->hash_ = result.hash;
      m_->modified_ = result.modified;
      if (result.appended.isEmpty ()) return;
      // a header in front, so that the loader reads the records as a log
      QByteArray const data {"<eoh>\n" + result.appended.trimmed () + '\n'};
      try
        {
          auto const parsed = loader (m_->known_path_, &m_->prefixes_, &data);
          for (auto const& entry : parsed) insert_worked (m_->worked_, entry);
          m_->known_size_ += result.appended.size ();
          LOG_DEBUG (QString {"WorkedBefore: %1 QSO(s) from the shared log"}.arg (parsed.size ()));
        }
      catch (LoaderException const& e)
        {
          LOG_WARN ("WorkedBefore: shared log: " << e.error ());
          reload ();
        }
    });
  m_->poll_timer_.start (2000);
  reload ();
}

QString WorkedBefore::cty_version () const
{
  return m_->prefixes_.version ();
}

void WorkedBefore::reload ()
{
  m_->reload ();
}

void WorkedBefore::updateLogPath ()
{
  // force a rescan using the new log_directory/log_name globals
  reload ();
}

WorkedBefore::~WorkedBefore ()
{
}

QString WorkedBefore::path () const
{
  return m_->current_path ();
}

AD1CCty const * WorkedBefore::countries () const
{
  return &m_->prefixes_;
}

bool WorkedBefore::add (QString const& call
                        , QString const& grid
                        , QString const& band
                        , QString const& mode
                        , QByteArray const& ADIF_record)
{
  if (call.size ())
    {
      auto const& entity = m_->prefixes_.lookup (call);
      // "Share logbook": other instances append to the same file, one at a
      // time under a lock file next to it (declared before file: released
      // after the record is written and the file closed)
      QLockFile lock {m_->current_path () + ".lock"};
      if (m_->configuration_->share_log ())
        {
          lock.setStaleLockTime (30000);
          if (!lock.tryLock (2000))
            LOG_WARN ("Could not lock the shared ADIF log, appending anyway: " << m_->current_path ());
        }
      QFile file {m_->current_path ()};
      if (!file.open(QIODevice::Text | QIODevice::Append))
        {
          return false;
        }
      else
        {
          qint64 const size_at_open {file.size ()};
          {
          QTextStream out {&file};
          if (!file.size ())
            {
              auto ts = QDateTime::currentDateTimeUtc ().toString ("yyyyMMdd HHmmss");
              auto ver = version (true);
              out <<            // new file
                QString {
                  "ADIF Export\n"
                  "<adif_ver:5>3.1.8\n"
                  "<created_timestamp:15>%0\n"
                  "<programid:6>WSJT-X\n"
                  "<programversion:%1>%2\n"
                  "<eoh>"
                    }.arg (ts).arg (ver.size ()).arg (ver)
                  <<
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
                 endl
#else
                 Qt::endl
#endif
                 ;
            }
          out << ADIF_record << " <eor>" <<
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
                 endl
#else
                 Qt::endl
#endif
                 ;
          }
          // our own record is no news for the shared-log check, unless
          // another instance appended since we last looked
          if (size_at_open == m_->known_size_ && file.fileName () == m_->known_path_)
            m_->known_size_ = file.size ();
        }
      auto state = extract_adif_state (QString::fromUtf8 (ADIF_record));
      // Derive state from grid or callsign database when STATE field is missing
      if (state.isEmpty () && entity.primary_prefix == "K")
        {
          if (state.isEmpty () && grid.size () >= 4)
            {
              auto grid_st = m_->prefixes_.findState (grid.left (4));
              if (grid_st.size () == 2 && grid_st != "**")
                {
                  state = grid_st;
                }
              else
                {
                  state = USStates::callsignToState (call);
                }
            }
        }
      // Only track the 50 US states (ignore territories like PR, VI, GU)
      if (!USStates::allStates ().contains (state))
        {
          state.clear ();
        }
      // QSO_DATE of the record being logged; today (UTC) if it has none
      QDate date;
      try
        {
          date = QDate::fromString (extractField (QString::fromUtf8 (ADIF_record), "QSO_DATE"), "yyyyMMdd");
        }
      catch (LoaderException const&)
        {
        }
      if (!date.isValid ()) date = QDateTime::currentDateTimeUtc ().date ();
      insert_worked (m_->worked_, worked_entry {call.toUpper (), grid.left (4).toUpper (), band.toUpper (), mode.toUpper ()
                           , entity.entity_name, entity.continent, entity.CQ_zone, entity.ITU_zone, state, date});
    }
  return true;
}

bool WorkedBefore::country_worked (QString const& country, QString const& mode, QString const& band) const
{
  if (mode.size ())
    {
      if (band.size ())
        {
          return
            country.size ()
            && m_->worked_.get<entity_mode_band> ().end ()
            != m_->worked_.get<entity_mode_band> ().find (std::make_tuple (country, mode.toUpper (), band.toUpper ()));
        }
      else
        {
          // partial key lookup
          return
            country.size ()
            && m_->worked_.get<entity_mode_band> ().end ()
            != m_->worked_.get<entity_mode_band> ().find (std::make_tuple (country, mode.toUpper ()));
        }
    }
  else
    {
      if (band.size ())
        {
          return
            country.size ()
            && m_->worked_.get<entity_band> ().end ()
            != m_->worked_.get<entity_band> ().find (std::make_tuple (country, band.toUpper ()));
        }
      else
        {
          // partial key lookup
          return
            country.size ()
            && m_->worked_.get<entity_band> ().end ()
            != m_->worked_.get<entity_band> ().find (country);
        }
    }
}

bool WorkedBefore::grid_worked (QString const& grid, QString const& mode, QString const& band) const
{
  auto gridsquare = grid.left (4).toUpper ();
  if (m_->configuration_->highlight_only_fields ())
    {
      // can't use a direct set find operation or a set operation with
      // a (CompatibleKey, CompatibleCompare) concept so we must
      // partially scan the index
      auto range = boost::make_iterator_range (
                                               m_->worked_.get<grid_mode_band> ().lower_bound (gridsquare.left (2))
                                               , m_->worked_.get<grid_mode_band> ().upper_bound (gridsquare.left (2) + "99"));
      for (worked_entry const& worked : range)
        {
          if ((!mode.size () || mode.toUpper () == worked.mode_)
              && (!band.size () || worked.band_ == band.toUpper ()))
            {
              return true;
            }
        }
    }
  else
    {
      if (mode.size ())
        {
          if (band.size ())
            {
              return m_->worked_.get<grid_mode_band> ().end ()
                != m_->worked_.get<grid_mode_band> ().find (std::make_tuple (gridsquare, mode.toUpper (), band.toUpper ()));
            }
          else
            {
              // partial key lookup
              return m_->worked_.get<grid_mode_band> ().end ()
                != m_->worked_.get<grid_mode_band> ().find (std::make_tuple (gridsquare, mode.toUpper ()));
            }
        }
      else
        {
          if (band.size ())
            {
              return m_->worked_.get<grid_band> ().end ()
                != m_->worked_.get<grid_band> ().find (std::make_tuple (gridsquare, band.toUpper ()));
            }
          else
            {
              // partial key lookup
              return m_->worked_.get<grid_band> ().end ()
                != m_->worked_.get<grid_band> ().find (gridsquare);
            }
        }
    }
  return false;
}

namespace
{
  // Any entry of an equal_range worked on one of days (C++11: no generic lambda)
  template<typename Range>
  bool any_worked_on (Range const& range, QSet<QDate> const& days)
  {
    for (auto it = range.first; it != range.second; ++it)
      {
        if (it->worked_on (days)) return true;
      }
    return false;
  }
}

bool WorkedBefore::call_worked_on_days (QString const& call, QString const& mode, QString const& band,
                                        QSet<QDate> const& days) const
{
  if (days.isEmpty ()) return call_worked (call, mode, band);
  if (mode.size ())
    {
      auto const& index = m_->worked_.get<call_mode_band> ();
      return band.size ()
        ? any_worked_on (index.equal_range (std::make_tuple (call.toUpper (), mode.toUpper (), band.toUpper ())), days)
        : any_worked_on (index.equal_range (std::make_tuple (call.toUpper (), mode.toUpper ())), days);
    }
  auto const& index = m_->worked_.get<call_band> ();
  return band.size ()
    ? any_worked_on (index.equal_range (std::make_tuple (call.toUpper (), band.toUpper ())), days)
    : any_worked_on (index.equal_range (std::make_tuple (call.toUpper ())), days);
}

int WorkedBefore::calls_worked_on_days (QString const& band, QSet<QDate> const& days) const
{
  auto const wanted_band = band.toUpper ();
  int count {0};
  QString last_counted;
  // Ordered by call, then band: each call's entries are adjacent.
  for (auto const& entry : m_->worked_.get<call_band> ())
    {
      if (entry.call_ == last_counted) continue;
      if (!wanted_band.isEmpty () && entry.band_ != wanted_band) continue;
      if (!entry.worked_on (days)) continue;
      last_counted = entry.call_;
      ++count;
    }
  return count;
}

bool WorkedBefore::call_worked (QString const& call, QString const& mode, QString const& band) const
{
  if (mode.size ())
    {
      if (band.size ())
        {
          return m_->worked_.get<call_mode_band> ().end ()
            != m_->worked_.get<call_mode_band> ().find (std::make_tuple (call.toUpper (), mode.toUpper (), band.toUpper ()));
        }
      else
        {
          // partial key lookup
          return m_->worked_.get<call_mode_band> ().end ()
            != m_->worked_.get<call_mode_band> ().find (std::make_tuple (call.toUpper (), mode.toUpper ()));
        }
    }
  else
    {
      if (band.size ())
        {
          return m_->worked_.get<call_band> ().end ()
            != m_->worked_.get<call_band> ().find (std::make_tuple (call.toUpper (), band.toUpper ()));
        }
      else
        {
          // partial key lookup
          return m_->worked_.get<call_band> ().end ()
            != m_->worked_.get<call_band> ().find (std::make_tuple (call.toUpper ()));
        }
    }
}

bool WorkedBefore::continent_worked (Continent continent, QString const& mode, QString const& band) const
{
  if (mode.size ())
    {
      if (band.size ())
        {
          return m_->worked_.get<continent_mode_band> ().end ()
            != m_->worked_.get<continent_mode_band> ().find (std::make_tuple (continent, mode.toUpper (), band.toUpper ()));
        }
      else
        {
          // partial key lookup
          return m_->worked_.get<continent_mode_band> ().end ()
            != m_->worked_.get<continent_mode_band> ().find (std::make_tuple (continent, mode.toUpper ()));
        }
    }
  else
    {
      if (band.size ())
        {
          return m_->worked_.get<continent_band> ().end ()
            != m_->worked_.get<continent_band> ().find (std::make_tuple (continent, band.toUpper ()));
        }
      else
        {
          // partial key lookup
          return m_->worked_.get<continent_band> ().end ()
            != m_->worked_.get<continent_band> ().find (continent);
        }
    }
}

bool WorkedBefore::CQ_zone_worked (int CQ_zone, QString const& mode, QString const& band) const
{
  if (mode.size ())
    {
      if (band.size ())
        {
          return m_->worked_.get<CQ_zone_mode_band> ().end ()
            != m_->worked_.get<CQ_zone_mode_band> ().find (std::make_tuple (CQ_zone, mode.toUpper (), band.toUpper ()));
        }
      else
        {
          // partial key lookup
          return m_->worked_.get<CQ_zone_mode_band> ().end ()
            != m_->worked_.get<CQ_zone_mode_band> ().find (std::make_tuple (CQ_zone, mode.toUpper ()));
        }
    }
  else
    {
      if (band.size ())
        {
          return m_->worked_.get<CQ_zone_band> ().end ()
            != m_->worked_.get<CQ_zone_band> ().find (std::make_tuple (CQ_zone, band.toUpper ()));
        }
      else
        {
          // partial key lookup
          return m_->worked_.get<CQ_zone_band> ().end ()
            != m_->worked_.get<CQ_zone_band> ().find (CQ_zone);
        }
    }
}

bool WorkedBefore::ITU_zone_worked (int ITU_zone, QString const& mode, QString const& band) const
{
  if (mode.size ())
    {
      if (band.size ())
        {
          return m_->worked_.get<ITU_zone_mode_band> ().end ()
            != m_->worked_.get<ITU_zone_mode_band> ().find (std::make_tuple (ITU_zone, mode.toUpper (), band.toUpper ()));
        }
      else
        {
          // partial key lookup
          return m_->worked_.get<ITU_zone_mode_band> ().end ()
            != m_->worked_.get<ITU_zone_mode_band> ().find (std::make_tuple (ITU_zone, mode.toUpper ()));
        }
    }
  else
    {
      if (band.size ())
        {
          return m_->worked_.get<ITU_zone_band> ().end ()
            != m_->worked_.get<ITU_zone_band> ().find (std::make_tuple (ITU_zone, band.toUpper ()));
        }
      else
        {
          // partial key lookup
          return m_->worked_.get<ITU_zone_band> ().end ()
            != m_->worked_.get<ITU_zone_band> ().find (ITU_zone);
        }
    }
}

bool WorkedBefore::state_worked (QString const& state, QString const& mode, QString const& band) const
{
  auto const st = state.left (2).toUpper ();
  if (st.size () < 2) return true; // no state → do not treat as "new state"
  if (mode.size ())
    {
      if (band.size ())
        {
          return m_->worked_.get<state_mode_band> ().end ()
            != m_->worked_.get<state_mode_band> ().find (std::make_tuple (st, mode.toUpper (), band.toUpper ()));
        }
      return m_->worked_.get<state_mode_band> ().end ()
        != m_->worked_.get<state_mode_band> ().find (std::make_tuple (st, mode.toUpper ()));
    }
  if (band.size ())
    {
      return m_->worked_.get<state_band> ().end ()
        != m_->worked_.get<state_band> ().find (std::make_tuple (st, band.toUpper ()));
    }
  return m_->worked_.get<state_band> ().end ()
    != m_->worked_.get<state_band> ().find (st);
}
