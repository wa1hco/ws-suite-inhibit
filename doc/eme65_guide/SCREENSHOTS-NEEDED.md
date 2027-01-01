# EME65 User Guide: real screenshots still needed

**Status 2026-11-15:** `EME65.png` (Uwe: playback of a 20-station JT65B recording with
Wide Graph, Astronomical Data, Messages and main window) is at the top of the Main
window chapter in place of `EME65-main.png` (en + de). `menu-Help.png` re-rendered
from nightly 64a14f9. The single-window shots below are still wanted.


The Settings tabs, the menus and the Tx Tune window are rendered from the
.ui forms by `tools/eme65-guide-shots.cpp` (see README.txt). The windows
below are painted by code at run time and need real screenshots of a
running EME65. Each one has a commented-out `image::` line in the guide
(`// SCREENSHOT: ...`); put the file into `en/images/` under the name
given, then remove the `// SCREENSHOT: ` prefix (en and de).

Take them on Windows with the default style, monitoring a real band or a
recording with several stations (File > Open, e.g. a busy 2 m JT65/Q65
minute), callsign and grid of the station that took the shots, not a
third party's. Width about 1000 px for the large windows.

| File | Where in the guide | What it should show |
|---|---|---|
| `EME65-main.png` | en/main-window.adoc, top of "Main window" | The main window after a decode: a few JT65 (`#`) and Q65 (`:`) lines in the upper pane, DX Call/DX Grid filled, Tx1-Tx6 generated, the status bar with "Receiving I1" (or I2 with Xpol), QSO Freq, Rx noise, mode fields and sample rate. NB and Tol visible. |
| `EME65-widegraph.png` | en/wide-graph.adoc, top of "Wide Graph" | The Wide Graph with signals in the upper waterfall, callsign labels on (JT65 cyan, Q65 yellow, one red DX Call label, one CQ with green background), the green QSO tick, the zoomed lower waterfall, and the full control row (Offset, Span, N Avg, Gain, Zero, Auto Zero, 2D Spectrum, Lock Tx=Rx Freq, Force Center Freq, Set Rx Freq, Show callsigns, x TR, Clear). Not zoomed (title "Wide Graph"). |
| `EME65-messages.png` | en/windows.adoc, "Messages" | The Messages window with 15-25 lines of mixed JT65 and Q65 decodes in the default "White on Blue" colors, showing at least two age colors; CQ Only / CQ* Only unchecked. Ideally with Xpol, so the Pol column and an H/V Tx polarization mark appear. |
| `EME65-bandmap.png` | en/windows.adoc, "Band Map" | The Band Map wide enough for two columns, several stations, some with `*` (not worked), two or more age colors. |
| `EME65-astro.png` | en/windows.adoc, "Astronomical Data" | The Astronomical Data window with a DX Grid set (so DxAz/DxEl/DxDop/MNR are filled), Pointing Tests unchecked. A second shot with Pointing Tests checked is optional. |
| `EME65-radio-panel.png` | en/windows.adoc, "Radio panel" | The Radio panel with the built-in FlexRadio input, Xpol on, own panadapters, on a two-SCU radio: the full layout (View > Compact radio panel off) showing the H and V receiver lines with a calibration result, the Frequency field, Calibrate H/V, H/V gain and IQ level rows. Optionally a second, compact shot. |

Optional, not referenced yet:

- `EME65-widegraph-zoom.png`: the Wide Graph zoomed (title "Wide Graph - view 20 kHz (decoding 60 kHz, Home = back)"), for the zoom note in "Mouse and keys".
- `EME65-radio-panel-norad.png`: the Radio panel with a non-FlexRadio input ("The input is not a FlexRadio ...").
