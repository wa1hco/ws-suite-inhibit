// Render the Radio panel (FlexRadio) for the WS User Guide: the real
// FlexPanelWidget from flexradio/, Full and Compact, filled with the guide's
// example (FLEX-8600 "Garage" attached to the SmartSDR station RYZEN).
//
// usage: radio-panel-shots <image dir>
//   writes radio-panel.png (Full) and radio-panel-compact.png
//
// build (MSYS2 mingw64, from the source dir, after building ws):
//   g++ -std=c++17 -O1 -Iflexradio doc/ws_guide/tools/radio-panel-shots.cpp build/flexradio/libflexradio.a \
//     -o radio-panel-shots $(pkg-config --cflags --libs Qt5Widgets Qt5Network) -lws2_32
// run with QT_SCALE_FACTOR=1.25 for the guide's 125 % images.
#include <QApplication>
#include <QDir>
#include <QStringList>
#include "FlexPanelState.h"
#include "FlexPanelWidget.h"

int main(int argc, char** argv)
{
  QApplication app {argc, argv};
  QDir const out {argc > 1 ? QString::fromLocal8Bit(argv[1]) : QStringLiteral(".")};
  for (int view = 0; view < 2; ++view) {
    FlexPanelWidget p;
    p.setCompact(view == 1);
    p.setInstanceLabel("WS");
    FlexPanelState s;
    s.connected = true; s.model = "FLEX-8600"; s.nickname = "Garage"; s.connection = "Attached to RYZEN";
    s.sliceLetter = "B"; s.sliceMode = "DIGU"; s.sliceHz = 7074500; s.sliceTx = true;
    s.rxAnt = s.txAnt = "ANT1"; s.txAnts = QStringList {"ANT1", "ANT2", "XVTA"};
    s.filterHi = 3100;
    s.controlsEditable = true; s.txAllowed = true; s.rfPower = 10; s.tunePower = 15;
    s.paTempC = 26; s.volts = 14.1f;
    s.sliceChoices = QStringList {"RYZEN: slice B  7.0745 DIGU  (TX)", "WS's own slice"};
    s.sliceChoiceKeys = QStringList {"B", "own"}; s.sliceChoiceKey = "B";
    s.otherReceivers = QStringList {"slice A 7.0740 DIGU · ANT1 (RYZEN)", "AG port 2: - (auto)"};
    s.ampPresent = true; s.ampModel = "PGXL"; s.ampState = "IDLE"; s.ampMetered = true;
    s.tunerPresent = true; s.tunerOperate = true; s.tunerMetered = true;
    p.setState(s);
    p.setAntennaGenius(true, 1, "Follows Flex · auto", "Vertical", QStringList {"Vertical", "SteppIR"}, true);
    p.show();
    for (int i = 0; i < 20; ++i) app.processEvents();
    p.adjustSize();
    for (int i = 0; i < 20; ++i) app.processEvents();
    p.grab().save(out.filePath(view == 0 ? "radio-panel.png" : "radio-panel-compact.png"));
  }
  return 0;
}
