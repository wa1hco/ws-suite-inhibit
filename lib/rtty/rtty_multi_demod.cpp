// RTTY receive decoder, 45.45 Bd / 170 Hz, all signals in the passband.
//
// Decoder core from https://github.com/chrbayer84/ws (Christian Bayer WA4YA/DL4YA),
// commit 5cf5e3e (2026-11-15), lib/rtty/rtty_multi_demod.cpp: a search for
// mark/space tone pairs over a local noise floor, one demodulator per pair (both
// polarities framed at once, characters held 0.4 s so the junk of a fading signal
// is dropped), frequency tracking, and an RSID detector. It replaces the earlier
// vendored code (WA4YA 5c9704e, RTTY DSP adapted from fldigi, Copyright (C) Dave
// Freese W1HKJ and the fldigi contributors, GPLv3 or later) and N6NU's signal
// search of 2026-10-22, which it was built on.
//
// N6NU 2026-11-17, kept from our version: the class and interface (RttyMultiDemod,
// rxProcess, reset), 64 channels, the passband meaning (both tones inside
// lowFreq..highFreq) and the squelch (0 = off = minThresholdDb). Changed: SNR in
// 2500 Hz as in all WSJT modes (his was in the baud bandwidth, ~17 dB higher), a
// running channel silent longest may be reused when all are busy, and the
// per-channel demodulator is called MultiDemodChannel (Rtty::Decoder is WS's).
// Added: a one-tone gate - a channel opens only while mostly exactly one of its
// tones is on, as in RTTY; two keyed CW carriers one shift apart (contest bands)
// gave letter soup.
#include "rtty_multi_demod.hpp"
#include "rtty_baudot.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <complex>
#include <cstring>
#include <deque>
#include <limits>
#include <utility>

namespace Rtty
{
  namespace
  {
    using cmplx = std::complex<double>;
    constexpr double twoPi = 2.0 * M_PI;

    struct Band
    {
      double signal {0.0};
      double noise {0.0};
    };

    bool knownRttWord(std::string const& token)
    {
      static char const* const words[] = {
        "CQ", "CQDX", "DE", "TU", "QRZ", "AGN", "PSE", "QSL", "TNX", "TKS",
        "NR", "BK", "KN", "SK", "73", "88", "5NN", "599", "R", "K", "RR",
        "RRR", "QRL", "UR", "RST", "NAME", "QTH", "CFM", "TEST", "DX", "QSY",
        "NIL", "OK", "HW", "CPY", "FB", "GL", "GM", "GA", "GE", "GN", "WX",
        "PWR", "ANT", "RIG", "QRV", "QRT", "RPRT"};
      for (char const* w : words) if (token == w) return true;
      return false;
    }

    // Drop the short, wordless token noise often decoded before the squelch
    // opens. Callsigns and third-party traffic carry digits and are kept.
    std::string trimPendingNoise(std::string const& pending)
    {
      std::size_t pos = 0;
      while (pos < pending.size()) {
        while (pos < pending.size() && std::isspace(static_cast<unsigned char>(pending[pos]))) ++pos;
        if (pos >= pending.size()) return {};
        std::size_t end = pos;
        while (end < pending.size() && !std::isspace(static_cast<unsigned char>(pending[end]))) ++end;
        std::string token = pending.substr(pos, end - pos);
        bool lettersOnly = !token.empty();
        for (char c : token) if (!std::isalpha(static_cast<unsigned char>(c))) { lettersOnly = false; break; }
        std::size_t next = end;
        while (next < pending.size() && std::isspace(static_cast<unsigned char>(pending[next]))) ++next;
        std::size_t nextEnd = next;
        int nextLetters = 0;
        while (nextEnd < pending.size() && !std::isspace(static_cast<unsigned char>(pending[nextEnd]))) {
          if (std::isalpha(static_cast<unsigned char>(pending[nextEnd]))) ++nextLetters;
          ++nextEnd;
        }
        if (token.size() == 3 && lettersOnly && nextLetters >= 4 && !knownRttWord(token)) {
          pos = end;
          continue;
        }
        return pending.substr(pos);
      }
      return {};
    }
  }

  // Minimal RSID detector for the RTTY identifiers (codes 39, 40, 41).
  // RSID is 15 FSK tones, 1024 samples each at 11025 Hz, 16 tones spaced
  // 10.77 Hz apart; tone 7 is the mode's centre. The input is interpolated to
  // 11025 Hz, a 2048-point spectrum is taken every half tone, and the last
  // 29 spectra are checked against the RTTY code words.
  struct RttyRsidDetector
  {
    static constexpr int baseRate = 11025;
    static constexpr int symLen = 1024;
    static constexpr int fftSize = 2048;
    static constexpr int symbols = 15;
    static constexpr int tones = 16;
    static constexpr int rows = 2 * symbols - 1;

    struct Code
    {
      int number {0};
      std::array<int, symbols> tone {};
    };

