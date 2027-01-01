#include "CwDecoder.hpp"
#include <algorithm>
#include <cmath>

#include <QCoreApplication>
#include <QEventLoop>
#include <QFuture>
#include <QtConcurrent/QtConcurrentRun>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStringList>
#include <QDebug>
#include <QRegularExpression>
#include <thread>

namespace Cw {

namespace {

// GT's SNR is a channel's keyed level over its noise, in its channel filter
// (two 8 ms boxcars, about 90 Hz). WS shows dB in 2500 Hz. Measured with
// CwModem CW (18 and 25 WPM, 600 and 800 Hz) in white noise: GT reads
// 18 dB at 0 dB in 2500 Hz and 0.78 dB more per dB (9.4 at -12, 31.8 at
// +18); this fits within 1 dB over that range. GT decodes cleanly from
// about -3 dB.
float gtSnrIn2500Hz(float gtDb) {
    if (gtDb <= 0.0f) return 0.0f;   // not measured yet
    return (gtDb - 18.0f) * 1.28f;
}

#ifdef WSJT_HAVE_DEEPCW
// DeepCW's SNR is the keyed level of one 12.5 Hz FFT bin (Hann window, about
// 19 Hz noise bandwidth) over the median power of the band: CW at 0 dB in
// 2500 Hz reads 22.7 dB, and everything 23 dB too high (DG2YCB). WS shows dB
// in 2500 Hz, as for the other modes. Measured with CwModem CW in white
// noise: bin dB = 10 log10 (186 S/N + 3.04); the 3.04 is the noise in the
// keyed level (the 90th percentile of a noise bin), taken out here, so weak
// signals are not lifted to -12 dB. Calibrated with white noise up to
// 4 kHz; with a rig filter ending at 3.4 or 2.7 kHz the band's median is
// lower and the values still read 1 or 4 dB high.
float snrIn2500Hz(float binDb) {
    // The primary lane (the Rx frequency) comes without an estimate, 0: it
    // stays 0 as before, not -30.
    if (binDb == 0.0f) return 0.0f;
    double const ratio = (std::pow(10.0, binDb / 10.0) - 3.04) / 186.0;
    if (ratio <= 0.001) return -30.0f;
    return static_cast<float>(10.0 * std::log10(ratio));
}

// The inverse, for the squelch: dB in 2500 Hz -> DeepCW's bin dB.
float binDbFrom2500Hz(double snr2500) {
    return static_cast<float>(10.0 * std::log10(186.0 * std::pow(10.0, snr2500 / 10.0) + 3.04));
}


QString deepcwModelPath() {
    QStringList dirs;
    const QString env = qEnvironmentVariable("WSJT_DEEPCW_MODELS");
    if (!env.isEmpty()) dirs << env;

    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!appData.isEmpty()) dirs << appData + "/models/deepcw";

    const QString appDir = QCoreApplication::applicationDirPath();
    dirs << appDir + "/models/deepcw";
    dirs << appDir + "/../share/ws/models/deepcw";
#if defined(Q_OS_MAC)
    dirs << appDir + "/../Resources/ws/models/deepcw";   // inside ws.app
#endif

    for (const QString& dir : dirs) {
        const QString path = QDir(dir).filePath("model.onnx");
        if (QFileInfo::exists(path)) return path;
    }
    return {};
}
#endif

} // namespace

// Noise filter to reduce garbage CW decodes
bool Decoder::hiddenAsNoise(QString const& text) const {
  if (!noiseFilter_) return false;

  QString t = text.simplified();
  static QRegularExpression const keywords(
      QStringLiteral("\\b(CQ|DE|TU|73)\\b"),
      QRegularExpression::CaseInsensitiveOption);
  if (keywords.match(t).hasMatch()) return false;

  return t.remove(QLatin1Char(' ')).size() < 3;
}

