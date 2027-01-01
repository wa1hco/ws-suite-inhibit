// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// Where a FlexRadio panadapter we own sits on each band. The band list is the
// SDR bridges' table (n6nu/sdr-bridges, bridge-core/ParkTable); the rule is
// the Flex one - a DDC radio has no DC spike to keep out of the band, but only
// 96 or 192 kHz of IQ:
//   1. a manual centre for the band, when the user typed one: always;
//   2. else the band's first window: centre = band bottom + rate/2, so the IQ
//      starts at the band edge (20 m at 192 kHz: 14.000-14.192, every digital
//      segment) - while the VFO's 3 kHz segment sits in its flat part;
//   3. else (VFO above that, or outside every band) the VFO itself, kept
//      while the VFO's segment stays inside the current window's flat part so
//      a QSY within it does not shift the waterfall.
// The flat part: 42 % of the rate either side of the centre (the decimating
// filters roll off above ~45 %), and no wider than the shown span. SM4GGC:
// 144.174 at 192 kHz went to 144.000-144.192, FT8 on the filter's slope, and
// off the screen with a 96 kHz span.
#ifndef FLEXBANDS_H
#define FLEXBANDS_H

#include <cstdint>

namespace flexbands {

struct Band {
  uint64_t lo, hi;      // band edges, Hz
  uint64_t dial;         // where the band's digital activity is (20m: 14.074)
  const char* name;     // "20m", "6m", "432", ...
};

// All bands, low to high.
const Band* bands(int* count);

// The band called name ("20m", "1296"), or nullptr.
const Band* bandNamed(const char* name);

// The band containing hz, or nullptr.
const Band* bandFor(uint64_t hz);

// Rule 2's centre for a band: bottom + rate/2.
uint64_t autoCentre(const Band& b, int rateHz);

// How far inside a window's edge the VFO must stay (Hz).
constexpr uint64_t kEdgeMarginHz = 5000;

// A dial's segment (FT8, FT4, JT65, Q65 ... up to 3 kHz above it), the part
// that must be in the window, and the flat share of the window on each side.
constexpr uint64_t kSegmentHz = 3000;
constexpr double   kFlatFraction = 0.42;

// Half the usable window: the flat part, or half the shown span when that is
// narrower (spanHz 0 = the whole window).
double usableHalf(int rateHz, int spanHz = 0);

// The dial's segment inside the usable part of the window at centreHz.
bool segmentInside(uint64_t vfoHz, uint64_t centreHz, int rateHz, int spanHz = 0);

// The panadapter centre for `vfoHz` (rules 1-3 above). `manualHz` is the
// user's centre for the VFO's band (0 = none); `currentHz` is where the
// panadapter is now (0 = nowhere yet); `spanHz` the span shown (0 = all).
uint64_t panCentre(uint64_t vfoHz, int rateHz, uint64_t manualHz, uint64_t currentHz,
                   int spanHz = 0);

}  // namespace flexbands

#endif // FLEXBANDS_H
