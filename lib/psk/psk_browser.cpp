#include "psk_browser.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <utility>

namespace Psk {

namespace
{
  int textQuality(std::string const& text)
  {
    int score = static_cast<int>(text.size());
    std::string word;
    auto finishWord = [&] {
      if (word.empty()) return;
      std::string upper;
      upper.reserve(word.size());
      bool hasDigit = false;
      bool hasLetter = false;
      for (unsigned char c : word) {
        if (c >= 'a' && c <= 'z') c = static_cast<unsigned char>(c - 'a' + 'A');
        if (c >= '0' && c <= '9') hasDigit = true;
        if (c >= 'A' && c <= 'Z') hasLetter = true;
        upper.push_back(static_cast<char>(c));
      }
      if (upper == "CQ" || upper == "DE" || upper == "QRZ") {
        score += 100;
      } else if (hasDigit && hasLetter && upper.size() >= 3 && upper.size() <= 11) {
        score += 50;
      }
      word.clear();
    };

    for (char c : text) {
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        finishWord();
      } else {
        word.push_back(c);
      }
    }
    finishWord();
    return score;
  }

  int clampInt(int value, int low, int high)
  {
    return std::max(low, std::min(high, value));
  }

  // Probes cover the detector's frequency error, but stay inside half the
  // AFC's pull-in range (+/- baud/4 for BPSK, +/- baud/8 for QPSK): a probe
  // further out locks a quarter (QPSK) or half (BPSK) baud off, where the
  // metric is perfect and the text is garbage. Fixed +/- 6 Hz was beyond
  // that at QPSK31 and nothing at PSK250.
  std::vector<double> probeOffsets (double baud, bool qpsk)
  {
    double const range = qpsk ? baud / 16.0 : baud / 8.0;
    std::vector<double> offsets;
    offsets.reserve (9);
    for (int k = -4; k <= 4; ++k) {
      offsets.push_back (range * k / 4.0);
    }
    return offsets;
  }
}

PskBrowser::PskBrowser(double sampleRate)
  : sampleRate_ {sampleRate}
  , detector_ {sampleRate}
{
  channels_.resize(MAX_CHANNELS + 1);
  // The detector starts with the whole 0-6 kHz. Give it the configured band:
  // setFrequencyRange() skips the update while the range equals these
  // defaults (200-2800 Hz), and above the rig's filter the audio is almost
  // silent, so the median "noise floor" fell on that silence and every noise
  // bump became a carrier (hundreds of channels a minute, 25 modems each).
  detector_.setPassband(config_.lowFrequency, config_.highFrequency);
  detector_.setBandwidth(config_.bandwidthHz);
  detector_.setThresholdDb(config_.detectorThresholdDb);
  reset();
}

PskBrowser::~PskBrowser() = default;

void PskBrowser::configure(Config const& config)
{
  config_ = config;
  config_.maxCarriers = clampInt(config_.maxCarriers, 1, MAX_CHANNELS);
  config_.lowFrequency = std::max(0, config_.lowFrequency);
  config_.highFrequency = std::max(config_.lowFrequency + 1, config_.highFrequency);
  config_.baud = std::max(1.0, config_.baud);
  config_.bandwidthHz = std::max(1.0, config_.bandwidthHz);
  config_.minSeparationHz = std::max(1.0, config_.minSeparationHz);
  config_.timeoutSeconds = std::max(0.25, config_.timeoutSeconds);
  config_.probeSeconds = std::max(0.25, config_.probeSeconds);

  detector_.setSampleRate(sampleRate_);
  detector_.setPassband(config_.lowFrequency, config_.highFrequency);
  detector_.setBandwidth(config_.bandwidthHz);
  detector_.setThresholdDb(config_.detectorThresholdDb);

  reset();
}

void PskBrowser::setCenterFrequency(double frequency)
{
  if (std::abs(config_.centerFrequency - frequency) <= 0.01) return;
  config_.centerFrequency = frequency;
  Channel& primary = channels_[PRIMARY_CHANNEL];
  primary.frequency = frequency;
  if (!primary.modem) primary.modem = makeModem(frequency);
  else {
    primary.modem->setFrequency(frequency);
    primary.modem->rxInit();
  }
  primary.peakMetric = 0.0;
  primary.lastOutputSample = -1;
}