    explicit RttyRsidDetector(double inputRate)
      : inputRate_ {inputRate > 0.0 ? inputRate : 12000.0}
      , step_ {inputRate_ / baseRate}
      , binHz_ {double(baseRate) / fftSize}
      , buf_(symLen, 0.0)
      , window_(symLen)
      , fftIn_(static_cast<float *>(fftwf_malloc(sizeof(float) * fftSize)))
      , fftOut_(static_cast<fftwf_complex *>(fftwf_malloc(sizeof(fftwf_complex) * (fftSize / 2 + 1))))
      , power_(fftSize / 2 + 1, 0.0)
    {
      for (int i = 0; i < symLen; ++i)
        window_[i] = 0.5 - 0.5 * std::cos(2.0 * M_PI * (i + 0.5) / symLen);
      plan_ = fftwf_plan_dft_r2c_1d(fftSize, fftIn_, fftOut_, FFTW_ESTIMATE);
      int const top = fftSize / 2 - 1;
      lowBin_ = std::max(1, int(std::floor(100.0 / binHz_)) - 14);
      highBin_ = std::min(top - 2 * (tones - 1), int(std::ceil(3100.0 / binHz_)) - 14);
      for (int code : {39, 40, 41}) {
        Code c;
        c.number = code;
        encode(code, c.tone);
        codes_.push_back(c);
      }
      reset();
    }

    ~RttyRsidDetector()
    {
      if (plan_) fftwf_destroy_plan(plan_);
      fftwf_free(fftIn_);
      fftwf_free(fftOut_);
    }

    void reset()
    {
      std::fill(buf_.begin(), buf_.end(), 0.0);
      bufPos_ = 0;
      sinceFrame_ = 0;
      havePrev_ = false;
      prev_ = 0.0;
      next_ = 0.0;
      inputIndex_ = 0;
      frame_ = 0;
      ring_.clear();
      quiet_.clear();
      found_.clear();
    }

    void rxProcess(double const * samples, int count)
    {
      for (int i = 0; i < count; ++i) {
        double const x = samples[i];
        double const t = double(inputIndex_);
        if (!havePrev_) {
          prev_ = x;
          havePrev_ = true;
          next_ = 0.0;
        }
        while (next_ <= t) {
          double const frac = next_ - (t - 1.0);
          feed(prev_ + (x - prev_) * frac);
          next_ += step_;
        }
        prev_ = x;
        ++inputIndex_;
      }
    }

    std::vector<double> take()
    {
      std::vector<double> out;
      out.swap(found_);
      return out;
    }

  private:
    static int gfMul(int a, int b)
    {
      int p = 0;
      for (int i = 0; i < 4; ++i) {
        if (b & (1 << i)) p ^= a;
        a <<= 1;
        if (a & 0x10) a ^= 0x19;
      }
      return p;
    }

    static void encode(int code, std::array<int, symbols>& c)
    {
      static int const roots[] = {2, 4, 8, 9, 11, 15, 7, 14, 5, 10, 13, 3};
      c.fill(0);
      c[0] = (code >> 8) & 15;
      c[1] = (code >> 4) & 15;
      c[2] = code & 15;
      for (int root : roots) {
        for (int j = symbols - 1; j > 0; --j) c[j] = c[j - 1] ^ gfMul(c[j], root);
        c[0] = gfMul(c[0], root);
      }
    }

    void feed(double sample)
    {
      buf_[bufPos_] = sample;
      bufPos_ = (bufPos_ + 1) % symLen;
      if (++sinceFrame_ < symLen / 2) return;
      sinceFrame_ = 0;
      spectrum();
      search();
    }

    void spectrum()
    {
      for (int i = 0; i < symLen; ++i)
        fftIn_[i] = float(buf_[(bufPos_ + i) % symLen] * window_[i]);
      for (int i = symLen; i < fftSize; ++i) fftIn_[i] = 0.0f;
      fftwf_execute(plan_);
      for (int i = 0; i <= fftSize / 2; ++i)
        power_[i] = double(fftOut_[i][0]) * fftOut_[i][0] + double(fftOut_[i][1]) * fftOut_[i][1];
    }

    void search()
    {
      std::vector<uint8_t> row(size_t(fftSize / 2 + 1), 0);
      for (int b = lowBin_; b <= highBin_; ++b) {
        int best = 0;
        double max = power_[b];
        for (int k = 1; k < tones; ++k) {
          double const p = power_[b + 2 * k];
          if (p > max) { max = p; best = k; }
        }
        row[size_t(b)] = uint8_t(best);
      }
      ring_.push_back(std::move(row));
      if (int(ring_.size()) > rows) ring_.pop_front();
      ++frame_;
      if (int(ring_.size()) < rows) return;

      quiet_.erase(std::remove_if(quiet_.begin(), quiet_.end(),
                                  [this] (Quiet const& q) { return q.until <= frame_; }),
                   quiet_.end());
      for (int b = lowBin_; b <= highBin_; ++b) {
        for (Code const& code : codes_) {
          int errors = 0;
          for (int i = 0; i < symbols && errors <= 2; ++i)
            if (ring_[size_t(2 * i)][size_t(b)] != code.tone[size_t(i)]) ++errors;
          if (errors > 2) continue;
          bool quiet = false;
          for (auto const& q : quiet_)
            if (q.code == code.number && std::abs(q.bin - b) <= 8) { quiet = true; break; }
          if (quiet) continue;
          found_.push_back((b + 14) * binHz_);
          quiet_.push_back({code.number, b, frame_ + 40});
          break;
        }
      }
    }

    struct Quiet
    {
      int code {0};
      int bin {0};
      int until {0};
    };

