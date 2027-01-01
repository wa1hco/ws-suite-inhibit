// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "xpolwindow.h"

#include <QDateTime>
#include <QMutexLocker>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

namespace {
int16_t to16(float v) { return int16_t(std::lround(std::max(-1.0f, std::min(1.0f, v)) * 32767.0f)); }

// Kaiser-windowed sinc, beta 8 (~80 dB stop band), cut-off fc in cycles per sample.
std::vector<float> lowPass(int taps, double fc, double sum)
{
  auto i0 = [](double x) { double s = 1, t = 1; for (int k = 1; k < 30; ++k) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; } return s; };
  std::vector<float> h(static_cast<size_t>(taps));
  const double m = (taps - 1) / 2.0, beta = 8.0;
  double total = 0;
  for (int n = 0; n < taps; ++n) {
    const double x = n - m;
    const double sinc = x == 0 ? 2 * fc : std::sin(2 * M_PI * fc * x) / (M_PI * x);
    const double r = x / m;
    h[size_t(n)] = float(sinc * i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / i0(beta));
    total += h[size_t(n)];
  }
  for (float& v : h) v = float(v * sum / total);
  return h;
}
}  // namespace

XpolWindow::XpolWindow(float gain, int outRate)
  : m_out(outRate), m_shift(uint32_t(outRate / 2) + kGuard),
    m_L(outRate / std::gcd(outRate, kMid)), m_M(kMid / std::gcd(outRate, kMid)),
    m_P((1505 + m_L - 1) / m_L),
    // Stage 1 cut-off 125 kHz (flat to 75) for 96 and 192 kHz; a 128 or 256
    // kHz window needs it flat to 128: 170 kHz, its stop band (~220 kHz up)
    // still folds outside the window at the 400 kHz middle rate.
    m_f1(lowPass(kTaps1, (outRate > 192000 || outRate % 128000 == 0 ? 170000.0 : 125000.0) / kCapture, 1.0)),
    m_f2(lowPass(m_L * m_P, 0.47 * outRate / (double(kMid) * m_L), double(m_L))),
    m_gain(gain)
{
  for (Side& s : m_side) {
    s.h1.assign(2 * kTaps1, {});
    s.h2.assign(size_t(2 * m_P), {});
    s.step = std::polar(1.0, -2 * M_PI * double(m_shift) / kCapture);
  }
}

void XpolWindow::clear()
{
  QMutexLocker lock(&m_mx);
  m_pend[0].clear();
  m_pend[1].clear();
  m_queue.clear();
}

void XpolWindow::push(int pol, const short* xi, const short* xq, size_t count)
{
  pol = pol ? 1 : 0;
  Side& s = m_side[pol];
  if (m_shiftDirty[pol].load(std::memory_order_relaxed) && m_shiftDirty[pol].exchange(false)) {
    // The window centre c shows at c * (1 - ppm) in an RSP whose clock is off.
    const double shift = double(m_shift) - double(m_centre.load()) * m_ppm.load() * 1e-6;
    s.step = std::polar(1.0, -2 * M_PI * shift / kCapture);
  }
  std::vector<std::complex<float>> out;
  out.reserve(count / 20 + 2);
  for (size_t k = 0; k < count; ++k)
    input(s, std::complex<float>(xi[k] / 32768.0f, xq[k] / 32768.0f), out);
  s.in += count;
  QMutexLocker lock(&m_mx);
  m_pend[pol].insert(m_pend[pol].end(), out.begin(), out.end());
  // One side running more than half a second ahead: the two lost step (a
  // stream restarted). Start both again from here rather than send X and Y
  // that are not the same moment.
  const size_t lim = size_t(m_out) / 2;
  if (m_pend[pol].size() > lim && m_pend[1 - pol].empty()) {
    m_pend[0].clear();
    m_pend[1].clear();
  }
  emitPackets();
}

// One 2 Msps sample: shift, stage 1 (keep every 5th), stage 2 (L/M polyphase).
void XpolWindow::input(Side& s, std::complex<float> x, std::vector<std::complex<float>>& out)
{
  const std::complex<float> y = x * std::complex<float>(float(s.rot.real()), float(s.rot.imag()));
  s.rot *= s.step;
  if (++s.renorm == 4096) { s.rot /= std::abs(s.rot); s.renorm = 0; }
  s.h1[size_t(s.pos1)] = y;
  s.h1[size_t(s.pos1 + kTaps1)] = y;
  s.pos1 = (s.pos1 + 1) % kTaps1;
  if (++s.phase1 < kDecim1) return;
  s.phase1 = 0;
  const std::complex<float>* w1 = s.h1.data() + s.pos1;      // oldest first
  float re = 0, im = 0;
  for (int t = 0; t < kTaps1; ++t) { re += m_f1[size_t(t)] * w1[t].real(); im += m_f1[size_t(t)] * w1[t].imag(); }

  // Stage 2: x2[k] in; every output u (in L-times-upsampled samples) whose
  // input index u / L is k is y[u] = sum_j f2[u % L + j L] x2[k - j].
  const std::complex<float> v(re, im);
  s.h2[size_t(s.pos2)] = v;
  s.h2[size_t(s.pos2 + m_P)] = v;
  s.pos2 = (s.pos2 + 1) % m_P;
  const uint64_t k = s.n2++;
  const std::complex<float>* w2 = s.h2.data() + s.pos2;      // oldest first, newest at m_P - 1
  while (s.nextU / uint64_t(m_L) == k) {
    const int p = int(s.nextU % uint64_t(m_L));
    float r2 = 0, i2 = 0;
    for (int j = 0; j < m_P; ++j) {
      const float c = m_f2[size_t(p + j * m_L)];
      const std::complex<float>& z = w2[m_P - 1 - j];
      r2 += c * z.real();
      i2 += c * z.imag();
    }
    out.emplace_back(r2, i2);
    s.nextU += uint64_t(m_M);
  }
}

void XpolWindow::emitPackets()
{
  const float g = m_gain.load(std::memory_order_relaxed);
  while (m_pend[0].size() >= 174 && m_pend[1].size() >= 174) {
    Packet p {};
    for (int j = 0; j < 174; ++j, ++m_n) {
      const float sign = (m_n & 1) ? -1.0f : 1.0f;
      const std::complex<float> x = m_pend[0][size_t(j)], v = m_pend[1][size_t(j)];
      p.d[4 * j]     = to16( sign * x.real() * g);
      p.d[4 * j + 1] = to16(-sign * x.imag() * g);
      p.d[4 * j + 2] = to16( sign * v.real() * g);
      p.d[4 * j + 3] = to16(-sign * v.imag() * g);
    }
    m_pend[0].erase(m_pend[0].begin(), m_pend[0].begin() + 174);
    m_pend[1].erase(m_pend[1].begin(), m_pend[1].begin() + 174);
    p.cfreq = m_centre.load() / 1e6;
    p.msec = int32_t(QDateTime::currentMSecsSinceEpoch() % 86400000);
    p.iblk = m_blk++;
    p.nrx = +2;
    if (m_queue.size() >= kMaxQueued) m_queue.pop_front();
    m_queue.push_back(p);
  }
}

int XpolWindow::pop(char* buf, int maxBytes)
{
  if (maxBytes < int(sizeof(Packet))) return 0;
  QMutexLocker lock(&m_mx);
  if (m_queue.empty()) return 0;
  std::memcpy(buf, &m_queue.front(), sizeof(Packet));
  m_queue.pop_front();
  return int(sizeof(Packet));
}