void PskBrowser::setFrequencyRange(int lowHz, int highHz)
{
  if (lowHz < 0) lowHz = 0;
  if (highHz <= lowHz) highHz = lowHz + 1;
  highHz = std::min(highHz, static_cast<int>(sampleRate_ / 2.0));
  if (config_.lowFrequency == lowHz && config_.highFrequency == highHz) return;

  config_.lowFrequency = lowHz;
  config_.highFrequency = highHz;
  detector_.setPassband(lowHz, highHz);
  lastDetectorSequence_ = detector_.sequence();
  retireBrowserChannels();
}

void PskBrowser::setBaud(double baud)
{
  if (!(baud > 0.0) || std::abs(config_.baud - baud) <= 0.01) return;
  config_.baud = baud;
  config_.bandwidthHz = baud;
  detector_.setBandwidth(baud);
  reset();
}

void PskBrowser::setQpsk(bool qpsk)
{
  if (config_.qpsk == qpsk) return;
  config_.qpsk = qpsk;
  reset();
}

void PskBrowser::setReverse(bool reverse)
{
  config_.reverse = reverse;
  for (auto& channel : channels_) {
    if (channel.modem) channel.modem->setReverse(reverse);
    for (auto& probe : channel.probes) {
      if (probe.modem) probe.modem->setReverse(reverse);
    }
  }
}

void PskBrowser::setSquelch(double squelch)
{
  config_.squelch = squelch;
  for (auto& channel : channels_) {
    if (channel.modem) channel.modem->setSquelch(squelch);
    for (auto& probe : channel.probes) {
      if (probe.modem) probe.modem->setSquelch(squelch);
    }
  }
}

void PskBrowser::setSearchRange(double hz)
{
  config_.searchRangeHz = std::max(0.0, hz);
}

void PskBrowser::reset()
{
  for (int i = 0; i <= MAX_CHANNELS; ++i) channels_[i].id = i;
  detector_.reset();
  lastDetectorSequence_ = detector_.sequence();
  samplesProcessed_ = 0;
  history_.clear();
  pendingResults_.clear();

  for (auto& channel : channels_) {
    resetChannel(channel);
  }

  Channel& primary = channels_[PRIMARY_CHANNEL];
  primary.primary = true;
  primary.active = true;
  primary.frequency = config_.centerFrequency;
  primary.idleResetDone = false;
  primary.modem = makeModem(primary.frequency);
}

std::vector<PskBrowser::Result> PskBrowser::takeResults()
{
  std::vector<Result> result;
  result.swap(pendingResults_);
  return result;
}

void PskBrowser::process(int16_t const* samples, int count)
{
  if (!samples || count <= 0) return;

  appendHistory(samples, count);
  std::int64_t const now = samplesProcessed_ + count;

  feedChannel(channels_[PRIMARY_CHANNEL], samples, count, now);
  for (int i = 1; i <= MAX_CHANNELS; ++i) {
    if (channels_[i].active) {
      feedChannel(channels_[i], samples, count, now);
    }
  }

  detector_.process(samples, count);
  if (detector_.sequence() != lastDetectorSequence_) {
    lastDetectorSequence_ = detector_.sequence();
    discoverCarriers(now);
  }

  std::int64_t const timeoutSamples =
    static_cast<std::int64_t>(std::lround(config_.timeoutSeconds * sampleRate_));
  {
    Channel& primary = channels_[PRIMARY_CHANNEL];
    std::int64_t const primaryTimeout = std::max<std::int64_t>(
      static_cast<std::int64_t>(0.75 * sampleRate_),
      timeoutSamples - static_cast<std::int64_t>(0.5 * sampleRate_));
    // Only once the carrier is gone: while it is there without text it is
    // the preamble (2 s at QPSK31) or a typing pause, and a reset lost the
    // next characters.
    if (!primary.idleResetDone && primary.lastOutputSample >= 0 &&
        now - primary.lastOutputSample > primaryTimeout &&
        !(primary.modem && primary.modem->isDCD())) {
      resetPrimary(now);
    }
  }
  for (int i = 1; i <= MAX_CHANNELS; ++i) {
    Channel& channel = channels_[i];
    if (!channel.active || channel.probing) continue;
    std::int64_t const last = channel.lastOutputSample >= 0
      ? channel.lastOutputSample : channel.probeStartSample;
    if (now - last > timeoutSamples) {
      retireChannel(channel);
    }
  }

  samplesProcessed_ = now;
}