    double inputRate_;
    double step_;
    double binHz_;
    std::vector<double> buf_;
    std::vector<double> window_;
    float * fftIn_ {nullptr};
    fftwf_complex * fftOut_ {nullptr};
    fftwf_plan plan_ {nullptr};
    std::vector<double> power_;
    int bufPos_ {0};
    int sinceFrame_ {0};
    bool havePrev_ {false};
    double prev_ {0.0};
    double next_ {0.0};
    long long inputIndex_ {0};
    int frame_ {0};
    int lowBin_ {1};
    int highBin_ {1};
    std::deque<std::vector<uint8_t>> ring_;
    std::vector<Quiet> quiet_;
    std::vector<Code> codes_;
    std::vector<double> found_;
  };

  struct MultiDemodChannel
  {
    struct Framer
    {
      explicit Framer(int s = 1) : sign {s} {}

      int sign {1};
      long long scan {1};
      double t0 {-1.0};
      ShiftState shiftState {ShiftState::Letters};
      double q {0.3};
      int fails {0};
      std::string pending;

      void sample(MultiDemodChannel& ch);
      double bitLevel(MultiDemodChannel const& ch, int b) const;
      void readFrame(MultiDemodChannel& ch);
      void decodeCharacter(MultiDemodChannel& ch, int code);
    };

    MultiDemodChannel(int id, int generation, double frequency, double baud,
            double shift, double rate, bool uos)
      : id {id}
      , generation {generation}
      , frequency {frequency}
      , baud {baud}
      , shift {shift}
      , rate {rate}
      , spb {rate / baud}
      , uos {uos}
    {
      int const len = std::max(8, int(std::lround(1.25 * spb)));
      hann.resize(len);
      double sum = 0.0;
      for (int i = 0; i < len; ++i) {
        hann[i] = std::pow(std::sin(M_PI * (i + 0.5) / len), 2.0);
        sum += hann[i];
      }
      if (sum > 0.0) for (double& v : hann) v /= sum;
      markRing.assign(len, cmplx {});
      spaceRing.assign(len, cmplx {});
      v.assign(vSize, 0.0);
      holdSamples = std::llround(0.4 * rate);
      dropKeepSamples = std::llround(0.15 * rate);
      updateSteps();
    }

    void updateSteps()
    {
      markRot = std::polar(1.0, -twoPi * (frequency + shift / 2.0) / rate);
      spaceRot = std::polar(1.0, -twoPi * (frequency - shift / 2.0) / rate);
    }

    void setFrequency(double f)
    {
      frequency = f;
      updateSteps();
    }

    void process(double sample)
    {
      cmplx const mark = markOsc * sample;
      cmplx const space = spaceOsc * sample;
      markOsc *= markRot;
      spaceOsc *= spaceRot;
      if ((++oscCount & 1023) == 0) {
        markOsc /= std::sqrt(std::norm(markOsc));
        spaceOsc /= std::sqrt(std::norm(spaceOsc));
      }

      int const len = int(hann.size());
      markRing[ringPos] = mark;
      spaceRing[ringPos] = space;
      int const start = (ringPos + 1) % len;
      int j0 = start;
      int j1 = (start + len - 1) % len;
      cmplx markSum {};
      cmplx spaceSum {};
      for (int k = 0; k < len / 2; ++k) {
        double const h = hann[k];
        markSum += h * (markRing[j0] + markRing[j1]);
        spaceSum += h * (spaceRing[j0] + spaceRing[j1]);
        if (++j0 == len) j0 = 0;
        if (j1 == 0) j1 = len - 1; else --j1;
      }
      if (len & 1) {
        double const h = hann[len / 2];
        markSum += h * markRing[j0];
        spaceSum += h * spaceRing[j0];
      }
      ringPos = (ringPos + 1) % len;

      double const markMag = std::sqrt(std::norm(markSum));
      double const spaceMag = std::sqrt(std::norm(spaceSum));

      markPeak += (markMag - markPeak) / (markMag > markPeak ? spb / 4.0 : spb * 16.0);
      spacePeak += (spaceMag - spacePeak) / (spaceMag > spacePeak ? spb / 4.0 : spb * 16.0);
      markFloor += (markMag - markFloor) / (markMag < markFloor ? spb / 4.0 : spb * 48.0);
      spaceFloor += (spaceMag - spaceFloor) / (spaceMag < spaceFloor ? spb / 4.0 : spb * 48.0);

      double const a = std::max(0.0, markPeak - markFloor);
      double const b = std::max(0.0, spacePeak - spaceFloor);
      double const level = (markMag - spaceMag - 0.5 * (markPeak - spacePeak)) * (a + b) * 0.5;
      scale = std::max(1e-30, 0.5 * (a * a + b * b));

      if (afc_ && markMag > 2.0 * spaceMag && markMag > 3.0 * markFloor) {
        double const w = markMag * markMag;
        afcSum += std::arg(std::conj(lastMark) * mark) * w;
        afcWeight += w;
      } else if (afc_ && spaceMag > 2.0 * markMag && spaceMag > 3.0 * spaceFloor) {
        double const w = spaceMag * spaceMag;
        afcSum += std::arg(std::conj(lastSpace) * space) * w;
        afcWeight += w;
      }
      lastMark = mark;
      lastSpace = space;
      if (afc_ && ++afcCount >= int(spb)) {
        afcCount = 0;
        if (afcWeight > 0.0 && framers[chosen].q > 0.65) {
          double const hz = afcSum / afcWeight * rate / twoPi;
          if (std::abs(hz) < 5.0) setFrequency(frequency + 0.02 * hz);
        }
        afcSum = 0.0;
        afcWeight = 0.0;
      }

      // N6NU: the share of time not exactly one tone is on (both or neither), over
      // about 2 s. RTTY keeps it low; a pair of keyed CW carriers does not.
      bool const markOn = markMag > 0.5 * markPeak;
      bool const spaceOn = spaceMag > 0.5 * spacePeak;
      twoToneShare += ((markOn == spaceOn ? 1.0 : 0.0) - twoToneShare) / (spb * 90.0);

      double const mag = std::max(markMag, spaceMag);
      quick += (mag - quick) / spb;
      slow += (mag - slow) / (spb * 30.0);
      if (active && quick < 0.25 * slow) {
        active = false;
        wasActive = true;
        for (auto& f : framers) f.q = std::min(f.q, 0.3);
        for (auto const& h : held) if (n - h.second > dropKeepSamples) text += h.first;
        held.clear();
      }

      v[n & (vSize - 1)] = level;
      for (auto& f : framers) f.sample(*this);
      if (!held.empty()) releaseCharacters();
      if (active) wasActive = true;
      ++n;
    }

