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

#include "fsk441_gen.hpp"

#include <cmath>

namespace fsk441
{
  std::vector<float> generate_wave (std::vector<int> const& tones, Mode mode, double fs,
                                    double amplitude, int repeat_to_nsamples, double df_hz)
  {
    // MSHV genms(): freq = (LTone-1+itone)*df, pha += 2*pi*freq*dt,
    // sample = sin (pha); here the symbol clock runs at exactly baud (mode)
    // symbols/s for any fs instead of an integer nspd*fs/11025.
    std::vector<float> out;
    if (tones.empty () || repeat_to_nsamples <= 0 || fs <= 0.0) return out;
    out.resize (repeat_to_nsamples);
    double const sym_len = fs / baud (mode); // samples per symbol
    double const dt = 1.0 / fs;
    double const twopi = 6.283185307179586;
    int const ntones = static_cast<int> (tones.size ());
    double pha = 0.0;
    for (int k = 0; k < repeat_to_nsamples; ++k)
      {
        int m = static_cast<int> ((k + 0.5) / sym_len) % ntones;
        double freq = tone_hz (mode, tones[m]) + df_hz;
        pha += twopi * freq * dt;
        if (pha > twopi) pha -= twopi;
        out[k] = static_cast<float> (amplitude * std::sin (pha));
      }
    return out;
  }
}
