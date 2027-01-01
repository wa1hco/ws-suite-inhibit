// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// Playback of WS-MAP's wide-mode recordings (MainWindow::writeWidePeriod).
// The .qm files of a folder, from the chosen one on, are streamed into the
// input thread as Linrad r*4 datagrams in real time, at the level they were
// recorded at, so WS-MAP decodes and shows them exactly as a live stream.
//
// Playback runs a whole number of period pairs (or minutes) after the
// recording: a period recorded at hh:mm:45 plays at a wall-clock :15 or :45,
// so even and odd periods stay what they were and a transmission spread over
// several files plays whole. Consecutive periods follow each other untouched,
// as the stream came in (the recorder loses no sample between two periods); a
// gap of up to a minute between two files is played as silence, after a
// longer one playback waits for the next even or odd period again.
#ifndef QMPLAYER_H
#define QMPLAYER_H

#include <QByteArray>
#include <QDateTime>
#include <QObject>
#include <QString>
#include <QStringList>
#include <atomic>
#include <QMutex>

class QmPlayer : public QObject
{
  Q_OBJECT
public:
  struct Info {
    bool ok = false;          // a wide-mode recording
    int rate = 0;             // IQ rate, Hz
    int period = 0;           // s
    int modes = 0;            // MainWindow::wideModeBits() when recorded
    double fcenterMHz = 0.0;
    QDateTime start;          // UTC of the first sample
  };
  // The header of a wide-mode recording; ok = false for anything else (a
  // 60 s Q65 .qm, a .iq, an unreadable file).
  static Info probe(const QString& path);

  // files: played in this order. fAddMHz: what the input thread adds to the
  // datagrams' centre (the recording already has it in). scaleDb: the gain
  // the input thread applies (Settings Scale dB; the recording already has it).
  QmPlayer(const QStringList& files, double fAddMHz, int scaleDb, QObject* parent = nullptr);

  // Input thread: the next datagram once its last sample is due, its size,
  // or 0. After the last file, finished() and 0 from then on.
  int pop(char* buf, int maxBytes);
  // True from the first real (non-silence) sample on; any thread.
  bool audible() const { return m_audible.load(std::memory_order_relaxed); }

  // GUI thread: queue more files behind the ones playing. False if the
  // player has already run out of files (then a new start is needed).
  bool append(const QStringList& files);
  QString lastFile() const;          // the last file queued

signals:
  // playsAt: when its first sample goes out (silence until then); odd: it
  // was recorded in an odd period.
  void playing(const QString& file, const QDateTime& recorded, const QDateTime& playsAt, bool odd);
  void finished();

private:
  bool loadNext();
  std::atomic<bool> m_audible {false};
  mutable QMutex m_mutex;     // guards m_files and m_next

  QStringList m_files;
  int m_next = 0;
  double m_fAdd = 0.0;
  float m_inGain = 1.0f;      // the input thread's Scale dB gain
  std::atomic<bool> m_done {false};

  // The stream: the wall-clock time (ms) of the next sample to go out.
  bool m_started = false;
  double m_tMs = 0.0;
  qint64 m_offsetMs = -1;     // playback - recording, whole period pairs; -1 = not yet set
  qint64 m_prevRecMs = 0;     // recording start of the file played last
  int m_rate = 0;

  // The file being played
  bool m_loaded = false;
  QByteArray m_iq;            // 8-bit I/Q pairs
  float m_gain = 1.0f;        // to the live level (1 / fac0 / m_inGain)
  double m_fcenter = 0.0;
  int m_pairs = 0, m_pos = 0;
  int m_silence = 0;          // zero pairs still to go before the file
};

#endif // QMPLAYER_H
