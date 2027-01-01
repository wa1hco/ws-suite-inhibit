# WS User Guide 2026-11: open questions for Uwe

Questions that came up while bringing the guide up to date with nightly
7d8507e (everything since the guide update of 2026-10-22). Each one is
also marked `// CHECK:` in the English guide where it matters. The guide
describes the code as it is; please say which behavior is intended.

## Keyboard modes (JTTY, RTTY, PSK, CW)

1. **Lower case in PSK and CW.** The *Lower case* box is shown in JTTY only
   (widgets/mainwindow_jtty.cpp:2660), but `execute_psk_tx` and
   `execute_cw_tx` still lower-case the Tx text when it is checked
   (widgets/mainwindow_jtty.cpp:1069 and :1238), and `psk_decode` lower-cases
   the display (:986). Someone who checked it in JTTY then sends PSK in lower
   case without seeing why, and in CW the prosigns `<SK>`, `<AR>` ... become
   `<sk>` and are no longer found in the encode map (sent as plain letters).
   Ignore the box outside JTTY?

2. **PSK always shows the time.** `psk_decode` puts the UTC time in front of
   every line whether *Include Time* is checked or not
   (widgets/mainwindow_jtty.cpp:987-988), while the headings follow the box.
   Intended?

3. **"Call Next" box.** The JTTY page has a *Call Next* label and an edit box
   (widgets/mainwindow.ui:4549-4559, `lineEdit`) that no code reads; `%Q`
   gives the DX Call. Not documented in the guide. Remove it, or wire it to
   `%Q`?

4. **Waterfall double-click in CW.** `jttyDecodeAgainAt()` has a CW branch
   (widgets/mainwindow_jtty.cpp:1949, "waterfall picks as a whole"), but
   `CPlotter::mouseDoubleClickEvent` sends the time-based pick only in JTTY
   and RTTY (widgets/plotter.cpp:1169). In CW and PSK a double-click falls
   through to `freezeDecode` and decodes the whole period again. The guide
   says so. Should CW (and PSK) get the time-based pick too?

5. **RTTY squelch 0.** The spin box goes from 0 to 30 dB, but
   `RttyMultiDemod::setSquelch` ignores values <= 0 and keeps the previous
   threshold (lib/rtty/rtty_multi_demod.cpp:82-85; initial value 10 dB,
   lib/rtty/rtty_multi_demod.hpp:95). So 0 does not switch the RTTY squelch
   off, unlike PSK (0 = off). Range 1-30, or make 0 = off?

6. **N1MM in RTTY.** `handleMmttyTxString` encodes a tagged N1MM message as
   JTTY atoms and sends it with `execute_jtty_tones` in any conversational
   mode (widgets/mainwindow_jtty.cpp:2149-2160), so in RTTY a tagged message
   would go out as JTTY tones. Plain text goes through `execute_jtty_tx` and
   is RTTY. Does N1MM's MMTTY link need to work in RTTY? The guide mentions
   N1MM for JTTY only.

7. **CW speed setting stored twice.** `on_comboBoxSubmode_currentIndexChanged`
   and `doubleClickOnCall` write `CW_WPM` / `CW_Submode` with no settings
   group open, `writeJttySettings` writes them in group `MainWindow`, and
   `updateConversationalSubmodeControls` reads the top-level one
   (widgets/mainwindow_jtty.cpp:2735, :2789, :2355). Also two stray lines
   read `CW_WPM` / `CW_Submode` in the middle of `sendJttyFunctionKey`
   (widgets/mainwindow_jtty.cpp:2001-2002). Harmless, but probably not meant.

8. **Saving .wav in the keyboard modes.** `completeJttyTxEnqueue` calls
   `jtty_save_wav()` for every accepted Tx message when *Save all* or *Save
   decoded* is on (widgets/mainwindow_jtty.cpp:1664-1666), in addition to the
   save at the end of each 3-minute period (widgets/mainwindow.cpp, dataSink).
   The guide says "at the end of every period and when you start to
   transmit". Correct?

## Main window

