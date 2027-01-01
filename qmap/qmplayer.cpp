// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "qmplayer.h"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{
  // save_qm.f90's header, as MainWindow::writeWidePeriod writes it.
  constexpr int kHeader = 142;
  constexpr int kOffFcenter = 42, kOffNutc = 50, kOffIa = 70, kOffIb = 74, kOffFac0 = 78, kOffNxtra = 82;
  constexpr int kPairsPerDatagram = 512;    // r*4: soundin.cpp's linradBuffer holds 4096 bytes

  qint32 int32At(const QByteArray& b, int off) { qint32 v; std::memcpy(&v, b.constData() + off, 4); return v; }

  // The recording's start: from the name (yyMMdd_hhmmss.qm) when it has one,
  // else today at the header's hhmm and second.
  QDateTime startOf(const QString& path, qint32 nutc, qint32 second)
  {
    static const QRegularExpression re("(\\d{2})(\\d{2})(\\d{2})_(\\d{2})(\\d{2})(\\d{2})\\.qm$");
    const QRegularExpressionMatch m = re.match(path);
    if (m.hasMatch()) {
      const QDate d(2000 + m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt());
      const QTime t(m.captured(4).toInt(), m.captured(5).toInt(), m.captured(6).toInt());
      if (d.isValid() && t.isValid()) return QDateTime(d, t, Qt::UTC);
    }
    return QDateTime(QDateTime::currentDateTimeUtc().date(), QTime(nutc / 100, nutc % 100, second), Qt::UTC);
  }
}

QmPlayer::Info QmPlayer::probe(const QString& path)
{
  Info info;
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly)) return info;
  const QByteArray h = f.read(kHeader);
  if (h.size() < kHeader) return info;
  info.rate = int32At(h, kOffNxtra);
  info.period = int32At(h, kOffNxtra + 4);
  info.modes = int32At(h, kOffNxtra + 12);
  if (info.period <= 0 || info.rate <= 0) return info;   // nxtra(2) = 0: a 60 s Q65 recording
  std::memcpy(&info.fcenterMHz, h.constData() + kOffFcenter, 8);
  info.start = startOf(path, int32At(h, kOffNutc), int32At(h, kOffNxtra + 8));
  info.ok = info.start.isValid();
  return info;
}

QmPlayer::QmPlayer(const QStringList& files, double fAddMHz, int scaleDb, QObject* parent)
  : QObject(parent), m_files(files), m_fAdd(fAddMHz), m_inGain(float(std::pow(10.0, 0.05 * scaleDb)))
{}

bool QmPlayer::append(const QStringList& files)
{
  QMutexLocker lock(&m_mutex);
  if (m_done) return false;                  // already out of files: start anew
  for (const QString& f : files)
    if (!m_files.contains(f)) m_files << f;  // never queue a file twice
  return true;
}

QString QmPlayer::lastFile() const
{
  QMutexLocker lock(&m_mutex);
  return m_files.isEmpty() ? QString() : m_files.last();
}

