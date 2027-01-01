/* The algorithms, source code, look-and-feel of WSJT-X and related
 * programs, and protocol specifications for the modes FSK441, FT8, JT4,
 * JT6M, JT9, JT65, JTMS, QRA64, ISCAT, MSK144, are Copyright © 2001-2017
 * by one or more of the following authors: Joseph Taylor, K1JT; Bill
 * Somerville, G4WJS; Steven Franke, K9AN; Nico Palermo, IV3NWV; Greg Beam,
 * KI7MT; Michael Black, W9MDB; Edson Pereira, PY2SDR; Philip Karn, KA9Q;
 * and other members of the WSJT Development Group.
 *
 * MSHV FSK Decoder
 * Rewritten into C++ and modified by Hrisimir Hristov, LZ2HV 2015-2017
 * May be used under the terms of the GNU General Public License (GPL)
 *
 * Portions derived from MSHV, Copyright © 2015-2025 Hrisimir Hristov,
 * LZ2HV, https://github.com/LZ2HV/MSHV, GPL-3.0.
 * Adapted for WS by the WS team 2026.
 */

// Self-contained, Qt-free FSK441 / FSK315 decoder and encoder.
//
// The decoder is a re-entrant port of MSHV's DecoderMs FSK441 path
// (spec2d -> wsjt1_mtdecode -> spec441/longx/chk441), which in turn is a
// C++ transliteration of K1JT's original WSJT Fortran (spec2d.f, ping.f,
// spec441.f, longx.f, detect.f, sync441.f, chk441.f, gen441.f, abc441.f).
//
// Audio is real, mono, 11025 samples/s, float in the range +-1.0.
// Internally samples are scaled to MSHV's working units (see README.md,
// "Level normalisation"); the decoder is insensitive to absolute level
// wherever MSHV is.

#ifndef FSK441_HPP_
#define FSK441_HPP_

#include <string>
#include <vector>

namespace fsk441
{
  enum class Mode { FSK441, FSK315 };

  // Nominal sample rate of the decoder / encoder core.
  constexpr double sample_rate = 11025.0;

  // Samples per symbol ("dit") at 11025 Hz: MSHV NSPD_FOM_MODE().
  constexpr int nspd (Mode m) { return m == Mode::FSK441 ? 25 : 35; }

  // Symbol rate in baud (11025 / nspd, exact for both modes).
  constexpr int baud (Mode m) { return m == Mode::FSK441 ? 441 : 315; }

  // Index of the lowest tone in units of the baud rate: MSHV LTONE_FOM_MODE().
  constexpr int ltone (Mode m) { return m == Mode::FSK441 ? 2 : 3; }

  // Tone frequency in Hz for tone index k = 0..3
  // (FSK441: 882/1323/1764/2205, FSK315: 945/1260/1575/1890).
  constexpr double tone_hz (Mode m, int k) { return (ltone (m) + k) * static_cast<double> (baud (m)); }

  // Symbols per character.
  constexpr int symbols_per_char = 3;

  // Longest message accepted by the MSHV generator (genms NMSGMAX); the
  // generator appends one trailing blank so the repeated message stays
  // readable. Not enforced by encode_tones().
  constexpr int max_message_length = 36;

  // Longest text the decoder returns per ping (MSHV longx: 46 characters).
  constexpr int max_decoded_length = 46;

  // The 48-entry receive alphabet indexed by the 6-bit symbol triple value
  // 16*t0 + 4*t1 + t2 (MSHV c_FSK441_RX). Several codes decode as blank.
  constexpr char const* character_set () { return " 123456789.,?/# $ABCD FGHIJKLMNOPQRSTUVWXY 0EZ*!"; }

  struct Params
  {
    Mode mode {Mode::FSK441};
    double df_tolerance_hz {400.0}; // MSHV G_DfTolerance
    int min_sig_db {1};             // MSHV G_MinSigdB (clamped to >= -2)
    bool pick {false};              // "mouse pick" decode of the window [t0_s, t1_s]
    double t0_s {0.0};              // pick window start, seconds (ignored unless pick)
    double t1_s {0.0};              // pick window end, seconds (ignored unless pick)
  };

  struct Decode
  {
    double t_start_s;               // ping start relative to the start of the buffer
    int width_ms;                   // MSHV mswidth: 10 * int (100 * width)
    int peak_db;                    // ping peak strength above the noise baseline
    int report;                     // MSHV nrpt = 10 * nwidth + nstrength
    int df_hz;                      // frequency offset from nominal (chk441 dfx)
    std::string text;               // decoded characters, blanks collapsed and trimmed
    int f0_hz;                      // strongest bin of the ping's average spectrum (spec441)
  };

  // Decode all pings in a buffer of 11025 Hz audio. Re-entrant; no state is
  // kept between calls. FFTW plan creation is serialised internally.
  std::vector<Decode> decode (float const* audio_11025, int nsamples, Params const& params);

  // Text -> tone indices (0..3), three per character, exactly as MSHV's
  // abc441() with lookup_FSK441_TXRX. Input is upper-cased first; characters
  // outside the alphabet become blanks.
  std::vector<int> encode_tones (std::string const& text, Mode mode);

  // 12000 -> 11025 Hz windowed-sinc rational (147:160) resampler for int16
  // input, output float in +-1.0. The filter's group delay is compensated:
  // output sample m is the input signal at time m / 11025 s, i.e. the
  // effective delay is resample_group_delay_samples (zero). The output holds
  // floor (nsamples * 147 / 160) samples; the first and last
  // resample_edge_samples output samples are computed against zero padding.
  std::vector<float> resample_12000_to_11025 (short const* in, int nsamples);
  constexpr int resample_group_delay_samples = 0;
  constexpr int resample_edge_samples = 16;
}

#endif
