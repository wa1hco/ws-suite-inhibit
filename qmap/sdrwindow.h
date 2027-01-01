// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// The decode window a dongle input (RTL-SDR, SDRplay) cuts out of its stream:
// the dongle runs at 960 kHz with its LO kShift below the window, so the DC
// spike and its image stay out; an NCO + FIR decimator brings the window to
// 192 kHz and packs it into exactly the Linrad datagrams the SDR bridges send,
// x'[n] = (-1)^n * conj(x[n]) (LinradServer::sendUdpPacket), for SoundInThread.
// Where the window goes follows WS's dial by ../flexradio/FlexBands.h.
// EME65 uses it too, at 96 kHz (or 192) in its 1416-byte datagrams.
#ifndef SDRWINDOW_H
#define SDRWINDOW_H

#include <QMutex>
#include <QString>

#include <atomic>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

class SdrWindow
{
public:
  static constexpr int      kCapture = 960000;            // the receiver's rate for 96 and 192 kHz
  static constexpr int      kCapture2 = 1024000;          // ... and for 128 and 256 kHz
  static constexpr int      kOut     = 192000;            // WS-MAP's window
  static constexpr uint32_t kGuard   = 50000;             // LO this far below the window
  static constexpr int      kPairs   = 1024;              // WS-MAP: I/Q pairs per datagram (the most)

  // gain: the bridges' Linrad gain (+20 dB). outRate: the window's rate,
  // 96000, 128000, 192000 or 256000. pairs: I/Q pairs per datagram, kPairs
  // or 348 (EME65: 24-byte header + 1392 bytes).
  explicit SdrWindow(float gain = 10.0f, int outRate = kOut, int pairs = kPairs);
  int outRate() const { return m_out; }

  // The rate the receiver must deliver for a window of outRate: a multiple
  // of it (960 kHz for 96 and 192 kHz, 1.024 MHz for 128 and 256 kHz).
  static int captureFor(int outRate) { return outRate % 128000 == 0 ? kCapture2 : kCapture; }
  int captureRate() const { return m_capture; }

  // The window centre for WS's dial: the band rule, held while the dial stays
  // inside the current window. And the LO that puts it there.
  uint64_t centreFor(uint64_t dialHz) const;
  uint64_t loFor(uint64_t centreHz) const { return centreHz > m_shift ? centreHz - m_shift : centreHz; }

  // The centre written into the datagrams from now on (0 = none yet).
  void setCentre(uint64_t hz) { m_centre.store(hz); m_shiftDirty.store(true); }

  // Frequency correction: + when this receiver shows stations too low
  // (20 Hz low at 14.080 MHz = +1.42 ppm). Applied in the window's NCO, so it
  // takes fractions of a ppm and leaves the LO and the tuning alone.
  void setPpm(double ppm) { m_ppm.store(ppm); m_shiftDirty.store(true); }

  // The output gain (linear, on samples scaled to +-1): any thread, at once.
  void setGain(float gain) { m_gain.store(gain); }
  double ppm() const { return m_ppm.load(); }
  uint64_t centre() const { return m_centre.load(); }

  void clear();   // drop what is queued (a new stream starts)

  // Stream thread: samples at captureRate(), centred on the LO.
  void pushU8(const unsigned char* iq, size_t bytes);           // RTL-SDR: offset binary I,Q,I,Q
  void pushI16(const short* xi, const short* xq, size_t count); // SDRplay: separate I and Q

  // Any thread: the oldest pending datagram into buf, its size, or 0.
  int pop(char* buf, int maxBytes);

private:
  void push(float i, float q);
  void emitPacket();


  struct Packet {
    double   cfreq;
    int32_t  msec;
    float    userfreq;
    int32_t  iptr;
    uint16_t iblk;
    int8_t   nrx;
    char     iusb;
    int16_t  iq[2 * kPairs];
  };
  static_assert(sizeof(Packet) == 24 + 4 * kPairs, "Linrad datagram layout");

  std::atomic<float> m_gain;
  const int      m_out;     // the window's rate
  const int      m_capture; // the receiver's: captureFor(m_out)
  const uint32_t m_shift;   // window centre above the LO: m_out / 2 + kGuard
  const int      m_decim;   // m_capture / m_out
  const int      m_pairs;   // per datagram
  const int      m_taps;    // low-pass: 51 per decimation step (255 at 192 kHz, 511 at 96 kHz)
  const size_t   m_maxQueued;  // datagrams kept: 400, or 2 s when that is more
  std::atomic<uint64_t> m_centre {0};
  std::atomic<double>   m_ppm {0.0};
  std::atomic<bool>     m_shiftDirty {true};

  // Stream thread only.
  std::vector<float> m_h;
  std::vector<std::complex<float>> m_hist;
  int      m_pos = 0;
  int      m_phase = 0;
  std::complex<double> m_rot {1, 0}, m_step;
  uint32_t m_renorm = 0;
  Packet   m_cur {};
  int      m_fill = 0;
  uint16_t m_blk = 0;
  uint64_t m_n = 0;

  QMutex             m_mx;
  std::deque<Packet> m_queue;
};

// "+1.42" for the status lines.
inline QString ppmText(const SdrWindow& w) { return QString::number(w.ppm(), 'f', 2); }

#endif // SDRWINDOW_H
