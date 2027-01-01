// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "FlexBands.h"

#include <algorithm>
#include <cstring>

namespace flexbands {

namespace {
// The bridges' band edges and dials (bridge-core/ParkTable kBands), low to high.
constexpr Band kBands[] = {
  {        1'800'000,        2'000'000,        1'840'000, "160m"  },
  {        3'500'000,        4'000'000,        3'573'000, "80m"   },
  {        5'330'000,        5'410'000,        5'357'000, "60m"   },
  {        7'000'000,        7'300'000,        7'074'000, "40m"   },
  {       10'100'000,       10'150'000,       10'136'000, "30m"   },
  {       14'000'000,       14'350'000,       14'074'000, "20m"   },
  {       18'068'000,       18'168'000,       18'100'000, "17m"   },
  {       21'000'000,       21'450'000,       21'074'000, "15m"   },
  {       24'890'000,       24'990'000,       24'915'000, "12m"   },
  {       28'000'000,       29'700'000,       28'074'000, "10m"   },
  {       50'000'000,       54'000'000,       50'313'000, "6m"    },
  {      144'000'000,      148'000'000,      144'174'000, "2m"    },
  {      222'000'000,      225'000'000,      222'100'000, "222"   },
  {      420'000'000,      450'000'000,      432'100'000, "432"   },
  {      902'000'000,      928'000'000,      903'100'000, "902"   },
  {    1'240'000'000,    1'300'000'000,    1'296'100'000, "1296"  },
  {    2'300'000'000,    2'310'000'000,    2'304'100'000, "2304"  },
  {    2'320'000'000,    2'320'255'000,    2'320'100'000, "2320"  },
  {    5'760'000'000,    5'760'255'000,    5'760'100'000, "5760"  },
  {   10'368'000'000,   10'368'255'000,   10'368'100'000, "10368" },
};
}  // namespace

const Band* bands(int* count)
{
  if (count) *count = int(sizeof(kBands) / sizeof(kBands[0]));
  return kBands;
}

const Band* bandNamed(const char* name)
{
  for (const Band& b : kBands)
    if (std::strcmp(b.name, name) == 0) return &b;
  return nullptr;
}

const Band* bandFor(uint64_t hz)
{
  for (const Band& b : kBands)
    if (hz >= b.lo && hz <= b.hi) return &b;
  return nullptr;
}

uint64_t autoCentre(const Band& b, int rateHz)
{
  return b.lo + static_cast<uint64_t>(rateHz / 2);
}

double usableHalf(int rateHz, int spanHz)
{
  double half = kFlatFraction * rateHz;
  if (spanHz > 0) half = std::min(half, 0.5 * spanHz);
  return half;
}

bool segmentInside(uint64_t vfoHz, uint64_t centreHz, int rateHz, int spanHz)
{
  const double half = usableHalf(rateHz, spanHz);
  const double lo = static_cast<double>(vfoHz) - static_cast<double>(centreHz);
  return lo >= -half && lo + static_cast<double>(kSegmentHz) <= half;
}

uint64_t panCentre(uint64_t vfoHz, int rateHz, uint64_t manualHz, uint64_t currentHz, int spanHz)
{
  if (vfoHz == 0) return currentHz;
  const Band* b = bandFor(vfoHz);
  if (b && manualHz) return manualHz;                       // 1
  if (b) {
    const uint64_t c = autoCentre(*b, rateHz);              // 2: the IQ starts at the band edge,
    if (vfoHz >= b->lo && segmentInside(vfoHz, c, rateHz, spanHz))   // the segment in its flat part
      return c;
  }
  if (currentHz && segmentInside(vfoHz, currentHz, rateHz, spanHz)) return currentHz;   // 3, held
  return vfoHz;                                             // 3
}

}  // namespace flexbands