    void releaseCharacters()
    {
      while (!held.empty() && n - held.front().second > holdSamples) {
        text += held.front().first;
        held.pop_front();
      }
    }

    void holdCharacter(Framer& f, char c)
    {
      if (active && &f == &framers[chosen]) {
        held.emplace_back(c, n);
      } else {
        f.pending += c;
        if (f.pending.size() > 40) f.pending.erase(0, f.pending.size() - 40);
      }
    }

    void updateState()
    {
      Framer* best = nullptr;
      for (int i = 0; i < 2; ++i) {
        if (i == chosen) continue;
        if (!best || framers[i].q > best->q) best = &framers[i];
      }
      if (best && best->q > framers[chosen].q + 0.25) {
        chosen = 1 - chosen;
        active = false;
      }
      Framer& f = framers[chosen];
      if (!active && f.q > 0.5 && f.fails == 0 && twoToneShare < twoToneGate) {
        active = true;
        everActive = true;
        trimNextText = true;
        std::string const clean = trimPendingNoise(f.pending);
        for (char c : clean) held.emplace_back(c, n);
        f.pending.clear();
      } else if (active && (f.q < 0.3 || f.fails >= 3)) {
        active = false;
        wasActive = true;
        held.clear();
        for (auto& g : framers) g.q = std::min(g.q, 0.3);
      }
      if (active) wasActive = true;
      for (auto& g : framers) if (g.q < 0.3) g.pending.clear();
    }

    double result() const { return framers[chosen].q; }

    int id {0};
    int generation {0};
    double frequency {1500.0};
    double baud {45.4545};
    double shift {170.0};
    double rate {12000.0};
    double spb {264.0};
    bool uos {true};
    bool afc_ {true};

    std::vector<double> hann;
    std::vector<cmplx> markRing;
    std::vector<cmplx> spaceRing;
    int ringPos {0};
    cmplx markOsc {1.0, 0.0};
    cmplx spaceOsc {1.0, 0.0};
    cmplx markRot {1.0, 0.0};
    cmplx spaceRot {1.0, 0.0};
    int oscCount {0};
    long long holdSamples {4800};
    long long dropKeepSamples {1800};
    double markPeak {0.0};
    double spacePeak {0.0};
    double markFloor {0.0};
    double spaceFloor {0.0};
    double scale {1e-30};
    double quick {0.0};
    double slow {0.0};
    double afcSum {0.0};
    double afcWeight {0.0};
    int afcCount {0};
    cmplx lastMark {};
    cmplx lastSpace {};

    static constexpr int vSize = 4096;
    std::vector<double> v;
    long long n {0};
    Framer framers[2] {Framer {1}, Framer {-1}};
    int chosen {0};
    bool active {false};
    bool everActive {false};
    bool wasActive {false};
    bool conflict {false};
    bool trimNextText {true};
    std::deque<std::pair<char, long long>> held;
    std::string text;
    long long born {0};
    long long lastGood {0};
    double snr {0.0};
    double balance {1.0};
    double twoToneShare {0.0};                 // N6NU, see process()
    static constexpr double twoToneGate = 0.4; // CW pair 122 -> 10 junk lines, RTTY recall unchanged
  };

  void MultiDemodChannel::Framer::sample(MultiDemodChannel& ch)
  {
    while (scan <= ch.n) {
      if (t0 < 0.0) {
        long long const i = scan++;
        double const a = sign * ch.v[(i - 1) & (MultiDemodChannel::vSize - 1)];
        double const b = sign * ch.v[i & (MultiDemodChannel::vSize - 1)];
        if (a > 0.0 && b <= 0.0) t0 = double(i - 1) + a / (a - b);
      } else {
        if (double(ch.n) < t0 + 6.8 * ch.spb + 1.0) break;
        readFrame(ch);
      }
    }
  }

  double MultiDemodChannel::Framer::bitLevel(MultiDemodChannel const& ch, int b) const
  {
    long long const from = std::llround(std::ceil(t0 + (b + 0.2) * ch.spb));
    long long const to = std::llround(std::floor(t0 + (b + 0.8) * ch.spb));
    double sum = 0.0;
    for (long long j = from; j <= to; ++j) sum += ch.v[j & (MultiDemodChannel::vSize - 1)];
    return sign * sum / std::max<long long>(1, to - from + 1);
  }

