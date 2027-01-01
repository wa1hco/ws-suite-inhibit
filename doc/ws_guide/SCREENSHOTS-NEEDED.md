# WS User Guide 2026-11: real screenshots needed

**Status 2026-11-15:** Uwe sent new `WS.png`, `WS-AL.png`, `WS-widescreen.png` and
`WS-AL_dark_style.png` (replaced), and Andreas a WS-in-RTTY shot, now `WS-RTTY.png`
in the RTTY subsection (en + de). Still open: `WS-PSK.png`,
`WS-CW.png`.


The Settings tabs and menus are rendered from the Designer forms
(tools/ws-guide-shots.cpp); re-rendered for this update: `menu-Mode.png`,
`menu-View.png`, `settings-radio.png`. The pictures below are real
main-window screenshots and have to be taken by hand. Size and style as
the existing ones (standard layout, light style unless noted), saved in
`doc/ws_guide/en/images/`. The German guide uses the same files.

| File | Status | What it should show |
|---|---|---|
| `WS-JTTY.png` | done | Replaced by Uwe 2026-11-18 (4a0538d). |
| `WS-RTTY.png` | new (optional) | WS in RTTY with the Wide Graph: the green and red goal posts and bars on the two tones (170 Hz apart), *Squelch:* visible, decoded RTTY lines in *All Decodes*. Would go into the RTTY subsection (RTTY_MODE). |
| `WS-PSK.png` | new (optional) | WS in PSK with *Submode:* open or set to PSK31, *Squelch:*, the *PSK* button visible (green), several PSK31 stations in *All Decodes*, the mode label showing the submode. Would go into the PSK subsection (PSK_MODE). |
| `WS-CW.png` | new (recommended) | WS in CW: *TX WPM*, *Decoder:* (DeepCW selected; ideally the drop-down open showing DeepCW and GT), *Squelch:* (Off), several CW stations in *All Decodes*, a QSO in *QSO Frequency*, the *PSK* button reading *CW* (yellow). Would go into the CW subsection (CW_MODE). |
| `WS.png`, `WS-AL.png`, `WS-widescreen.png`, `WS-AL_dark_style.png` | check | Only if the mode button row changed visibly in your builds (the optional *PSK* button is off by default). No change needed otherwise. |

When `WS-RTTY.png`, `WS-PSK.png` or `WS-CW.png` exist, add them to the
English and German main-window chapters with
`image::WS-CW.png[WS in CW mode,align="center"]` (German alt text
"WS im Modus CW") under the subsection heading.
