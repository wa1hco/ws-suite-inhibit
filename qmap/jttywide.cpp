#include "jttywide.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {
//  constexpr int    OUT_RATE = 12000;
  constexpr int    MID_RATE = 24000;    // stage-1 output rate
  constexpr double PASS_LO  = 100.0;    // audio passband the slice keeps (-6 dB edges)
  constexpr double PASS_HI  = 3000.0;
  constexpr double TARGET_RMS = 1500.0; // int16 level handed to the decoder

  QString findExe(const QString& name)
  {
    const QString app = QCoreApplication::applicationDirPath();
    for (const QString& dir : {app, QFileInfo(app).dir().absolutePath()}) {
      const QString p = QDir(dir).absoluteFilePath(name);
      if (QFileInfo::exists(p)) return p;
#ifdef Q_OS_WIN
      if (QFileInfo::exists(p + ".exe")) return p + ".exe";
#endif
    }
    return QString();
  }
}

JttyWide::JttyWide(QObject* parent) : QObject(parent) {}

JttyWide::~JttyWide() { stopSlices(); }

QString JttyWide::workerExecutable() const { return findExe(m_worker); }

void JttyWide::setWorker(const QString& exeName, const QString& label)
{
  if (exeName == m_worker) return;
  stop();
  m_worker = exeName;
  m_label = label;
}

void JttyWide::setWorkerArgs(const QStringList& args)
{
  if (args == m_workerArgs) return;
  m_workerArgs = args;
  if (m_slices.isEmpty()) return;
  const QList<QPair<double, double>> ranges = m_ranges;
  const int rate = m_rate;
  const double fcenter = m_fcenter;
  stop();
  setWindows(ranges, rate, fcenter);
}

// Two stages. Stage 1 is a polyphase complex low-pass from the IQ rate to
// 24 kHz: passband +-6.5 kHz, stopband from 20 kHz (what would alias onto the
// audio band), so a short Hamming windowed sinc does. den = 3 for 256 kHz
// (ratio 32/3), 1 for 48/96/192 kHz; the stride is ratioNum/den IQ samples
// and each phase has its own tap set. Stage 2, at 24 kHz, is the one-sided
// band-pass that makes the real audio: a windowed sinc of half-width
// (PASS_HI - PASS_LO)/2 modulated to the passband centre, 250 Hz transition
// (317 taps), so that -150 Hz is already 50 dB down. The real part of a
// one-sided signal folds the negative frequencies onto the positive ones;
// with the old single 2 kHz-transition filter a strong signal 0.5-1 kHz
// below a slice landed at -20..-50 dB inside it (a data modem next to the
// 20 m JTTY dial cost two QSOs their weak frames, 2026-10-08).
namespace {
  // Hamming windowed sinc low-pass of half-width fc at rate, modulated to fm,
  // sampled at positions (k - c) - frac; unity gain at fm.
  std::vector<std::complex<float>> windowedSinc(int taps, double rate, double fc, double fm, double frac)
  {
    const double c = (taps - 1) / 2.0;
    std::vector<std::complex<double>> h(taps);
    double sum = 0.0;
    for (int k = 0; k < taps; ++k) {
      const double t = (k - c) - frac;
      const double x = 2.0 * fc * t / rate;
      const double sinc = (std::fabs(x) < 1e-9) ? 1.0 : std::sin(M_PI * x) / (M_PI * x);
      const double w = 0.54 - 0.46 * std::cos(2.0 * M_PI * k / (taps - 1));
      const double lp = 2.0 * fc / rate * sinc * w;
      const double ang = 2.0 * M_PI * fm * t / rate;
      h[k] = lp * std::complex<double>(std::cos(ang), std::sin(ang));
      sum += lp;
    }
    std::vector<std::complex<float>> out(taps);
    for (int k = 0; k < taps; ++k) out[k] = std::complex<float>(h[k] / sum);
    return out;
  }
}

void JttyWide::designFilter(int rateHz)
{
  m_rate = rateHz;
  m_den = (rateHz % MID_RATE == 0) ? 1 : 3;
  m_ratioNum = (static_cast<long long>(rateHz) * m_den) / MID_RATE;   // 8, 4, 2 or 32
  int taps = static_cast<int>(std::lround(rateHz / 3500.0));          // ~12 kHz transition
  if (taps < 7) taps = 7;
  if (taps % 2 == 0) ++taps;
  m_taps = taps;
  m_h.assign(m_den, std::vector<std::complex<float>>());
  for (int ph = 0; ph < m_den; ++ph)
    m_h[ph] = windowedSinc(taps, rateHz, 6500.0, 0.0, static_cast<double>(ph) / m_den);
  m_taps2 = 317;
  m_h2 = windowedSinc(m_taps2, MID_RATE, (PASS_HI - PASS_LO) / 2.0, (PASS_HI + PASS_LO) / 2.0, 0.0);
}

