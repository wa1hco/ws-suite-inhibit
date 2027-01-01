#ifndef CW_DECODER_HPP
#define CW_DECODER_HPP

#include "lib/cw/cw_gtdemod.hpp"
#ifdef WSJT_HAVE_DEEPCW
#include "lib/cw/deepcw/deepcw_decoder.hpp"
#endif
#include "widgets/JttyMessages.hpp"
#include <QVector>
#include <QString>
#include <QDateTime>
#include <memory>
#include <string>
#include <vector>

namespace Cw {

// The CW receive engines: DeepCW, the neural decoder, and GT, the
// GridTracker decoder. GT runs everywhere; DeepCW needs ONNX Runtime 1.23 or
// newer, which does not support Windows 7 or any 32-bit build.
enum class DecoderType {
    DeepCw,
    Gt
};

// CW receive front end.
class Decoder
{
public:
    static constexpr qint64 idleSamples = 18000; // 1.5 s at 12 kHz

    Decoder();
    ~Decoder();

    Decoder(Decoder const&) = delete;
    Decoder& operator=(Decoder const&) = delete;

    bool valid() const { return true; }

    // The engine chosen. DeepCW that cannot start decodes with GT instead,
    // without a word: activeType() says which one runs.
    void setDecoderType(DecoderType type);
    DecoderType decoderType() const { return decoder_type_; }
    DecoderType activeType() const;

    // Starts DeepCW if it has not been tried yet: false when it cannot run
    // here (no ONNX Runtime 1.23, no model), and deepCwError() says why.
    bool deepCwAvailable();
    QString deepCwError() const { return startError_; }

    void begin(qint64 sessionId, qint64 gridOrigin, qint64 firstSearch, int samplesPerSymbol = 384);
    // The sample buffer restarted at firstSearch (live period rollover): the
    // audio goes on, so DeepCW keeps its context. The lines on screen end
    // here; text that follows starts new ones.
    void rewind(qint64 firstSearch);

    void setSubmode(const QString& submode);
    void setReverse(bool rev);
    // Squelch in dB in 2500 Hz, as the dB column, for both engines;
    // squelchOff or less = off.
    static constexpr int squelchOff = -20;
    void setSquelch(double s);

    int process(qint16 const* samples, int count, qint64 firstSample,
                qint64 stopSample, int maxSteps, int lowFrequency,
                int highFrequency, float centerFrequency, float tolerance);

    // A whole recording at once (WAV file, Decode again, a waterfall pick),
    // synchronously: samples[0] is buffer sample firstSample. Streamed like
    // live audio, a file arrives far faster than real time and DeepCW, which
    // decodes on the wall clock, saw only its last seconds.
    int decodeRecording(qint16 const* samples, int count, qint64 firstSample,
                        float centerFrequency, int lowFrequency, int highFrequency);

    qint64 nextRequiredSample() const { return nextRequiredSample_; }
    qint64 nextSearchSample() const { return nextRequiredSample_; }

    QVector<Jtty::MessageUpdate> takeUpdates();

    // Drops CW lines that are only noise: fewer than 3 characters and no CQ/DE/TU/73.
    void setNoiseFilter(bool on) { noiseFilter_ = on; }

private:
    qint64 sessionId_ {0};
    qint64 gridOrigin_ {0};
    qint64 nextRequiredSample_ {0};
    qint64 sampleBase_ {0};   // samples before the current buffer start, for the idle timing

    DecoderType decoder_type_ {DecoderType::DeepCw};
    double squelch2500_ {squelchOff};

    CwGtDemod gt_;
    bool useGt() const { return activeType() == DecoderType::Gt; }
    void resetGt();
    void takeGtResult(CwDecodeResult const& r, double elapsedSeconds, qint64 streamSample);

#ifdef WSJT_HAVE_DEEPCW
    std::unique_ptr<DeepCw::Decoder> deepcw_;
    float squelchBinDb_ {0.0f};   // in DeepCW's scale, 0 = off
#endif
    bool deepcw_started_ {false};
    bool deepcw_failed_ {false};
    QString startError_;
    void ensureDeepCwStarted();

    struct ChannelState {
        qint64 messageId {0};
        QString text;
        double startSeconds {0.0};
        double frequency {0.0};
        bool active {false};
        int idleFrames {0};
        double snr {0.0};
        qint64 lastTextSample {0};
        int wpm {0};
    };
    std::vector<ChannelState> channels_;

    QVector<Jtty::MessageUpdate> pendingUpdates_;

    qint64 generateMessageId(int channelId);
    quint32 nextMessageSerial_ {0};
    void feedText(int channelId, std::string const& text, float frequency,
                  float snr, int wpm, double elapsedSeconds, qint64 firstSample);
    // GT reads a transmission again as it learns the sender: the whole line.
    void replaceText(int channelId, std::string const& text, float frequency,
                     float snr, int wpm, double elapsedSeconds, qint64 firstSample);
    void emitPartial(int channelId);
    void completeChannel(int channelId);
    void completeIdleChannels(qint64 streamSample);

    bool noiseFilter_ {false};
    bool hiddenAsNoise(QString const& text) const;
};

} // namespace Cw

#endif // CW_DECODER_HPP
