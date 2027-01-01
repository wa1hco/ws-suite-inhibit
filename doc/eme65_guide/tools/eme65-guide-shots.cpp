// Render the illustrations for the EME65 User Guide from the real Designer
// forms: every Settings tab (map65/devsetup.ui, full size; the I/O Devices
// tab once per input source), every main-window menu with its submenus
// (map65/mainwindow.ui), and the Tx Tune window (map65/txtune.ui), in the
// stock look. Adapted from doc/ws_guide/tools/ws-guide-shots.cpp.
//
// The forms are drawn with the values EME65 itself puts in them on a fresh
// install (readSettings() / DevSetup::initDlg()), not with the placeholder
// values saved in the .ui files. The check marks that EME65 sets in code
// (action groups, defaults) are set here the same way; keep them in step
// with map65/mainwindow.cpp and map65/devsetup.cpp.
//
// Not drawn: the Wide Graph, Messages, Band Map, Astronomical Data and Radio
// windows. Their contents (CPlotter, DisplayText, the Radio panel's style
// sheet) are painted by code at run time; they need real screenshots (see
// doc/eme65_guide/SCREENSHOTS-NEEDED.md).
//
// usage: eme65-guide-shots <source dir> <image dir>
//
// build (MSYS2 mingw64):
//   g++ -std=c++17 -O1 -Iqmap doc/eme65_guide/tools/eme65-guide-shots.cpp -o eme65-guide-shots \
//       $(pkg-config --cflags --libs Qt5UiTools Qt5Widgets)   (from the WS source dir)
#include <QAbstractButton>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDebug>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QGroupBox>
#include <QHeaderView>
#include <QFile>
#include <QFont>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QRadioButton>
#include <QSpinBox>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QUiLoader>

#include "xvtrbands.h"   // qmap/: the transverter band table, as map65/devsetup.cpp uses it

static QWidget * load (QString const& path)
{
  QUiLoader loader;
  QFile f {path};
  if (!f.open (QFile::ReadOnly)) { qWarning () << "cannot open" << path; return nullptr; }
  QWidget * w = loader.load (&f);
  if (!w) qWarning () << "load failed" << path << loader.errorString ();
  return w;
}

static void settle (QWidget * w)
{
  w->setAttribute (Qt::WA_DontShowOnScreen);
  w->show ();
  for (int i = 0; i < 5; ++i) QApplication::processEvents ();
}

template <class T> static T * child (QWidget * top, char const * name)
{
  auto * w = top->findChild<T *> (name);
  if (!w) qWarning () << "no widget" << name;
  return w;
}

static void enable (QWidget * top, std::initializer_list<char const *> names, bool on)
{
  for (auto const * n : names)
    if (auto * w = child<QWidget> (top, n)) w->setEnabled (on);
}

static QString const kDataDir {"C:/Users/you/AppData/Local/EME65"};

