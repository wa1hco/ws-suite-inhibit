#ifndef FT8WIDE_H
#define FT8WIDE_H

// FT8 / FT4 over a wide window: channelize the IQ buffer into overlapping
// 4.5 kHz slices, decode each slice with a jt9 worker process, merge the
// decodes with their absolute RF.  Step 2 of the QMAP FT8 plan
// (C:/dev/QMAP-FT8-WIDEBAND-RESEARCH.md); the offline prototype that
// settled slice width, overlap and CPU cost is C:/dev/Q65/ft8wide/ft8wide.py.
//
// Why slices + jt9 processes rather than the in-process decoder: the Fortran
// FT8 decoder keeps `save` state, so only one decode per process can run at a
// time, and 12 slices decoded serially do not fit a 15 s period.  Processes
// give the parallelism for free (CWSL_DIGI does the same).  jt9 decodes
// nothing above ~4.9 kHz audio (measured: 4500 Hz yes, 5000 Hz no), hence
// 4.5 kHz slices with 500 Hz overlap: 12 slices for a 48 kHz window.
//
// FT4 (2026-09-09): same machinery on 7.5 s periods.  QMAP keeps its 15 s
// input buffer; the caller hands in the first and the second half of it as
// two FT4 periods (jt9 -5 reads 6.048 s of a 7.5 s wav).  Each mode has its
// own decode job, so an FT4 half and an FT8 period can decode at once.

#include <QObject>
#include <QDateTime>
#include <QList>
#include <QString>
#include <QVector>
#include <QProcess>
#include <QElapsedTimer>
#include <QSharedMemory>
#include <QHash>
#include <QPair>
#include "ft8fwd.h"

// FT2 (2026-10-07): FT4's waveform at half the symbol length, 3.75 s
// periods; jt9 --ft2 decodes it with the FT4 decoder on time-stretched
// samples. The caller hands in the four quarters of the 15 s buffer, and
// only the slices around the band's FT2 dial (the load would otherwise be
// 16 periods a minute across the window).
enum class WideMode { FT8, FT4, FT2 };

struct Ft8Decode {
  QString utc;        // HHMMSS of the period start
  int     snr = 0;
  double  dt = 0.0;
  double  rfHz = 0.0; // absolute RF of the decoded signal (audio 0 Hz + jt9's freq)
  int     slice = 0;
  QString msg;
  QString mode;       // "FT8", "FT4" or "FT2"
  double  fcenterHz = 0.0;  // the stream centre of its period: the band it belongs to
};

struct Ft8WideConfig {
  double centerHz = 0.0;     // window centre, absolute RF; 0 = the bridge's centre
  double widthHz = 48000.0;  // window width
  double sliceHz = 4500.0;   // usable audio band per slice
  double overlapHz = 500.0;
  int    depth = 2;          // jt9 -d; 3 needs ~2x the CPU of 2
  int    workers = 0;        // concurrent jt9 processes; 0 = cores
  QString jt9Path;           // empty = next to the qmap executable (or its parent dir)
  bool   foxDetect = true;   // mark Fox (F/H DXpedition) stations, see FoxTracker
  int    clickOffset = 0;    // a click tunes WS with the station at 1500 or 500 Hz; 0 = Auto
};

// Fox detection over the FT8-wide decodes. A Fox (WSJT-X F/H DXpedition
// mode) gives itself away two ways: the DXpedition-mode message (type 0.1,
// "K1ABC RR73; W9XYZ <KH7Z> -11"), which nothing else sends, and several
// streams from the same sender in one period (up to 5, 60 Hz apart), which
// a normal station cannot transmit. Each sign opens or extends a Fox region
// (lowest to highest stream, at least 300 Hz) that lives for 10 minutes
// after the last sign.
class FoxTracker
{
public:
  void update(const QList<Ft8Decode>& list, qint64 nowMs);   // one FT8 period
  void clear() { m_regions.clear(); }
  // True for the Fox's own decodes: its DXpedition-mode lines and lines it
  // sends under its own call. Hounds answering on its frequency are not.
  bool isFoxDecode(double rfHz, const QString& msg, qint64 nowMs) const;
  // The Fox's call for a region around rfHz, empty if not known yet.
  QString foxCall(double rfHz, qint64 nowMs) const;
  // The Fox's lowest stream when rfHz lies in a Fox region and call is the
  // Fox (or empty / "FOX" for a click without a known call), else 0.
  double foxBase(double rfHz, const QString& call, qint64 nowMs) const;
  // "K1ABC RR73; W9XYZ <KH7Z> -11": true, and *hashed = "KH7Z" ("" for <...>).
  static bool isDxpedMsg(const QString& msg, QString* hashed = nullptr);
  // Sender of a standard message ("CQ [DX] CALL ...", "TO CALL ..."), "" if none.
  static QString sender(const QString& msg);
private:
  // streams: where the Fox's own signs came from; answered: the Hounds its
  // DXpedition lines named (both used to name the region, see update()).
  struct Region { double loHz, hiHz; QString call; int callRank; qint64 lastMs;
                  QList<double> streams; QStringList answered; };
  const Region* find(double rfHz, qint64 nowMs) const;
  Region& sign(double rfHz, const QString& call, int callRank, qint64 nowMs);
  static bool onStream(const Region& r, double rfHz);
  QList<Region> m_regions;
};

class Ft8Wide : public QObject
{
  Q_OBJECT
public:
  explicit Ft8Wide(QObject* parent = nullptr);
  ~Ft8Wide() override;