  void MultiDemodChannel::Framer::readFrame(MultiDemodChannel& ch)
  {
    double const start = bitLevel(ch, 0);
    double const stop = bitLevel(ch, 6);
    bool const ok = start < 0.0 && stop > 0.0;
    int code = 0;
    double margin = std::min(-start, stop);
    if (ok) {
      for (int k = 0; k < 5; ++k) {
        double const level = bitLevel(ch, 1 + k);
        if (level > 0.0) code |= 1 << k;
        margin = std::min(margin, std::abs(level));
      }
    }
    bool const clean = ok && margin > 0.1 * ch.scale;
    q += ((clean ? 1.0 : 0.0) - q) * 0.12;
    fails = ok ? 0 : fails + 1;
    scan = ok ? std::llround(std::floor(t0 + 6.5 * ch.spb))
              : std::llround(std::ceil(t0 + 0.5 * ch.spb));
    t0 = -1.0;
    ch.updateState();
    if (ok) decodeCharacter(ch, code);
  }

  void MultiDemodChannel::Framer::decodeCharacter(MultiDemodChannel& ch, int code)
  {
    char const c = Baudot::decode(uint8_t(code), shiftState, ch.uos);
    if (!ch.active && (c == '\r' || c == '\n')) {
      pending.clear();
      return;
    }
    if (c != '\0') ch.holdCharacter(*this, c);
  }

  RttyMultiDemod::RttyMultiDemod(double baud, double shift, double sampleRate)
    : baud_ {baud > 0.0 ? baud : 45.4545}
    , shift_ {shift > 0.0 ? shift : 170.0}
    , sampleRate_ {sampleRate > 0.0 ? sampleRate : 12000.0}
    , channels_(MAX_CHANNELS)
    , history_(historySamples, 0.0)
    , floor_(scanSize / 2 + 1, 0.0)
    , window_(scanSize)
    , spectrum_(scanSize / 2 + 1, 0.0)
  {
    for (int i = 0; i < scanSize; ++i)
      window_[i] = std::pow(std::sin(M_PI * (i + 0.5) / scanSize), 2.0);
    fftIn_ = static_cast<float *>(fftwf_malloc(sizeof(float) * scanSize));
    fftOut_ = static_cast<fftwf_complex *>(fftwf_malloc(sizeof(fftwf_complex) * (scanSize / 2 + 1)));
    plan_ = fftwf_plan_dft_r2c_1d(scanSize, fftIn_, fftOut_, FFTW_ESTIMATE);
    rsid_ = std::make_unique<RttyRsidDetector>(sampleRate_);
    reset();
  }

  RttyMultiDemod::~RttyMultiDemod()
  {
    if (plan_) fftwf_destroy_plan(plan_);
    fftwf_free(fftIn_);
    fftwf_free(fftOut_);
  }

  void RttyMultiDemod::setBandpass(double lowFreq, double highFreq)
  {
    // Both tones of a pair lie inside lowFreq..highFreq (WS-MAP's slices rely on it).
    lowFreq_ = std::clamp(lowFreq, 100.0, 4000.0);
    highFreq_ = std::clamp(highFreq, lowFreq_ + 200.0, 5000.0);
  }

  void RttyMultiDemod::setBaud(double baud)
  {
    if (baud > 0.0) baud_ = baud;
  }

  void RttyMultiDemod::setShift(double shift)
  {
    if (shift > 0.0) shift_ = shift;
  }

  void RttyMultiDemod::setReverse(bool reverse) { reverse_ = reverse; }
  void RttyMultiDemod::setUos(bool uos) { uos_ = uos; }
  void RttyMultiDemod::setSquelch(double squelch) { thresholdDb_ = std::max(minThresholdDb, squelch); }

  void RttyMultiDemod::reset()
  {
    for (auto& c : channels_) c.reset();
    std::fill(history_.begin(), history_.end(), 0.0);
    std::fill(spectrum_.begin(), spectrum_.end(), 0.0);
    std::fill(floor_.begin(), floor_.end(), 0.0);
    historyPos_ = 0;
    historyFill_ = 0;
    now_ = 0;
    sinceHop_ = 0;
    lastFlush_ = 0;
    frames_ = 0;
    nextGeneration_ = 0;
    candidates_.clear();
    blocked_.clear();
    rsidHolds_.clear();
    pending_.clear();
    if (rsid_) rsid_->reset();
  }

  void RttyMultiDemod::rxProcess(int16_t const * samples, int count)
  {
    if (!samples || count <= 0) return;
    std::vector<double> dbl(count);
    for (int i = 0; i < count; ++i) dbl[i] = double(samples[i]) / 32768.0;
    rxProcess(dbl.data(), count);
  }

  void RttyMultiDemod::rxProcess(double const * samples, int count)
  {
    if (!samples || count <= 0) return;

    if (rsid_) {
      rsid_->rxProcess(samples, count);
      for (double f : rsid_->take()) applyRsid(f);
    }

    while (count > 0) {
      int const room = scanHop - int(sinceHop_);
      int const n = std::min(count, room);
      for (int i = 0; i < n; ++i) {
        double const x = samples[i];
        history_[historyPos_] = x;
        historyPos_ = (historyPos_ + 1) % historySamples;
        for (auto& c : channels_) if (c) c->process(x);
        ++now_;
      }
      historyFill_ = std::min<long long>(historySamples, historyFill_ + n);
      sinceHop_ += n;
      if (now_ - lastFlush_ >= flushInterval) {
        lastFlush_ = now_;
        updateStations();
      }
      if (sinceHop_ >= scanHop) {
        sinceHop_ = 0;
        if (historyFill_ >= scanSize) frame();
      }
      samples += n;
      count -= n;
    }
  }

