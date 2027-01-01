EME65 User Guide
================

A short, illustrated guide to EME65, the wideband JT65 / Q65-60 EME
program of WS - Weak Signal Digital Mode Suite: every window, every menu
and every setting, the built-in receiver inputs and the link to WS.
Decoders and operating procedures inherited from MAP65 are still covered
by K1JT's MAP65 User's Guide.

en/eme65-main.adoc   main document (includes the chapter files)
en/images/           illustrations
de/eme65-main.adoc   German translation (uses ../en/images)

The header image is the WS guide's (../../ws_guide/en/images/ws-header.png),
read from there, not copied.

The Settings, menu and Tx Tune pictures are drawn from the real Designer
forms in map65/, so they can be regenerated whenever a .ui file changes:

  tools/eme65-guide-shots.cpp   renders every Settings tab (the I/O Devices
                                tab once per input), every menu and Tx Tune
    build (MSYS2 mingw64):
      g++ -std=c++17 -O1 tools/eme65-guide-shots.cpp -o eme65-guide-shots \
          $(pkg-config --cflags --libs Qt5UiTools Qt5Widgets)
    run:
      eme65-guide-shots <WS source dir>/map65 doc/eme65_guide/en/images

  The forms are filled with EME65's fresh-install defaults; keep the values
  in the tool in step with map65/mainwindow.cpp (readSettings) and
  map65/devsetup.cpp. EME65 has no translations, so there are no German
  renders: the German guide uses the English pictures and labels.

  tools/preview.py              single-file HTML preview without asciidoctor
      python tools/preview.py en/eme65-main.adoc eme65-main.html

The Main window, Wide Graph, Messages, Band Map, Astronomical Data and
Radio panel need real screenshots; SCREENSHOTS-NEEDED.md lists them. Until
they exist their image lines are commented out (// SCREENSHOT:).

QUESTIONS-2026-11.md lists the open points (// CHECK: in the guide).

Build (no warnings expected):
  asciidoctor -v -d book -a data-uri -a toc=left -o eme65-main_en.html en/eme65-main.adoc
  asciidoctor -v -d book -a data-uri -a toc=left -o eme65-main_de.html de/eme65-main.adoc
