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

// FSK441 / FSK315 waveform generator (MSHV GenMessage::genms, FSK branch).

#ifndef FSK441_GEN_HPP_
#define FSK441_GEN_HPP_

#include <vector>

#include "fsk441.hpp"

namespace fsk441
{
  // Continuous-phase 4-FSK waveform of a tone sequence (tone indices 0..3,
  // e.g. from encode_tones()), repeated as often as needed to fill
  // repeat_to_nsamples output samples at sample rate fs. Symbol length is
  // exactly nspd (mode) / 11025 s at any fs (equal to MSHV's integer nspd
  // when fs is a multiple of 11025). df_hz shifts all four tones.
  std::vector<float> generate_wave (std::vector<int> const& tones, Mode mode, double fs,
                                    double amplitude, int repeat_to_nsamples, double df_hz = 0.0);
}

#endif