  void RttyMultiDemod::updateStations()
  {
    for (int i = 0; i < MAX_CHANNELS; ++i) {
      auto& c = channels_[i];
      if (!c) continue;
      if (c->text.empty()) continue;
      if (!c->everActive || c->conflict || now_ - c->born < historySamples / 4) continue;
      if (c->trimNextText) {
        std::string const clean = trimPendingNoise(c->text);
        if (clean.empty()) continue;
        c->text = clean;
        c->trimNextText = false;
      }
      pending_.push_back({i, c->frequency, c->text, c->snr});
      c->text.clear();
    }
  }

  double RttyMultiDemod::toneRatio(int k) const
  {
    double const df = sampleRate_ / scanSize;
    int const w = std::max(2, int(std::lround(12.0 / df)));
    int const from = std::max(1, k - w);
    int const to = std::min(int(spectrum_.size()) - 1, k + w);
    double signal = 0.0;
    double noise = 0.0;
    for (int j = from; j <= to; ++j) {
      signal += spectrum_[j];
      noise += std::max(1e-20, floor_[j]);
    }
    return noise > 0.0 ? signal / noise : 0.0;
  }

  double RttyMultiDemod::centroid(int k, double halfWidthHz) const
  {
    double const df = sampleRate_ / scanSize;
    int const w = std::max(1, int(std::lround(halfWidthHz / df)));
    int const from = std::max(1, k - w);
    int const to = std::min(int(spectrum_.size()) - 1, k + w);
    double sum = 0.0;
    double weighted = 0.0;
    for (int j = from; j <= to; ++j) {
      double const p = std::max(0.0, spectrum_[j] - floor_[j]);
      sum += p;
      weighted += p * j;
    }
    return sum > 0.0 ? weighted / sum * df : k * df;
  }

  void RttyMultiDemod::computeFloor()
  {
    double const df = sampleRate_ / scanSize;
    int const nbins = int(spectrum_.size());
    int const kLo = std::max(2, int(lowFreq_ / df));
    int const kHi = std::min(nbins - 2, int(highFreq_ / df));
    int const reach = std::max(2, int(std::lround(225.0 / df)));
    int const block = 16;
    int const lo = std::max(1, kLo - reach);
    int const hi = std::min(nbins - 1, kHi + reach);
    std::vector<double> values;
    values.reserve(size_t(2 * reach + 1));
    for (int first = lo; first <= hi; first += block) {
      int const centre = std::min(hi, first + block / 2);
      int const from = std::max(lo, centre - reach);
      int const to = std::min(hi, centre + reach);
      values.clear();
      for (int j = from; j <= to; ++j) values.push_back(spectrum_[j]);
      size_t const q = values.size() / 4;
      std::nth_element(values.begin(), values.begin() + q, values.end());
      double const noise = std::max(1e-20, values[q] * 1.2);
      int const stop = std::min(hi + 1, first + block);
      for (int j = first; j < stop; ++j) floor_[j] = noise;
    }
    for (int j = 0; j < lo; ++j) floor_[j] = floor_[lo];
    for (int j = hi + 1; j < nbins; ++j) floor_[j] = floor_[hi];
  }

