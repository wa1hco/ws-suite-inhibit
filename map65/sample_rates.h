#ifndef MAP65_SAMPLE_RATES_H
#define MAP65_SAMPLE_RATES_H

// EME65's sample-rate code (MainWindow::m_fs96000), saved as the rate itself
// in Common/SampleRateHz:
//   0 = 95238 Hz (legacy slow 96k), 1 = 96000, 2 = 192000, 3 = 128000, 4 = 256000.
// Codes 3 and 4 as in WSJT-X 3.3.0-beta6 MAP65 (sample_rates.h).
#include <cstddef>

constexpr int kMaxSampleRateCode = 4;

inline int sampleRateForCode(int code)
{
  switch (code) {
  case 0:  return 95238;
  case 2:  return 192000;
  case 3:  return 128000;
  case 4:  return 256000;
  default: return 96000;
  }
}

// The code for a saved rate, -1 for one EME65 does not know.
inline int codeForSampleRate(int hz)
{
  for (int code = 0; code <= kMaxSampleRateCode; ++code)
    if (sampleRateForCode(code) == hz) return code;
  return -1;
}

// SoundInThread's rate: the 95238 code runs at the exact 96000/1.008.
inline double soundInRateForCode(int code)
{
  return code == 0 ? 95238.1 : double(sampleRateForCode(code));
}

// Largest Wide Graph span (kHz) that fits inside the sampled bandwidth.
inline int maxFreqSpanKHz(int rate)
{
  switch (rate) {
  case 128000: return 125;
  case 192000: return 190;
  case 256000: return 250;
  default:     return 90;
  }
}

// Percentage of a half-symbol's samples the noise blanker zeroed: nzap/178.3
// at 96 kHz; a half-symbol has more samples at a higher rate.
inline double zapPercent(int nzap, int rate)
{
  return nzap / (178.3 * rate / 96000.0);
}

// The built-in FlexRadio input delivers 96 or 192 kHz only: DAX IQ tops out
// at 192 kHz. RTL-SDR and SDRplay take every rate but 95238 (their window
// captures at 960 kHz for 96/192 and 1.024 MHz for 128/256).
inline bool flexInputRate(int rate)
{
  return rate == 96000 || rate == 95238 || rate == 192000;
}

// At 256 kHz the sample buffers alone take about 3.2 GiB, more than a
// 32-bit process can address: such a build falls back to 192 kHz.
inline int usableSampleRateCode(int code, std::size_t pointerSize = sizeof(void*))
{
  return (pointerSize > 4 || code != 4) ? code : 2;
}

#endif