void Decoder::ensureDeepCwStarted() {
    if (deepcw_started_ || deepcw_failed_) return;

#ifndef WSJT_HAVE_DEEPCW
    deepcw_failed_ = true;
    startError_ = QStringLiteral("this build has no DeepCW");
#else
    const QString model_path = deepcwModelPath();
    if (model_path.isEmpty()) {
        deepcw_failed_ = true;
        startError_ = QStringLiteral("model.onnx is missing in %1")
            .arg(QDir::toNativeSeparators(QCoreApplication::applicationDirPath() + "/models/deepcw"));
        qInfo() << "DeepCW not available, CW decodes with GT:" << startError_;
        return;
    }

    if (!deepcw_) deepcw_.reset(new DeepCw::Decoder());
    DeepCw::Settings settings;
    settings.model_path = model_path.toStdString();
    const QString narrow_path = QFileInfo(model_path).dir().filePath("model_narrow.onnx");
    if (QFileInfo::exists(narrow_path)) {
        settings.model_narrow_path = narrow_path.toStdString();
    }
    settings.max_segment_seconds = 12;
    settings.cadence_ms = 500;
    settings.idle_finalize_ms = 600;
    settings.multi_channel = true;
    settings.max_channels = 5;
    const int hw = static_cast<int>(std::thread::hardware_concurrency());
    settings.intra_threads = std::max(1, std::min(4, hw / 2));

    std::string error;
    if (!deepcw_->start(settings, error)) {
        deepcw_failed_ = true;
        deepcw_.reset();
        startError_ = QString::fromStdString(error);
        qInfo() << "DeepCW not available, CW decodes with GT:" << startError_;
        return;
    }
    deepcw_started_ = true;
    deepcw_->set_squelch(squelchBinDb_);
#endif
}

Decoder::Decoder() {
    // The squelch is ours (dB in 2500 Hz, see takeGtResult), not GT's own.
    gt_.setSquelch(0.0f);
    gt_.setWpm(20);
}

Decoder::~Decoder() = default;

DecoderType Decoder::activeType() const {
    return decoder_type_ == DecoderType::DeepCw && !deepcw_failed_
        ? DecoderType::DeepCw : DecoderType::Gt;
}

bool Decoder::deepCwAvailable() {
    ensureDeepCwStarted();
    return deepcw_started_;
}

void Decoder::setDecoderType(DecoderType type) {
    if (type == decoder_type_) return;
    // The lines of the engine before end here.
    for (size_t i = 0; i < channels_.size(); ++i) completeChannel(static_cast<int>(i));
    decoder_type_ = type;
    if (type == DecoderType::DeepCw) {
        ensureDeepCwStarted();
#ifdef WSJT_HAVE_DEEPCW
        if (deepcw_started_) deepcw_->reset();
#endif
    }
    resetGt();
}

void Decoder::resetGt() {
    gt_.reset();
}

void Decoder::begin(qint64 sessionId, qint64 gridOrigin, qint64 firstSearch, int samplesPerSymbol) {
    (void)samplesPerSymbol;
    sessionId_ = sessionId;
    gridOrigin_ = gridOrigin;
    nextRequiredSample_ = firstSearch;
    sampleBase_ = 0;

    if (decoder_type_ == DecoderType::DeepCw) ensureDeepCwStarted();
#ifdef WSJT_HAVE_DEEPCW
    if (deepcw_started_) deepcw_->reset();
#endif
    resetGt();

    channels_.assign(64, ChannelState());
    pendingUpdates_.clear();
}

void Decoder::rewind(qint64 firstSearch) {
    sampleBase_ += nextRequiredSample_ - firstSearch;
    nextRequiredSample_ = firstSearch;
    // MainWindow has just dropped the period's lines (written to ALL.TXT);
    // completing them here would print their whole text again.
    for (ChannelState& ch : channels_) {
        ch.active = false;
        ch.text.clear();
        ch.idleFrames = 0;
    }
}

void Decoder::setSubmode(const QString& submode) {
    (void)submode;
}

