// Render the illustrations for the WS-MAP User Guide from the real Designer
// forms: the Settings tabs (the SDR setup tab once per input type, the way
// DevSetup::initDlg() shows it), every main-window menu with its submenus,
// the Wide Graph control row and the FT8 wide settings dialog.
//
// What the program adds in code is added here the same way (the Help item,
// the Wide Graph view and callsign controls, the combo-box entries and table
// rows of the SDR setup tab, the FT8 wide settings form). Keep those parts in
// step with qmap/mainwindow.cpp, qmap/widegraph.cpp and qmap/devsetup.cpp.
//
// usage: wsmap-guide-shots <WS source dir> <image dir>
//
// build (MSYS2 mingw64), from the WS source dir:
//   g++ -std=c++17 -O1 -Iqmap -Iflexradio doc/wsmap_guide/tools/wsmap-guide-shots.cpp \
//       flexradio/FlexBands.cpp -o wsmap-guide-shots \
//       $(pkg-config --cflags --libs Qt5UiTools Qt5Widgets)
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDebug>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFont>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QPushButton>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QUiLoader>

#include "FlexBands.h"
#include "xvtrbands.h"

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

static void save (QWidget * w, QString const& out)
{
  for (int i = 0; i < 5; ++i) QApplication::processEvents ();
  w->grab ().save (out);
  qInfo ().noquote () << "  wrote" << out;
}

template <typename T> static T * child (QWidget * top, char const * name)
{
  T * w = top->findChild<T *> (name);
  if (!w) qWarning () << "no" << name;
  return w;
}

static void greyLast (QComboBox * cb)
{
  if (auto * model = qobject_cast<QStandardItemModel *> (cb->model ()))
    if (QStandardItem * item = model->item (cb->count () - 1)) item->setEnabled (false);
}

