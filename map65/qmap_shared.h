#ifndef QMAP_SHARED_H
#define QMAP_SHARED_H

#include <QtGlobal>   // qint64

// Layout of the "mem_qmap"[_N] shared-memory segment that WSJT-X polls for
// click-to-work. This is a plain-C++ MIRROR of WSJT-X's `qmapcom`
// (widgets/mainwindow.cpp) and QMAP's Fortran-COMMON `decodes_`
// (qmap/commons.h) -- the three MUST stay byte-for-byte identical up to and
// including click_start_qso. MAP65 is NOT the decode source, so it only
// writes the click_* fields; the decode-payload fields exist purely to place
// click_seq at the same offset every client agrees on.
//
// The reverse-channel fields (dxcall_seq/dxcall) are APPENDED after the
// original layout on purpose: QMAP never reads or writes past
// click_start_qso, so extending the tail leaves the existing QMAP<->WSJT-X
// contract untouched. Only WSJT-X (writer) and MAP65 (reader) use them.
struct QmapShared {
  int    ndecodes;
  int    ncand;
  int    nQDecoderDone;
  int    nWDecoderBusy;
  int    nWTransmitting;
  int    kHzRequested;
  char   result[50][72];
  // Click-to-work (MAP65 -> WSJT-X). MAP65 fills these and bumps click_seq;
  // WSJT-X edge-detects click_seq each tick and acts on the click.
  int    click_seq;
  char   click_callsign[16];
  qint64 click_rf_hz;          // absolute Hz, so WSJT-X derives its own audio offset
  int    click_even_period;
  char   click_grid[8];
  char   click_mode[8];        // Q65 sub-mode designator ("60A"); empty for JT65
  int    click_start_qso;      // 1 = double-click: also enable Tx in WSJT-X
  // Reverse channel (WSJT-X -> MAP65): WSJT-X writes its current DX Call and
  // Grid here and bumps dxcall_seq whenever either changes, so MAP65 can
  // mirror both.
  int    dxcall_seq;
  char   dxcall[16];
  char   dxgrid[8];
  // Click extension, mirrored from WSJT-X's qmapcom (WS-MAP's QmapClickExt).
  // Valid only while click_ext_seq == click_seq, so the ordinary clicks above
  // (which leave it alone) are never read as extended ones. MAP65 writes only
  // kind 3: a waterfall double-click, tune only -- click_rf_hz is then the
  // station's sync-tone RF (tone 0, JT65 and Q65 alike), no call, no mode,
  // and WSJT-X puts it on its own mode's nominal audio frequency. An older
  // WSJT-X knows only kinds 1/2 and ignores a call-less click.
  int    click_ext_seq;
  int    click_kind;
  int    click_offset_hz;
  int    click_fox;
  // WS's dial and FlexRadio slice for WS-MAP (EME65 only keeps the offsets).
  int    dial_khz;
  char   flex_slice[32];
  // DX extension: valid while dx_ext_seq == dxcall_seq (an older WS never
  // writes it). A DX Call WS sets then comes over with its mode and Tx
  // period, so EME65 can work the station (OK1DIX).
  int    dx_ext_seq;
  int    dx_tx_first;          // WS's "Tx even/1st"
  char   dx_mode[8];           // WS's mode, "JT65", "Q65", ...
  // Link check: each side writes its clock (seconds since the epoch, low 31
  // bits) every second, so the other one knows it is there (OK1DIX).
  int    ws_alive;
  int    eme65_alive;
};
static constexpr int kQmapClickTuneOnly = 3;

// Separate segment "mem_qmap_fwd"[_N] carrying MAP65's full decode stream to
// WSJT-X for processMessage(). Kept out of QmapShared because forwarding every
// decode needs an array that would blow the 4096-byte mem_qmap segment (and
// break QMAP). Each entry is a ready-to-parse WSJT-X DecodedText line
// ("HHMMSS -SS  D.d FFFF M  MESSAGE", # = JT65 / @ = Q65). write_seq is a
// monotonic total-written counter; a reader tracks its own last_read_seq and
// consumes lines[write_seq % QMAPFWD_CAP], skipping the tail on overrun. Layout
// hand-mirrored in widgets/mainwindow.cpp (struct QmapFwd).
static constexpr int QMAPFWD_CAP  = 64;
static constexpr int QMAPFWD_LINE = 96;
struct QmapFwd {
  int  write_seq;
  char lines[QMAPFWD_CAP][QMAPFWD_LINE];
};

// Separate segment "mem_eme65_list"[_N]: EVERY decode EME65 makes, for WS's
// Active Stations list (WS-MAP's FT8-wide ring does the same for its decodes).
// mem_qmap_fwd above only carries what the QSO sequencer needs, without a
// real frequency. Line: "HHMMSS SNR DT DIAL_HZ MODE MESSAGE", e.g.
//   "213400 -23  0.0 144117730 JT65B CQ DL3WDG JO62"
// DIAL_HZ is WS's dial for the station (what a click in EME65 sends: the
// station on 1270 Hz in JT65, 1500 Hz in Q65); MODE is the click's mode
// designator ("JT65B", "60A"). Single writer (EME65): a slot is filled, then
// write_seq is bumped behind a release fence, so the reader takes no lock.
// Layout hand-mirrored in widgets/mainwindow.cpp (struct Eme65List).
static constexpr int EME65LIST_CAP  = 256;
static constexpr int EME65LIST_LINE = 96;
struct Eme65List {
  int  write_seq;
  char lines[EME65LIST_CAP][EME65LIST_LINE];
};

#endif // QMAP_SHARED_H