void Decoder::setReverse(bool rev) {
    (void)rev;
}

void Decoder::setSquelch(double s) {
    squelch2500_ = s;
#ifdef WSJT_HAVE_DEEPCW
    squelchBinDb_ = s <= squelchOff ? 0.0f : binDbFrom2500Hz(s);
    if (deepcw_) deepcw_->set_squelch(squelchBinDb_);
#endif
}

namespace {
// GT scans the waterfall's range, away from DC and hum.
void gtRange(int lowFrequency, int highFrequency, int& low, int& high) {
    low = std::max(50, lowFrequency);
    high = (highFrequency > low + 50) ? highFrequency : low + 2700;
}
} // namespace

int Decoder::process(qint16 const* samples, int count, qint64 firstSample,
                     qint64 /*stopSample*/, int /*maxSteps*/, int lowFrequency,
                     int highFrequency, float centerFrequency, float /*tolerance*/) {
    if (count <= 0) return 0;

    std::vector<float> float_samples(count);
    for (int i = 0; i < count; ++i) {
        float_samples[i] = samples[i] / 32768.0f;
    }

    nextRequiredSample_ = firstSample + count;
    double elapsed_seconds = static_cast<double>(firstSample - gridOrigin_) / 12000.0;
    qint64 const streamSample = sampleBase_ + firstSample;   // continues across rewind()

    if (decoder_type_ == DecoderType::DeepCw) ensureDeepCwStarted();
    if (useGt()) {
        int low, high;
        gtRange(lowFrequency, highFrequency, low, high);
        gt_.setRange(low, high);
        gt_.rx_process(float_samples.data(), count, 0.0f);
        for (auto const& r : gt_.get_results()) {
            takeGtResult(r, elapsed_seconds, streamSample);
        }
    }
#ifdef WSJT_HAVE_DEEPCW
    else if (deepcw_started_) {
        deepcw_->set_center_frequency(centerFrequency > 0.0f ? centerFrequency : 800.0);
        deepcw_->process(float_samples.data(), count);
        auto results = deepcw_->take_results();
        for (const auto& r : results) {
            feedText(r.channel, r.text, r.frequency_hz, snrIn2500Hz(r.snr_db), r.wpm,
                     elapsed_seconds, streamSample);
            if (r.complete) completeChannel(r.channel);
        }
    }
#else
    (void)centerFrequency;
#endif

    completeIdleChannels(streamSample);
    return count;
}

void Decoder::takeGtResult(CwDecodeResult const& r, double elapsedSeconds, qint64 streamSample) {
    float const snr = gtSnrIn2500Hz(r.snr_db);
    bool const squelched = squelch2500_ > squelchOff && r.snr_db > 0.0f && snr < squelch2500_;
    if (!squelched) {
        if (r.replace) {
            replaceText(r.channel, r.text, r.frequency_hz, snr, r.wpm, elapsedSeconds, streamSample);
        } else {
            feedText(r.channel, r.text, r.frequency_hz, snr, r.wpm, elapsedSeconds, streamSample);
        }
    }
    // GT completes a line on a new transmission or a closed channel.
    if (r.complete) completeChannel(r.channel);
}