void PskBrowser::appendHistory(int16_t const* samples, int count)
{
  history_.insert(history_.end(), samples, samples + count);
  std::size_t const maximum =
    static_cast<std::size_t>(std::lround(sampleRate_));
  if (history_.size() > maximum) {
    history_.erase(history_.begin(),
                   history_.begin() + (history_.size() - maximum));
  }
}

void PskBrowser::feedHistoryToProbes(Channel& channel)
{
  if (history_.empty()) return;
  for (auto& probe : channel.probes) {
    probe.modem->rxProcess(history_.data(), static_cast<int>(history_.size()));
    probe.peakMetric = std::max(probe.peakMetric, probe.modem->metric());
    if (probe.modem->hasOutput()) {
      probe.text += probe.modem->takeOutput();
    }
  }
}

void PskBrowser::resetBrowserChannel(int channelId)
{
  if (channelId <= PRIMARY_CHANNEL || channelId > MAX_CHANNELS) return;
  retireChannel(channels_[channelId]);
}

void PskBrowser::resetChannel(Channel& channel)
{
  channel.active = false;
  channel.probing = false;
  channel.idleResetDone = false;
  channel.frequency = 0.0;
  channel.candidateFrequency = 0.0;
  channel.peakMetric = 0.0;
  channel.probeStartSample = 0;
  channel.lastOutputSample = -1;
  channel.lastDetectSample = -1;
  channel.acquireFrequency = 0.0;
  channel.lastAcquireSample = -1;
  channel.narrowDetections = 0;
  channel.modem.reset();
  channel.probes.clear();
}

void PskBrowser::resetPrimary(std::int64_t now)
{
  Channel& primary = channels_[PRIMARY_CHANNEL];
  if (!primary.modem) primary.modem = makeModem(config_.centerFrequency);
  else {
    primary.modem->setFrequency(config_.centerFrequency);
    primary.modem->rxInit();
  }
  primary.frequency = config_.centerFrequency;
  primary.peakMetric = 0.0;
  primary.lastOutputSample = now;
  primary.idleResetDone = true;
}

void PskBrowser::retireChannel(Channel& channel)
{
  channel.active = false;
  channel.probing = false;
  channel.modem.reset();
  channel.probes.clear();
  channel.lastOutputSample = -1;
  channel.lastDetectSample = -1;
  channel.peakMetric = 0.0;
}

void PskBrowser::retireBrowserChannels()
{
  for (int i = 1; i <= MAX_CHANNELS; ++i) {
    retireChannel(channels_[i]);
  }
}

void PskBrowser::initModem(PskModem& modem, double frequency) const
{
  modem.setBaud(config_.baud);
  modem.setQpsk(config_.qpsk);
  modem.setFrequency(frequency);
  modem.setReverse(config_.reverse);
  modem.setSquelch(config_.squelch);
  modem.setAfc(true);
  modem.rxInit();
}

std::unique_ptr<PskModem> PskBrowser::makeModem(double frequency) const
{
  std::unique_ptr<PskModem> modem(new PskModem(sampleRate_, PskModem::SAMPLE_RATE_TX));
  initModem(*modem, frequency);
  return modem;
}

void PskBrowser::startProbes(Channel& channel, double frequency)
{
  channel.active = true;
  channel.probing = true;
  channel.frequency = frequency;
  channel.candidateFrequency = frequency;
  channel.peakMetric = 0.0;
  channel.probeStartSample = samplesProcessed_ -
    static_cast<std::int64_t>(history_.size());
  channel.lastOutputSample = -1;
  channel.probes.clear();

  for (double offset : probeOffsets (config_.baud, config_.qpsk)) {
    double const probeFrequency = frequency + offset;
    if (probeFrequency < 20.0 ||
        probeFrequency > sampleRate_ / 2.0 - 20.0) {
      continue;
    }
    Probe probe;
    probe.frequency = probeFrequency;
    probe.modem = makeModem(probeFrequency);
    channel.probes.push_back(std::move(probe));
  }

  if (channel.probes.empty()) {
    Probe probe;
    probe.frequency = frequency;
    probe.modem = makeModem(frequency);
    channel.probes.push_back(std::move(probe));
  }

  feedHistoryToProbes(channel);
}

void PskBrowser::startCarrier(Channel& channel, double frequency)
{
  retireChannel(channel);
  startProbes(channel, frequency);
}