void JttyWide::setWindow(double loHz, double hiHz, int rateHz, double fcenterHz)
{
  setWindows({qMakePair(loHz, hiHz)}, rateHz, fcenterHz);
}

void JttyWide::setWindows(const QList<QPair<double, double>>& rangesHz, int rateHz, double fcenterHz)
{
  QList<QPair<double, double>> ranges;
  for (const auto& r : rangesHz)
    if (r.second > r.first) ranges << r;
  if (rateHz <= 0 || ranges.isEmpty()) { stop(); return; }
  auto same = [this, &ranges] {
    if (ranges.size() != m_ranges.size()) return false;
    for (int i = 0; i < ranges.size(); ++i)
      if (std::fabs(ranges[i].first - m_ranges[i].first) >= 1.0
          || std::fabs(ranges[i].second - m_ranges[i].second) >= 1.0) return false;
    return true;
  };
  if (same() && rateHz == m_rate && std::fabs(fcenterHz - m_fcenter) < 1.0) return;   // same window (slices, or none to be had)
  stopSlices();
  m_ranges = ranges;
  m_lo = ranges.first().first; m_hi = ranges.last().second; m_rate = rateHz; m_fcenter = fcenterHz;
  const QString exe = workerExecutable();
  if (exe.isEmpty()) {
    // Said once per window, not on every IQ block.
    emit status(QString("%1: %2.exe not found - it belongs next to wsmap.exe (installed with WS-MAP)").arg(m_label, m_worker));
    return;
  }
  designFilter(rateHz);
  int idx = 0;
  for (const auto& r : ranges)
  for (double f = r.first; f + 100.0 < r.second; f += kStepHz, ++idx) {
    auto* s = new Slice;
    s->index = idx;
    s->rfLo = f;
    // Mix the slice's lower edge to 0 Hz. The stream is (-1)^n conj(x): the
    // conjugate is applied to the sample, the (-1)^n goes into the phase as
    // half the rate.
    s->dphase = M_PI - 2.0 * M_PI * (f - fcenterHz) / rateHz;
    s->drot = std::polar(1.0, s->dphase);
    s->ring.assign(m_taps, std::complex<float>(0.0f, 0.0f));
    s->ring2.assign(m_taps2, std::complex<float>(0.0f, 0.0f));
    s->nextOutQ = static_cast<long long>(m_taps) * m_den;   // first output once the history is full
    m_slices << s;
    startWorker(s);
  }
  QStringList spans;
  for (const auto& r : ranges)
    spans << QString("%1-%2").arg(r.first / 1e6, 0, 'f', 4).arg(r.second / 1e6, 0, 'f', 4);
  emit status(QString("%1: %2 slices over %3 MHz").arg(m_label).arg(m_slices.size()).arg(spans.join(", ")));
}

void JttyWide::stop() { stopSlices(); m_lo = m_hi = 0.0; m_rate = 0; m_ranges.clear(); }

void JttyWide::stopSlices()
{
  for (Slice* s : m_slices) {
    if (s->proc) {
      s->proc->disconnect(this);
      s->proc->closeWriteChannel();
      if (!s->proc->waitForFinished(300)) s->proc->kill();
      s->proc->deleteLater();
    }
    delete s;
  }
  m_slices.clear();
}

void JttyWide::startWorker(Slice* s)
{
  s->proc = new QProcess(this);
  s->proc->setProcessChannelMode(QProcess::SeparateChannels);
  connect(s->proc, &QProcess::readyReadStandardOutput, this, [this, s]() { readWorker(s); });
  connect(s->proc, &QProcess::readyReadStandardError, this, [this, s]() {
    std::fprintf(stderr, "[qmap-%s] slice %d: %s", m_label.toLower().toUtf8().constData(), s->index,
                 s->proc->readAllStandardError().constData());
  });
  s->proc->start(workerExecutable(), QStringList() << "--f0" << "1500" << "--ftol" << "1400"
                                                   << "--nfa" << "100" << "--nfb" << QString::number(int(kUsableHz))
                                                   << m_workerArgs);
  s->startMs = QDateTime::currentMSecsSinceEpoch();
}