int Decoder::decodeRecording(qint16 const* samples, int count, qint64 firstSample,
                             float centerFrequency, int lowFrequency, int highFrequency) {
    channels_.assign(64, ChannelState());
    nextRequiredSample_ = firstSample + std::max(0, count);
    sampleBase_ = 0;
    if (count <= 0) return 0;

    if (decoder_type_ == DecoderType::DeepCw) ensureDeepCwStarted();

    std::vector<float> float_samples(count);
    for (int i = 0; i < count; ++i) {
        float_samples[i] = samples[i] / 32768.0f;
    }

    if (useGt()) {
        // GT does not run on the clock: the recording is streamed through it
        // as live audio, on a pool thread while the window keeps painting.
        // Each result is kept with the audio decoded by then.
        resetGt();
        int low, high;
        gtRange(lowFrequency, highFrequency, low, high);
        gt_.setRange(low, high);
        std::vector<std::pair<qint64, CwDecodeResult>> results;
        CwGtDemod* const gt = &gt_;
        QFuture<void> done = QtConcurrent::run([gt, &float_samples, count, &results] {
            int constexpr step = 1200;   // 100 ms
            for (int off = 0; off < count; off += step) {
                int const n = std::min(step, count - off);
                gt->rx_process(float_samples.data() + off, n, 0.0f);
                for (auto& r : gt->get_results()) results.emplace_back(off + n, std::move(r));
            }
        });
        while (!done.isFinished()) {
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 50);
        }
        for (auto const& item : results) {
            qint64 const at = firstSample + item.first;
            completeIdleChannels(at);
            takeGtResult(item.second, static_cast<double>(at - gridOrigin_) / 12000.0, at);
        }
        for (size_t i = 0; i < channels_.size(); ++i) completeChannel(static_cast<int>(i));
        return count;
    }

#ifndef WSJT_HAVE_DEEPCW
    (void)centerFrequency;
    return count;
#else
    if (!deepcw_started_) return 0;
    std::vector<DeepCw::DecodeResult> results;
    std::string error;
    // Some seconds for a 3 minute file (22 s on a Ryzen): decoded on a pool
    // thread while the window keeps painting. No user input meanwhile; the
    // caller ignores decodes that arrive with live audio (MainWindow::cw_decode).
    double const center = centerFrequency > 0.0f ? centerFrequency : 800.0;
    DeepCw::Decoder* const deepcw = deepcw_.get();
    QFuture<bool> done = QtConcurrent::run([deepcw, &float_samples, count, center, &results, &error] {
        return deepcw->decode_recording(float_samples.data(), count, center, results, error);
    });
    while (!done.isFinished()) {
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 50);
    }
    if (!done.result()) {
        qWarning() << "DeepCW: decoding the recording failed:" << QString::fromStdString(error);
    }
    // In the order DeepCW produced them, each at the audio it had decoded by
    // then, so lines start and end as they would have live.
    for (const auto& r : results) {
        qint64 const at = firstSample + r.end_sample;
        completeIdleChannels(at);
        feedText(r.channel, r.text, r.frequency_hz, snrIn2500Hz(r.snr_db), r.wpm,
                 static_cast<double>(at - gridOrigin_) / 12000.0, at);
        if (r.complete) completeChannel(r.channel);
    }
    for (size_t i = 0; i < channels_.size(); ++i) completeChannel(static_cast<int>(i));
    return count;
#endif
}

// DeepCW and GT emit characters as they are decoded. A message ends after a real
// pause, not at every word gap, so CW shows a growing live line.
void Decoder::completeIdleChannels(qint64 streamSample) {
  for (size_t i = 0; i < channels_.size(); ++i) {
    ChannelState& ch = channels_[i];
    if (!ch.active) continue;
    // GT delivers a character only when it is finished, so a long one
    // (digit, punctuation: up to 19 dits) leaves a long silence in the text.
    qint64 idle_limit = useGt() ? 3 * 12000 : idleSamples;
    if (ch.wpm > 0) {
      double const dot_seconds = 1.2 / ch.wpm;
      double const seconds = useGt()
                                 ? std::max(3.0, 30.0 * dot_seconds)
                                 : std::max(0.35, 8.0 * dot_seconds);
      idle_limit = static_cast<qint64>(std::lround(seconds * 12000.0));
    }
    if (streamSample - ch.lastTextSample > idle_limit) {
      completeChannel(static_cast<int>(i));
    }
  }
}

qint64 Decoder::generateMessageId(int channelId) {
    // One id per transmission, not per channel: a station that transmits again
    // on the same channel must get a new line + timestamp in the UI.
    const qint64 serial = static_cast<qint64>(++nextMessageSerial_);
    return (sessionId_ << 40)
        | ((static_cast<qint64>(channelId) & 0xFFLL) << 32)
        | (serial & 0xFFFFFFFFLL);
}

