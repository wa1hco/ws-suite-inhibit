// RTTY receive decoder, 45.45 Bd / 170 Hz, all signals in the passband.
//
// Decoder core from https://github.com/chrbayer84/ws (Christian Bayer WA4YA/DL4YA),
// commit 5cf5e3e (2026-11-15); see rtty_multi_demod.cpp for what N6NU kept and
// changed (2026-11-17). Earlier vendored code: WA4YA 5c9704e, RTTY DSP adapted from
// fldigi, Copyright (C) Dave Freese W1HKJ and the fldigi contributors, GPLv3 or later.
//==============================================================================

#ifndef RTTY_MULTI_DEMOD_HPP
#define RTTY_MULTI_DEMOD_HPP

#include <fftw3.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Rtty
{
  struct ChannelDecode
  {
    ChannelDecode(int id, double f, std::string t, double s) : channelId(id), frequency(f), text(std::move(t)), snr(s) {}
    ChannelDecode() = default;
    int channelId {0};
    double frequency {0.0};
    std::string text;
    double snr {0.0};
  };

  struct MultiDemodChannel;
  struct RttyRsidDetector;

  class RttyMultiDemod
  {
  public:
    static constexpr int MAX_CHANNELS = 64;

    explicit RttyMultiDemod(double baud = 45.4545, double shift = 170.0,
                            double sampleRate = 12000.0);
    ~RttyMultiDemod();

    RttyMultiDemod(RttyMultiDemod const&) = delete;
    RttyMultiDemod& operator=(RttyMultiDemod const&) = delete;

    void setBandpass(double lowFreq, double highFreq);   // both tones of a pair inside
    void setBaud(double baud);
    void setShift(double shift);
    void setReverse(bool reverse);     // both polarities are always decoded
    void setUos(bool uos);
    void setSquelch(double squelch);   // tone-pair threshold in dB over the local noise; 0 = off
    // Off is the lowest threshold: below 3 dB the search finds so many candidates
    // that it takes 2.5 to 6 times the CPU and decodes no more (N6NU 2026-11-17).
    static constexpr double minThresholdDb = 3.0;

    void reset();

    // Process 12 kHz input samples across the band
    void rxProcess(int16_t const * samples, int count);
    void rxProcess(double const * samples, int count);

    // Retrieve accumulated decodes from all channels
    std::vector<ChannelDecode> takeDecodes();

    // True if a decoding signal sits within tolHz of freqHz
    bool signalAt(double freqHz, double tolHz) const;

    // Changes whenever the channel is given to a newly found signal
    int generation(int channel) const;

    // Centre frequencies the search must leave alone (+-excludeHz): a steady
    // non-RTTY signal that only ever yields junk. A channel there is freed.
    void setExcluded(std::vector<double> const& centersHz) { excluded_ = centersHz; }
    static constexpr double excludeHz = 40.0;

  private:
    struct Candidate
    {
      double frequency {0.0};
      double ratio {0.0};
      int frames {0};
      int seen {0};
    };

    struct Blocked
    {
      double frequency {0.0};
      long long until {0};
    };

    void frame();
    void discover(double centerHz, double ratio);
    void tidy();
    void updateStations();
    void applyRsid(double frequency);
    void computeFloor();
    double toneRatio(int k) const;
    double centroid(int k, double halfWidthHz) const;
    bool excluded(double f) const;
    bool blocked(double f) const;

    static constexpr int scanSize = 4096;
    static constexpr int scanHop = 3000;         // 0.25 s at 12 kHz
    static constexpr int historySamples = 48000; // 4 s
    static constexpr int catchupSamples = 30000; // 2.5 s replayed into a new channel
    static constexpr int spectrumFrames = 6;     // let the average settle before searching
    static constexpr int findFrames = 3;         // a candidate seen in three frames running
    static constexpr int flushInterval = 1200;   // 0.1 s
    static constexpr double spectrumShare = 0.15;
    static constexpr double dropSeconds = 15.0;
    static constexpr double trialSeconds = 6.0;
    static constexpr double blockSeconds = 15.0;
    static constexpr double reuseSeconds = 3.0;  // N6NU: all busy, a channel this quiet may be reused
    static constexpr double snrOffsetDb = 2.0;   // N6NU: SNR calibration against rttysynth.py (0..-12 dB)

    double baud_ {45.4545};
    double shift_ {170.0};
    double sampleRate_ {12000.0};
    double lowFreq_ {200.0};
    double highFreq_ {3000.0};
    bool reverse_ {false};
    bool uos_ {true};
    double thresholdDb_ {3.0};

    std::vector<std::unique_ptr<MultiDemodChannel>> channels_;
    std::vector<double> history_;
    int historyPos_ {0};
    long long historyFill_ {0};
    long long now_ {0};
    long long sinceHop_ {0};
    long long lastFlush_ {0};
    int frames_ {0};
    int nextGeneration_ {0};

    std::vector<Candidate> candidates_;
    std::vector<Blocked> blocked_;
    std::vector<Blocked> rsidHolds_;
    std::unique_ptr<RttyRsidDetector> rsid_;
    std::vector<double> excluded_;
    std::vector<ChannelDecode> pending_;

    std::vector<double> floor_;
    std::vector<double> window_;
    std::vector<double> spectrum_;
    float * fftIn_ {nullptr};
    fftwf_complex * fftOut_ {nullptr};
    fftwf_plan plan_ {nullptr};
  };
}

#endif // RTTY_MULTI_DEMOD_HPP