  void RttyMultiDemod::frame()
  {
    int const start = (historyPos_ - scanSize + historySamples) % historySamples;
    for (int i = 0; i < scanSize; ++i)
      fftIn_[i] = static_cast<float>(history_[(start + i) % historySamples] * window_[i]);
    fftwf_execute(plan_);

    int const nbins = int(spectrum_.size());
    for (int k = 0; k < nbins; ++k) {
      double const p = double(fftOut_[k][0]) * fftOut_[k][0] + double(fftOut_[k][1]) * fftOut_[k][1];
      if (frames_ == 0) spectrum_[k] = p;
      else spectrum_[k] += (p - spectrum_[k]) * spectrumShare;
    }
    ++frames_;

    computeFloor();

    double const df = sampleRate_ / scanSize;
    int const kLo = std::max(2, int(lowFreq_ / df));
    int const kHi = std::min(nbins - 2, int(highFreq_ / df));
    double const halfHz = shift_ / 2.0;

    auto band = [&] (double fromHz, double toHz) {
      int const lo = std::max(1, int(std::lround(fromHz / df)));
      int const hi = std::min(nbins - 1, int(std::lround(toHz / df)));
      double signal = 0.0;
      double noise = 0.0;
      for (int j = lo; j <= hi; ++j) {
        signal += std::max(0.0, spectrum_[j] - floor_[j]);
        noise += floor_[j];
      }
      return Band {signal, noise / std::max(1, hi - lo + 1)};
    };

    for (auto& c : channels_) {
      if (!c) continue;
      Band const a = band(c->frequency + halfHz - 25.0, c->frequency + halfHz + 25.0);
      Band const b = band(c->frequency - halfHz - 25.0, c->frequency - halfHz + 25.0);
      double const pa = std::max(0.0, a.signal);
      double const pb = std::max(0.0, b.signal);
      c->balance = std::max(pa, pb) > 0.0 ? std::min(pa, pb) / std::max(pa, pb) : 0.0;
      if (c->everActive) {
        double const up = centroid(int(std::lround((c->frequency + halfHz) / df)), 20.0);
        double const down = centroid(int(std::lround((c->frequency - halfHz) / df)), 20.0);
        if (up > 0.0 && down > 0.0) {
          double const refined = 0.5 * (up + down);
          if (std::abs(refined - c->frequency) < 30.0)
            c->setFrequency(c->frequency + 0.2 * (refined - c->frequency));
        }
      }
      double const s = a.signal + b.signal;
      double const noise = (a.noise + b.noise) / 2.0;
      c->snr = s > 0.0 && noise > 0.0     // in 2500 Hz, as in all WSJT modes
        ? std::max(-30.0, 10.0 * std::log10(s / (noise * (2500.0 / df))) + snrOffsetDb)
        : -30.0;
      if (c->active || c->wasActive) c->lastGood = now_;
      c->wasActive = false;
    }

    tidy();

    if (frames_ < spectrumFrames) return;

    int const half = int(std::lround(halfHz / df));
    int const near = std::max(1, int(std::lround(40.0 / df)));
    std::vector<double> tone(nbins, 1.0);
    for (int k = 1; k < nbins; ++k) tone[k] = toneRatio(k);

    std::vector<double> pairRatio(nbins, 0.0);
    for (int c = kLo + half; c <= kHi - half; ++c)
      pairRatio[c] = std::min(tone[c + half], tone[c - half]);

    struct Found { double frequency; double ratio; };
    std::vector<Found> found;
    for (int c = kLo + half; c <= kHi - half; ++c) {
      double const weak = pairRatio[c];
      if (weak < std::pow(10.0, thresholdDb_ / 10.0)) continue;
      bool isMax = true;
      for (int j = std::max(kLo, c - near); j <= std::min(kHi, c + near) && isMax; ++j)
        if (j != c && pairRatio[j] > weak) isMax = false;
      if (!isMax) continue;
      double const a = tone[c + half] - 1.0;
      double const b = tone[c - half] - 1.0;
      if (std::max(a, b) > 20.0 * std::max(1e-12, std::min(a, b))) continue;
      double const up = centroid(c + half, 20.0);
      double const down = centroid(c - half, 20.0);
      double const frequency = 0.5 * (up + down);
      if (frequency >= lowFreq_ && frequency <= highFreq_)
        found.push_back({frequency, weak});
    }

    std::sort(found.begin(), found.end(),
              [] (Found const& a, Found const& b) { return a.ratio > b.ratio; });

    for (Found const& f : found) {
      Candidate* cand = nullptr;
      for (auto& c : candidates_) if (std::abs(c.frequency - f.frequency) < 10.0) cand = &c;
      if (!cand) {
        candidates_.push_back({f.frequency, f.ratio, 0, frames_ - 1});
        cand = &candidates_.back();
      }
      cand->frames = cand->seen == frames_ - 1 ? cand->frames + 1 : 1;
      cand->seen = frames_;
      cand->frequency = f.frequency;
      cand->ratio = f.ratio;
    }
    candidates_.erase(std::remove_if(candidates_.begin(), candidates_.end(),
                                     [this] (Candidate const& c) { return c.seen != frames_; }),
                      candidates_.end());

    std::vector<Candidate> confirmed;
    for (auto const& c : candidates_) if (c.frames >= findFrames) confirmed.push_back(c);
    std::sort(confirmed.begin(), confirmed.end(),
              [] (Candidate const& a, Candidate const& b) { return a.ratio > b.ratio; });
    for (auto const& c : confirmed) discover(c.frequency, c.ratio);
  }

  bool RttyMultiDemod::excluded(double f) const
  {
    for (double x : excluded_) if (std::abs(x - f) < excludeHz) return true;
    return false;
  }

  bool RttyMultiDemod::blocked(double f) const
  {
    for (auto const& b : blocked_) if (std::abs(b.frequency - f) < 25.0) return true;
    return false;
  }

  void RttyMultiDemod::applyRsid(double frequency)
  {
    for (auto& c : channels_) {
      if (c && !c->everActive && std::abs(c->frequency - frequency) < 60.0) c.reset();
    }
    rsidHolds_.push_back({frequency, now_ + static_cast<long long>(1.0 * sampleRate_)});
  }