// The Settings dialog as DevSetup::initDlg() fills it on a fresh install.
static void fresh_settings (QWidget * top)
{
  child<QLineEdit> (top, "myCallEntry")->setText ("N6NU");
  child<QLineEdit> (top, "myGridEntry")->setText ("CM87ux");
  child<QSpinBox> (top, "idIntSpinBox")->setValue (0);
  auto * ptt = child<QComboBox> (top, "pttComboBox");
  ptt->clear ();
  ptt->addItem ("NONE");
  child<QSpinBox> (top, "astroFont")->setValue (20);
  child<QLineEdit> (top, "dxccEntry")->setText ("");
  child<QSpinBox> (top, "timeoutSpinBox")->setValue (20);
  child<QSpinBox> (top, "fCalSpinBox")->setValue (0);
  child<QLineEdit> (top, "faddEntry")->setText ("0.000");
  child<QCheckBox> (top, "cbXpol")->setChecked (false);
  child<QRadioButton> (top, "rbAntenna")->setChecked (true);
  enable (top, {"rbAntenna", "rbAntennaX", "dPhiSpinBox", "labelDphi"}, false);   // on_cbXpol_stateChanged
  child<QLineEdit> (top, "saveDirEntry")->setText (kDataDir + "/save");
  child<QLineEdit> (top, "azelDirEntry")->setText (kDataDir);
  child<QLineEdit> (top, "call3PathEntry")->setText (kDataDir + "/CALL3.TXT");
  child<QLineEdit> (top, "editorEntry")->setText ("notepad");

  // I/O Devices: the lists DevSetup fills at run time
  auto * flex = child<QComboBox> (top, "cbFlexRadio");
  flex->addItem ("First radio found");
  flex->addItem ("At this address:");
  child<QComboBox> (top, "cbFlexAntH")->setCurrentText ("ANT1");   // FlexAntH / FlexAntV defaults
  child<QComboBox> (top, "cbFlexAntV")->setCurrentText ("ANT2");
  child<QComboBox> (top, "cbRtlDongle")->addItem ("First dongle found");
  auto * gain = child<QComboBox> (top, "cbRtlGain");
  for (auto const * g : {"0.0 dB", "0.9 dB", "1.4 dB", "2.7 dB", "3.7 dB", "7.7 dB", "8.7 dB", "12.5 dB", "14.4 dB", "15.7 dB"
        , "16.6 dB", "19.7 dB", "20.7 dB", "22.9 dB", "25.4 dB", "28.0 dB", "29.7 dB", "32.8 dB", "33.8 dB", "36.4 dB"
        , "37.2 dB", "38.6 dB", "40.2 dB", "42.1 dB", "43.4 dB", "43.9 dB", "44.5 dB", "48.0 dB", "49.6 dB"})
    gain->addItem (g);
  gain->setCurrentText ("29.7 dB");                     // RtlGain default 297
  child<QComboBox> (top, "cbSdrplayRsp")->addItem ("First RSP found");
  child<QComboBox> (top, "comboBoxSndIn")->addItem (" 1   2  MME: Line In (USB Audio CODEC)");
  child<QComboBox> (top, "comboBoxSndOut")->addItem (" 4   MME       Speakers (USB Audio CODEC)");
  child<QSpinBox> (top, "sbPort")->setValue (50004);
  child<QRadioButton> (top, "rb96000")->setChecked (true);
  child<QLabel> (top, "labFlexScuWarn")->hide ();
  // the Sample Rate box has no layout of its own (fixed geometry, at most
  // 60 px high): give it the height the dialog gives it on screen
  child<QGroupBox> (top, "groupBox_3")->setMinimumHeight (56);

  // Colors: the default preset, White on Blue (readSettings / applyColorPreset)
  auto * preset = child<QComboBox> (top, "colorPresetComboBox");
  for (auto const * p : {"Classic", "Black on white", "White on Blue", "Custom"}) preset->addItem (p);
  preset->setCurrentText ("White on Blue");
  int const values[5][3] {{0, 0, 128}, {255, 255, 255}, {200, 200, 230}, {140, 140, 180}, {90, 90, 130}};
  char const * const rows[5][3] {{"sbBackgroundRed", "sbBackgroundGreen", "sbBackgroundBlue"},
                                 {"sbRed0", "sbGreen0", "sbBlue0"}, {"sbRed1", "sbGreen1", "sbBlue1"},
                                 {"sbRed2", "sbGreen2", "sbBlue2"}, {"sbRed3", "sbGreen3", "sbBlue3"}};
  for (int r = 0; r < 5; ++r)
    for (int c = 0; c < 3; ++c) child<QSpinBox> (top, rows[r][c])->setValue (values[r][c]);
  auto hex = [] (int const * v) { return QString {"#%1%2%3"}.arg (v[0], 2, 16, QLatin1Char {'0'})
                                    .arg (v[1], 2, 16, QLatin1Char {'0'}).arg (v[2], 2, 16, QLatin1Char {'0'}); };
  for (int i = 0; i < 4; ++i)
    child<QLabel> (top, QString {"lab%1"}.arg (i).toLatin1 ().constData ())
      ->setStyleSheet (QString {"QLabel{background-color: %1; color: %2}"}.arg (hex (values[0]), hex (values[i + 1])));

  // Si570 Control: Generic Si570, so the Tx rows are off (on_rbIQXT_toggled)
  child<QRadioButton> (top, "rbSi570")->setChecked (true);
  enable (top, {"mult570TxSpinBox", "label_25", "sbTxOffset", "label_26"}, false);
  child<QDoubleSpinBox> (top, "sbTxOffset")->setValue (130.9);

  // Transverter table: 2 m ticked on a 28 MHz IF (DL1SUZ's XV144), as Fill ticked bands leaves it
  if (auto * t = child<QTableWidget> (top, "tblSdrXvtr")) {
    int n = 0;
    const xvtrbands::Band * b = xvtrbands::bands (&n);
    t->setRowCount (n);
    for (int r = 0; r < n; ++r) {
      auto * band = new QTableWidgetItem (QString ("%1  (%2)").arg (QLatin1String (b[r].name)).arg (b[r].base));
      band->setFlags (Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
      const bool on = b[r].base == 144;
      band->setCheckState (on ? Qt::Checked : Qt::Unchecked);
      t->setItem (r, 0, band);
      t->setItem (r, 1, new QTableWidgetItem (on ? QString::number (b[r].base - 28) : QString {}));
    }
    t->verticalHeader ()->setDefaultSectionSize (t->fontMetrics ().height () + 6);
    t->resizeColumnsToContents ();
  }
  child<QLineEdit> (top, "leSdrXvtrIf")->setText ("28");

  // LiveCQ: N6NU on, W3SZ off, so its program name is greyed
  child<QComboBox> (top, "cbLiveCQW3SZAppId")->setEnabled (false);
  child<QCheckBox> (top, "pskBox")->setChecked (true);              // spotPSK default
}

// The input source rows, as on_*RadioButton_toggled() leave them.
static void select_input (QWidget * top, QString const& input)
{
  child<QRadioButton> (top, (input + "RadioButton").toLatin1 ().constData ())->setChecked (true);
  bool const card = input == "soundCard";
  bool const net = input == "network";
  bool const flex = input == "flex";
  bool const rtl = input == "rtl";
  bool const sdrplay = input == "sdrplay";
  enable (top, {"comboBoxSndIn", "label_InputDev", "cbIQswap", "sb_dB"}, card);
  enable (top, {"label_Port", "sbPort", "rb95238"}, net);
  enable (top, {"label_FlexHost", "leFlexHost", "cbFlexRadio", "label_FlexAntH", "cbFlexAntH", "label_FlexAntV",
                "cbFlexAntV", "cbFlexCalTune", "cbFlexMode"}, flex);
  enable (top, {"label_RtlDongle", "cbRtlDongle", "label_RtlGain", "cbRtlGain", "label_RtlPpm", "sbRtlPpm", "cbRtlAgc",
                "cbRtlBiasTee", "label_RtlLevel", "sbRtlLevel"}, rtl);
  enable (top, {"label_SdrplayRsp", "cbSdrplayRsp", "label_SdrplayTuner", "cbSdrplayTuner", "label_SdrplayPpm",
                "sbSdrplayPpm", "label_SdrplayLna", "sbSdrplayLna", "cbSdrplayAgc", "cbSdrplayBiasTee",
                "label_SdrplayLevel", "sbSdrplayLevel", "label_SdrplayGr", "sbSdrplayGr"}, sdrplay);
  enable (top, {"gbSdrXvtr"}, rtl || sdrplay);       // DevSetup's xvtrOn
}

static void grab_tab (QTabWidget * tabs, int i, QString const& out)
{
  tabs->setCurrentIndex (i);
  auto * page = tabs->widget (i);
  QSize const bar = tabs->tabBar ()->sizeHint ();
  QSize const want {qMax (page->sizeHint ().width () + 8, bar.width ()), page->sizeHint ().height () + bar.height () + 8};
  tabs->setMinimumSize (want);
  tabs->setMaximumSize (want);
  // let the style's check-mark transitions finish (the Windows style animates them)
  QElapsedTimer t;
  t.start ();
  while (t.elapsed () < 500) QApplication::processEvents ();
  tabs->grab ().save (out);
  qInfo ().noquote () << "  wrote" << out;
}

static void render_settings (QString const& source, QString const& outdir)
{
  QWidget * top = load (source + "/devsetup.ui");
  if (!top) return;
  fresh_settings (top);
  select_input (top, "network");                       // the default input
  auto * tabs = child<QTabWidget> (top, "ioTabWidget");
  if (!tabs) return;
  settle (top);
  // file names after the tab titles: Station, I/O Devices, Colors, Si570 Control, LiveCQ
  QString const names[] {"station", "io_devices", "colors", "si570", "livecq"};
  for (int i = 0; i < tabs->count () && i < 5; ++i)
    grab_tab (tabs, i, outdir + "/settings-" + names[i] + ".png");
  // the I/O Devices tab again with each built-in input selected
  int const io = tabs->indexOf (top->findChild<QWidget *> ("tab_2"));
  for (auto const * input : {"flex", "rtl", "sdrplay"}) {
    select_input (top, input);
    grab_tab (tabs, io, outdir + "/settings-io_devices-" + input + ".png");
  }
}

// a menu drawn on its own, as it looks when dropped down
static void render_menu (QMenu * menu, QString const& out)
{
  menu->setAttribute (Qt::WA_DontShowOnScreen);
  menu->popup (QPoint {0, 0});
  for (int i = 0; i < 5; ++i) QApplication::processEvents ();
  menu->grab ().save (out);
  qInfo ().noquote () << "  wrote" << out;
  menu->hide ();
  for (auto * a : menu->actions ())
    if (a->menu ())
      render_menu (a->menu (), out.chopped (4) + "-" + a->menu ()->objectName ().remove ("menu").remove (QRegExp {"^_"}) + ".png");
}

static void group (QWidget * top, std::initializer_list<char const *> names, char const * checked)
{
  auto * g = new QActionGroup {top};
  for (auto const * n : names)
    if (auto * a = top->findChild<QAction *> (n)) {
      a->setActionGroup (g);
      a->setChecked (QString {n} == checked);
    } else {
      qWarning () << "no action" << n;
    }
}

static void render_menus (QString const& source, QString const& outdir)
{
  QWidget * top = load (source + "/mainwindow.ui");
  if (!top) return;
  // the exclusive groups and the fresh-install check marks EME65 sets in code
  group (top, {"actionLinrad", "actionCuteSDR", "actionAFMHot", "actionBlue"}, "actionCuteSDR");
  group (top, {"actionNoJT65", "actionJT65A", "actionJT65B", "actionJT65C"}, "actionJT65B");
  group (top, {"actionNoQ65", "actionQ65A", "actionQ65B", "actionQ65C", "actionQ65D", "actionQ65E"}, "actionQ65B");
  group (top, {"actionNone", "actionSave_all"}, "actionNone");
  group (top, {"actionNo_Deep_Search", "actionNormal_Deep_Search", "actionAggressive_Deep_Search"}, "actionNo_Deep_Search");
  group (top, {"actionQ65_Fast", "actionQ65_Normal", "actionQ65_Deep"}, "actionQ65_Deep");
  group (top, {"actionTransparency_None", "actionTransparency_Low", "actionTransparency_Medium", "actionTransparency_High"},
         "actionTransparency_None");
  group (top, {"actionCallsign_font_small", "actionCallsign_font_normal", "actionCallsign_font_medium",
               "actionCallsign_font_large"}, "actionCallsign_font_normal");
  group (top, {"actionCallsign_position_top", "actionCallsign_position_below_top", "actionCallsign_position_bottom"}, "actionCallsign_position_below_top");
  group (top, {"actionWfTunesWs_Off", "actionWfTunesWs_Upper", "actionWfTunesWs_Lower", "actionWfTunesWs_Both"},
         "actionWfTunesWs_Both");
  group (top, {"actionInstance_ID_1", "actionInstance_ID_2", "actionInstance_ID_3", "actionInstance_ID_4"},
         "actionInstance_ID_1");
  if (auto * a = top->findChild<QAction *> ("actionFind_Delta_Phi")) a->setEnabled (false);   // only with Xpol
  settle (top);
  auto * bar = top->findChild<QMenuBar *> ();
  if (!bar) { qWarning () << "no menu bar"; return; }
  bar->grab ().save (outdir + "/menubar.png");
  qInfo ().noquote () << "  wrote" << outdir + "/menubar.png";
  for (auto * a : bar->actions ())
    if (a->menu ())
      render_menu (a->menu (), outdir + "/menu-" + a->menu ()->objectName ().remove ("menu").remove (QRegExp {"^_"}) + ".png");
}

static void render_txtune (QString const& source, QString const& outdir)
{
  QWidget * top = load (source + "/txtune.ui");
  if (!top) return;
  settle (top);
  top->adjustSize ();
  for (int k = 0; k < 5; ++k) QApplication::processEvents ();
  top->grab ().save (outdir + "/txtune.png");
  qInfo ().noquote () << "  wrote" << outdir + "/txtune.png";
}

int main (int argc, char * argv[])
{
  if (argc < 3) { qWarning () << "usage: eme65-guide-shots <map65 source dir> <image dir>"; return 2; }
  QApplication app {argc, argv};
  app.setFont (QFont {"MS Shell Dlg 2", 8});
  QString const source {argv[1]};
  QString const outdir {argv[2]};
  QDir {}.mkpath (outdir);
  render_settings (source, outdir);
  render_menus (source, outdir);
  render_txtune (source, outdir);
  return 0;
}
