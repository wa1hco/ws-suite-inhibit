// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// WS-MAP's built-in RTL-SDR input. The dongle captures at 960 kHz (1.024 MHz for
// a 128 or 256 kHz window) with its LO
// parked below the decode window, so the DC spike and its image stay out of it;
// an NCO + FIR decimator cuts the window out at 192 kHz and packs it into
// exactly the Linrad datagrams the SDR bridges send, which SoundInThread takes
// in-process instead of from a UDP socket.
//
// The window follows WS's dial (WS writes it into mem_qmap; a dongle knows no
// dial) by the band rule of ../flexradio/FlexBands.h: band start + rate/2,
// else the dial. HF direct sampling (Q branch) switches itself on below 25 MHz
// when allowed.
//
// librtlsdr is loaded at run time, not linked: WS-MAP builds without it, and
// the input is offered only where the library and a dongle are found.
#ifndef RTLINPUT_H
#define RTLINPUT_H

#include <QList>
#include <QObject>
#include <QString>

class RtlInput : public QObject
{
  Q_OBJECT
public:
  // One dongle for the Setup dialog's input list.
  struct Dongle {
    int     index;      // librtlsdr device index
    QString serial;     // USB serial, the key the setting is stored under
    QString label;      // "Nooelec NESDR SMArt v5  SN 57427634"
  };
  // Empty when librtlsdr could be loaded, else why not.
  static QString libraryProblem();
  static QList<Dongle> dongles();
  // The tuner gains offered in Setup (tenths of a dB, R820T steps).
  static QList<int> gainSteps();

  // outRate / pairs: the window's rate and I/Q pairs per datagram, see
  // SdrWindow (EME65: 96000 or 192000, 348).
  explicit RtlInput(QObject* parent = nullptr, int outRate = 192000, int pairs = 1024);
  ~RtlInput() override;

  // Open the dongle with this serial (empty = the first one) and stream.
  // gainTenthsDb < 0 = tuner AGC. startDialHz = where to begin until WS's
  // dial is known. Returns at once; retries every 5 s while it cannot open.
  // ppm: frequency correction, + when the dongle shows stations too low.
  void start(const QString& serial, int gainTenthsDb, bool directSamplingAuto,
             quint64 startDialHz, double ppm = 0.0);

  // WS's dial (Hz), from any thread. Moves the window by the band rule.
  void setDial(quint64 hz);

  // Any thread: the window's center exactly here (EME65's Wide Graph center),
  // no band rule; from then on setDial() is ignored.
  void setCenter(quint64 hz);

  // Any thread, at once: the window's output level in dB (0 dB = the dongle's
  // full scale at the datagrams' full scale). Without it the bridges' +20 dB
  // is used, right for WS-MAP's HF direct sampling; at VHF the tuner's noise
  // alone would clip with it (EME65 wants its noise floor near 20 dB).
  void setLevelDb(double db);

  // Before start(): power a preamp over the coax (the bias-tee of RTL-SDR
  // Blog V3/V4 and others). Not called = left as the dongle is.
  void setBiasTee(bool on);

  // Any thread: copy the oldest pending Linrad datagram into buf and return
  // its size in bytes, or 0 when none is waiting.
  int pop(char* buf, int maxBytes);

signals:
  void status(const QString& text);       // one line for the status bar / log
  void deviceChanged(const QString& name); // e.g. 'Nooelec NESDR SMArt v5' (empty while closed)

private:
  struct Impl;
  Impl* d;
};

#endif // RTLINPUT_H