  void RttyMultiDemod::discover(double centerHz, double ratio)
  {
    if (excluded(centerHz) || blocked(centerHz)) return;
    for (auto const& h : rsidHolds_)
      if (h.until > now_ && std::abs(h.frequency - centerHz) < 60.0) return;
    for (auto const& c : channels_)
      if (c && std::abs(c->frequency - centerHz) < 80.0) return;

    int slot = -1;
    for (int i = 0; i < MAX_CHANNELS; ++i) if (!channels_[i]) { slot = i; break; }
    if (slot < 0) {
      long long oldest = std::numeric_limits<long long>::max();
      for (int i = 0; i < MAX_CHANNELS; ++i) {
        if (channels_[i] && !channels_[i]->everActive && channels_[i]->born < oldest) {
          oldest = channels_[i]->born;
          slot = i;
        }
      }
      if (slot < 0) {
        long long quietest = now_ - static_cast<long long>(reuseSeconds * sampleRate_);
        for (int i = 0; i < MAX_CHANNELS; ++i) {
          if (channels_[i] && channels_[i]->lastGood < quietest) {
            quietest = channels_[i]->lastGood;
            slot = i;
          }
        }
      }
      if (slot < 0) return;
      if (channels_[slot] && channels_[slot]->everActive && !channels_[slot]->text.empty())
        pending_.push_back({slot, channels_[slot]->frequency, channels_[slot]->text, channels_[slot]->snr});
    }

    auto ch = std::make_unique<MultiDemodChannel>(slot, ++nextGeneration_, centerHz,
                                            baud_, shift_, sampleRate_, uos_);
    ch->born = now_;
    ch->lastGood = now_;
    ch->snr = -30.0;   // set from the spectrum at the next frame, before any text
    (void)ratio;
    channels_[slot] = std::move(ch);

    long long const have = std::min<long long>(historyFill_, catchupSamples);
    int const start = (historyPos_ - have + historySamples) % historySamples;
    for (long long i = 0; i < have; ++i)
      channels_[slot]->process(history_[(start + i) % historySamples]);
  }

  void RttyMultiDemod::tidy()
  {
    blocked_.erase(std::remove_if(blocked_.begin(), blocked_.end(),
                                  [this] (Blocked const& b) { return b.until <= now_; }),
                   blocked_.end());
    rsidHolds_.erase(std::remove_if(rsidHolds_.begin(), rsidHolds_.end(),
                                    [this] (Blocked const& b) { return b.until <= now_; }),
                     rsidHolds_.end());

    std::vector<bool> drop(MAX_CHANNELS, false);
    std::vector<bool> lost(MAX_CHANNELS, false);
    for (int i = 0; i < MAX_CHANNELS; ++i) {
      auto& c = channels_[i];
      if (!c) continue;
      c->conflict = false;
      if (c->everActive && now_ - c->lastGood > dropSeconds * sampleRate_) {
        drop[i] = true;
      } else if (!c->everActive && now_ - c->born > trialSeconds * sampleRate_) {
        drop[i] = true;
        blocked_.push_back({c->frequency, now_ + static_cast<long long>(blockSeconds * sampleRate_)});
      } else if (c->frequency < lowFreq_ - 30.0 || c->frequency > highFreq_ + 30.0) {
        drop[i] = true;
      }
    }

    auto sharesTone = [this] (MultiDemodChannel const& a, MultiDemodChannel const& b) {
      double const h = shift_ / 2.0;
      for (double ta : {a.frequency - h, a.frequency + h})
        for (double tb : {b.frequency - h, b.frequency + h})
          if (std::abs(ta - tb) < 40.0) return true;
      return false;
    };

    for (int i = 0; i < MAX_CHANNELS; ++i) {
      if (!channels_[i] || drop[i]) continue;
      for (int j = i + 1; j < MAX_CHANNELS; ++j) {
        if (!channels_[j] || drop[j]) continue;
        auto& a = *channels_[i];
        auto& b = *channels_[j];
        double const apart = std::abs(a.frequency - b.frequency);
        if (apart >= 40.0 && sharesTone(a, b)) {
          if (now_ - std::max(a.born, b.born) < sampleRate_) {
            a.conflict = true;
            b.conflict = true;
            continue;
          }
          bool const fa = a.balance >= 0.25;
          bool const fb = b.balance >= 0.25;
          int loser = -1;
          if (fa != fb) loser = fa ? j : i;
          else if (std::abs(a.result() - b.result()) > 0.15) loser = a.result() < b.result() ? i : j;
          else loser = a.snr < b.snr ? i : j;
          drop[loser] = true;
          lost[loser] = true;
          blocked_.push_back({channels_[loser]->frequency, now_ + static_cast<long long>(blockSeconds * sampleRate_)});
          continue;
        }
        if (apart < 40.0) {
          int loser = -1;
          if (a.everActive != b.everActive) loser = a.everActive ? j : i;
          else loser = a.generation > b.generation ? i : j;
          drop[loser] = true;
          lost[loser] = true;
        }
      }
    }

    for (int i = 0; i < MAX_CHANNELS; ++i) {
      if (!drop[i] || !channels_[i]) continue;
      auto& c = channels_[i];
      if (!lost[i] && c->everActive && !c->text.empty()) {
        if (c->trimNextText) c->text = trimPendingNoise(c->text);
        if (!c->text.empty()) pending_.push_back({i, c->frequency, c->text, c->snr});
      }
      c.reset();
    }
  }

  std::vector<ChannelDecode> RttyMultiDemod::takeDecodes()
  {
    std::vector<ChannelDecode> out;
    out.swap(pending_);
    return out;
  }

  bool RttyMultiDemod::signalAt(double freqHz, double tolHz) const
  {
    for (auto const& c : channels_) {
      if (c && c->everActive && now_ - c->lastGood <= static_cast<long long>(dropSeconds * sampleRate_)
          && std::abs(c->frequency - freqHz) <= tolHz) return true;
    }
    return false;
  }

  int RttyMultiDemod::generation(int channel) const
  {
    if (channel < 0 || channel >= MAX_CHANNELS || !channels_[channel]) return 0;
    return channels_[channel]->generation;
  }
}
