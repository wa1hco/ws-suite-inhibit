// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// What the radio panel shows, as one snapshot: the input builds it on the
// driver's thread from FlexRadioDevice's getters and hands it to the panel on
// the GUI thread. Plain data, C++11, no driver types, so the panel and its
// window need not see the driver.
#ifndef FLEXPANELSTATE_H
#define FLEXPANELSTATE_H

#include <QMetaType>
#include <QString>
#include <QStringList>

struct FlexPanelState
{
  // Radio and connection
  bool    connected = false;   // a radio is open and streaming to us
  QString model;               // "FLEX-8600"
  QString nickname;            // "Garage"
  QString connection;          // "Attached to SmartSDR", "Own panadapter", "Connecting"
  bool    iqMissing = false;   // no IQ for a few seconds
  bool    iqTaken = false;     // ... because another program opened our DAX IQ channel
  int     daxIq = 0;

  // The followed slice
  QString sliceLetter;         // "A"
  QString sliceMode;           // "DIGU"
  quint64 sliceHz = 0;
  bool    sliceTx = false;     // it is the TX slice
  QString txSliceLetter;       // the radio's TX slice, when it is another one
  QString rxAnt, txAnt;
  QStringList txAnts;
  // The slice's receive filter, Hz from the dial; both 0 = the panel shows no
  // Filter box (WS-MAP and EME65 take IQ, no slice filter in it).
  int     filterLo = 0, filterHi = 0;

  // Two receivers on the radio's two SCUs (EME65's H and V): a line each,
  // and how they were last lined up. Empty = not shown.
  QString receivers;

  // What the panel may change (step 2), as the input allows it: the dial
  // (the receivers' center: EME65 with panadapters of its own), and a fresh
  // H/V calibration. `notice` is the answer to the last request -- a refusal
  // in red, or what was done -- shown in the status line for a while.
  quint64 dialHz = 0;
  bool    dialEditable = false;
  // Step 2: antenna, power, Tune, PG XL / TG XL work from the panel. WS's own
  // FlexRadio rig sets it; WS-MAP and EME65 leave their panels read-only.
  bool    controlsEditable = false;
  // Which slice the input drives, where it can choose (WS's FlexRadio rig):
  // one entry per slice of the GUI clients (SmartSDR) plus WS's own; keys
  // "own", "tx@<station>", "<letter>@<station>". `waiting`: the chosen
  // station or slice is gone - the panel offers "Create WS slice".
  QStringList sliceChoices, sliceChoiceKeys;
  QString sliceChoiceKey;
  bool    waiting = false;
  // The slice WS's rig works now, "<letter>@<station>" ("A@RYZEN", its own
  // "A@WS"); empty while it has none. WS hands it to WS-MAP, which then
  // streams that slice's panadapter.
  QString wsSlice;
  // The radio's other receiver(s), read-only: "SmartSDR (RYZEN) slice A
  // 7.074 · ANT2"; the Radio window adds the other AG port.
  QStringList otherReceivers;
  bool    canCalibrate = false;
  QString notice;
  bool    noticeRefused = false;

  // One row per receiver (EME65's H and V): its RF gain (the panadapter's
  // preamp, in the radio's steps) and its IQ level. Shown only when the
  // input sets receiverRows; WS-MAP does not.
  bool    receiverRows = false;
  bool    hasV = false;
  QString vNote;          // why there is no V, for its greyed row: "one SCU", "Xpol off"
  bool    gainEditable = false;
  int     gainLo = 0, gainHi = 0, gainStep = 0;   // step 0 = the radio has not said
  bool    gainKnownH = false, gainKnownV = false;
  int     gainH = 0, gainV = 0;                   // dB
  float   levelH = -200.0f, levelV = -200.0f;     // dBFS of the IQ, -200 = none

  // Transmit (whole radio)
  bool    txAllowed = false;
  QString interlockState, interlockReason;
  bool    tuning = false;
  int     rfPower = -1, tunePower = -1;   // percent, -1 = not reported yet
  float   fwdW = 0.0f, swr = 1.0f, paTempC = 0.0f, volts = 0.0f, paAmps = 0.0f;
  float   alcDbfs = -120.0f;              // the radio's ALC meter in dBFS; -120 = no ALC action

  // Power Genius XL / Tuner Genius XL
  bool    ampPresent = false;
  QString ampModel, ampState;
  bool    ampMetered = false;            // its meters are in (PG XL)
  float   ampFwdW = 0.0f, ampSwr = 1.0f, ampDriveW = 0.0f, ampTempC = 0.0f;
  bool    tunerMetered = false;          // TG XL meters
  float   tunerFwdW = 0.0f, tunerSwr = 1.0f;
  bool    tunerPresent = false, tunerOperate = false, tunerBypass = false, tunerTuning = false;
};

Q_DECLARE_METATYPE(FlexPanelState)

#endif // FLEXPANELSTATE_H
