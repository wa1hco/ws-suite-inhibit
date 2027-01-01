// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "sdrwindow.h"
#include "FlexBands.h"

#include <QDateTime>
#include <QMutexLocker>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace {
int16_t to16(float v) { return int16_t(std::lround(std::max(-1.0f, std::min(1.0f, v)) * 32767.0f)); }
}

SdrWindow::SdrWindow(float gain, int outRate, int pairs)
  : m_gain(gain), m_out(outRate), m_capture(captureFor(outRate)), m_shift(uint32_t(outRate / 2) + kGuard),
    m_decim(m_capture / outRate), m_pairs(std::max(1, std::min(pairs, kPairs))), m_taps((51 * m_decim) | 1),
    m_maxQueued(std::max<size_t>(400, size_t(2 * outRate / m_pairs))),
    m_h(m_taps), m_hist(2 * m_taps),
    m_step(std::polar(1.0, -2 * M_PI * double(m_shift) / m_capture))
{
  // Kaiser-windowed sinc, beta 8 (~80 dB stop band), unity gain at DC; the
  // cut-off and the length scale with the rate, so the edges stay as sharp.
  const double fc = 90000.0 * m_out / kOut / m_capture, beta = 8.0, m = (m_taps - 1) / 2.0;
  auto i0 = [](double x) { double s = 1, t = 1; for (int k = 1; k < 30; ++k) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; } return s; };
  double sum = 0;
  for (int n = 0; n < m_taps; ++n) {
    const double x = n - m;
    const double sinc = x == 0 ? 2 * fc : std::sin(2 * M_PI * fc * x) / (M_PI * x);
    const double r = x / m;
    m_h[n] = float(sinc * i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / i0(beta));
    sum += m_h[n];
  }
  for (float& v : m_h) v = float(v / sum);
}

uint64_t SdrWindow::centreFor(uint64_t dialHz) const
{
  return flexbands::panCentre(dialHz, m_out, 0, m_centre.load());
}

void SdrWindow::clear()
{
  QMutexLocker lock(&m_mx);
  m_queue.clear();
}

void SdrWindow::pushU8(const unsigned char* iq, size_t bytes)
{
  for (size_t k = 0; k + 1 < bytes; k += 2)
    push((iq[k] - 127.5f) / 128.0f, (iq[k + 1] - 127.5f) / 128.0f);
}

void SdrWindow::pushI16(const short* xi, const short* xq, size_t count)
{
  for (size_t k = 0; k < count; ++k)
    push(xi[k] / 32768.0f, xq[k] / 32768.0f);
}

// Shift the window to 0 Hz, low-pass, keep every m_decim-th sample.
void SdrWindow::push(float i, float q)
{
  // The window centre c shows at c * (1 - ppm) in a receiver whose clock is
  // off: shift that, not c, down to 0 Hz. Recomputed only when it changes.
  if (m_shiftDirty.load(std::memory_order_relaxed) && m_shiftDirty.exchange(false)) {
    const double shift = double(m_shift) - double(m_centre.load()) * m_ppm.load() * 1e-6;
    m_step = std::polar(1.0, -2 * M_PI * shift / m_capture);
  }
  const std::complex<float> y = std::complex<float>(i, q)
      * std::complex<float>(float(m_rot.real()), float(m_rot.imag()));
  m_rot *= m_step;
  if (++m_renorm == 4096) { m_rot /= std::abs(m_rot); m_renorm = 0; }
  m_hist[m_pos] = y;
  m_hist[m_pos + m_taps] = y;
  m_pos = (m_pos + 1) % m_taps;
  if (++m_phase < m_decim) return;
  m_phase = 0;
  // m_hist[m_pos .. m_pos + m_taps) holds the last m_taps samples, oldest first.
  const std::complex<float>* w = m_hist.data() + m_pos;
  float re = 0, im = 0;
  for (int t = 0; t < m_taps; ++t) {
    re += m_h[t] * w[t].real();
    im += m_h[t] * w[t].imag();
  }
  const float sign = (m_n++ & 1) ? -1.0f : 1.0f;
  const float gain = m_gain.load(std::memory_order_relaxed);
  m_cur.iq[2 * m_fill]     = to16( sign * re * gain);
  m_cur.iq[2 * m_fill + 1] = to16(-sign * im * gain);
  if (++m_fill == m_pairs) emitPacket();
}

void SdrWindow::emitPacket()
{
  m_cur.cfreq = m_centre.load() / 1e6;
  m_cur.msec = int32_t(QDateTime::currentMSecsSinceEpoch() % 86400000);
  m_cur.userfreq = 0.0f;
  m_cur.iptr = 0;
  m_cur.iblk = m_blk++;
  m_cur.nrx = +1;
  m_cur.iusb = 0;
  {
    QMutexLocker lock(&m_mx);
    if (m_queue.size() >= m_maxQueued) m_queue.pop_front();
    m_queue.push_back(m_cur);
  }
  m_fill = 0;
}

int SdrWindow::pop(char* buf, int maxBytes)
{
  const int bytes = int(offsetof(Packet, iq)) + 4 * m_pairs;
  if (maxBytes < bytes) return 0;
  QMutexLocker lock(&m_mx);
  if (m_queue.empty()) return 0;
  std::memcpy(buf, &m_queue.front(), size_t(bytes));
  m_queue.pop_front();
  return bytes;
}
