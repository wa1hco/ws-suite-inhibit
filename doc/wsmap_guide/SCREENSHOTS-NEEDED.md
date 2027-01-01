# WS-MAP User Guide - real screenshots still needed

**Status 2026-11-15:** `WS-MAP.png` (Uwe: 20 m with FT8/FT4/FT2/RTTY wide, Wide Graph,
RTTY + JTTY Chat, Band Map per mode, main window) is at the top of the Main window
chapter (en + de). The single-window shots below are still wanted for their chapters.
`menu-Help.png`, `settings-sdr-rtl.png` and `settings-sdr-sdrplay.png` re-rendered
from nightly 64a14f9.


The Settings tabs, the menus, the Wide Graph control row and the FT8 wide
settings dialog are rendered from the .ui forms by
`tools/wsmap-guide-shots.cpp` (see README.txt). The windows below show
live data and need real screenshots. Save them as PNG in `en/images/`
under the file name given, then add the `image::` line at the place named
(each place has a `// CHECK: no screenshot` comment today).

Take them on a real station with real decodes, default window colors,
light Windows theme, at 100 % display scaling. Crop to the window.
No personal data beyond callsigns on the air.

| File name | What it should show | Goes into |
|---|---|---|
| `wsmap-main-q65.png` | Main window in Q65 (Q65-60A or C on 1296 or 144 MHz, EME or tropo): decode list with a few Q65-60 and one Q65-30 line (yellow), a line with My Call highlighted, the dashed minute separator; status bar with Receiving, Rx level, Q65-60x, decoder time, IQ rate. | en/main-window.adoc, top of the chapter |
| `wsmap-main-ft8wide.png` | Main window with FT8 + FT4 wide on 20 m: grey period header lines, FT8 and FT4 lines with the *Mode* column, one light-red line (a selected DX call); status bar with "FT8+FT4 wide 48 kHz". | en/main-window.adoc, after the Decode list table |
| `wsmap-widegraph-q65.png` | Wide Graph in Q65: wide waterfall with callsign labels (one green CQ label, one red selected), the green QSO marker, the zoomed waterfall with DF marker and Tol bar, control row. | en/wide-graph.adoc, top of the chapter |
| `wsmap-widegraph-ft8wide.png` | Wide Graph in FT8/FT4 wide on 20 m, *View: decode window*, span about 30-50 kHz: segment brackets (FT8, FT4, FT2, JTTY, RTTY, DX) on the scale, many labels, ideally one orange Fox label. | en/wide-graph.adoc, section Callsigns and segments |
| `wsmap-bandmap.png` | Band Map on 20 m in *FT8 \| FT4 \| DX/JTTY* layout with headers and counts, green CQ entries, some faded entries, Retain and Clear. | en/other-windows.adoc, Band Map |
| `wsmap-jtty-chat.png` | JTTY Chat with *All channels, by time*, a message growing in place, the station list on the right. | en/other-windows.adoc, JTTY Chat and RTTY Chat |
| `wsmap-rtty-chat.png` | RTTY Chat (20 m, RTTY contest window on during a contest if possible): raw RTTY text, the Squelch box, the station list. | en/other-windows.adoc, JTTY Chat and RTTY Chat |
| `wsmap-astro.png` | Astro Data window, with *Pointing Tests* checked so its controls show. | en/other-windows.adoc, Astro Data |
| `wsmap-radio-flex-compact.png` | Radio panel, FlexRadio input, compact view (View > Compact radio panel on). | en/iq-inputs.adoc, Radio panel |
| `wsmap-radio-flex-full.png` | Radio panel, FlexRadio input, full view, with an Antenna Genius and (if available) PGXL/TGXL. Shows the read-only status line. | en/iq-inputs.adoc, Radio panel |
| `wsmap-radio-sdrplay.png` | Radio panel, SDRplay input, streaming: Gain group with LNA range, Level bar with RMS/peak. One more with the red *Overload* chip would be useful. | en/iq-inputs.adoc, Radio panel and SDRplay |
| `wsmap-playback-waiting.png` | Main window status bar during playback: cyan Monitor button, the red "waiting for the next full even/odd period" text. | en/recordings.adoc, Opening and playing back |
| `wsmap-sdr-input-list.png` | Settings > SDR setup with the *Input* list dropped down on a PC with a FlexRadio on the LAN, an RTL-SDR and an SDRplay (or a greyed entry with its reason). | en/iq-inputs.adoc, top of the chapter |

Not rendered from the forms, because they are built in code and only
make sense with data: the Band Map, the chat windows, the SDRplay Radio
panel. The FlexRadio panel forms (flexradio/FlexPanelCompact.ui,
FlexPanelFull.ui) could be rendered, but their sample texts would show
enabled controls that WS-MAP keeps read-only, so a real screenshot is
better.