void PskBrowser::feedChannel(Channel& channel, int16_t const* samples, int count,
                             std::int64_t now)
{
  if (!channel.active) return;

  if (channel.probing) {
    for (auto& probe : channel.probes) {
      probe.modem->rxProcess(samples, count);
      probe.peakMetric = std::max(probe.peakMetric, probe.modem->metric());
      if (probe.modem->hasOutput()) {
        probe.text += probe.modem->takeOutput();
      }
    }

    std::int64_t const probeSamples = static_cast<std::int64_t>(
      std::lround(config_.probeSeconds * sampleRate_));
    if (now - channel.probeStartSample >= probeSamples) {
      selectProbe(channel, now);
    }
    return;
  }

  if (!channel.modem) return;
  channel.modem->rxProcess(samples, count);
  channel.peakMetric = std::max(channel.peakMetric, channel.modem->metric());
  emitOutput(channel, now);
}

void PskBrowser::selectProbe(Channel& channel, std::int64_t now)
{
  if (channel.probes.empty()) {
    retireChannel(channel);
    return;
  }

  std::size_t best = 0;
  int bestQuality = -1;
  for (std::size_t i = 0; i < channel.probes.size(); ++i) {
    Probe const& probe = channel.probes[i];
    int const quality = textQuality(probe.text);
    double const bestDistance =
      std::abs(channel.probes[best].frequency - channel.candidateFrequency);
    double const distance =
      std::abs(probe.frequency - channel.candidateFrequency);
    if (quality > bestQuality ||
        (quality == bestQuality &&
         (probe.peakMetric > channel.probes[best].peakMetric ||
          (probe.peakMetric == channel.probes[best].peakMetric &&
           distance < bestDistance)))) {
      best = i;
      bestQuality = quality;
    }
  }

  Probe& selected = channel.probes[best];
  std::string text = std::move(selected.text);
  channel.modem = std::move(selected.modem);
  channel.frequency = selected.frequency;
  channel.peakMetric = selected.peakMetric;
  channel.probing = false;
  channel.probes.clear();
  channel.lastOutputSample = now;

  if (!text.empty()) {
    addResult(channel, std::move(text), now);
  }
}

void PskBrowser::emitOutput(Channel& channel, std::int64_t now)
{
  if (!channel.modem || !channel.modem->hasOutput()) return;
  std::string text = channel.modem->takeOutput();
  if (text.empty()) return;
  channel.lastOutputSample = now;
  channel.idleResetDone = false;
  addResult(channel, std::move(text), now);
}

void PskBrowser::discoverCarriers(std::int64_t now)
{
  // A PSK signal is about one baud wide on each side of its centre: at
  // PSK125/250 two candidates 25 Hz apart are one signal (its keying
  // sidebands), not two stations.
  double const separation = std::max(config_.minSeparationHz, config_.bandwidthHz);
  auto candidates = detector_.detectAll(separation);
  std::sort(candidates.begin(), candidates.end(),
            [] (CarrierCandidate const& lhs, CarrierCandidate const& rhs) {
              return lhs.frequency < rhs.frequency;
            });
  double const matchTolerance =
    std::max(8.0, separation * 0.7);

  for (auto const& candidate : candidates) {
    if (isNearPrimary(candidate)) {
      acquirePrimary(candidate, now);
      continue;
    }

    Channel* match = nullptr;
    for (int i = 1; i <= config_.maxCarriers; ++i) {
      Channel& channel = channels_[i];
      if (!channel.active) continue;
      if (std::abs(channel.candidateFrequency - candidate.frequency) <=
          matchTolerance
          || std::abs(channel.frequency - candidate.frequency) <= matchTolerance) {
        match = &channel;
        break;
      }
    }

    if (match) {
      match->lastDetectSample = now;
      // Still as wide as PSK? (See below; the attack of a tone is a click
      // that looks wide for one analysis and opens a channel on it.)
      if (candidate.spread < config_.bandwidthHz / 5.0) {
        ++match->narrowDetections;
      } else {
        match->narrowDetections = 0;
      }
      continue;
    }

    // A new station must fit into the passband: its centre at least one
    // baud from either edge. A channel at the low edge (Wide Graph start
    // 100 Hz: PSK125 at 100 Hz reaches from -25 to 225 Hz) takes in mains
    // hum, DC and their mirror images below 0 Hz; a line and its image are
    // a carrier that reverses its phase 100 times a second, to the modem
    // BPSK: Uwe's garbage at "26-67 Hz" in PSK125 at any squelch.
    if (candidate.frequency < config_.lowFrequency + config_.bandwidthHz
        || candidate.frequency > config_.highFrequency - config_.bandwidthHz) {
      continue;
    }

    // And it must be as wide as PSK: a carrier, a CW or RTTY signal, a hum
    // line or the tones of a gong are much narrower than a fifth of the
    // baud rate, are coherent enough to pass the squelch and print garbage
    // for as long as they last (Uwe on 20 m: 30 s of "3eteIa" from an 8 Hz
    // wide signal in PSK31). Checked again when they have changed.
    if (candidate.spread < config_.bandwidthHz / 5.0) {
      continue;
    }

    for (int i = 1; i <= config_.maxCarriers; ++i) {
      Channel& channel = channels_[i];
      if (channel.active) continue;
      startCarrier(channel, candidate.frequency);
      channel.lastDetectSample = now;
      break;
    }
  }
}

