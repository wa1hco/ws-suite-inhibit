#ifndef JTTYWIDE_H
#define JTTYWIDE_H

// JTTY over a window of the IQ stream (2026-10-07). JTTY has no T/R
// period: messages are free-running, up to 30 s, decoded incrementally. So
// unlike FT8/FT4/FT2 (one FFT per period, a jt9 per slice and wav) each
// slice is a CONTINUOUS 12 kHz audio stream - a complex mixer at the slice's
// lower edge, a two-stage decimator (a cheap complex low-pass to 24 kHz,
// then a sharp one-sided band-pass 0.1..3 kHz to 12 kHz real audio: what sits
// just below the slice must not fold in), run on every block the IQ buffer
// receives - piped into a jttyskim process (lib/jtty's
// incremental decoder, see lib/jtty/jttyskim.cpp), one per slice, whose
// message updates come back as lines. The slice is 2.8 kHz usable (the
// decoder reads f1, the lowest tone, up to ~2.9 kHz of a 12 kHz real
// input), stepped 2.6 kHz so a signal near an edge is whole in the next one.

#include <QObject>
#include <QProcess>
#include <QList>
#include <QPair>
#include <QStringList>
#include <QString>
#include <QByteArray>
#include <QDateTime>

#include <complex>
#include <vector>

struct JttyUpdate {
  int     slice = 0;
  double  rfLoHz = 0.0;   // RF of the slice's audio 0 Hz
  qint64  id = 0;         // the decoder's message id (per slice process)
  double  f1Hz = 0.0;     // lowest tone, audio Hz
  double  tsync = 0.0;    // message start, seconds from the worker's buffer start
  bool    eom = false;    // message complete
  int     snr = -10;      // S/N in 2500 Hz of the message's first frame
  QString text;
  qint64  startMs = 0;    // epoch ms of the worker's buffer start (tsync's zero)
};

class JttyWide : public QObject
{
  Q_OBJECT
public:
  explicit JttyWide(QObject* parent = nullptr);
  ~JttyWide() override;

  static constexpr double kSliceHz  = 3100.0;   // audio passband of one slice
  static constexpr double kStepHz   = 2600.0;   // next slice starts here (500 Hz overlap)
  // Where the slices setWindow lays over [loHz, hiHz] really end: the last one
  // starts below hiHz - 100 Hz and passes kSliceHz, so a 3 kHz window is
  // received up to about 5.7 kHz (the brackets show this, not the window).
  static double coveredHiHz(double loHz, double hiHz)
  {
    double f = loHz;
    while (f + kStepHz + 100.0 < hiHz) f += kStepHz;
    return f + kSliceHz;
  }
  static constexpr double kUsableHz = 2900.0;   // f1 the decoder can report

  QString workerExecutable() const;             // the worker next to WS-MAP, empty if none
  // The per-slice decoder: "jttyskim" (JTTY, the default) or "rttyskim"
  // (RTTY, lib/rtty/rttyskim.cpp - same stdin/stdout contract, its UPD
  // frequency is the lower tone, as WS's RTTY Rx/Tx). A change stops the slices; the next
  // setWindow starts the new workers.
  void setWorker(const QString& exeName, const QString& label);
  // Extra worker options (RTTY: --threshold from the RTTY Chat squelch). A
  // change restarts the running slices with them.
  void setWorkerArgs(const QStringList& args);
  QString label() const { return m_label; }

  // Slices for the RF window [loHz, hiHz]; a window that did not change is
  // a no-op, anything else stops the workers and starts the new set.
  void setWindow(double loHz, double hiHz, int rateHz, double fcenterHz);
  // The same for several ranges (RTTY on 40 m: 7.025-7.050 and 7.080-7.100),
  // slices only where a range is, numbered on through all of them.
  void setWindows(const QList<QPair<double, double>>& rangesHz, int rateHz, double fcenterHz);
  void stop();
  bool active() const { return !m_slices.isEmpty(); }
  int  sliceCount() const { return m_slices.size(); }
  double windowLoHz() const { return m_lo; }
  double windowHiHz() const { return m_hi; }

  // IQ frames [from, to) of the period buffer: interleaved I/Q floats in
  // the bridge's Linrad convention y[n] = (-1)^n conj(x[n]).
  void feed(const float* iq, int fromFrame, int toFrame);

signals:
  void update(const JttyUpdate& u);
  void status(const QString& text);

private:
  struct Slice {
    int    index = 0;
    double rfLo = 0.0;
    QProcess* proc = nullptr;
    double phase = 0.0, dphase = 0.0;              // mixer
    std::complex<double> rot {1.0, 0.0}, drot {1.0, 0.0};   // phasor and its per-sample step
    std::vector<std::complex<float>> ring;         // stage-1 history at the IQ rate
    int    ringPos = 0;
    long long inCount = 0;                         // IQ samples mixed so far
    long long nextOutQ = 0;                        // next stage-1 output's position, in 1/den IQ samples
    std::vector<std::complex<float>> ring2;        // stage-2 history at 24 kHz
    int    ring2Pos = 0;
    long long count2 = 0;                          // stage-1 outputs so far (stage 2 takes every 2nd)
    double  level = 0.0;                           // running RMS of the audio, for the int16 scale
    QByteArray out;                                // int16 audio waiting for the worker
    QByteArray line;                               // partial stdout line
    qint64  startMs = 0;                           // worker buffer start (READY / WRAP)
    long long wrapsSeen = 0;
    bool   ready = false;
  };
  void designFilter(int rateHz);
  void startWorker(Slice* s);
  void readWorker(Slice* s);
  void stopSlices();

  QList<Slice*> m_slices;
  QString m_worker {"jttyskim"};
  QString m_label {"JTTY"};
  QStringList m_workerArgs;
  double m_lo = 0.0, m_hi = 0.0, m_fcenter = 0.0;
  QList<QPair<double, double>> m_ranges;           // the window, range by range
  int    m_rate = 0;
  // Stage 1: polyphase complex low-pass to 24 kHz, m_h[phase][k], phase in 0..m_den-1.
  int    m_taps = 0, m_den = 1;
  long long m_ratioNum = 0;                        // stage-1 output stride in 1/den IQ samples
  std::vector<std::vector<std::complex<float>>> m_h;
  // Stage 2: one-sided band-pass at 24 kHz, decimated by 2 to 12 kHz real audio.
  int    m_taps2 = 0;
  std::vector<std::complex<float>> m_h2;
};

#endif // JTTYWIDE_H
