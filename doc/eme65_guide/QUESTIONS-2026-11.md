# EME65 User Guide: open questions (2026-11)

Points found while writing the guide from the code at nightly 7d8507e.
Each is marked `// CHECK:` in the English guide (and the German copy).
The guide describes the code as it is; please say which behavior is
intended, then the guide (or the code) can be adjusted.

1. **Clicks reaching WS with "Double-click keys WS" off**
   - Guide: en/ws-link.adoc:45
   - Code: map65/mainwindow.cpp:4379 (`relayClickToWsjtx` sends only when
     `(ms-m_msErase)<500 or m_txViaWsjtx`), and the double-click early
     returns at mainwindow.cpp:3859, 3932, 3995, 4458.
   - With "Double-click keys WS" off, a single click never reaches WS, and a
     double-click reaches WS only when View > "Double-clicking activates
     Enable Tx" is on (it then also switches on EME65's own Enable Tx). With
     both off, nothing is relayed to WS except the forwarded decode line.
     Intended?

2. **Two EME65 instances share eme65.ini**
   - Guide: en/ws-link.adoc:115
   - Code: map65/main.cpp (only `--open`), mainwindow.cpp:210
     (`map65SettingsFile`: one `eme65.ini` in the data dir), Instance ID
     and UDPport in [Common].
   - How should users run two EME65 (e.g. 144 and 432 MHz receivers) with
     different Instance IDs and UDP ports? Is a `--rig-name`/`--config`
     option planned?

3. **Log QSO "mode" field**
   - Guide: en/main-window.adoc:27
   - Code: map65/mainwindow.cpp:4807 takes `lab5->text()`; after the first
     decode lab5 shows the number of decodes (mainwindow.cpp:1116), not
     the JT65 submode. So wsjt.log gets a number in the mode column.
     Intended?

4. **Unused Settings fields "ID Interval (min)" and "DXCC"**
   - Guide: en/settings.adoc:20 and :30
   - Code: `m_idInt` is read only in a K1JT test path
     (mainwindow.cpp:2842, 2894); `m_dxccPfx` is saved/restored but never
     used (mainwindow.cpp:1542, 1681). The guide says "Kept from MAP65;
     EME65 does not use it." Remove the fields?

5. **Colors tab: "Color Selector" button does nothing**
   - Guide: en/settings.adoc:137
   - Code: map65/devsetup.cpp:968-973 opens QColorDialog and discards the
     result. Remove the button, or make it set a color?

6. **Help menu**
   - Guide: en/menus.adoc:289
   - Code: mainwindow.cpp:2735 (F1 opens K1JT's MAP65_Users_Guide.pdf);
     "Keyboard shortcuts", "Special mouse commands" and "Available
     suffixes and add-on-prefixes" show "Not yet implemented."
     (mainwindow.cpp:3029-3042); "No shorthand decodes if Tx1" in the
     Decode menu likewise (mainwindow.cpp:2982).
   - Should Help get an "EME65 User Guide" item for this guide (as WS's
     Help > User Guide), and the stub items be removed?

7. **Find Delta Phi with Q65**
   - Guide: en/inputs.adoc:241
   - Code: the dPhi fit runs in the JT65 path (map65/libm65/afc65b.f90:39,
     getdphi.f90). The guide says it needs a JT65 signal at the QSO
     frequency. Correct, or does a Q65 signal work too?

Not marked in the guide (no user-visible text depends on it):

8. **PSK Reporter spots from recordings**
   - Code: map65/messages.cpp:458 `sendPSKReporterData` has no disk-mode
     check, while LiveCQ sends recordings only to livecq.n6nu.org, flagged
     (messages.cpp:314). So playing back a recording spots its CQs to PSK
     Reporter as if they were live. Intended?

## Answers (Uwe, 2026-11-15) and status

| # | Answer | Status |
|---|---|---|
| 1 | Leave the click relay as it is | guide unchanged, CHECK removed |
| 2 | Two instances not supported; do not mention | guide done (note and question removed) |
| 3 | Leave Log QSO as it is, do not dwell on it | "mode" no longer listed |
| 4 | Keep the unused fields | guide unchanged, CHECKs removed |
| 5 | Color Selector: bug; select an RGB box of a row, pick, OK writes it there (check old MAP65 first) | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 6 | Help menu done by Uwe (64a14f9) | guide done, menu-Help.png re-rendered |
| 7 | Question for Andreas | code: the dPhi fit runs only in the JT65 path; guide unchanged, CHECK removed |
| 8 | Never spot recordings to PSK Reporter | done: nightly 855ddb9, qt6 1adbdf0; guide done |