bool PskBrowser::isNearPrimary(CarrierCandidate const& candidate) const
{
  // Within one PSK bandwidth (or F Tol) of the Rx tone, or of the frequency
  // the Rx modem was retuned to, a candidate is the selected signal itself (a
  // keying sideband or a rough centre estimate), not another station. A
  // channel there only printed that signal again, mistuned: garbage.
  Channel const& primary = channels_[PRIMARY_CHANNEL];
  double const zone = std::max(8.0, config_.bandwidthHz);
  double const fromRx = std::abs(candidate.frequency - config_.centerFrequency);
  double const fromPrimary = std::abs(candidate.frequency - primary.frequency);
  return fromRx < std::max(zone, config_.searchRangeHz) || fromPrimary < zone;
}

void PskBrowser::acquirePrimary(CarrierCandidate const& candidate, std::int64_t now)
{
  // As fldigi's search range: the Rx modem has no lock, and the selected
  // signal lies beyond the AFC's pull-in range (+/- baud/4 BPSK, baud/8
  // QPSK; 7.8 Hz at PSK31), e.g. clicked 10 Hz off. Retune to it and replay
  // the last second, so its preamble and first characters are not lost.
  Channel& primary = channels_[PRIMARY_CHANNEL];
  if (!primary.modem || primary.modem->isLocked()) return;
  double const zone = std::max(8.0, config_.bandwidthHz);
  if (std::abs(candidate.frequency - config_.centerFrequency)
      >= std::max(zone, config_.searchRangeHz)) return;
  double const pullIn = config_.qpsk ? config_.baud / 8.0 : config_.baud / 4.0;
  if (std::abs(candidate.frequency - primary.frequency) <= pullIn) return;
  // A weak signal's estimate scatters: retune only on the same estimate in
  // two detector frames, and at most every 2 s, or the modem kept starting
  // over (QPSK31 at -9 dB).
  if (primary.lastAcquireSample >= 0
      && now - primary.lastAcquireSample < static_cast<std::int64_t>(2.0 * sampleRate_)) return;
  if (std::abs(primary.acquireFrequency - candidate.frequency) > pullIn / 2.0) {
    primary.acquireFrequency = candidate.frequency;
    return;
  }
  double const frequency = 0.5 * (primary.acquireFrequency + candidate.frequency);
  primary.acquireFrequency = 0.0;
  primary.lastAcquireSample = now;
  primary.frequency = frequency;
  primary.modem->setFrequency(frequency);
  primary.modem->rxInit();
  primary.peakMetric = 0.0;
  if (!history_.empty()) {
    primary.modem->rxProcess(history_.data(), static_cast<int>(history_.size()));
    primary.peakMetric = primary.modem->metric();
  }
}

void PskBrowser::addResult(Channel const& channel, std::string text,
                           std::int64_t now)
{
  (void) now;
  // Three analyses in a row (half a second) of a signal too narrow for PSK:
  // a tone, not a station. Nothing is printed until it is wide again.
  if (channel.id != PRIMARY_CHANNEL && channel.narrowDetections >= 3) return;
  Result result;
  result.channelId = channel.id;
  result.frequency = channel.frequency;
  result.text = std::move(text);
  result.snr = channel.modem ? channel.modem->getSNR() : 0.0;   // dB in 2500 Hz
  pendingResults_.push_back(std::move(result));
}

} // namespace Psk