bool QmPlayer::loadNext()
{
  for (;;) {
    QString path;
    {
      QMutexLocker lock(&m_mutex);
      if (m_next >= m_files.size()) { m_done = true; return false; }
      path = m_files[m_next++];
    }
    const Info info = probe(path);
    if (!info.ok || (m_rate && info.rate != m_rate)) continue;   // not a wide recording, or another rate
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) continue;
    const QByteArray b = f.readAll();
    if (b.size() < kHeader + 2) continue;
    const qint32 ia = int32At(b, kOffIa), ib = int32At(b, kOffIb);
    float fac0;
    std::memcpy(&fac0, b.constData() + kOffFac0, 4);
    const int pairs = std::min(ib - ia + 1, (b.size() - kHeader) / 2);
    if (pairs <= 0) continue;
    m_rate = info.rate;
    // A period copy runs to the first datagram after the boundary, so it is a
    // few ms more or less than the period; the next one starts with exactly
    // that datagram. Played back to back unchanged, consecutive files give
    // the stream as it came in (Uwe 2026-11-04): RTTY/JTTY text over a period
    // boundary stays whole. A second over the period is not a period copy.
    m_pairs = std::min(pairs, (info.period + 1) * info.rate);
    m_iq = b.mid(kHeader, 2 * m_pairs);
    m_pos = 0;
    m_fcenter = info.fcenterMHz;
    // Back at the level the input thread had when it was recorded (the 8-bit
    // copy is that times fac0, after the Scale dB gain): r*4 needs no cap,
    // which an i*2 stream took 8 dB and more off a built-in SDR's level
    // (Uwe 2026-11-06: the waterfall much darker than live).
    m_gain = fac0 > 0.0f ? 1.0f / (fac0 * m_inGain) : 1.0f;

    const qint64 rec = info.start.toMSecsSinceEpoch();
    const qint64 plays = rec + m_offsetMs;
    // The period right after the one just played: straight on, no silence,
    // unless the stream has drifted more than a second from the clock.
    const bool next = m_offsetMs >= 0 && rec == m_prevRecMs + qint64(info.period) * 1000
                      && std::fabs(plays - m_tMs) < 1000.0;
    // First file, a gap of more than a minute, or out of order: the next
    // even or odd period, as it was recorded (1 s ahead at least, for the
    // first one); whole minutes when two periods are no part of one. A
    // shorter gap is played as silence.
    if (!next && (m_offsetMs < 0 || plays < m_tMs - 500.0 || plays > m_tMs + 60000.0)) {
      const double lead = m_offsetMs < 0 ? 1000.0 : 0.0;
      const qint64 step = 60 % (2 * info.period) == 0 ? qint64(2 * info.period) * 1000 : 60000;
      m_offsetMs = qint64(std::ceil((m_tMs + lead - rec) / double(step))) * step;
    }
    m_prevRecMs = rec;
    const double startMs = next ? m_tMs : double(rec + m_offsetMs);
    m_silence = next ? 0 : std::max(0, int(std::lround((startMs - m_tMs) * m_rate / 1000.0)));
    m_loaded = true;
    emit playing(QFileInfo(path).fileName(), info.start,
                 QDateTime::fromMSecsSinceEpoch(qint64(startMs), Qt::UTC),
                 (info.start.toSecsSinceEpoch() / info.period) % 2 == 1);
    return true;
  }
}

int QmPlayer::pop(char* buf, int maxBytes)
{
  if (m_done) return 0;
  const double now = double(QDateTime::currentMSecsSinceEpoch());
  if (!m_started) { m_started = true; m_tMs = now; }
  if (!m_loaded && !loadNext()) {
    m_done = true;
    emit finished();
    return 0;
  }
  int n = std::min(kPairsPerDatagram, (maxBytes - 24) / 8);
  if (m_silence > 0) n = std::min(n, m_silence);
  else n = std::min(n, m_pairs - m_pos);
  if (n <= 0 || m_tMs + n * 1000.0 / m_rate > now) return 0;   // not due yet

  // The Linrad header (soundin.cpp's linradBuffer): centre, then nrx = -1
  // (one channel, r*4) at byte 22.
  std::memset(buf, 0, 24);
  const double cfreq = m_fcenter - m_fAdd;
  std::memcpy(buf, &cfreq, 8);
  buf[22] = char(-1);
  float* out = reinterpret_cast<float*>(buf + 24);
  if (m_silence > 0) {
    std::memset(out, 0, size_t(n) * 8);
    m_silence -= n;
  } else {
    m_audible.store(true, std::memory_order_relaxed);
    const qint8* in = reinterpret_cast<const qint8*>(m_iq.constData()) + 2 * m_pos;
    for (int i = 0; i < 2 * n; ++i) out[i] = in[i] * m_gain;
    m_pos += n;
    if (m_pos >= m_pairs) m_loaded = false;
  }
  m_tMs += n * 1000.0 / m_rate;
  return 24 + 8 * n;
}