//------------------------------------------------------------------ Settings
static void render_settings (QString const& source, QString const& outdir)
{
  QWidget * top = load (source + "/qmap/devsetup.ui");
  if (!top) return;
  auto * tabs = child<QTabWidget> (top, "ioTabWidget");
  if (!tabs) return;

  // Station tab, as DevSetup::initDlg() fills it
  child<QLineEdit> (top, "myCallEntry")->setText ("K1ABC");
  child<QLineEdit> (top, "myGridEntry")->setText ("FN42");
  auto * color = child<QComboBox> (top, "myCallColor");
  color->addItems ({"", "red", "green", "cyan", "custom"});
  color->setCurrentIndex (1);
  child<QLineEdit> (top, "faddEntry")->setText ("0.000");
  child<QLineEdit> (top, "saveDirEntry")->setText ("C:/Users/you/AppData/Local/WSMAP/instance-1/save");
  child<QLineEdit> (top, "azelDirEntry")->setText ("C:/Users/you/AppData/Local/WSMAP/instance-1");

  // SDR setup tab: the input list as initDlg() builds it (no radio found here)
  auto * input = child<QComboBox> (top, "cbSdrInput");
  input->addItem ("FlexRadio  at the address below");
  input->addItem ("RTL-SDR  RTL2832U");
  input->addItem ("SDRplay  RSP1A");
  auto * gain = child<QComboBox> (top, "cbSdrRtlGain");
  gain->addItem ("AGC");
  for (double g : {0.0, 0.9, 1.4, 2.7, 3.7, 7.7, 8.7, 12.5, 14.4, 15.7, 16.6, 19.7, 20.7, 22.9, 25.4,
                   28.0, 29.7, 32.8, 33.8, 36.4, 37.2, 38.6, 40.2, 42.1, 43.4, 43.9, 44.5, 48.0, 49.6})
    gain->addItem (QString ("%1 dB").arg (g, 0, 'f', 1));
  child<QCheckBox> (top, "cbSdrRtlDirect")->setChecked (true);
  child<QCheckBox> (top, "cbSdrFollowWs")->setChecked (true);
  child<QLineEdit> (top, "leSdrFreq")->setText ("14.074");

  // Own-panadapter band table (DevSetup::fillFlexBands, 192 kHz)
  if (auto * t = child<QTableWidget> (top, "tblSdrFlexBands")) {
    int n = 0;
    const flexbands::Band * b = flexbands::bands (&n);
    t->setRowCount (n);
    for (int r = 0; r < n; ++r) {
      const uint64_t c = flexbands::autoCentre (b[r], 192000);
      t->setItem (r, 0, new QTableWidgetItem (QString::fromLatin1 (b[r].name)));
      t->setItem (r, 1, new QTableWidgetItem (QString {}));
      t->setItem (r, 2, new QTableWidgetItem (QString ("%1 - %2").arg ((c - 96000) / 1e6, 0, 'f', 3)
                                                 .arg ((c + 96000) / 1e6, 0, 'f', 3)));
    }
    t->verticalHeader ()->setDefaultSectionSize (t->fontMetrics ().height () + 6);
    t->resizeColumnsToContents ();
  }
  // Transverter table, 2 m and 70 cm ticked on a 28 MHz IF (the example of xvtrbands.h)
  if (auto * t = child<QTableWidget> (top, "tblSdrXvtr")) {
    int n = 0;
    const xvtrbands::Band * b = xvtrbands::bands (&n);
    t->setRowCount (n);
    for (int r = 0; r < n; ++r) {
      auto * band = new QTableWidgetItem (QString ("%1  (%2)").arg (QLatin1String (b[r].name)).arg (b[r].base));
      band->setFlags (Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
      const bool on = b[r].base == 144 || b[r].base == 432;
      band->setCheckState (on ? Qt::Checked : Qt::Unchecked);
      t->setItem (r, 0, band);
      t->setItem (r, 1, new QTableWidgetItem (on ? QString::number (b[r].base - 28) : QString {}));
    }
    t->verticalHeader ()->setDefaultSectionSize (t->fontMetrics ().height () + 6);
    t->resizeColumnsToContents ();
  }
  child<QLineEdit> (top, "leSdrXvtrIf")->setText ("28");

  // Colors: the Classic scheme (DevSetup::initDlg + applyColorPreset)
  child<QComboBox> (top, "colorPresetComboBox")->addItems ({"Classic", "Black on white", "White on Blue", "Custom"});
  const struct { const char * btn; QColor c; } swatches[] {
    {"btnColorDecodeBg", {255, 255, 255}}, {"btnColorDecodeText", {0, 0, 0}},
    {"btnColorMyCall", {255, 102, 102}}, {"btnColorDxCall", {255, 215, 225}},
    {"btnColorBandFox", {255, 150, 30}}, {"btnColorBandCq", {80, 220, 80}},
    {"btnColorBandOther", {230, 230, 230}}};
  for (auto const& w : swatches)
    child<QPushButton> (top, w.btn)->setStyleSheet (QString ("background-color: %1; border: 1px solid #808080;").arg (w.c.name ()));

  settle (top);
  auto grabTab = [&] (QWidget * page, QString const& name) {
    tabs->setCurrentWidget (page);
    for (int k = 0; k < 5; ++k) QApplication::processEvents ();
    QSize const bar = tabs->tabBar ()->sizeHint ();
    QSize const want {qMax (page->sizeHint ().width () + 8, bar.width ()), page->sizeHint ().height () + bar.height () + 8};
    tabs->setMinimumSize (want);
    tabs->setMaximumSize (want);
    top->adjustSize ();
    save (tabs, outdir + "/settings-" + name + ".png");
  };
  grabTab (child<QWidget> (top, "tab"), "station");
  grabTab (child<QWidget> (top, "tabColors"), "colors");
  grabTab (child<QWidget> (top, "tab_2"), "io");

  // SDR setup: only the selected input's boxes are shown (initDlg's flexSelected)
  QWidget * sdr = child<QWidget> (top, "tabSdr");
  auto show = [&] (int index, bool flex, bool rtl, bool play) {
    input->setCurrentIndex (index);
    child<QGroupBox> (top, "gbSdrFlex")->setVisible (flex);
    child<QGroupBox> (top, "gbSdrFlex")->setEnabled (index == 1);
    child<QGroupBox> (top, "gbSdrRtl")->setVisible (rtl);
    child<QGroupBox> (top, "gbSdrPlay")->setVisible (play);
    child<QGroupBox> (top, "gbSdrFreq")->setVisible (rtl || play);
    child<QGroupBox> (top, "gbSdrXvtr")->setVisible (rtl || play);
    tabs->setMinimumSize (0, 0);
    tabs->setMaximumSize (QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
  };
  show (0, true, false, false);
  grabTab (sdr, "sdr-network");
  show (1, true, false, false);
  grabTab (sdr, "sdr-flex");
  show (2, false, true, false);
  grabTab (sdr, "sdr-rtl");
  show (3, false, false, true);
  grabTab (sdr, "sdr-sdrplay");
}

//------------------------------------------------------------------- Menus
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

static void render_menus (QString const& source, QString const& outdir)
{
  QWidget * top = load (source + "/qmap/mainwindow.ui");
  if (!top) return;
  // the action groups of MainWindow's constructor (radio-button look)
  auto group = [top] (std::initializer_list<char const *> names) {
    auto * g = new QActionGroup {top};
    for (auto const * n : names)
      if (auto * a = top->findChild<QAction *> (n)) { a->setCheckable (true); a->setActionGroup (g); }
  };
  group ({"actionCuteSDR", "actionLinrad", "actionAFMHot", "actionBlue"});
  group ({"actionQ65A", "actionQ65B", "actionQ65C", "actionQ65D", "actionQ65E"});
  group ({"actionNone", "actionSave_all", "actionSave_decoded"});
  group ({"actionTick_5kHz", "actionTick_10kHz", "actionTick_20kHz", "actionTick_50kHz"});
  group ({"actionTransparency_None", "actionTransparency_Low", "actionTransparency_Medium", "actionTransparency_High"});
  group ({"actionCallsign_font_small", "actionCallsign_font_normal", "actionCallsign_font_medium", "actionCallsign_font_large"});
  group ({"actionCallsign_position_top", "actionCallsign_position_below_top", "actionCallsign_position_bottom"});
  group ({"actionBandMap_single", "actionBandMap_ft8_ft4", "actionBandMap_ft8_ft4_dx", "actionBandMap_per_mode"});
  // defaults of readSettings(): Q65-60C, Save None, CuteSDR, one Band Map column, position a little lower
  for (auto const * n : {"actionQ65C", "actionNone", "actionCuteSDR", "actionBandMap_single", "actionCallsign_position_below_top"})
    if (auto * a = top->findChild<QAction *> (n)) a->setChecked (true);
  if (auto * a = top->findChild<QAction *> ("actionAlso_Q65_30x")) a->setText ("Also Q65-30B");   // on_actionQ65C_triggered
  // Help > FT8/FT4-wide: settings, mouse and keys is added in code, before About
  if (auto * help = top->findChild<QMenu *> ("menuHelp"))
    if (auto * about = top->findChild<QAction *> ("actionAbout"))
      help->insertAction (about, new QAction {"FT8/FT4-wide: settings, mouse and keys", help});
  settle (top);
  auto * bar = top->findChild<QMenuBar *> ();
  if (!bar) { qWarning () << "no menu bar"; return; }
  bar->grab ().save (outdir + "/menubar.png");
  qInfo ().noquote () << "  wrote" << outdir + "/menubar.png";
  for (auto * a : bar->actions ())
    if (a->menu ())
      render_menu (a->menu (), outdir + "/menu-" + a->menu ()->objectName ().remove ("menu") + ".png");
}

//------------------------------------------------------- Wide Graph controls
static void render_widegraph (QString const& source, QString const& outdir)
{
  QWidget * top = load (source + "/qmap/widegraph.ui");
  if (!top) return;
  if (auto * plot = top->findChild<QWidget *> ("widePlot")) plot->hide ();
  auto * row = top->findChild<QHBoxLayout *> ("horizontalLayout_3");
  auto * span = child<QComboBox> (top, "cbFreqSpanMode");
  auto * value = child<QSpinBox> (top, "freqSpanValueSpinBox");
  if (!row || !span || !value) return;
  span->setCurrentIndex (0);
  value->setValue (192);
  value->setEnabled (false);
  child<QSpinBox> (top, "waterfallAvgSpinBox")->setValue (10);
  child<QSpinBox> (top, "zeroSpinBox")->setValue (20);
  child<QLabel> (top, "labFreq")->setText ("Center: 14.096.000");
  child<QLabel> (top, "labIqRate")->setText ("IQ rate: 192 kHz (auto)");
  // the view controls (WideGraph constructor), after the span value
  auto * view = new QComboBox {top};
  view->addItems ({"View: stream centre", "View: decode window", "View: manual"});
  view->setCurrentIndex (1);
  auto * centre = new QDoubleSpinBox {top};
  centre->setRange (0.0, 30000.0);
  centre->setDecimals (3);
  centre->setSuffix (" MHz");
  centre->setValue (14.0785);
  centre->setEnabled (false);
  auto * shown = new QLabel {"14.068 - 14.089 MHz", top};
  int const at = row->indexOf (value) + 1;
  row->insertWidget (at, view);
  row->insertWidget (at + 1, centre);
  row->insertWidget (at + 2, shown);
  // the callsign overlay controls, at the end of the row
  auto * show = new QCheckBox {"Show callsigns", top};
  show->setChecked (true);
  auto * age = new QSpinBox {top};
  age->setRange (1, 5);
  age->setValue (5);
  age->setSuffix (QString::fromUtf8 (" \xc3\x97 TR"));
  row->addWidget (show);
  row->addWidget (age);
  row->addWidget (new QPushButton {"Clear", top});
  settle (top);
  top->resize (top->sizeHint ().width (), top->minimumSizeHint ().height ());
  save (top, outdir + "/widegraph-controls.png");
}

//---------------------------------------------------- FT8 wide settings dialog
// The form of MainWindow::on_actionFT8_wide_settings_triggered(), on 20 m.
static void render_ft8_settings (QString const& outdir)
{
  QDialog dlg;
  dlg.setWindowTitle ("FT8 wide settings");
  auto * form = new QFormLayout {&dlg};
  auto * mode = new QComboBox {&dlg};
  mode->addItems ({"Auto (14.0835 MHz)", "Bridge centre (follows the stream)", "Manual"});
  auto * center = new QDoubleSpinBox {&dlg};
  center->setRange (0.0, 20000.0);
  center->setDecimals (4);
  center->setSuffix (" MHz");
  center->setValue (14.0835);
  center->setEnabled (false);
  auto * width = new QSpinBox {&dlg};
  width->setRange (5, 48);
  width->setSuffix (" kHz");
  width->setValue (48);
  auto * depth = new QSpinBox {&dlg};
  depth->setRange (1, 3);
  depth->setValue (2);
  auto * workers = new QSpinBox {&dlg};
  workers->setRange (0, 64);
  workers->setSpecialValueText ("auto (cores)");
  workers->setValue (0);
  auto * jt9 = new QLineEdit {&dlg};
  jt9->setPlaceholderText ("C:/WS/bin/jt9.exe");
  form->addRow ("Window centre (20m)", mode);
  form->addRow ("", center);
  form->addRow ("Window width", width);
  form->addRow ("Decode depth (jt9 -d)", depth);
  form->addRow ("Worker processes", workers);
  form->addRow ("jt9 executable", jt9);
  auto * fox = new QCheckBox {"Mark Fox-style stations (DXpedition messages)", &dlg};
  fox->setChecked (true);
  form->addRow (fox);
  auto * offset = new QComboBox {&dlg};
  offset->addItems ({"Auto (1500; Hound set in WS: Rx 500 / Tx 1500)", "1500 Hz", "500 Hz"});
  form->addRow ("Click tunes WS", offset);
  auto * note = new QLabel {"Slices of 4.5 kHz with 500 Hz overlap, one jt9 per slice. "
                            "Depth 3 costs about twice depth 2; a Pi 5 keeps up with 48 kHz at depth 2.", &dlg};
  note->setWordWrap (true);
  form->addRow (note);
  form->addRow (new QDialogButtonBox {QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg});
  settle (&dlg);
  dlg.resize (dlg.sizeHint ());
  save (&dlg, outdir + "/dialog-ft8-wide-settings.png");
}

int main (int argc, char * argv[])
{
  if (argc < 3) { qWarning () << "usage: wsmap-guide-shots <WS source dir> <image dir>"; return 2; }
  QApplication app {argc, argv};
  app.setFont (QFont {"MS Shell Dlg 2", 8});
  QString const source {argv[1]};
  QString const outdir {argv[2]};
  QDir {}.mkpath (outdir);
  render_settings (source, outdir);
  render_menus (source, outdir);
  render_widegraph (source, outdir);
  render_ft8_settings (outdir);
  return 0;
}
