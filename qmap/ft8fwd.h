#ifndef FT8FWD_H
#define FT8FWD_H

// Shared-memory ring carrying QMAP's FT8-wide decodes to WSJT-X.
//
// Separate from "mem_qmap" (4096 bytes, 50 result lines) because a 48 kHz FT8
// window can produce more than a hundred decodes per 15 s period, and from
// "mem_qmap_fwd" (MAP65's DX-Call-filtered stream, 64 lines, consumed by the
// QSO sequencer) because these lines feed the Active Stations table and
// PSK Reporter, not processMessage.  Same write_seq convention as QmapFwd: a
// monotonic total-written counter; the reader keeps last_read_seq and takes
// lines[seq % QMAPFT8_CAP], skipping the oldest on overrun.
//
// Line: "HHMMSS SNR DT RF_HZ FT8 MESSAGE", e.g.
//       "133015 -12  0.1 144177000 FT8 CQ SM4GGC JO79"
// HHMMSS is the period start; RF_HZ the decoded signal's absolute RF.
//
// Key: "mem_qmap_ft8" for instance 1, "mem_qmap_ft8_N" for instances 2..4.
// Layout hand-mirrored in widgets/mainwindow.cpp (struct QmapFt8Fwd).

static constexpr int QMAPFT8_CAP  = 512;
static constexpr int QMAPFT8_LINE = 96;
struct QmapFt8Fwd {
  int  write_seq;
  char lines[QMAPFT8_CAP][QMAPFT8_LINE];
};

#endif // FT8FWD_H