9. **Log QSO flash on View > Contest log.** The cyan flash of *Log QSO* is in
   `acceptQSO` (widgets/mainwindow.cpp:12981) and also in
   `on_contest_log_action_triggered` (widgets/mainwindow.cpp:5548), so opening
   the Contest log window flashes the button too. The second copy looks
   accidental.

10. **DX Call passes the filters, but not all of them.** The DX Call now
    passes Blacklist, Whitelist, territories, continents, worked before on
    band and *CQ only*, but not *Hide stations worked today or yesterday* and
    *Hide stations from Ignore List* (widgets/mainwindow.cpp:3470-3471 and
    :7869-7870). The guide says so. Intended?

11. **Help > Special mouse commands** (widgets/mainwindow.cpp:5893 ff.) does
    not list the right-clicks on *JTTY* (RTTY), *PSK* (CW), *MSK* (FSK441)
    and *FT4* (FT2).

12. **PSK button in the AL layout.** The commit adding *View > Show PSK
    Button* says "as we have in the AL version". Does WS AL show the PSK
    button always, or also only with this menu item? The guide does not say.

13. **Decode > Enable AP for DX Call** is in the menu (and in the menu
    picture) but hidden in every mode (position 26 of every `nWidgets`
    string is 0). The guide does not list it. Fine?

## Settings

14. **Share rig and TX Inhibit.** For a shared rig `TransceiverFactory::create`
    sets `enable_tx_inhibit = false` (Transceiver/TransceiverFactory.cpp:345),
    so *Enable TX Inhibit* has no effect while *Share rig on port* is on. The
    guide says so. Intended, or should the rig server get the inhibit?

15. **Share rig with Flrig.** `HamlibTransceiver::can_share` accepts every
    Hamlib model with a serial, USB or network port
    (Transceiver/HamlibTransceiver.cpp:603 ff.), so the option is also
    enabled for *FLRig* (a Hamlib model on a network port). Flrig can
    already serve several programs itself. Keep it enabled?

## Translations

16. These new UI strings have no German translation yet (translations/ws_de.ts);
    the German guide shows them in English: *Share rig on port*, *RTTY*,
    *PSK/QPSK*, *Show PSK Button*, *Squelch:*, *Submode:*, *Decoder:*,
    *TX WPM*, *Off* (CW squelch, MainWindow context), *Width Rpt* (FSK441
    heading).

## Answers (Uwe, 2026-11-15) and status

| # | Answer | Status |
|---|---|---|
| 1 | Show *Lower case* in PSK/QPSK too; why not send upper and lower case as typed? | done: 855ddb9, PSK as typed f237ffe, RTTY switch 5b2b2af; guide done |
| 2 | PSK: time only with *Include Time* | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 3 | Check WSJT-X 3.3.0 beta5/beta6; if *Call Next* is still unwired, wire it into the macros | 3.3.0-beta5 has the same unwired box (beta6 not checked); wired to `%Q`: f237ffe; guide done |
| 4 | Time-based double-click pick in CW and PSK too | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 5 | RTTY squelch 0 = off | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 6 | N1MM in RTTY the same as JTTY | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 7 | Remove the extra `CW_WPM` / `CW_Submode` writes and reads | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 8 | Not known | guide unchanged |
| 9 | Flash needed for normal and contest QSOs | done: flash only in acceptQSO (normal and contest QSOs), 855ddb9 |
| 10 | DX Call must pass *Hide worked today/yesterday* and *Ignore List* too | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 11 | Add the missing right-clicks to Help > Special mouse commands; keep the window short | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 12 | AL always has eight mode buttons (JTTY/RTTY and PSK/CW at the right) | guide done |
| 13 | Leave *Enable AP for DX Call* as it is | guide unchanged |
| 14 | The rig server should get the TX inhibit | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 15 | Share rig disabled for Flrig | done: nightly 855ddb9, qt6 1adbdf0; guide done |
| 16 | Translate *Share rig on port* and *Show PSK Button* (keep Squelch, Submode) | done: added to ws_de.ts by hand (855ddb9); German guide uses them |
