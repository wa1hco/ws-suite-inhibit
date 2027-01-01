WS-MAP User Guide
=================

A short, illustrated guide to WS-MAP, the wideband monitor of
WS - Weak Signal Digital Mode Suite: its windows, every menu and every
setting, the wide modes, the IQ inputs and how it works with WS. Modes and
operating procedures are covered by the WSJT-X User Guide, the main
program by the WS User Guide (doc/ws_guide).

en/wsmap-main.adoc   main document (includes the chapter files)
en/images/           pictures (rendered from the .ui forms, see below)
de/wsmap-main.adoc   German translation, uses ../en/images
tools/               picture renderer and HTML preview
SCREENSHOTS-NEEDED.md  real screenshots still to be taken
QUESTIONS-2026-11.md   open questions; also marked "// CHECK:" in the .adoc

The header picture is the WS guide's (../ws_guide/en/images/ws-header.png),
referenced, not copied.

The Settings tabs, the menus, the Wide Graph control row and the FT8 wide
settings dialog are drawn from the real Designer forms (qmap/*.ui), with
what WS-MAP adds in code added the same way, so they can be regenerated
whenever a form changes:

  tools/wsmap-guide-shots.cpp
    build (MSYS2 mingw64), from the WS source dir:
      g++ -std=c++17 -O1 -Iqmap -Iflexradio doc/wsmap_guide/tools/wsmap-guide-shots.cpp \
          flexradio/FlexBands.cpp -o wsmap-guide-shots \
          $(pkg-config --cflags --libs Qt5UiTools Qt5Widgets)
    run (from the WS source dir):
      wsmap-guide-shots . doc/wsmap_guide/en/images
    The windows are drawn with WA_DontShowOnScreen and never appear on the
    desktop. WS-MAP's strings are not in translations/ws_de.ts, so there
    is no translated set; the German guide uses the English pictures.

  tools/preview.py           single-file HTML preview without asciidoctor
      python tools/preview.py en/wsmap-main.adoc wsmap-main.html

asciidoctor renders it directly (images embedded):
  asciidoctor -d book -a data-uri -a toc=left -o wsmap-main_en.html en/wsmap-main.adoc
  asciidoctor -d book -a data-uri -a toc=left -o wsmap-main_de.html de/wsmap-main.adoc

The WS build (doc/CMakeLists.txt, WSJT_GENERATE_DOCS) makes and installs
wsmap-main_<lang>.html for the languages it builds; Help > WS-MAP User
Guide opens the online copy.
