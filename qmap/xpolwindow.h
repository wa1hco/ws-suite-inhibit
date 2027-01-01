// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// The decode window of an RSPduo in dual-tuner mode, for EME65's H/V (Xpol):
// the SDRplay API delivers each tuner at 2 Msps zero-IF, both from the same
// clock and sample for sample. Each is shifted so the window lands on 0 Hz
// (its LO sits below the window, as with SdrWindow), low-passed and cut to
// 400 kHz, then resampled by 6/25 to 96 kHz (12/25 to 192 kHz), and the two
// go out together as EME65's two-polarization Linrad datagrams (nrx=+2:
// X I, X Q, Y I, Y Q per sample, int16, 174 samples in 1416 bytes), each
// polarization x'[n] = (-1)^n * conj(x[n]) as from a Linrad source.
#ifndef XPOLWINDOW_H
#define XPOLWINDOW_H

#include <QMutex>

#include <atomic>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

class XpolWindow
{
public:
  static constexpr int      kCapture = 2000000;   // each tuner's rate in dual-tuner mode
  static constexpr uint32_t kGuard   = 50000;     // LO this far below the window

  // gain: linear, on samples scaled to +-1. outRate: 96000, 128000, 192000 or 256000.
  explicit XpolWindow(float gain = 10.0f, int outRate = 96000);

  int outRate() const { return m_out; }
  uint64_t loFor(uint64_t centreHz) const { return centreHz > m_shift ? centreHz - m_shift : centreHz; }
  uint64_t centre() const { return m_centre.load(); }

  // Any thread.
  void setCentre(uint64_t hz) { m_centre.store(hz); m_shiftDirty[0].store(true); m_shiftDirty[1].store(true); }
  void setPpm(double ppm) { m_ppm.store(ppm); m_shiftDirty[0].store(true); m_shiftDirty[1].store(true); }
  void setGain(float gain) { m_gain.store(gain); }
  void clear();                      // a new stream starts: both sides from scratch

  // Stream threads: pol 0 = X (H), 1 = Y (V), samples at kCapture.
  void push(int pol, const short* xi, const short* xq, size_t count);

  // Any thread: the oldest pending datagram (1416 bytes) into buf, its size, or 0.
  int pop(char* buf, int maxBytes);

private:
  struct Packet {
    double   cfreq;      // MHz
    int32_t  msec;
    float    userfreq;
    int32_t  iptr;
    uint16_t iblk;
    int8_t   nrx;
    char     iusb;
    int16_t  d[4 * 174];
  };
  static_assert(sizeof(Packet) == 1416, "EME65 Linrad datagram layout");
  static constexpr int    kDecim1 = 5;          // 2 MHz -> 400 kHz
  static constexpr int    kTaps1 = 101;         // its low-pass: flat to 75 kHz, 80 dB from 175 kHz
  static constexpr int    kMid = kCapture / kDecim1;
  static constexpr size_t kMaxQueued = 3000;   // datagrams: 2 s at 256 kHz

  struct Side {                       // one polarization; its stream thread only
    std::complex<double> rot {1, 0}, step;
    uint32_t renorm = 0;
    std::vector<std::complex<float>> h1;        // stage 1 history, doubled
    int pos1 = 0, phase1 = 0;
    std::vector<std::complex<float>> h2;        // stage 2 history (400 kHz), doubled
    int pos2 = 0;
    uint64_t n2 = 0;                            // stage 2 inputs so far
    uint64_t nextU = 0;                         // next output, in L-times-upsampled samples
    uint64_t in = 0;                            // samples pushed (resync check)
  };

  void input(Side& s, std::complex<float> x, std::vector<std::complex<float>>& out);
  void emitPackets();                           // with m_mx held

  const int      m_out;
  const uint32_t m_shift;
  const int      m_L, m_M;                      // 400 kHz * L / M = m_out
  const int      m_P;                           // stage 2 taps per phase
  std::vector<float> m_f1;                      // stage 1 taps
  std::vector<float> m_f2;                      // stage 2 taps, m_L * m_P, gain m_L
  std::atomic<float>    m_gain;
  std::atomic<uint64_t> m_centre {0};
  std::atomic<double>   m_ppm {0.0};
  std::atomic<bool>     m_shiftDirty[2] {{true}, {true}};
  Side m_side[2];

  QMutex m_mx;
  std::deque<std::complex<float>> m_pend[2];    // window samples waiting for the other side
  std::deque<Packet> m_queue;
  uint64_t m_n = 0;                             // datagram samples so far, for (-1)^n
  uint16_t m_blk = 0;
};

#endif // XPOLWINDOW_H
