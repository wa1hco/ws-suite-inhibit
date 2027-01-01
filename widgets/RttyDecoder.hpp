// Vendored from https://github.com/chrbayer84/ws (Christian Bayer WA4YA/DL4YA),
// commit 5c9704e (2026-10-22), RttyDecoder.hpp. RTTY DSP adapted from fldigi,
// Copyright (C) Dave Freese W1HKJ and the fldigi contributors, GPLv3 or later.
#ifndef RTTY_DECODER_HPP
#define RTTY_DECODER_HPP

#include "lib/rtty/rtty_modem.hpp"
#include "lib/rtty/rtty_multi_demod.hpp"
#include "widgets/JttyMessages.hpp"
#include <QVector>
#include <QString>
#include <QDateTime>

namespace Rtty {

class Decoder
{
public:
  Decoder();
  ~Decoder();

  Decoder(Decoder const&) = delete;
  Decoder& operator=(Decoder const&) = delete;

  bool valid() const { return true; }

  void begin(qint64 sessionId, qint64 gridOrigin, qint64 firstSearch, int samplesPerSymbol = 264);
  // N6NU: a new period of the same live stream. The demodulators keep their
  // lock; only the sample cursor starts again at firstSearch, and the
  // messages in progress continue as new lines (as Psk/Cw::Decoder::rewind).
  void rewind(qint64 firstSearch = 0);

  int process(qint16 const * samples, int count, qint64 firstSample,
              qint64 stopSample, int maxSteps, int lowFrequency,
              int highFrequency, float centerFrequency, float tolerance);

  qint64 nextRequiredSample() const { return nextRequiredSample_; }
  qint64 nextSearchSample() const { return nextRequiredSample_; } // We process all available

  QVector<Jtty::MessageUpdate> takeUpdates();

  void setSquelch(double db) { squelchDb_ = db; }     // RTTY squelch

private:
  qint64 sessionId_ {0};
  qint64 gridOrigin_ {0};
  qint64 nextRequiredSample_ {0};
  qint64 sampleBase_ {0};      // stream position of sample 0 of this period (idle timing across rewind)

  RttyModem qsoModem_;
  RttyMultiDemod multiDemod_;
  double squelchDb_ {0.0};     // RTTY squelch, 0 = off

  // State tracking for the QSO modem
  double qsoCenterFrequency_ {0.0};
  qint64 qsoMessageId_ {0};
  QString qsoText_;
  double qsoStartSeconds_ {0.0};
  bool qsoActive_ {false};
  int qsoIdleFrames_ {0};

  // State tracking for multi channels
  struct ChannelState {
    qint64 messageId {0};
    QString text;
    double startSeconds {0.0};
    double frequency {0.0};
    bool active {false};
    int idleFrames {0};
    double snr {0.0};
    qint64 lastTextSample {0};
    int generation {-1};          // RttyMultiDemod::generation of the signal the text came from
    bool continued {false};       // the line goes on from the last period (rewind): no 3-character minimum
    bool shown {false};           // this line has been shown (noise of 1-2 characters never is)
  };
  static constexpr qint64 idleSamples = 12000;   // 1 s without text ends a message (0.5 s cut "EA8/DG2YCB" in two)
  std::vector<ChannelState> channels_;

  QVector<Jtty::MessageUpdate> pendingUpdates_;

  qint64 generateMessageId(int channelId);
  void flushQsoMessage(bool complete);
  void flushChannelMessage(int channelId, ChannelDecode const& decode, bool complete);
};

} // namespace Rtty

#endif // RTTY_DECODER_HPP
