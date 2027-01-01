# WS-MAP User Guide - open questions (2026-11)

Questions that came up while writing the guide from the source (nightly
7d8507e). Each one is marked in the .adoc with a `// CHECK:` comment;
the guide currently describes what the code does.

1. **Wide window "max. 48 kHz" vs. 5-250 kHz.**
   The Mode menu says "FT8 wide (max. 48 kHz)" / "FT4 wide (max. 48 kHz)"
   (qmap/mainwindow.ui:1122 and the FT4 item) and About says "up to 48 kHz
   bandwidth" (qmap/about.cpp:18), but *FT8 wide settings > Window width*
   accepts 5-250 kHz (qmap/mainwindow.cpp:3940). Is 48 kHz a maximum or the
   default? The guide says "default 48 kHz".
   (en/wide-modes.adoc, CHECK after the mode table)

2. **FT8 wide settings window title.** The dialog is titled "terrestrial
   mode" (qmap/mainwindow.cpp:3919), the menu item "FT8 wide settings...".
   Intended? (en/wide-modes.adoc, section FT8 wide settings)

3. **Delete all *.iq and *.qm files in SaveDir misses the wide-mode
   recordings.** Only names with 11 characters before the extension are
   deleted (qmap/mainwindow.cpp:2511-2514), i.e. the Q65 files
   `yyMMdd_hhmm.qm`. The wide-mode files `yyMMdd_hhmmss.qm` (13 characters)
   stay. Bug or intended? (en/recordings.adoc, end)

4. **Decode button in FT2/JTTY/RTTY-only wide mode.** `decode()` returns
   with "decoding runs automatically" only when FT8 or FT4 wide is on
   (qmap/mainwindow.cpp:2583). With only FT2, JTTY or RTTY wide on, Decode
   runs a Q65 decode of the 15 s buffer. Intended?
   (en/main-window.adoc, Controls table)

5. **Right-click red Tx marker.** A right-click in the Wide Graph moves a
   red "Tx" tick (qmap/plotter.cpp:694-699); nothing else reads it. Keep it
   in the guide (it is documented as a marker only), or is it a QMAP
   leftover to remove? (en/wide-graph.adoc, Mouse and keys in Q65)

6. **Status bar "Receiving I1 / F1 / I2 / F2 / S1 / S2".** What do these
   codes tell the user (qmap/mainwindow.cpp:3341-3354)? The guide mentions
   only "Receiving" and "Receiving Nil". (en/main-window.adoc, end)

7. **Fcal sign.** The decoder subtracts Fcal from Frx
   (qmap/libqmap/q65b.f90:174) and the Wide Graph shifts by it. Is "a
   receiver that shows stations 20 Hz too high needs Fcal = +20" correct?
   The guide currently gives no sign. (en/settings.adoc, Station tab)

8. **all_qmap.txt of instance 1.** Q65 decodes go to
   `instance-1\all_qmap.txt` (the Fortran opens it relative to the work
   folder, qmap/libqmap/ftninit.f90:15), the wide-mode decodes of instance 1
   to the data folder's `all_qmap.txt` (qmap/mainwindow.cpp:116-121).
   Instances 2-4 have both in their instance folder. Intended? The guide
   describes it as it is. (en/files.adoc)

9. **RTTY stations in the Band Map.** In the 1-, 2- and 3-column layouts
   RTTY entries fall into the first (FT8) column
   (qmap/bandmap.cpp:213-219); only "One column per mode" gives them their
   own. Intended? (en/other-windows.adoc, Band Map)

10. **FlexRadio own panadapter without SmartSDR / WS on the radio.**
    WS-MAP owns no slice (qmap/flexinput.cpp:214) and the Frequency menu is
    off for the FlexRadio (qmap/mainwindow.cpp:554), so with nothing else
    on the radio the panadapter stays on its startup band and an Antenna
    Genius connects no antenna. A fix exists on the development branch
    (WS-MAP takes a slice of its own and the Frequency menu drives it).
    Bring it to nightly, or document the limitation?
    (en/iq-inputs.adoc, FlexRadio)

11. **Help menu.** Help still opens K1JT's "Quick-Start Guide to WSJT-X 2.7
    and QMAP" (qmap/mainwindow.cpp:3442) and has no entry for this guide.
    Add *Help > User Guide* opening `wsmap-main_<lang>.html`, and build
    doc/wsmap_guide in doc/CMakeLists.txt like ws_guide? (en/menus.adoc,
    Help)

12. **German UI labels.** translations/ws_de.ts has no WS-MAP (qmap/,
    flexradio/) strings, so the German guide keeps all WS-MAP labels in
    English. Only the WS labels it mentions (Decode menu, Active Stations)
    are taken from ws_de.ts. Are WS-MAP translations planned?

## Answers (Uwe, 2026-11-15) and status

| # | Answer | Status |
|---|---|---|
| 1 | Stream up to 256 kHz, decoding in a 48 kHz window: leave as is | Window width box now 5-48 kHz (c1949eb, Uwe); guide done |
| 2 | Dialog title back to "FT8 wide settings" | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 3 | Delete the wide-mode .qm files too | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 4 | FT2, JTTY and RTTY wide must work without FT8 wide | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 5 | Red Tx marker: not worth fixing | guide unchanged, CHECK removed |
| 6 | Not known | guide done from the code (I1/F1/S1, two-pol codes not decoded) |
| 7 | Say nothing about the Fcal sign unless known (question to Andreas) | sign not mentioned, CHECK removed |
| 8 | Either way; data folder easier for single-instance users | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 9 | RTTY with FT2 in the 2- and 3-column layouts, header "FT2/RTTY" | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 10 | Question for Andreas | in nightly since b0bb57b (own slice, Frequency menu): guide done |
| 11 | Help menu done by Uwe (64a14f9) | guide done, menu-Help.png re-rendered |
| 12 | WS-MAP translations later, not for v3.3.0 | guide unchanged |
