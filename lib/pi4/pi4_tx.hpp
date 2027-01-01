// pi4_tx.hpp — small PI4 TX synthesizer for self-testing the ported
// MSHV PI4 decoder (lib/pi4/pi4_decoder.hpp). Not part of MSHV — it is
// built to the exact tone/fec conventions the MSHV decoder expects:
//
//   payload : 8 base-38 chars -> 42-bit value v (char 0 = most significant)
//             decoded-bit b_i = bit(42-i) of v, i = 1..42
//   FEC     : K=32 rate-1/2 convolutional code, npoly1=0xF2D05351,
//             npoly2=0xE4613C47. State model EXTRACTED from fano232():
//             for t=1..73 (x_t = b_t for t<=42, tail x_43..x_73 = 0):
//               state = (state<<1 | x_t) (32-bit)
//               y_{2t-1} = parity(state & npoly1), y_{2t} = parity(state & npoly2)
//   interleave: raw[j0[i]] = code[i], j0 = filtered 8-bit bit-reversal
//             (exact inverse of DecoderMs::interleavepi4(..., ndir=-1))
//   tones   : symbol j, bit b: tone index m = 2*b + npr2_pi4[j]
//             freq(m) = anchor + m*toneSpacing   (anchor 682.8125 Hz,
//             spacing 234.375 Hz = mode4*df at 6k sample rate)
//   timing  : 40 chips x 25 samples per symbol @ 6 kHz  (166.667 ms/sym),
//             146 symbols = 24.333 s, rendered at 12 kHz (2000 sym samples)
//
// GPL-3 (derived from the same MSHV sources as the decoder).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pi4 {

// Knobs needed to resolve TX/decoder convention questions; defaults are
// the conventions documented above (the ones the sweep validates).
enum class Idir { InverseOfDecoderNdirMinus1 = 0, Raw = 1 }; // raw = no interleaving
enum class Pol  { Normal = 0, Flip = 1 };                    // flip swaps bit<->tone

struct TxOptions {
    double fs           = 12000.0;
    double anchor       = 682.8125;  // Hz, tone m=0
    double toneSpacing  = 234.375;   // Hz
    double freqOffsetHz = 0.0;       // applied to all tones
    double startSec     = 0.0;       // signal start time inside output
    double totalSec     = 0.0;       // 0 -> startSec + 24.333 + 5 s pad
    double amplitude    = 0.70;      // per-tone amplitude
    double noiseDb      = -1e9;      // AWGN SNR in full 12 kHz band, rel. signal
    unsigned seed       = 12345;
    Idir   idir         = Idir::InverseOfDecoderNdirMinus1;
    Pol    pol          = Pol::Normal;
};

// 8 chars (padded with spaces) from the base-38 charset -> 42-bit payload
uint64_t encodePayload(const std::string &text);

// Convolutional + interleaved 146-symbol bit array (index = raw symbol j)
std::vector<unsigned char> encodeFrame(const std::string &text, const TxOptions &opt);

// 12 kHz double samples (-1..1); length = totalSec*fs
std::vector<double> synthesize(const std::string &text, const TxOptions &opt);

// 16-bit PCM WAV I/O (mono)
bool writeWav(const std::string &path, const std::vector<double> &samples, double fs);
bool readWav(const std::string &path, std::vector<double> &samples, double &fs);

} // namespace pi4