void Decoder::feedText(int channelId, std::string const& text, float frequency,
                       float snr, int wpm, double elapsedSeconds, qint64 firstSample) {
    if (channelId < 0 || channelId >= static_cast<int>(channels_.size())) return;

    ChannelState& ch = channels_[channelId];
    if (!ch.active) {
        ch.active = true;
        ch.messageId = generateMessageId(channelId);
        ch.startSeconds = elapsedSeconds;
        ch.frequency = frequency;
        ch.snr = snr;
        ch.wpm = wpm;
        ch.lastTextSample = firstSample;
        ch.idleFrames = 0;
    } else {
        ch.frequency = frequency;
        ch.snr = snr;
        ch.wpm = wpm;
    }

    for (char c : text) {
        if (ch.text.isEmpty() && c == ' ') continue; // no leading space on a new line
        ch.text += QChar(static_cast<unsigned char>(c));   // Latin-1: Ä Ö Ü Å ß (cw_morse_table)
        ch.lastTextSample = firstSample;
        ch.idleFrames = 0;
        emitPartial(channelId);
    }
}

void Decoder::replaceText(int channelId, std::string const& text, float frequency,
                          float snr, int wpm, double elapsedSeconds, qint64 firstSample) {
    if (channelId < 0 || channelId >= static_cast<int>(channels_.size())) return;

    ChannelState& ch = channels_[channelId];
    if (!ch.active) {
        ch.active = true;
        ch.messageId = generateMessageId(channelId);
        ch.startSeconds = elapsedSeconds;
        ch.idleFrames = 0;
    }
    ch.frequency = frequency;
    ch.snr = snr;
    ch.wpm = wpm;
    ch.lastTextSample = firstSample;

    QString revised = QString::fromLatin1(text.data(), int(text.size()));   // as feedText
    while (revised.startsWith(' ')) revised.remove(0, 1);
    ch.text = revised;
    emitPartial(channelId);
}

void Decoder::emitPartial(int channelId) {
    if (channelId < 0 || channelId >= static_cast<int>(channels_.size())) return;
    ChannelState& ch = channels_[channelId];
    if (hiddenAsNoise(ch.text)) return;
    if (!ch.active || ch.text.isEmpty()) return;

    Jtty::MessageUpdate update;
    update.messageId = ch.messageId;
    update.text = ch.text;
    update.frequency = ch.frequency;
    update.snr = ch.snr;
    update.sequenceStart = static_cast<float>(ch.startSeconds);
    update.complete = false;
    update.wpm = ch.wpm;
    pendingUpdates_.append(update);
}

void Decoder::completeChannel(int channelId) {
    ChannelState& c = channels_[channelId];
    if (c.active && hiddenAsNoise(c.text)) {
      c = ChannelState();   // never shown, so nothing to finish
      return;
    }

    if (channelId < 0 || channelId >= static_cast<int>(channels_.size())) return;
    ChannelState& ch = channels_[channelId];
    if (!ch.active) return;

    if (!ch.text.trimmed().isEmpty()) {
        Jtty::MessageUpdate update;
        update.messageId = ch.messageId;
        update.text = ch.text;
        update.frequency = ch.frequency;
        update.snr = ch.snr;
        update.sequenceStart = static_cast<float>(ch.startSeconds);
        update.complete = true;
        update.wpm = ch.wpm;
        pendingUpdates_.append(update);
    }

    ch.active = false;
    ch.text.clear();
    ch.idleFrames = 0;
}

QVector<Jtty::MessageUpdate> Decoder::takeUpdates() {
    QVector<Jtty::MessageUpdate> updates = pendingUpdates_;
    pendingUpdates_.clear();
    return updates;
}

} // namespace Cw
