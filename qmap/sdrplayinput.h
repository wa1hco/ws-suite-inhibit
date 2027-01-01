// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// WS-MAP's built-in SDRplay input (RSP1A/1B/2/duo/dx). The RSP runs zero-IF at
// 3.84 MHz (4.096 for a 128 or 256 kHz window), decimated by 4 in the API to
// 960 kHz (1.024 MHz), with its LO parked below
// the decode window; SdrWindow cuts the window out at 192 kHz as for the
// RTL-SDR. The window follows WS's dial (mem_qmap) by the band rule.
//
// The SDRplay API is the user's own install: sdrplay_api.dll (libsdrplay_api)
// is loaded at run time, never shipped or linked, and its headers are taken
// from that install when WS-MAP is built. Built without them, or run without
// the API, the input is offered greyed out with the reason.
#ifndef SDRPLAYINPUT_H
#define SDRPLAYINPUT_H

#include <QList>
#include <QObject>
#include <QString>

class SdrplayInput : public QObject
{
  Q_OBJECT
public:
  struct Rsp {
    QString serial;     // the key the setting is stored under
    QString label;      // "RSPduo  SN 240504E334"
  };
  // Empty when the API could be loaded and opened, else why not.
  static QString apiProblem();
  static QList<Rsp> devices();

  // outRate / pairs: the window's rate and I/Q pairs per datagram, see
  // SdrWindow (EME65: 96000 or 192000, 348).
  explicit SdrplayInput(QObject* parent = nullptr, int outRate = 192000, int pairs = 1024);
  ~SdrplayInput() override;

  // Open the RSP with this serial (empty = the first one) and stream. agc =
  // the API's IF AGC; else ifGainReductionDb (20..59). lnaState 0..9, lowered
  // by itself where the band has fewer states. startDialHz = where to begin
  // until WS's dial is known. Returns at once; retries every 5 s.
  // ppm: frequency correction, + when the RSP shows stations too low.
  void start(const QString& serial, bool agc, int ifGainReductionDb, int lnaState,
             quint64 startDialHz, double ppm = 0.0);

  // WS's dial (Hz), from any thread. Moves the window by the band rule.
  void setDial(quint64 hz);

  // Any thread: the window's center exactly here (EME65's Wide Graph center),
  // no band rule; from then on setDial() is ignored.
  void setCenter(quint64 hz);

  // Any thread, at once: the window's output level in dB (0 dB = the RSP's
  // full scale at the datagrams' full scale). Without it the bridges' +20 dB.
  void setLevelDb(double db);

  // Before start(): an RSPduo's tuner, 1 (A, the default) or 2 (B; its bias-T
  // is the RSPduo's only one); other RSPs have one. And the bias-T that
  // powers a preamp over the coax (RSP1A/1B, RSP2, RSPduo tuner 2, RSPdx).
  // Not called = tuner 1, bias-T left as it is.
  void setTuner(int tuner);

  // True while this input has its RSP selected (the API then no longer lists
  // it, so Setup shows it from here as the one streaming now).
  bool isOpen() const;
  void setBiasTee(bool on);

  // Before start(): an RSPduo in dual-tuner mode, for EME65's H/V. H is the
  // tuner setTuner() names, V the other one, both on the same frequency; the
  // datagrams carry both (nrx=+2, see XpolWindow). Where dual-tuner mode is
  // not free (another program on one tuner) or the RSP is no RSPduo, the
  // input stays single and says so.
  void setDualTuner(bool on);

  // Any thread: the oldest pending Linrad datagram into buf, its size, or 0.
  int pop(char* buf, int maxBytes);

  // The gain, live (the Radio panel, Settings). lnaState is lowered by itself
  // to the highest state the RSP has at its frequency; gainApplied says what
  // it got. While the RSP is closed this only sets what the next open uses.
  void setGain(bool agc, int ifGainReductionDb, int lnaState);
  // GUI thread, every GUI tick: whether our own transmitter is on (WS keyed,
  // or EME65 transmitting). With the AGC on, its gain is frozen at what it
  // was half a second before the transmission, and the AGC resumes from
  // there 1 s after it ends (the sequencer's relays settle first). Without
  // the hold the transmitter drives the AGC to full gain reduction, and it
  // takes a long time to come back. With a fixed gain this does nothing.
  void setTransmitting(bool tx);

  // What the Radio panel shows, since the last call (GUI thread, a few times
  // a second). Levels are of the whole 960 kHz stream the window is cut from,
  // in dB below 16-bit full scale; the gains are the API's own report.
  struct Meter {
    bool   streaming = false;
    bool   valid = false;           // samples arrived since the last call
    double rmsDbfs = -200.0;
    double peakDbfs = -200.0;
    bool   overload = false;        // the API reports an overload now
    bool   overloadSeen = false;    // ... or did since the last call
    int    grDb = -1;               // IF gain reduction in use (moves with the AGC), -1 = no report yet
    int    lnaGrDb = -1;            // the LNA state's gain reduction (dB)
    double systemGainDb = 0.0;      // the API's total gain figure
  };
  Meter takeMeter();

  // LNA states the RSP model has at rfHz (state 0 .. count-1): the API's gain
  // tables, 50 ohm ports.
  static int lnaStates(int hwVer, double rfHz);

signals:
  void status(const QString& text);
  void deviceChanged(const QString& name);   // e.g. 'RSPduo  SN 240504E334' (empty while closed)
  // Where the RSP listens: the window's center and the LO (RSP frequencies,
  // before any transverter).
  void tuned(quint64 windowCentreHz, quint64 loHz);
  // The gain the RSP runs at, and how many LNA states it has here.
  void gainApplied(bool agc, int ifGainReductionDb, int lnaState, int lnaStates);

private:
  struct Impl;
  Impl* d;
};

#endif // SDRPLAYINPUT_H