void JttyWide::readWorker(Slice* s)
{
  s->line += s->proc->readAllStandardOutput();
  int nl;
  while ((nl = s->line.indexOf('\n')) >= 0) {
    QByteArray l = s->line.left(nl);
    s->line.remove(0, nl + 1);
    if (l.endsWith('\r')) l.chop(1);
    if (l.startsWith("READY")) { s->ready = true; s->startMs = QDateTime::currentMSecsSinceEpoch(); continue; }
    if (l.startsWith("WRAP")) {
      // The worker restarts its buffer after exactly 180.0 s of audio
      // (2,160,000 samples): the audio clock, not the pipe, sets tsync's zero.
      s->startMs += 180000;
      s->wrapsSeen++;
      continue;
    }
    if (!l.startsWith("UPD ")) continue;
    // UPD <id> <f1> <tsync> <eom> <snr> <text>
    const QList<QByteArray> w = l.mid(4).split(' ');
    if (w.size() < 5) continue;
    JttyUpdate u;
    u.slice = s->index;
    u.rfLoHz = s->rfLo;
    u.id = w[0].toLongLong();
    u.f1Hz = w[1].toDouble();
    u.tsync = w[2].toDouble();
    u.eom = w[3] == "1";
    u.snr = w[4].toInt();
    int pos = 4 + w[0].size() + w[1].size() + w[2].size() + w[3].size() + w[4].size() + 5;   // after the five fields and spaces
    u.text = QString::fromLatin1(l.mid(pos)).trimmed();
    u.startMs = s->startMs;
    emit update(u);
  }
}

void JttyWide::feed(const float* iq, int fromFrame, int toFrame)
{
  if (m_slices.isEmpty() || toFrame <= fromFrame) return;
  const int den = m_den;
  for (Slice* s : m_slices) {
    if (!s->proc || s->proc->state() != QProcess::Running) continue;
    const std::vector<std::complex<float>>& h0 = m_h[0];
    std::vector<qint16> audio;
    audio.reserve((toFrame - fromFrame) * den / m_ratioNum + 2);
    double sumSq = 0.0; int nOut = 0;
    for (int n = fromFrame; n < toFrame; ++n) {
      // conj(y) rotated by the mixer (which carries the (-1)^n). The phasor
      // is advanced by one complex multiply per sample (cos/sin per sample
      // cost a fifth of a core per 27 slices) and renormalised every 4096.
      const float re = iq[2 * n], im = -iq[2 * n + 1];
      const float c = static_cast<float>(s->rot.real()), sn = static_cast<float>(s->rot.imag());
      s->rot *= s->drot;
      if ((s->inCount & 4095) == 0) s->rot /= std::abs(s->rot);
      s->ring[s->ringPos] = std::complex<float>(re * c - im * sn, re * sn + im * c);
      s->ringPos = (s->ringPos + 1) % m_taps;
      s->inCount++;
      // Stage-1 outputs whose instant has arrived: position nextOutQ/den IQ samples
      while (s->nextOutQ / den < s->inCount) {
        const int ph = static_cast<int>(s->nextOutQ % den);
        const std::vector<std::complex<float>>& h = (ph == 0) ? h0 : m_h[ph];
        // newest sample is ring[ringPos-1]; tap k reaches k samples back
        float y1r = 0.0f, y1i = 0.0f;
        int p = s->ringPos - 1; if (p < 0) p += m_taps;
        for (int k = 0; k < m_taps; ++k) {
          const std::complex<float>& x = s->ring[p];
          y1r += h[k].real() * x.real() - h[k].imag() * x.imag();
          y1i += h[k].real() * x.imag() + h[k].imag() * x.real();
          if (--p < 0) p += m_taps;
        }
        s->nextOutQ += m_ratioNum;
        s->ring2[s->ring2Pos] = std::complex<float>(y1r, y1i);
        s->ring2Pos = (s->ring2Pos + 1) % m_taps2;
        s->count2++;
        if (s->count2 & 1) continue;                 // stage 2 takes every second 24 kHz sample
        float yr = 0.0f;
        int q = s->ring2Pos - 1; if (q < 0) q += m_taps2;
        for (int k = 0; k < m_taps2; ++k) {
          const std::complex<float>& x = s->ring2[q];
          yr += m_h2[k].real() * x.real() - m_h2[k].imag() * x.imag();   // real part of h2*x
          if (--q < 0) q += m_taps2;
        }
        sumSq += double(yr) * yr; ++nOut;
        audio.push_back(static_cast<qint16>(std::max(-32767.0f, std::min(32767.0f, yr * static_cast<float>(s->level > 0.0 ? TARGET_RMS / s->level : 1.0)))));
      }
    }
    if (nOut > 0) {
      // Slow level track (0.15 s blocks, ~2 s time constant) so the decoder
      // sees a steady int16 level whatever the IQ scale is.
      const double rms = std::sqrt(sumSq / nOut);
      s->level = s->level <= 0.0 ? rms : 0.93 * s->level + 0.07 * rms;
      s->proc->write(reinterpret_cast<const char*>(audio.data()), static_cast<qint64>(audio.size() * sizeof(qint16)));
    }
  }
}