  void setConfig(const Ft8WideConfig& c) { m_cfg = c; }
  const Ft8WideConfig& config() const { return m_cfg; }
  bool busy(WideMode mode) const;    // a period of this mode is still decoding
  // Shared-memory handoff to WSJT-X (see ft8fwd.h); instance 1..4 selects the key.
  void setInstanceId(int id);
  void publish(const QList<Ft8Decode>& list, const QDateTime& periodStart);
  QString jt9Executable() const;     // resolved path, empty if none found

  static QString modeName(WideMode mode);        // "FT8" / "FT4"
  // The ham band an IQ stream lies in ("20m", "2m", ...; the first band the
  // stream overlaps), empty if none, and the band's automatic decode-window
  // centre: the middle of its FT8, FT4 and DXpedition dials (+3 kHz audio),
  // taken from WS's default frequency list. 0 = no table entry.
  static QString bandOf(double fcenterHz, int rateHz);
  // windowHz > 0: a window too narrow for the band's FT8..FT4 span is centred
  // on FT8 + the DXpedition dial instead (15 m in a 48 kHz window).
  static double  autoCentreHz(const QString& band, double windowHz = 0.0);
  static double  viewCentreHz(const QString& band);   // default Wide Graph view, 0 if none
  // The band's FT8, FT4 and FT8 DXpedition ("DX") segments, dial .. dial + 3 kHz.
  struct Segment { QString label; double loHz, hiHz; };
  // rttyContest: the RTTY brackets show the contest segments (see rttyRangesHz);
  // jttyContest: the JTTY bracket the contest span. JTTY and RTTY brackets
  // show what the skimmer's slices really receive (JttyWide::coveredHiHz).
  static QList<Segment> modeSegments(const QString& band, bool rttyContest = false, bool jttyContest = false);
  // Where RTTY wide looks on the band: WS's RTTY dial .. + 3 kHz, or with contest
  // up to two ranges where the contests cluster (Ed AJ6V). listed = the band is in
  // the table; a band that is not (6 m and up: no RTTY dial in WS) gets no slices.
  static QList<QPair<double, double>> rttyRangesHz(const QString& band, bool contest, bool* listed = nullptr);
  static double jttyDialHz(const QString& band);                       // 0 = none
  static bool   jttyContestHz(const QString& band, double* lo, double* hi);   // RTTY contest span
  static double  periodSeconds(WideMode mode);   // 15 / 7.5 / 3.75 / 3.75
  // HHmmss of a period start, rounded to the nearest second so FT4's second
  // half (:07.5) stamps as :08 and parses as the odd slot.
  static QString stamp(const QDateTime& periodStart);

  // Channelize and decode one period of `mode`.  iq = interleaved I,Q
  // floats, nsamples pairs available (the rest of the period is zero-filled),
  // rateHz = IQ rate, fcenterHz = absolute RF of the IQ stream's centre,
  // periodStart = UTC of the period's first sample.  Returns false (and logs
  // why) if a previous period of this mode is still decoding or the window
  // falls outside the stream.
  // onlyLoHz..onlyHiHz > 0: decode only the slices overlapping that range
  // (FT2: around the band's FT2 dial).
  // silentSamples: the first ones are decoded as silence - the old band's,
  // when the stream moved just after the period began.
  bool decodePeriod(WideMode mode, const float* iq, int nsamples, int rateHz,
                    double fcenterHz, const QDateTime& periodStart,
                    double onlyLoHz = 0.0, double onlyHiHz = 0.0, int silentSamples = 0);

signals:
  void decodes(const QList<Ft8Decode>& list, const QDateTime& periodStart,
               const QString& mode, int slices, double wallSec, double cpuSec);
  void status(const QString& text);

private slots:
  void workerFinished(int exitCode, QProcess::ExitStatus st);

private:
  struct Slice { int index; double rfLo; QString wav; QString dir; };
  struct Job {
    WideMode mode = WideMode::FT8;
    QDateTime start;
    QList<Slice> pending;
    int running = 0;
    int nslices = 0;
    QList<Ft8Decode> collected;
    QElapsedTimer wall;
    double cpuSec = 0.0;
    int failed = 0, hashOnly = 0, lowConf = 0;
    QString band;                       // the band's callsign hash table
    double fcenterHz = 0.0;             // the stream centre the period was recorded on
  };
  void say(const QString& text);
  bool startNext();
  void finishJob(Job* job);
  // jt9's hash table across periods: each one-shot jt9 starts empty, so a
  // hashed call (W1AW/5, /P, long calls) would never resolve. Per band, the
  // calls jt9 has seen in full; seeded into every slice (hashcalls.txt in its
  // data dir, read and rewritten by jt9) and merged back when it finishes.
  void seedHashCalls(const QString& dir, const QString& band) const;
  void learnHashCalls(const QString& dir, const QString& band);
  QHash<QString, QHash<QString, qint64>> m_hashCalls;   // band -> call -> last seen (order)
  qint64 m_hashSeq = 0;

  Ft8WideConfig m_cfg;
  QString m_tempRoot;
  QList<Job*> m_jobs;
  QList<QProcess*> m_running;
  QHash<QProcess*, QPair<Job*, Slice>> m_sliceOf;
  QSharedMemory m_memFt8;
  QmapFt8Fwd* m_ft8Shm = nullptr;
};

#endif // FT8WIDE_H
