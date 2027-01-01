//------------------------------------------------------------------ MainWindow
#include "mainwindow.h"
#include <fftw3.h>
#include <cmath>
#include <algorithm>
#include <QDir>
#include <QFile>
#include <QThreadPool>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QTextBlock>
#include <QTimer>
#include <QToolTip>
#include "revision_utils.hpp"
#include "qt_helpers.hpp"
#include "SettingsGroup.hpp"
#include "widgets/MessageBox.hpp"
#include "ui_mainwindow.h"
#include "devsetup.h"
#include "FlexBands.h"
#include "logfile.h"
#include "radiopanel.h"
#include "sdrplaypanel.h"
#include "plotter.h"
#include "about.h"
#include "astro.h"
#include "widegraph.h"
#include "bandmap.h"
#include "jttychat.h"
#include "qmplayer.h"
#include "xvtrbands.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QLineEdit>
#include <QCheckBox>
#include <QComboBox>
#include <QTextBrowser>
#include <QVBoxLayout>
#include "sleep.h"

#include <QCoreApplication>  //liveCQ
#include <QNetworkAccessManager>  //liveCQ
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QUrl>
#include <QUrlQuery>
#include <QEventLoop>

#include "qmap_runtime_config.h"
#include "DisplayManual.hpp"
#include "runtime_paths.h"
#include "Network/PSKReporter.hpp"
#include "Network/SourcePresence.hpp"

#define NFFT 32768   // 96 kHz baseline; runtime active size = qmap_runtime::activeNfft()

qint16 id[2*60*qmap_runtime::MAX_IQ_RATE_HZ];

QSharedMemory mem_qmap("mem_qmap");            //Memory segment to be shared (optionally) with WSJT-X
int* ipc_wsjtx;

struct QmapMetaLayout {
  char config_name[32];
  char claimed_by[32];
  qint64 claim_heartbeat;
};
QSharedMemory mem_qmap_meta("mem_qmap_meta");

extern const int RxDataFrequency = 96000;

// Parameters for highlighting the click-to-work callsign
bool is_active = false;
QString DXcall = "";

// Reverse channel appended past decodes_ in the mem_qmap segment (layout also
// mirrored in map65/qmap_shared.h): WSJT-X publishes its DX Call + Grid there
// and bumps dxcall_seq on every change. The fields sit beyond sizeof(decodes_),
// so QMAP's own full-struct pushes never overwrite them.
struct QmapReverse {
  int  dxcall_seq;
  char dxcall[16];
  char dxgrid[8];
};
static_assert(sizeof(decodes_) + sizeof(QmapReverse) <= 4096,
              "decodes_ + reverse tail must fit the 4096-byte mem_qmap segment");

// Click extension, after the reverse channel (layout mirrored in WS's qmapcom):
// what an FT8/FT4-wide click asks of WS. It is valid only while seq equals
// click_seq, so a click from MAP65 or an older WS-MAP, which never write it,
// is not misread. Written on its own, so QMAP's decodes_ pushes never touch it.
struct QmapClickExt {
  int seq;        // click_seq of the click these fields belong to
  int kind;       // 1 = FT8/FT4 station, click_rf_hz = its RF; 2 = tune only, no call
  int offset_hz;  // put the station at 1500 or 500 Hz; 0 = Auto
  int fox;        // 1 = a Fox: click_rf_hz is its lowest stream
};
static_assert(sizeof(decodes_) + sizeof(QmapReverse) + sizeof(QmapClickExt) <= 4096,
              "decodes_ + reverse tail + click extension must fit the 4096-byte mem_qmap segment");

// WS's dial in kHz, after the click extension (layout mirrored in WS's
// qmapcom). WS rewrites it whenever the segment disagrees, so it is back
// within a tick of WS-MAP zeroing the segment at its start. An SDR input
// that knows no dial (RTL-SDR) follows it.
struct QmapDial {
  int dial_khz;   // 0 = not known (no WS, or an older WS)
};
static_assert(sizeof(decodes_) + sizeof(QmapReverse) + sizeof(QmapClickExt) + sizeof(QmapDial) <= 4096,
              "decodes_ + reverse tail + click extension + dial must fit the 4096-byte mem_qmap segment");

// The FlexRadio slice WS works, after the dial (layout mirrored in WS's
// qmapcom): "A@RYZEN", or WS's own "A@WS"; empty when WS has none (no Flex rig,
// an older WS). Following SmartSDR, our Flex input streams that slice's
// panadapter, so WS and WS-MAP work the same band.
struct QmapFlexSlice {
  char ws_slice[32];
};
static_assert(sizeof(decodes_) + sizeof(QmapReverse) + sizeof(QmapClickExt) + sizeof(QmapDial)
              + sizeof(QmapFlexSlice) <= 4096,
              "decodes_ + reverse tail + click extension + dial + Flex slice must fit the 4096-byte mem_qmap segment");

// Where the wideband decodes (FT8/FT4/FT2/JTTY/RTTY) are logged. Instance 1
// keeps the data directory's all_qmap.txt, as always, now with its Q65 lines
// too (ftninit); instances 2-4 log to their own instance-N/all_qmap.txt, so
// two WS-MAPs on the same band no longer interleave unlabelled lines in one
// file.
static QString wideDecodeLog(int instanceId)
{
  return instanceId > 1
      ? QDir(qmapInstanceDir(qmapDataDir(), instanceId)).absoluteFilePath("all_qmap.txt")
      : QDir(qmapDataDir()).absoluteFilePath("all_qmap.txt");
}

//-------------------------------------------------- MainWindow constructor
MainWindow::MainWindow(QString const& settings_filename, QWidget *parent) :
  QMainWindow(parent),
  ui(new Ui::MainWindow),
  m_appDir {QApplication::applicationDirPath ()},
  m_dataDir {qmapDataDir ()},
  m_settings_filename {!settings_filename.isEmpty()
                       ? settings_filename
                       // Same (idempotent) resolution+migration main() already
                       // did for its early sample-rate peek.
                       : qmapSettingsFile(m_appDir, m_dataDir)},
  m_astro_window {new Astro {m_settings_filename}},
  m_wide_graph_window {new WideGraph {m_settings_filename}},
  m_bandmap_window {new BandMap {m_settings_filename}},
  m_radio_panel_window {new RadioPanel {m_settings_filename}},
  m_jttychat_window {new JttyChat {m_settings_filename}},
  m_rttychat_window {new JttyChat {m_settings_filename, QStringLiteral ("RTTY")}},
  m_gui_timer {new QTimer {this}}
{
  ui->setupUi(this);
//  ui->decodedTextBrowser->clear();
  // FT8/FT4-wide adds >10,000 rows an hour; unbounded, a DX Call change
  // (refreshDxHighlight) froze the GUI for hours. all_qmap.txt keeps them all.
  ui->decodedTextBrowser->document()->setMaximumBlockCount(5000);
  // The decode panel's colors come from the scheme (m_decodeBg/m_decodeText,
  // loaded in readSettings further down). The palette must be forced either
  // way: in a dark system appearance Qt hands the browser light text, which
  // vanished on the scheme's row backgrounds.
  applyDecodePalette();
  ui->decodedTextBrowser->document()->setUndoRedoEnabled(false);
  {
    // Help -> FT8/FT4-wide: settings, Wide Graph view, mouse and keys. Created
    // here so mainwindow.ui stays unchanged; one non-modal window at a time.
    QAction* help = new QAction("FT8/FT4-wide: settings, mouse and keys", this);
    ui->menuHelp->insertAction(ui->actionAbout, help);
    connect(help, &QAction::triggered, this, [this]() {
      static QPointer<QDialog> dlg;
      if (!dlg) {
        dlg = new QDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setWindowTitle("FT8/FT4-wide: settings, mouse and keys");
        QTextBrowser* text = new QTextBrowser(dlg);
        {
          QFont f = text->font();              // WS-MAP has no font setting: 11 pt to be readable
          f.setPointSize(11);
          text->setFont(f);
        }
        text->setHtml(
          "<h3>Getting started</h3>"
          "<ul>"
          "<li><b>Mode &rarr; FT8 wide / FT4 wide / FT2 wide</b>: decode FT8 and/or FT4 across a window of the IQ stream "
          "(all can run together; Q65 decoding is parked meanwhile). FT2 (3.75 s periods, four per 15 s) is decoded only "
          "in the slices around the band's FT2 dial (14.084, 7.052, 21.144 ...), and shares the FT4 column of the Band Map. <b>View &rarr; Band Map columns</b> chooses the layout: one column, FT8 | FT4, FT8 | FT4 | DX/JTTY, or one column per mode.</li>"
          "<li><b>Mode &rarr; JTTY wide</b>: skim JTTY (no T/R period, free-running messages) continuously around the band's "
          "JTTY dial (14.090, 7.078, 21.090 ...), one decoder process per 2.6 kHz slice; <b>JTTY contest window</b> covers "
          "the band's RTTY contest span instead (20 m 14.080-14.150, about 27 slices - roughly one CPU core per 10 slices; "
          "the workers run at low priority so the FT8/FT4 period decoders keep their CPU). A JTTY line is shown when the message "
          "is complete and either longer than one frame or on a confirmed channel (a callsign decoded there twice within "
          "ten minutes) - the decoder's wide search passes a random one-frame message now and then, and those are held back "
          "and expire. A click puts WS in JTTY on that station.</li>"
          "<li><b>View &rarr; JTTY Chat</b>: a reading window for JTTY - one channel's conversation in time order with the "
          "message being received growing in place (or all channels interleaved), the stations heard on the channel beside "
          "it (click one to work it). With <i>Follow clicks</i> on, a click on any JTTY station selects its channel.</li>"
          "<li><b>Mode &rarr; FT8 wide settings...</b>: the decode window and the click behaviour (below).</li>"
          "<li><b>View &rarr; Click to synchronize WS</b> (on): clicks in the Wide Graph tune WS.</li>"
          "<li>The bridge follows WS's band, WS-MAP follows the bridge: a band change in WS moves the decode "
          "window and the Wide Graph view to that band.</li>"
          "</ul>"
          "<h3>CPU needed</h3>"
          "<p>Measured on 20 m with a 256 kHz stream (a 9955HX, 32 threads; scale for your machine):</p>"
          "<ul>"
          "<li><b>FT8 wide</b>, 48 kHz / 12 slices, depth 3: about 15 CPU-seconds per 15 s period, i.e. one core on average, "
          "but wanted as a burst right after the period (2-3 s on many cores, 8-10 s on two). A period whose decode is still "
          "running at the next trigger is skipped.</li>"
          "<li><b>FT4 wide</b>: about 2 CPU-seconds per 7.5 s; <b>FT2 wide</b>: well under one CPU-second per quarter period.</li>"
          "<li><b>JTTY wide</b> around the dial: 2 workers, about 0.2 core continuously. <b>JTTY contest window</b> (20 m: 27 workers): "
          "about one core per 10 slices on a busy band, 2-3 cores continuously, plus 0.1-0.2 core in WS-MAP itself. "
          "The workers run at low priority, so the period decoders keep their CPU and JTTY lags when the machine is full.</li>"
          "</ul>"
          "<p>Rule of thumb: 4 cores for FT8/FT4/FT2 wide plus JTTY around the dial; 8 or more for the contest window.</p>"
          "<h3>FT8 wide settings</h3>"
          "<ul>"
          "<li><b>Window centre (band)</b>: <i>Auto</i> covers the band's FT8, FT4 and DXpedition frequencies; "
          "<i>Bridge centre</i> follows the stream; <i>Manual</i> = your own centre. Kept per band.</li>"
          "<li><b>Window width</b> (default 48 kHz), <b>Decode depth</b> 1-3 (3 costs about twice 2), "
          "<b>Worker processes</b> (auto = CPU cores), <b>jt9 executable</b>.</li>"
          "<li><b>Mark Fox-style stations</b>: stations sending DXpedition messages "
          "(\"K1ABC RR73; W9XYZ &lt;KH7Z&gt; -11\") are shown in orange. Marking only - WS is not switched "
          "to Hound; in the normal FT8 segment these are mostly MSHV multi-answer stations, worked in normal "
          "mode. For a real F/H DXpedition switch Hound on in WS.</li>"
          "<li><b>Click tunes WS</b>: where a clicked station lands in WS's passband - Auto (1500 Hz; with "
          "Hound switched on in WS: Rx 500 / Tx 1500), 1500 Hz or 500 Hz. WS keeps its standard dial when the "
          "station fits, else it steps the dial in 3 kHz.</li>"
          "</ul>"
          "<h3>Wide Graph view</h3>"
          "<ul>"
          "<li><b>View</b>: <i>stream centre</i>, <i>decode window</i>, or <i>manual</i> with the MHz box "
          "(its arrows move the view). <b>Span</b> sets the width.</li>"
          "<li>Each band keeps its own view. A band without one, <b>Home</b> and a double click on the "
          "frequency scale give the band's default: centred on FT8 + FT4 when a 20 kHz view holds both "
          "(20 m 14.0785), else on FT8 (40 m 7.0755).</li>"
          "<li>Ticks every kHz when zoomed in. Callsigns outside the view are not shown.</li>"
          "</ul>"
          "<h3>Mouse</h3>"
          "<table cellpadding='3'>"
          "<tr><td><b>Wheel</b> over the wide waterfall</td><td>zoom around the cursor</td></tr>"
          "<tr><td><b>Drag</b> the frequency scale</td><td>move the view up / down the band</td></tr>"
          "<tr><td><b>Double click</b> the frequency scale</td><td>the band's default view</td></tr>"
          "<tr><td><b>Click</b> in the wide waterfall</td><td>move the zoom panel (lower waterfall) only</td></tr>"
          "<tr><td><b>Ctrl+click</b> in the wide waterfall</td><td>also tune WS there (to a station within "
          "&plusmn;25 Hz, else to the bare frequency)</td></tr>"
          "<tr><td><b>Click</b> a callsign</td><td>select the station and tune WS to it</td></tr>"
          "<tr><td><b>Double click</b> a callsign</td><td>... and start the QSO</td></tr>"
          "<tr><td><b>Click</b> in the zoomed waterfall</td><td>tune WS to the station there "
          "(Hz-exact); double click starts the QSO</td></tr>"
          "</table>"
          "<h3>Keys</h3>"
          "<p>Click into the waterfall first.</p>"
          "<table cellpadding='3'>"
          "<tr><td><b>&rarr; / &uarr;</b>, <b>&larr; / &darr;</b></td><td>up / down the band by a tenth of "
          "the view</td></tr>"
          "<tr><td>with <b>Shift</b> / <b>Ctrl</b></td><td>half a view / 1 kHz</td></tr>"
          "<tr><td><b>Page Up / Page Down</b></td><td>a whole view</td></tr>"
          "<tr><td><b>+ / -</b></td><td>zoom in / out</td></tr>"
          "<tr><td><b>Home</b></td><td>the band's default view</td></tr>"
          "</table>");
        QDialogButtonBox* close = new QDialogButtonBox(QDialogButtonBox::Close, dlg);
        connect(close, &QDialogButtonBox::rejected, dlg.data(), &QDialog::close);
        QVBoxLayout* lay = new QVBoxLayout(dlg);
        lay->addWidget(text);
        lay->addWidget(close);
        dlg->resize(760, 820);
      }
      dlg->show();
      dlg->raise();
      dlg->activateWindow();
    });
  }
  ui->labUTC->setStyleSheet( \
        "QLabel { background-color : black; color : yellow; }");
  ui->labFreq->setStyleSheet( \
        "QLabel { background-color : black; color : yellow; }");
  ui->labTol1->setStyleSheet( \
        "QLabel { background-color : white; color : black; }");
  ui->labTol1->setFrameStyle(QFrame::Panel | QFrame::Sunken);

  m_ft8 = new Ft8Wide(this);
  connect(m_ft8, &Ft8Wide::decodes, this, &MainWindow::onFt8Decodes);
  connect(m_ft8, &Ft8Wide::status, this, &MainWindow::showStatusMessage);
  for (TextSkim* s : {&m_jtty, &m_rtty}) {
    s->wide = new JttyWide(this);
    connect(s->wide, &JttyWide::update, this, [this, s](const JttyUpdate& u) { onJttyUpdate(*s, u); });
    connect(s->wide, &JttyWide::status, this, &MainWindow::showStatusMessage);
  }
  m_rtty.wide->setWorker("rttyskim", "RTTY");
  // The RTTY Chat squelch is rttyskim's threshold; a change restarts the slices.
  auto rttySquelch = [this](double db) {
    m_rtty.wide->setWorkerArgs(QStringList() << "--threshold" << QString::number(db, 'f', 1));
  };
  rttySquelch(m_rttychat_window->squelch());
  connect(m_rttychat_window.data(), &JttyChat::squelchChanged, this, rttySquelch);
  m_jtty.chat = m_jttychat_window.data();
  m_rtty.chat = m_rttychat_window.data();
  for (QAction* a : {ui->actionQ65A, ui->actionQ65B, ui->actionQ65C, ui->actionQ65D, ui->actionQ65E})
    connect(a, &QAction::triggered, this, [this]{
      if (m_modeFT8 || m_modeFT4 || m_modeFT2 || m_modeJTTY || m_modeRTTY) { m_modeRTTY=false; setWideMode(false, false, false, false); }
    });

  QActionGroup* paletteGroup = new QActionGroup(this);
  ui->actionCuteSDR->setActionGroup(paletteGroup);
  ui->actionLinrad->setActionGroup(paletteGroup);
  ui->actionAFMHot->setActionGroup(paletteGroup);
  ui->actionBlue->setActionGroup(paletteGroup);

  QActionGroup* modeGroup2 = new QActionGroup(this);
  ui->actionQ65A->setActionGroup(modeGroup2);
  ui->actionQ65B->setActionGroup(modeGroup2);
  ui->actionQ65C->setActionGroup(modeGroup2);
  ui->actionQ65D->setActionGroup(modeGroup2);
  ui->actionQ65E->setActionGroup(modeGroup2);

  QActionGroup* saveGroup = new QActionGroup(this);
  ui->actionNone->setActionGroup(saveGroup);
  ui->actionSave_all->setActionGroup(saveGroup);
  ui->actionSave_decoded->setActionGroup(saveGroup);

  QActionGroup* tickGroup = new QActionGroup(this);
  ui->actionTick_5kHz->setActionGroup(tickGroup);
  ui->actionTick_10kHz->setActionGroup(tickGroup);
  ui->actionTick_20kHz->setActionGroup(tickGroup);
  ui->actionTick_50kHz->setActionGroup(tickGroup);

  QActionGroup* transparencyGroup = new QActionGroup(this);
  ui->actionTransparency_None  ->setActionGroup(transparencyGroup);
  ui->actionTransparency_Low   ->setActionGroup(transparencyGroup);
  ui->actionTransparency_Medium->setActionGroup(transparencyGroup);
  ui->actionTransparency_High  ->setActionGroup(transparencyGroup);

  QActionGroup* fontGroup = new QActionGroup(this);
  ui->actionCallsign_font_small ->setActionGroup(fontGroup);
  ui->actionCallsign_font_normal->setActionGroup(fontGroup);
  ui->actionCallsign_font_medium->setActionGroup(fontGroup);
  ui->actionCallsign_font_large ->setActionGroup(fontGroup);

  QActionGroup* positionGroup = new QActionGroup(this);
  ui->actionCallsign_position_top      ->setActionGroup(positionGroup);
  ui->actionCallsign_position_below_top->setActionGroup(positionGroup);
  ui->actionCallsign_position_bottom   ->setActionGroup(positionGroup);

  QActionGroup* bandMapColumnsGroup = new QActionGroup(this);
  ui->actionBandMap_single    ->setActionGroup(bandMapColumnsGroup);
  ui->actionBandMap_ft8_ft4   ->setActionGroup(bandMapColumnsGroup);
  ui->actionBandMap_ft8_ft4_dx->setActionGroup(bandMapColumnsGroup);
  ui->actionBandMap_per_mode  ->setActionGroup(bandMapColumnsGroup);

  updateWindowTitle();

  connect(&soundInThread, SIGNAL(readyForFFT(int)), this, SLOT(dataSink(int)));
  connect(&soundInThread, &SoundInThread::periodComplete, this, &MainWindow::onPeriodComplete);
  connect(&soundInThread, SIGNAL(error(QString)), this, SLOT(showSoundInError(QString)));
  connect(&soundInThread, SIGNAL(status(QString)), this, SLOT(showStatusMessage(QString)));
  createStatusBar();
  connect(m_gui_timer, &QTimer::timeout, this, &MainWindow::guiUpdate);

  m_waterfallAvg=1;
  m_network=true;
  m_restart=false;
  m_myCall="K1JT";
  m_myGrid="FN20qi";
  m_myCallColor=0;
  m_saveDir="";
  m_azelDir="";
  m_loopall=false;
  m_startAnother=false;
  m_saveAll=false;
  m_saveDecoded=false;
  m_sec0=-1;
  m_hsym0=-1;
  m_palette="CuteSDR";
  m_nutc0=9999;
  m_NB=false;
  m_mode="Q65";
  m_udpPort=50004;
  m_modeQ65=0;
  m_TRperiod=60;

  xSignalMeter = new SignalMeter(ui->xMeterFrame);
  xSignalMeter->resize(50, 160);

//Attach or create a memory segment to be shared with WSJT-X.
  int memSize=4096;
  {
    QSettings peek {m_settings_filename, QSettings::IniFormat};
    SettingsGroup g {&peek, "Common"};
    int id = peek.value("InstanceId", 1).toInt();
    if (id < 1 || id > 4) id = 1;
    const QString key = (id == 1) ? QStringLiteral("mem_qmap")
                                  : QString("mem_qmap_%1").arg(id);
    mem_qmap.setKey(key);
    std::fprintf(stderr, "[qmap] mem_qmap key: %s (instance ID %d)\n",
                 key.toUtf8().constData(), id);
  }
  if(!mem_qmap.attach()) {
    if(!mem_qmap.create(memSize)) {
      msgBox("Unable to create shared memory segment mem_qmap.");
    }
  }
  ipc_wsjtx = (int*)mem_qmap.data();
  mem_qmap.lock();
  memset(ipc_wsjtx,0,memSize);         //Zero all of shared memory
  mem_qmap.unlock();

  {
    QSettings peek {m_settings_filename, QSettings::IniFormat};
    SettingsGroup g {&peek, "Common"};
    int id = peek.value("InstanceId", 1).toInt();
    if (id < 1 || id > 4) id = 1;
    mem_qmap_meta.setKey(QString("mem_qmap_meta_%1").arg(id));
    if (!mem_qmap_meta.attach()) {
      if (mem_qmap_meta.create(sizeof(QmapMetaLayout))) {
        mem_qmap_meta.lock();
        memset(mem_qmap_meta.data(), 0, sizeof(QmapMetaLayout));
        mem_qmap_meta.unlock();
      }
    }
  }

//  fftwf_import_wisdom_from_filename (QDir {m_appDir}.absoluteFilePath ("qmap_wisdom.dat").toLocal8Bit ());
  readSettings();		             //Restore user's setup params
  updateWindowTitle();                        // now m_instanceId/m_configName are loaded
  if (m_wide_graph_window) m_wide_graph_window->setInstanceLabel(m_instanceId, m_configName);
  publishConfigNameToMeta();
  updatePSKReporter();

  m_pbdecoding_style1="QPushButton{background-color: cyan; \
      border-style: outset; border-width: 1px; border-radius: 5px; \
      border-color: black; min-width: 5em; padding: 3px;}";
  m_pbmonitor_style="QPushButton{background-color: #00ff00; \
      border-style: outset; border-width: 1px; border-radius: 5px; \
      border-color: black; min-width: 5em; padding: 3px;}";
  m_pbmonitor_style2="QPushButton{background-color: #ffff00; \
      border-style: outset; border-width: 1px; border-radius: 5px; \
      border-color: black; min-width: 5em; padding: 3px;}";
  m_pbmonitor_style3="QPushButton{background-color: #00ffff; \
       border-style: outset; border-width: 1px; border-radius: 5px; \
      border-color: black; min-width: 5em; padding: 3px;}";
  m_pbAutoOn_style="QPushButton{background-color: red; \
      border-style: outset; border-width: 1px; border-radius: 5px; \
      border-color: black; min-width: 5em; padding: 3px;}";

  // Reopen the Astro window only if it was open when QMAP last exited
  // (visibility captured in closeEvent, persisted as "AstroOpen").
  if(m_astroOpen) on_actionAstro_Data_triggered();
  on_actionWide_Waterfall_triggered();
  if (m_astro_window) m_astro_window->setFontSize (m_astroFont);

  if(m_modeQ65==1) on_actionQ65A_triggered();
  if(m_modeQ65==2) on_actionQ65B_triggered();
  if(m_modeQ65==3) on_actionQ65C_triggered();
  if(m_modeQ65==4) on_actionQ65D_triggered();
  if(m_modeQ65==5) on_actionQ65E_triggered();
  m_ft8->setInstanceId(m_instanceId);
  if(m_modeFT8 || m_modeFT4 || m_modeFT2 || m_modeJTTY || m_modeRTTY) setWideMode(m_modeFT8, m_modeFT4, m_modeFT2, m_modeJTTY);

  connect(&watcher3, SIGNAL(finished()),this,SLOT(decoderFinished()));

// Assign input device and start input thread
  soundInThread.setRate(96000.0);
  soundInThread.setBufSize(10*7056);
  soundInThread.setNetwork(m_network);
  soundInThread.setPort(m_udpPort);
  soundInThread.setPeriod(m_TRperiod);
  if (m_iqInput == "flex") {
    m_flexInput = new FlexInput(this);
    connect(m_flexInput, &FlexInput::status, this, [this](const QString& s) {
      std::fprintf(stderr, "[qmap] %s\n", s.toUtf8().constData());
      showStatusMessage(s);
    });
    connect(m_flexInput, &FlexInput::panelState, m_radio_panel_window.data(), &RadioPanel::setState);
    // The radio refused the IQ rate and streams a lower one. main() sized the
    // DSP from flex_rate before the radio was asked, so at the wrong rate half
    // of every period would be zero-filled and nothing decodes. Remember the
    // rate the radio gives and restart at it, the way the Wide Graph restarts
    // when a bridge changes its rate.
    connect(m_flexInput, &FlexInput::rateRefused, this, [this](int asked, int got) {
      if (got != 96000 || m_flexRate == got) {   // a rate WS-MAP cannot run: say so, no restart loop
        showStatusMessage(tr("FlexRadio: the radio sends %1 kHz IQ, not %2 kHz - WS-MAP cannot decode it")
                              .arg(got / 1000).arg(asked / 1000));
        return;
      }
      std::fprintf(stderr, "[qmap] FlexRadio takes %d Hz DAX IQ, not %d Hz: restarting WS-MAP at %d Hz\n",
                   got, asked, got);
      m_flexRate = got;
      {
        QSettings settings(m_settings_filename, QSettings::IniFormat);
        settings.setValue("Radio/flex_rate", got);   // before the new instance reads it
      }
      qmap_runtime::g_relaunch = true;   // main() starts the new one once this one has let go of the radio
      close();
    });
    connect(m_flexInput, &FlexInput::radioChanged, this, [this](const QString& name) {
      m_iqSourceName = QStringLiteral("FlexRadio") + (name.isEmpty() ? QString() : QStringLiteral(" ") + name);
      updateWindowTitle();
      if (m_wide_graph_window) m_wide_graph_window->setSourceLabel(m_iqSourceName);
    });
    m_iqSourceName = QStringLiteral("FlexRadio");
    if (m_wide_graph_window) m_wide_graph_window->setSourceLabel(m_iqSourceName);
    FlexInput* const fi = m_flexInput;
    soundInThread.setPacketSource([fi](char* buf, int maxBytes) { return fi->pop(buf, maxBytes); });
    QHash<QString, quint64> centres;   // [Radio] flex_centres "20m=14.150000;6m=50.250000"
    for (const QString& kv : m_flexCentres.split(';', SkipEmptyParts)) {
      const int eq = kv.indexOf('=');
      const double mhz = eq > 0 ? kv.mid(eq + 1).toDouble() : 0.0;
      if (mhz > 0.0) centres.insert(kv.left(eq).trimmed(), quint64(mhz * 1e6 + 0.5));
    }
    m_flexInput->start(m_flexHost, m_flexRate,
                       m_flexPan == "own" ? FlexInput::Panadapter::Own
                                          : FlexInput::Panadapter::FollowSmartSDR,
                       centres, m_flexSlice);
    // Own panadapter: come up on the band we were last given, the way the
    // RTL-SDR and SDRplay inputs take their dial on start(). Ignored while we
    // follow SmartSDR's panadapter, where its TX slice sets the band.
    if (m_rtlDialHz > 0) m_flexInput->setDial(quint64(m_rtlDialHz));
  } else if (m_iqInput == "rtl") {
    m_rtlInput = new RtlInput(this, qmap_runtime::activeRateHz());
    connect(m_rtlInput, &RtlInput::status, this, [this](const QString& s) {
      std::fprintf(stderr, "[qmap] %s\n", s.toUtf8().constData());
      showStatusMessage(s);
    });
    connect(m_rtlInput, &RtlInput::deviceChanged, this, [this](const QString& name) {
      m_iqSourceName = QStringLiteral("RTL-SDR") + (name.isEmpty() ? QString() : QStringLiteral(" ") + name);
      updateWindowTitle();
      if (m_wide_graph_window) m_wide_graph_window->setSourceLabel(m_iqSourceName);
    });
    m_iqSourceName = QStringLiteral("RTL-SDR");
    if (m_wide_graph_window) m_wide_graph_window->setSourceLabel(m_iqSourceName);
    RtlInput* const ri = m_rtlInput;
    soundInThread.setPacketSource([ri](char* buf, int maxBytes) { return ri->pop(buf, maxBytes); });
    m_rtlInput->start(m_rtlSerial, m_rtlGain, m_rtlDirect, quint64(sdrTuneFor(m_rtlDialHz)), m_rtlPpm);
  } else if (m_iqInput == "sdrplay") {
    m_playInput = new SdrplayInput(this, qmap_runtime::activeRateHz());
    connect(m_playInput, &SdrplayInput::status, this, [this](const QString& s) {
      std::fprintf(stderr, "[qmap] %s\n", s.toUtf8().constData());
      showStatusMessage(s);
    });
    connect(m_playInput, &SdrplayInput::deviceChanged, this, [this](const QString& name) {
      m_iqSourceName = QStringLiteral("SDRplay") + (name.isEmpty() ? QString() : QStringLiteral(" ") + name);
      updateWindowTitle();
      if (m_wide_graph_window) m_wide_graph_window->setSourceLabel(m_iqSourceName);
    });
    m_iqSourceName = QStringLiteral("SDRplay");
    if (m_wide_graph_window) m_wide_graph_window->setSourceLabel(m_iqSourceName);
    SdrplayInput* const pi = m_playInput;
    soundInThread.setPacketSource([pi](char* buf, int maxBytes) { return pi->pop(buf, maxBytes); });
    // View > Radio panel: the RSP's gain, live, and its level. Made before
    // start(), which reports the device and the gain straight away.
    m_playPanel = new SdrplayPanel(m_playInput);
    m_playPanel->setGain(m_playAgc, m_playGr, m_playLna);
    m_radio_panel_window->setRadioWidget(m_playPanel);
    connect(m_playPanel, &SdrplayPanel::gainRequested, this, [this](bool agc, int gr, int lna) {
      m_playAgc = agc;
      m_playGr = gr;
      m_playLna = lna;
      m_playInput->setGain(agc, gr, lna);
      QSettings settings(m_settings_filename, QSettings::IniFormat);   // kept at once, as Settings would
      settings.setValue("Radio/sdrplay_agc", agc);
      settings.setValue("Radio/sdrplay_gr", gr);
      settings.setValue("Radio/sdrplay_lna", lna);
    });
    const qint64 tune = sdrTuneFor(m_rtlDialHz);
    m_playPanel->setTuning(m_rtlDialHz, tune);
    m_playInput->start(m_playSerial, m_playAgc, m_playGr, m_playLna, quint64(tune), m_playPpm);
  }
  // Frequency menu: RTL-SDR / SDRplay only (a Flex has its own dial). The
  // band items are the .ui's actionDial_<band>, their dials the band table's.
  // Radio panel: the FlexRadio input feeds it; any other input says so in one line.
  m_radio_panel_window->setInstanceLabel(QStringLiteral("WS-MAP %1").arg(m_instanceId));
  if (!m_flexInput && !m_playInput)
    m_radio_panel_window->setNoRadio(tr("The IQ input is not a FlexRadio or an SDRplay (File > Settings > SDR setup)"));
  {
    // View menu: "Radio panel" checked while it is open (N1AV)
    auto syncPanel = [this] {
      ui->actionRadio_panel->setChecked(m_radio_panel_window && m_radio_panel_window->isVisible());
    };
    connect(ui->menuView, &QMenu::aboutToShow, this, syncPanel);
    connect(ui->actionRadio_panel, &QAction::triggered, this, syncPanel, Qt::QueuedConnection);
  }
  if (m_flexInput) m_radio_panel_window->setAntennaGeniusAddress(m_agHost);
  // ... and for a FlexRadio on a panadapter of OUR own, where standalone there
  // is no SmartSDR station and no WS to pick the band for us. Following
  // SmartSDR's panadapter the comment above holds and the menu stays off.
  ui->menuFrequency->setEnabled(m_rtlInput || m_playInput
                                || (m_flexInput && m_flexPan == QLatin1String("own")));
  ui->actionFollow_WS->setChecked(m_sdrFollowWs);
  {
    // Frequency > Keep WS's dial in the center (SM4GGC): the window's centre
    // is the dial itself, picked or WS's, in 1 kHz steps; a dial WS moves
    // inside the window waits for the next period. Made here, not in the .ui.
    m_actCenterDial = new QAction(tr("Keep WS's dial in the center"), this);
    m_actCenterDial->setCheckable(true);
    m_actCenterDial->setChecked(m_sdrCenterDial);
    m_actCenterDial->setToolTip(tr("<html><head/><body><p>RTL-SDR and SDRplay: the window's center is "
                                   "the dial - the one picked in this menu or, with Follow WS, WS's dial "
                                   "(it follows in 1 kHz steps, from the next period on, so no decode is "
                                   "split by a retune). Unticked, a dial in a band's first window keeps "
                                   "the window at the band edge (14.000 - 14.192 for 14.074 at 192 kHz), "
                                   "so every digital segment fits.</p></body></html>"));
    const QList<QAction*> acts = ui->menuFrequency->actions();
    const int at = acts.indexOf(ui->actionFollow_WS);
    ui->menuFrequency->insertAction(at >= 0 && at + 1 < acts.size() ? acts.at(at + 1) : nullptr, m_actCenterDial);
    ui->menuFrequency->setToolTipsVisible(true);
    connect(m_actCenterDial, &QAction::toggled, this, [this](bool on) {
      m_sdrCenterDial = on;
      if (m_rtlDialHz > 0) setSdrDial(m_rtlDialHz, true);
    });
  }
  if (m_wide_graph_window)
    connect(m_wide_graph_window.get(), &WideGraph::spanChanged, this, [this] {
      if ((m_rtlInput || m_playInput) && m_rtlDialHz > 0 && m_sdrCentreHz) setSdrDial(m_rtlDialHz, true);
    });
  if ((m_rtlInput || m_playInput) && m_rtlDialHz > 0) setSdrDial(m_rtlDialHz, true);
  ui->actionWrite_log_file->setChecked(m_logFile);
  {
    int nBands = 0;
    const flexbands::Band* bands = flexbands::bands(&nBands);
    for (int k = 0; k < nBands; ++k) {
      QAction* a = findChild<QAction*>(QStringLiteral("actionDial_") + bands[k].name);
      const qint64 hz = qint64(bands[k].dial);
      if (a) connect(a, &QAction::triggered, this, [this, hz] { setSdrDial(hz, false); });
    }
  }
  soundInThread.start(QThread::HighestPriority);

  m_monitoring=true;                           // Start with Monitoring ON
  soundInThread.setMonitoring(m_monitoring);
  m_diskData=false;
  m_wide_graph_window->setFcal(m_fCal);
  m_wide_graph_window->setFsample(qmap_runtime::activeRateHz());
  m_wide_graph_window->setIqRateLabel(qmap_runtime::activeRateHz(),
                                      QString::fromLatin1(qmap_runtime::rateSourceLabel()));
  QString rev{"WS-MAP v" + QCoreApplication::applicationVersion() + " " + revision()};
  m_revision=rev;

// Create "m_worked", a dictionary of all calls in wsjt.log
  QFile f("wsjt.log");
  f.open(QIODevice::ReadOnly);
  if(f.isOpen()) {
    QTextStream in(&f);
    QString line,t,callsign;
    for(int i=0; i<99999; i++) {
      line=in.readLine();
      if(line.length()<=0) break;
      t=line.mid(18,12);
      callsign=t.mid(0,t.indexOf(","));
      m_worked[callsign]=true;
    }
    f.close();
  }

// Read items for fAddComboBox
  ui->fAddComboBox->addItem (0);
  ui->fAddComboBox->setItemText(0, QString::number(m_fAdd));
  QFile g("fadd.txt");
  QTextStream stream(&g);
  if(g.open (QIODevice::ReadOnly | QIODevice::Text)) {
    while (!stream.atEnd()) {
      QString fAddline = stream.readLine();
      if (fAddline != "") ui->fAddComboBox->addItem (fAddline);
    }
    stream.flush();
    g.close();
  }

  if(ui->actionLinrad->isChecked()) on_actionLinrad_triggered();
  if(ui->actionCuteSDR->isChecked()) on_actionCuteSDR_triggered();
  if(ui->actionAFMHot->isChecked()) on_actionAFMHot_triggered();
  if(ui->actionBlue->isChecked()) on_actionBlue_triggered();

  connect (m_wide_graph_window.get (), &WideGraph::freezeDecode2, this, &MainWindow::freezeDecode);
  connect (m_wide_graph_window.get (), &WideGraph::f11f12, this, &MainWindow::bumpDF);
  connect (m_wide_graph_window.get (), &WideGraph::callsignClicked,
           this, &MainWindow::handleCallsignClick);
  connect (m_wide_graph_window.get (), &WideGraph::tuneClicked,
           this, &MainWindow::handleTuneClick);
  connect (m_wide_graph_window.get (), &WideGraph::bandChanged, this, [this] (QString const& band) {
    if (m_bandmap_window) {
      m_bandmap_window->clearEntries ();   // the old band's stations
      m_bandmap_window->setBand (band);    // title bar: "40m - Band Map"
    }
  });
  connect (m_bandmap_window.get (), &BandMap::callsignClicked,
           this, &MainWindow::handleCallsignClick);
  // A click on a station in a chat window works it in that window's mode
  // (RTTY: WS switches to RTTY and tunes it to Rx 1500, receive only).
  for (JttyChat* chat : {m_jttychat_window.data (), m_rttychat_window.data ()}) {
    QString const mode = chat == m_rttychat_window.data () ? "RTTY" : "JTTY";
    connect (chat, &JttyChat::stationClicked, this, [this, mode] (QString const& call, double rfHz) {
      const double freq_khz = (rfHz - std::floor(datcom_.fcenter)*1.0e6)/1000.0;
      handleCallsignClick(call, freq_khz, QString(), mode, -1, freq_khz - 1.5, false);
    });
  }
  connect (m_wide_graph_window.get (), &WideGraph::bandChanged, this, [this] (QString const& band) {
    for (JttyChat* chat : {m_jttychat_window.data (), m_rttychat_window.data ()}) {
      if (!chat) continue;
      chat->clearAll ();
      chat->setBand (band);   // title bar: "40m - JTTY Chat" / "40m - RTTY Chat"
    }
  });

  ui->decodedTextBrowser->viewport()->installEventFilter(this);

  ui->actionShow_callsigns_on_Waterfall->setChecked(m_wide_graph_window->decodeLabelsEnabled());
  connect (ui->actionShow_callsigns_on_Waterfall, &QAction::toggled,
           m_wide_graph_window.get (), &WideGraph::setDecodeLabelsEnabled);
  connect (m_wide_graph_window.get (), &WideGraph::decodeLabelsEnabledChanged,
           ui->actionShow_callsigns_on_Waterfall, &QAction::setChecked);

  {
    // View -> Mode segments (FT8/FT4-wide): the segment brackets in the Wide
    // Graph scale; the state lives in WideGraph (0 = show, 1 FT8, 2 FT4, 3 DX,
    // 4 FT2, 5 JTTY, 6 RTTY - the everyday or, with RTTY contest window, the contest segments).
    auto* wg = m_wide_graph_window.get();
    wg->setRttyContest(m_rttyContest);
    wg->setJttyContest(m_jttyContest);
    QAction* const segActs[] = {ui->actionSegments_show, ui->actionSegments_FT8,
                                ui->actionSegments_FT4, ui->actionSegments_DX, ui->actionSegments_FT2,
                                ui->actionSegments_JTTY, ui->actionSegments_RTTY};
    for (int i = 0; i < 7; ++i) {
      segActs[i]->setChecked(wg->modeSegmentOption(i));
      connect(segActs[i], &QAction::toggled, wg, [wg, i](bool on) { wg->setModeSegmentOption(i, on); });
    }
  }

  {
    const int tk = m_wide_graph_window->tickSpacingKhz();
    if      (tk == 10) ui->actionTick_10kHz->setChecked(true);
    else if (tk == 20) ui->actionTick_20kHz->setChecked(true);
    else if (tk == 50) ui->actionTick_50kHz->setChecked(true);
    else               ui->actionTick_5kHz ->setChecked(true);  // 5 = default
    auto* wg = m_wide_graph_window.get();
    connect(ui->actionTick_5kHz,  &QAction::triggered,
            wg, [wg]{ wg->setTickSpacingKhz(5);  });
    connect(ui->actionTick_10kHz, &QAction::triggered,
            wg, [wg]{ wg->setTickSpacingKhz(10); });
    connect(ui->actionTick_20kHz, &QAction::triggered,
            wg, [wg]{ wg->setTickSpacingKhz(20); });
    connect(ui->actionTick_50kHz, &QAction::triggered,
            wg, [wg]{ wg->setTickSpacingKhz(50); });
  }

  // Callsign-overlay transparency:
  {
    const int a = m_wide_graph_window->decodeLabelAlpha();
    if      (a == 175) ui->actionTransparency_High  ->setChecked(true);
    else if (a == 200) ui->actionTransparency_Medium->setChecked(true);
    else if (a == 220) ui->actionTransparency_Low   ->setChecked(true);
    else               ui->actionTransparency_None  ->setChecked(true);
    auto* wg = m_wide_graph_window.get();
    connect(ui->actionTransparency_None,   &QAction::triggered,
            wg, [wg]{ wg->setDecodeLabelAlpha(255); });
    connect(ui->actionTransparency_Low,    &QAction::triggered,
            wg, [wg]{ wg->setDecodeLabelAlpha(220); });
    connect(ui->actionTransparency_Medium, &QAction::triggered,
            wg, [wg]{ wg->setDecodeLabelAlpha(200); });
    connect(ui->actionTransparency_High,   &QAction::triggered,
            wg, [wg]{ wg->setDecodeLabelAlpha(175); });
  }

  // Callsign-overlay font size: Small=7, Normal=8 (default), Medium=10, Large=12.
  {
    auto* wg = m_wide_graph_window.get();
    switch (wg->decodeLabelFontSize()) {
      case DecodeLabelFontSize::Small:
        ui->actionCallsign_font_small ->setChecked(true); break;
      case DecodeLabelFontSize::Medium:
        ui->actionCallsign_font_medium->setChecked(true); break;
      case DecodeLabelFontSize::Large:
        ui->actionCallsign_font_large ->setChecked(true); break;
      case DecodeLabelFontSize::Normal:
      default:
        ui->actionCallsign_font_normal->setChecked(true); break;
    }
    connect(ui->actionCallsign_font_small,  &QAction::triggered,
            wg, [wg]{ wg->setDecodeLabelFontSize(DecodeLabelFontSize::Small);  });
    connect(ui->actionCallsign_font_normal, &QAction::triggered,
            wg, [wg]{ wg->setDecodeLabelFontSize(DecodeLabelFontSize::Normal); });
    connect(ui->actionCallsign_font_medium, &QAction::triggered,
            wg, [wg]{ wg->setDecodeLabelFontSize(DecodeLabelFontSize::Medium); });
    connect(ui->actionCallsign_font_large,  &QAction::triggered,
            wg, [wg]{ wg->setDecodeLabelFontSize(DecodeLabelFontSize::Large);  });
  }

  // Callsign-overlay anchor position
  {
    auto* wg = m_wide_graph_window.get();
    switch (wg->decodeLabelPosition()) {
    case DecodeLabelPosition::Bottom:
      ui->actionCallsign_position_bottom->setChecked(true);
      break;
    case DecodeLabelPosition::BelowTop:
      ui->actionCallsign_position_below_top->setChecked(true);
      break;
    default:
      ui->actionCallsign_position_top->setChecked(true);
      break;
    }
    connect(ui->actionCallsign_position_top,    &QAction::triggered,
            wg, [wg]{ wg->setDecodeLabelPosition(DecodeLabelPosition::Top);    });
    connect(ui->actionCallsign_position_below_top, &QAction::triggered,
            wg, [wg]{ wg->setDecodeLabelPosition(DecodeLabelPosition::BelowTop); });
    connect(ui->actionCallsign_position_bottom, &QAction::triggered,
            wg, [wg]{ wg->setDecodeLabelPosition(DecodeLabelPosition::Bottom); });
  }

  // Band Map columns: single, FT8 | FT4, FT8 | FT4 | DX/JTTY (DX = FT8 from the
  // band's DXpedition dial upward, sent by the Wide Graph on each band change),
  // or one column per mode (no DX column).
  {
    auto* bm = m_bandmap_window.get();
    QAction* const colActs[] = {ui->actionBandMap_single, ui->actionBandMap_ft8_ft4,
                                ui->actionBandMap_ft8_ft4_dx, ui->actionBandMap_per_mode};
    colActs[bm->columns() - 1]->setChecked(true);
    for (int i = 0; i < 4; ++i)
      connect(colActs[i], &QAction::triggered, bm, [bm, i]{ bm->setColumns(i + 1); });
    connect(m_wide_graph_window.get (), &WideGraph::dxRangesChanged, bm, &BandMap::setDxRanges);
  }

  //default freq at startup for Doppler and Tsky
  datcom_.fcenter = 1296.150;
  
  // only start the guiUpdate timer after this constructor has finished
  QTimer::singleShot (0, [=] {
                           m_gui_timer->start(100); //Don't change the 100 ms!
                         });

  if (!qmap_runtime::g_open_path.isEmpty()) {
    const QString open_path = qmap_runtime::g_open_path;
    QTimer::singleShot(1000, this, [this, open_path] {
      m_path = open_path;
      m_monitoring = false;
      soundInThread.setMonitoring(m_monitoring);
      m_diskData = true;
      int dbDgrd = 0;
      int iret = 4;
      if (open_path.indexOf(".iq") > 0) {
        getfile(open_path, dbDgrd);
      } else if (startPlayback(open_path)) {
        iret = 0;
      } else {
        read_qm_(open_path.toLatin1(), &iret, open_path.length());
      }
      if (iret > 0) diskDat(iret);
    });
  }
  if (qmap_runtime::activeRateHz() == 96000) {
    lab8->setStyleSheet("QLabel{background-color: #b4ffb4}");
    lab8->setText("96 kHz");
  }
  if (qmap_runtime::activeRateHz() == 128000) {
    lab8->setStyleSheet("QLabel{background-color: #ffff9b}");
    lab8->setText("128 kHz");
  }
  if (qmap_runtime::activeRateHz() == 192000) {
    lab8->setStyleSheet("QLabel{background-color: #ffccff}");
    lab8->setText("192 kHz");
  }
  if (qmap_runtime::activeRateHz() == 256000) {
    lab8->setStyleSheet("QLabel{background-color: #aaffff}");
    lab8->setText("256 kHz");
  }
}

  //--------------------------------------------------- MainWindow destructor
MainWindow::~MainWindow()
{
  // Nothing the wideband decoders still report may reach this window once
  // it is being torn down: their slots write into widgets about to go.
  m_ft8->disconnect(this);
  m_jtty.wide->disconnect(this);
  m_rtty.wide->disconnect(this);
  writeSettings();
  all_done_();

  if (soundInThread.isRunning()) {
    soundInThread.quit();
    soundInThread.wait(3000);
  }
  delete ui;
}

//----------------------------------------------------- updateWindowTitle()
void MainWindow::updateWindowTitle()
{
  QString title = program_title ();
  if (!m_configName.isEmpty()) {
    // Multi-instance identity is set — show "ID N  name", e.g.
    // "QMAP — 1  1296 CQ". More informative than the raw INI basename.
    title += QString(" \xe2\x80\x94 %1  %2").arg(m_instanceId).arg(m_configName);
  } else {
    const QString default_path = QDir {m_dataDir}.absoluteFilePath("wsmap.ini");
    if (m_settings_filename != default_path) {
      const QString base = QFileInfo {m_settings_filename}.completeBaseName();
      if (!base.isEmpty()) title += " \xe2\x80\x94 " + base;   // em-dash
    }
  }
  // The IQ source when it is a built-in radio: "FlexRadio FLEX-8600 "Garage"".
  if (!m_iqSourceName.isEmpty()) title += " \xe2\x80\x94 " + m_iqSourceName;   // em-dash
  setWindowTitle (title);
}

//---------------------------------------------- publishConfigNameToMeta()
void MainWindow::publishConfigNameToMeta()
{
  if (!mem_qmap_meta.data()) return;   // not attached (shouldn't happen, but be safe)
  mem_qmap_meta.lock();
  char* base = static_cast<char*>(mem_qmap_meta.data());
  memset(base, 0, 32);
  const QByteArray nameBytes = m_configName.toUtf8().left(31);
  memcpy(base, nameBytes.constData(), nameBytes.size());
  mem_qmap_meta.unlock();
}

//-------------------------------------------------------- writeSettings()
void MainWindow::writeSettings()
{
  QSettings settings(m_settings_filename, QSettings::IniFormat);
  {
    SettingsGroup g {&settings, "MainWindow"};
    settings.setValue("geometry", saveGeometry());
    settings.setValue("MRUdir", m_path);
  }

  {
  SettingsGroup g {&settings, "Common"};
  settings.setValue("MyCall",m_myCall);
  settings.setValue("LogFile",m_logFile);
  settings.setValue("MyGrid",m_myGrid);
  settings.setValue("AstroFont",m_astroFont);
  settings.setValue("MyCallColor",m_myCallColor);
  settings.setValue("SaveDir",m_saveDir);
  settings.setValue("AzElDir",m_azelDir);
  settings.setValue("Fcal",m_fCal);
  settings.setValue("Fadd",m_fAdd);
  settings.setValue("NetworkInput", m_network);
  settings.setValue("paInDevice",m_paInDevice);
  settings.setValue("Scale_dB",m_dB);
  settings.setValue("UDPport",m_udpPort);
  settings.setValue("PaletteCuteSDR",ui->actionCuteSDR->isChecked());
  settings.setValue("PaletteLinrad",ui->actionLinrad->isChecked());
  settings.setValue("PaletteAFMHot",ui->actionAFMHot->isChecked());
  settings.setValue("PaletteBlue",ui->actionBlue->isChecked());
  settings.setValue("Mode",m_mode);
  settings.setValue("nModeQ65",m_modeQ65);
  settings.setValue("FT8Mode",m_modeFT8);
  settings.setValue("FT4Mode",m_modeFT4);
  settings.setValue("FT2Mode",m_modeFT2);
  settings.setValue("JTTYMode",m_modeJTTY);
  settings.setValue("JTTYContest",m_jttyContest);
  settings.setValue("RTTYContest",m_rttyContest);
  settings.setValue("RTTYWide",m_modeRTTY);
  for (auto it = m_ft8BandCentre.cbegin(); it != m_ft8BandCentre.cend(); ++it)
    settings.setValue("FT8CenterHz_" + it.key(), it.value());
  settings.setValue("FT8WidthHz",m_ft8cfg.widthHz);
  settings.setValue("FT8Depth",m_ft8cfg.depth);
  settings.setValue("FT8Workers",m_ft8cfg.workers);
  settings.setValue("FT8Jt9Path",m_ft8cfg.jt9Path);
  settings.setValue("FT8FoxDetect",m_ft8cfg.foxDetect);
  settings.setValue("FT8ClickOffset",m_ft8cfg.clickOffset);
  settings.setValue("SaveNone",ui->actionNone->isChecked());
  settings.setValue("SaveAll",ui->actionSave_all->isChecked());
  settings.setValue("SaveDecoded",ui->actionSave_decoded->isChecked());
  settings.setValue("ContinuousWaterfall",ui->continuous_waterfall->isChecked());
  settings.setValue("FaddControls",ui->actionFadd_controls->isChecked());
  settings.setValue("SyncWSJTX",ui->actionSync_WSJTX->isChecked());
  settings.setValue("AstroOpen",m_astroOpen);
  settings.setValue("NB",m_NB);
  settings.setValue("NBslider",m_NBslider);
  settings.setValue("MaxDrift",ui->sbMaxDrift->value());
  settings.setValue("Offset",ui->sbOffset->value());
  settings.setValue("Also30",m_bAlso30);
  settings.setValue("LiveCQEnabled",m_livecqEnabled);        //liveCQ
  settings.setValue("LiveCQDestOfficial",m_livecqOfficial);  //liveCQ
  settings.setValue("LiveCQDestN6NU",m_livecqN6NU);          //liveCQ
  settings.setValue("LiveCQDestCustom",m_livecqCustom);      //liveCQ
  settings.setValue("LiveCQW3SZAppId",m_livecqW3szAppId);    //liveCQ
  settings.setValue("otherUrl",m_otherUrl);                  //liveCQ
  settings.setValue("spotPSK",m_spotPSK);
  settings.setValue("PSKReporterTCPIP",m_spotPSKTcpIp);
  settings.setValue("FTol",m_tol);
  settings.setValue("InstanceId",m_instanceId);
  settings.setValue("ConfigName",m_configName);
  }   // end Common SettingsGroup

  {
  SettingsGroup colors_g {&settings, "Colors"};
  settings.setValue("my_call",    m_colorMyCall.name());
  settings.setValue("dx_call",    m_colorDxCall.name());
  settings.setValue("band_fox",   m_colorBandFox.name());
  settings.setValue("band_cq",    m_colorBandCq.name());
  settings.setValue("band_other", m_colorBandOther.name());
  settings.setValue("decode_bg",   m_decodeBg.name());
  settings.setValue("decode_text", m_decodeText.name());
  settings.setValue("scheme",      m_colorScheme);
  }   // end Colors SettingsGroup

  {
    SettingsGroup linrad_g {&settings, "Linrad"};
    settings.setValue("sample_rate_mode",
                      m_sampleRateModeOrZero == 0 ? QString("auto")
                                                  : QString::number(m_sampleRateModeOrZero));
    settings.setValue("host", m_linradHost);
    settings.setValue("tcp_port", m_linradTcpPort);
  }
  {
    SettingsGroup radio_g {&settings, "Radio"};
    settings.setValue("input", m_iqInput);
    settings.setValue("flex_host", m_flexHost);
    settings.setValue("flex_rate", m_flexRate);
    settings.setValue("flex_pan", m_flexPan);
    settings.setValue("flex_centres", m_flexCentres);
    settings.setValue("flex_slice", m_flexSlice);
    settings.setValue("ag_host", m_agHost);
    settings.setValue("rtl_serial", m_rtlSerial);
    settings.setValue("rtl_gain", m_rtlGain);
    settings.setValue("rtl_direct_auto", m_rtlDirect);
    settings.setValue("rtl_dial_hz", m_rtlDialHz);
    settings.setValue("sdr_follow_ws", m_sdrFollowWs);
    settings.setValue("sdr_center_dial", m_sdrCenterDial);
    settings.setValue("sdr_xvtr_if", m_xvtrIf);
    settings.setValue("sdr_xvtr_fadd", m_xvtrFadd);
    settings.setValue("rtl_ppm", m_rtlPpm);
    settings.setValue("sdrplay_ppm", m_playPpm);
    settings.setValue("sdrplay_serial", m_playSerial);
    settings.setValue("sdrplay_agc", m_playAgc);
    settings.setValue("sdrplay_gr", m_playGr);
    settings.setValue("sdrplay_lna", m_playLna);
  }
}

//---------------------------------------------------------- readSettings()
void MainWindow::readSettings()
{
  QSettings settings(m_settings_filename, QSettings::IniFormat);
  // Per-instance work dir (also the process cwd, set by main()): default home
  // for recordings and azel.dat. Not shared across instances -- .qm names are
  // bare UTC timestamps and azel.dat's Doppler line is band-dependent.
  const QString instanceDir =
      qmapInstanceDir(m_dataDir, qmapInstanceId(m_settings_filename));
  {
    SettingsGroup g {&settings, "MainWindow"};
    restoreGeometry(settings.value("geometry").toByteArray());
    m_path = settings.value("MRUdir", instanceDir + "/save").toString();
  }

  {
  SettingsGroup g {&settings, "Common"};
  m_myCall=settings.value("MyCall","").toString();
  m_logFile=settings.value("LogFile",true).toBool();
  m_myGrid=settings.value("MyGrid","").toString();
  m_astroFont=settings.value("AstroFont",18).toInt();
  m_myCallColor=settings.value("MyCallColor",1).toInt();
  m_saveDir=settings.value("SaveDir",instanceDir + "/save").toString();
  m_azelDir=settings.value("AzElDir",instanceDir).toString();
  m_fCal=settings.value("Fcal",0).toInt();
  m_fAdd=settings.value("FAdd",0).toDouble();
  soundInThread.setFadd(m_fAdd);
  m_network = settings.value("NetworkInput",true).toBool();
  m_dB = settings.value("Scale_dB",0).toInt();
  m_udpPort = settings.value("UDPport",50004).toInt();
  soundInThread.setScale(m_dB);
  soundInThread.setPort(m_udpPort);
  ui->actionCuteSDR->setChecked(settings.value(
                                  "PaletteCuteSDR",true).toBool());
  ui->actionLinrad->setChecked(settings.value(
                                 "PaletteLinrad",false).toBool());

  m_astroOpen=settings.value("AstroOpen",true).toBool();
  m_modeQ65=settings.value("nModeQ65",3).toInt();
  m_modeFT8=settings.value("FT8Mode",false).toBool();
  m_modeFT4=settings.value("FT4Mode",false).toBool();
  m_modeFT2=settings.value("FT2Mode",false).toBool();
  m_modeJTTY=settings.value("JTTYMode",false).toBool();
  m_jttyContest=settings.value("JTTYContest",false).toBool();
  m_rttyContest=settings.value("RTTYContest",m_jttyContest).toBool();   // was one switch for both: keep its state
  m_modeRTTY=settings.value("RTTYWide",false).toBool();
  for (const char* b : {"160m","80m","60m","40m","30m","20m","17m","15m","12m","10m","6m","4m","2m","70cm","23cm"})
    if (settings.contains("FT8CenterHz_" + QString(b)))
      m_ft8BandCentre[b] = settings.value("FT8CenterHz_" + QString(b)).toDouble();
  {
    // An older single FT8CenterHz becomes the setting of the band it lies in.
    const double old = settings.value("FT8CenterHz", 0.0).toDouble();
    const QString ob = Ft8Wide::bandOf(old, 1);
    if (old > 0.0 && !ob.isEmpty() && !m_ft8BandCentre.contains(ob)) m_ft8BandCentre[ob] = old;
  }
  m_ft8cfg.centerHz=0.0;               // set per period from the stream's band (updateFt8Window)
  // The decode window is at most 48 kHz, as the Mode menu says; the stream and
  // the Wide Graph may be wider (Uwe, 2026-11-15). Older settings allowed 250.
  m_ft8cfg.widthHz=qBound(5000.0, settings.value("FT8WidthHz",48000.0).toDouble(), 48000.0);
  m_ft8cfg.depth=settings.value("FT8Depth",2).toInt();
  m_ft8cfg.workers=settings.value("FT8Workers",0).toInt();
  m_ft8cfg.jt9Path=settings.value("FT8Jt9Path","").toString();
  m_ft8cfg.foxDetect=settings.value("FT8FoxDetect",true).toBool();
  m_ft8cfg.clickOffset=settings.value("FT8ClickOffset",0).toInt();
  if(m_ft8) m_ft8->setConfig(m_ft8cfg);
  if(m_modeQ65==1) ui->actionQ65A->setChecked(true);
  if(m_modeQ65==2) ui->actionQ65B->setChecked(true);
  if(m_modeQ65==3) ui->actionQ65C->setChecked(true);
  if(m_modeQ65==4) ui->actionQ65D->setChecked(true);
  if(m_modeQ65==5) ui->actionQ65E->setChecked(true);

  ui->actionNone->setChecked(settings.value("SaveNone",true).toBool());
  ui->actionSave_all->setChecked(settings.value("SaveAll",false).toBool());
  ui->actionSave_decoded->setChecked(settings.value("SaveDecoded",false).toBool());
  ui->continuous_waterfall->setChecked(settings.value("ContinuousWaterfall",false).toBool());
  ui->actionFadd_controls->setChecked(settings.value("FaddControls",false).toBool());
  ui->actionSync_WSJTX->setChecked(settings.value("SyncWSJTX",true).toBool());
  m_saveAll=ui->actionSave_all->isChecked();
  m_saveDecoded=ui->actionSave_decoded->isChecked();
  if(m_saveAll) {
    lab5->setStyleSheet("QLabel{background-color: #ffff00}");
    lab5->setText("Save all");
  } else if(m_saveDecoded) {
    lab5->setStyleSheet("QLabel{background-color: #ffff00}");
    lab5->setText("Save decoded");
  } else {
    lab5->setStyleSheet("");
    lab5->setText("");
  }
  m_NB=settings.value("NB",false).toBool();
  ui->NBcheckBox->setChecked(m_NB);
  ui->sbMaxDrift->setValue(settings.value("MaxDrift",0).toInt());
  ui->sbOffset->setValue(settings.value("Offset",1500).toInt());
  m_NBslider=settings.value("NBslider",40).toInt();
  ui->NBslider->setValue(m_NBslider);
  m_bAlso30=settings.value("Also30",true).toBool();
  ui->actionAlso_Q65_30x->setChecked(m_bAlso30);
  on_actionAlso_Q65_30x_toggled(m_bAlso30);
  if(!ui->actionLinrad->isChecked() && !ui->actionCuteSDR->isChecked() &&
    !ui->actionAFMHot->isChecked() && !ui->actionBlue->isChecked()) {
    on_actionLinrad_triggered();
    ui->actionLinrad->setChecked(true);
  }
  // LiveCQ destinations are independent checkboxes (matches WSJT-X
  // 2026-08-12). A new install starts with W3SZ (w3sz.com) off and N6NU
  // on (Andreas, 2026-09-12); an existing ini keeps the operator's choice.
  m_livecqEnabled=settings.value("LiveCQEnabled",true).toBool();          //liveCQ
  m_spotPSK=settings.value("spotPSK",false).toBool();
  m_spotPSKTcpIp=settings.value("PSKReporterTCPIP",false).toBool();
  m_otherUrl=settings.value("otherUrl","").toString();  //liveCQ
  // Program name reported to w3sz.com: QMAP, its tag there before the
  // re-branding, or WSMAP. N6NU and Custom always receive WSMAP.
  m_livecqW3szAppId=settings.value("LiveCQW3SZAppId","QMAP").toString();  //liveCQ
  if(m_livecqW3szAppId!="WSMAP") m_livecqW3szAppId="QMAP";
  // Carry an older ini over. Before the checkboxes there was one destination
  // at a time: "livecqUrlSel" 0/1/2 = Official/N6NU/Other, and before that a
  // plain "w3szUrl" bool with false meaning Other. Without this an operator
  // who had picked Other -- a third-party LiveCQ such as EA8DBM's -- came up
  // after the upgrade with the URL still in the file but the destination
  // switched off, and no indication why the spots had stopped (G4SWX, 2026-08-15).
  if(!settings.contains("LiveCQDestN6NU") &&
     (settings.contains("livecqUrlSel") || settings.contains("w3szUrl"))) {
    bool const w3sz=settings.value("w3szUrl",true).toBool();
    int const sel=settings.value("livecqUrlSel",w3sz ? 0 : 2).toInt();
    m_livecqOfficial=(sel==0);
    m_livecqN6NU=(sel==1);
    m_livecqCustom=(sel==2);
  } else {
    m_livecqOfficial=settings.value("LiveCQDestOfficial",false).toBool(); //liveCQ
    m_livecqN6NU=settings.value("LiveCQDestN6NU",true).toBool();          //liveCQ
    m_livecqCustom=settings.value("LiveCQDestCustom",false).toBool();     //liveCQ
  }

  m_instanceId=settings.value("InstanceId",1).toInt();
  if (m_instanceId < 1 || m_instanceId > 4) m_instanceId = 1;
  m_configName=settings.value("ConfigName","").toString();
  m_tol=settings.value("FTol",500).toInt();
  m_wide_graph_window->setTol(m_tol);
  int i = 5;
  if(m_tol==20) i=1;
  if(m_tol==50) i=2;
  if(m_tol==100) i=3;
  if(m_tol==200) i=4;
  //  if(m_tol==500) i=5;
  if(m_tol==1000) i=6;
  ui->labTol1->setText(QString::number(m_tol));
  ui->tolSpinBox->setValue(i);

  ui->fAddComboBox->setVisible(ui->actionFadd_controls->isChecked());
  ui->fAdd_label->setVisible(ui->actionFadd_controls->isChecked());
  ui->pbSet->setVisible(ui->actionFadd_controls->isChecked());
  ui->pbAdd->setVisible(ui->actionFadd_controls->isChecked());
  }   // end Common SettingsGroup

  {
    SettingsGroup linrad_g {&settings, "Linrad"};
    QString mode_str = settings.value("sample_rate_mode", "auto").toString();
    bool ok = false;
    int hz = mode_str.toInt(&ok);
    m_sampleRateModeOrZero = (ok && hz > 0) ? hz : 0;
    m_linradHost    = settings.value("host", "127.0.0.1").toString();
    m_linradTcpPort = settings.value("tcp_port", 49812).toInt();
  }
  {
  // [Colors]: decode-window and Band Map colors (Settings > Colors tab).
  // The defaults are the colors hard-coded before this section existed.
  SettingsGroup colors_g {&settings, "Colors"};
  const auto colorOr = [](QString const& v, QColor const& d) {
    const QColor c {v};
    return c.isValid() ? c : d;
  };
  m_colorMyCall    = colorOr(settings.value("my_call",   "#FF6666").toString(), QColor(255,102,102));
  m_colorDxCall    = colorOr(settings.value("dx_call",   "#FFD7E1").toString(), QColor(255,215,225));
  m_colorBandFox   = colorOr(settings.value("band_fox",  "#FF961E").toString(), QColor(255,150,30));
  m_colorBandCq    = colorOr(settings.value("band_cq",   "#50DC50").toString(), QColor(80,220,80));
  m_colorBandOther = colorOr(settings.value("band_other","#E6E6E6").toString(), QColor(230,230,230));
  m_decodeBg       = colorOr(settings.value("decode_bg",  "#FFFFFF").toString(), QColor(255,255,255));
  m_decodeText     = colorOr(settings.value("decode_text","#000000").toString(), QColor(0,0,0));
  m_colorScheme    = settings.value("scheme", "Custom").toString();
  }   // end Colors SettingsGroup
  applyDecodePalette();   // the browser's base colors follow the scheme
  {
    SettingsGroup radio_g {&settings, "Radio"};
    {
      const QString in = settings.value("input", "network").toString();
      m_iqInput = (in == "flex" || in == "rtl" || in == "sdrplay") ? in : QStringLiteral("network");
    }
    m_flexHost = settings.value("flex_host").toString();
    m_flexRate = settings.value("flex_rate", 192000).toInt() == 96000 ? 96000 : 192000;
    m_flexPan  = settings.value("flex_pan", "follow").toString() == "own" ? "own" : "follow";
    m_flexCentres = settings.value("flex_centres").toString();
    m_flexSlice = settings.value("flex_slice").toString().trimmed().toUpper().left(1);
    m_agHost = settings.value("ag_host").toString().trimmed();
    if (!m_flexSlice.isEmpty() && (m_flexSlice < "A" || m_flexSlice > "H")) m_flexSlice.clear();
    m_rtlSerial = settings.value("rtl_serial").toString();
    m_rtlGain   = settings.value("rtl_gain", -1).toInt();
    m_rtlDirect = settings.value("rtl_direct_auto", true).toBool();
    m_rtlDialHz = settings.value("rtl_dial_hz", 0).toLongLong();
    m_sdrFollowWs = settings.value("sdr_follow_ws", true).toBool();
    m_sdrCenterDial = settings.value("sdr_center_dial", false).toBool();
    m_xvtrIf = settings.value("sdr_xvtr_if", 0.0).toDouble();
    m_xvtrFadd = settings.value("sdr_xvtr_fadd").toString();
    m_rtlPpm    = qBound(-200.0, settings.value("rtl_ppm", 0.0).toDouble(), 200.0);
    m_playPpm   = qBound(-200.0, settings.value("sdrplay_ppm", 0.0).toDouble(), 200.0);
    m_playSerial = settings.value("sdrplay_serial").toString();
    m_playAgc    = settings.value("sdrplay_agc", false).toBool();
    m_playGr     = qBound(20, settings.value("sdrplay_gr", 40).toInt(), 59);
    m_playLna    = qBound(0, settings.value("sdrplay_lna", 2).toInt(), 27);   // RSPdx: up to 27 on VHF
  }
}

//-------------------------------------------------------------- dataSink()
void MainWindow::dataSink(int k)
{
  // Sized at MAX_NFFT (256 kHz wide-mode upper bound) so any runtime
  // active NFFT fits; loops below bound by qmap_runtime::activeNfft().
  static float s[qmap_runtime::MAX_NFFT];
  static float splot[qmap_runtime::MAX_NFFT];
  const int nfft_a = qmap_runtime::activeNfft();
  static int n=0;
  static int ihsym=0;
  static int ihsym0=0;
  static int nzap=0;
  static int ntrz=0;
  static int nkhz;
  static int nfsample=96000;
  static int nsec0=0;
  static int nsum=0;
  static int ndiskdat;
  static int nb;
  static int k0=0;
  static float px=0.0;
  static uchar lstrong[1024];
  static float slimit;
  static double xsum=0.0;

  if(m_diskData) {
    ndiskdat=1;
    datcom_.ndiskdat=1;
  } else {
    ndiskdat=0;
    datcom_.ndiskdat=0;
  }
// Get power, spectrum, nkhz, and ihsym
  nb=0;
  if(m_NB) nb=1;
  nfsample=qmap_runtime::activeRateHz();    //was: 96000 hardcoded

  // WS's Tx flag is read with every block, not only once a second in
  // guiUpdate(): that let up to a second of each transmission into the
  // spectrum and the decoder. It still trails PTT by up to a GUI tick, so on
  // the rising edge the previous block is zeroed as well; a block in which a
  // new minute starts is zeroed from its first sample; one block after WS
  // unkeys stays muted for the relay and the receiver to settle.
  static int kprev=0;                     // where the previous block started
  static bool muted0=false;
  static int nhold=0;
  mem_qmap.lock();
  bool const keyed=!m_player && ipc_wsjtx[4]>0;
  mem_qmap.unlock();
  if(keyed) {
    nhold=1;
    m_bWTransmitting=true;
  } else if(nhold>0) {
    --nhold;
    m_bWTransmitting=true;
  } else {
    m_bWTransmitting=false;
  }
  if(m_bWTransmitting) {
    int kz0=(muted0 || kprev > k0) ? k0 : kprev;
    if(kz0 > k) kz0=0;                    // a new minute began with this block
    zaptx_(datcom_.d4, &kz0, &k);
  }
  muted0=m_bWTransmitting;
  kprev=k0;
  k0=k;

  symspec_(&k, &ndiskdat, &nb, &m_NBslider, &nfsample,
           &px, s, &nkhz, &ihsym, &nzap, &slimit, lstrong);

  int nsec=QDateTime::currentSecsSinceEpoch();
  if(nsec==nsec0) {
    xsum+=pow(10.0,0.1*px);
    nsum+=1;
  } else {
    m_xavg=0.0;
    if(nsum>0) m_xavg=xsum/nsum;
    xsum=pow(10.0,0.1*px);
    nsum=1;
  }
  nsec0=nsec;

  if(m_bWTransmitting) px=0.0;
  QString t;
  m_pctZap=nzap/178.3;

  lab2->setText (
        QString {" Rx: %1  %2 % "}
        .arg (px, 5, 'f', 1)
        .arg (m_pctZap, 5, 'f', 1)
        );

  xSignalMeter->setValue(px);                   // Update the signal meter
  //Suppress scrolling if WSJT-X is transmitting
  if((m_monitoring and (!m_bWTransmitting or ui->continuous_waterfall->isChecked())) or m_diskData or (m_player and m_player->audible())) {
      m_wide_graph_window->dataSink2(s,nkhz,ihsym,m_diskData,lstrong);
  }

  //Average over specified number of spectra
  if (n==0) {
    for (int i=0; i<nfft_a; i++)
      splot[i]=s[i];
  } else {
    for (int i=0; i<nfft_a; i++)
      splot[i] += s[i];
  }
  n++;

  if (n>=m_waterfallAvg) {
    for (int i=0; i<nfft_a; i++) {
        splot[i] /= n;                           //Normalize the average
    }

// Time according to this computer
    qint64 ms = QDateTime::currentMSecsSinceEpoch() % 86400000;
    int ntr = (ms/1000) % m_TRperiod;
    if((m_diskData && ihsym <= m_waterfallAvg) || (!m_diskData && ntr<ntrz)) {
      for (int i=0; i<nfft_a; i++) {
        splot[i] = 1.e30;
      }
    }
    ntrz=ntr;
    n=0;
  }

  if((m_modeFT8 || m_modeFT4 || m_modeFT2 || m_modeJTTY || m_modeRTTY) && !m_diskData) {
    updateFt8Window();
    // JTTY-wide and RTTY-wide: every new IQ frame goes to the slice streams
    // right away; the 15 s buffer restart only moves the index back to 0.
    if(m_modeJTTY || m_modeRTTY) updateJttyWindow();
    for (TextSkim* s : {&m_jtty, &m_rtty}) {
      if(!(s == &m_jtty ? m_modeJTTY : m_modeRTTY)) { s->lastK=0; continue; }
      if(k < s->lastK) {
        // The period restarted: the samples between dataSink's last look
        // and the restart (up to 0.15 s, more when dataSink was busy) are
        // still in the buffer above the new period's few samples - feed
        // them first, else the slices get a hole every period (JTTY frames
        // are 1.9 s long and continuous; a hole breaks their sync).
        const int kEnd = soundInThread.periodEndK();
        if(kEnd > s->lastK && s->lastK >= k) s->wide->feed(datcom_.d4, s->lastK, kEnd);
        s->lastK=0;
      }
      if(k > s->lastK) s->wide->feed(datcom_.d4, s->lastK, k);
      s->lastK=k;
    }
    // FT8/FT4 wide: soundin restarts the buffer at every 15 s boundary, so
    // d4 holds this period from its first sample. FT8 decodes once at
    // ~14.0 s (ihsym 93): transmissions end at 13.2 s, the remainder is
    // zero-filled. FT4 runs on the two 7.5 s halves: the first at ~6.15 s
    // (ihsym 41; jt9 uses 6.05 s of it) and the second at ~13.65 s (ihsym
    // 91) from sample 7.5 s on. A period in which WSJT-X was keyed is not
    // decoded.
    if(ihsym < 35) m_ft4Called1=false;
    if(ihsym < 85) m_ft4Called2=false;
    if(ihsym < 90) m_ft8Called=false;
    // FT2 quarters: 25 ihsym each (3.75 s); decode ~21-22 ticks in, when
    // jt9's 3.17 s of audio are there. The last trigger is 96: the period
    // ends at ~99.
    static const int ft2Trig[4] = {22, 47, 72, 96};
    for(int q=0; q<4; ++q) {
      if(ihsym < ft2Trig[q]-4) m_ft2Called[q]=false;
      if(ihsym < 25*q) m_ft2Started[q]=false;
    }
    // A period in which the stream moved (the bridge re-parked after a band
    // change) holds two bands' signals but would be decoded under the new one
    // only: 40 m stations showed up at 14.075 after a 40 -> 20 m switch. Note
    // where in the period fcenter changed; such periods (FT4: halves) are
    // skipped like a transmitted one.
    static double fcPeriod = 0.0;
    static int lastIhsym = 0, fcMovedAt = -1, fcMovedK = 0;
    if(ihsym < lastIhsym) {                                     // a new period
      fcMovedAt = -1;
      for(int q=0; q<4; ++q) m_ft2Started[q]=false;
    }
    else if(fcPeriod > 0.0 && datcom_.fcenter != fcPeriod) { fcMovedAt = ihsym; fcMovedK = k; }
    // A band hop of WS's lands just after the period began: the stream follows
    // 0.5-1 s late. Such a period is decoded, not skipped - the old band's
    // samples (plus 0.3 s for the retune) as silence. FT8 still decodes with
    // up to ~2 s missing, as WS's own MTD does (DG2YCB 2026-10-21). An FT4
    // half is shorter: 1 s.
    const int silentK = fcMovedK + qmap_runtime::activeRateHz()*3/10;
    const bool earlyMoveFT8 = fcMovedAt >= 0 && fcMovedAt <= 13;          // within ~2 s
    const bool earlyMoveFT4 = fcMovedAt >= 0 && fcMovedAt <= 6;           // within ~1 s
    for(int q=0; q<4; ++q)
      if(ihsym >= 25*q && !m_ft2Started[q]) { m_ft2Started[q]=true; m_nTxAtQuarter[q]=m_nTx15; }
    fcPeriod = datcom_.fcenter;
    lastIhsym = ihsym;
    const int rate=qmap_runtime::activeRateHz();
    const bool waiting = m_player && !m_player->audible();   // playback: silence until the first file starts
    QDateTime ps=QDateTime::currentDateTimeUtc();
    ps=ps.addSecs(-(ps.time().second() % 15));
    ps=QDateTime(ps.date(), QTime(ps.time().hour(), ps.time().minute(), ps.time().second()), Qt::UTC);
    if(m_modeFT4 && !waiting && ihsym >= 41 && !m_ft4Called1) {
      m_ft4Called1=true;
      m_nTxAtHalf=m_nTx15;
      if(m_bWTransmitting || m_nTx15 > 3) {
        showStatusMessage(QString("FT4: period %1 skipped, WS transmitted").arg(ps.toString("HH:mm:ss")));
      } else if(fcMovedAt >= 0 && !earlyMoveFT4) {
        showStatusMessage(QString("FT4: period %1 skipped, the stream moved").arg(ps.toString("HH:mm:ss")));
      } else {
        m_ft8->decodePeriod(WideMode::FT4, datcom_.d4, k, rate, datcom_.fcenter*1.0e6, ps,
                            0.0, 0.0, earlyMoveFT4 ? silentK : 0);
      }
    }
    if(m_modeFT4 && !waiting && ihsym >= 91 && !m_ft4Called2) {
      m_ft4Called2=true;
      const int n0=rate*15/2;                       // samples in the first 7.5 s
      const QDateTime ps2=ps.addMSecs(7500);
      if(m_bWTransmitting || m_nTx15-m_nTxAtHalf > 3) {
        showStatusMessage(QString("FT4: period %1 skipped, WS transmitted").arg(ps2.toString("HH:mm:ss.z")));
      } else if(fcMovedAt >= 45) {                    // moved in the second 7.5 s (ihsym ~50 on)
        showStatusMessage(QString("FT4: period %1 skipped, the stream moved").arg(ps2.toString("HH:mm:ss.z")));
      } else if(k > n0) {
        m_ft8->decodePeriod(WideMode::FT4, datcom_.d4 + 2*n0, k-n0, rate, datcom_.fcenter*1.0e6, ps2);
      }
    }
    if(m_modeFT2 && !waiting) {
      // Only the slices around the band's FT2 dial: dial - 1 kHz .. dial + 4 kHz.
      double segLo=0.0, segHi=0.0;
      for (const auto& s : Ft8Wide::modeSegments(m_ft8Band))
        if (s.label == "FT2") { segLo = s.loHz - 1000.0; segHi = s.hiHz + 1000.0; }
      for(int q=0; q<4; ++q) {
        if(ihsym < ft2Trig[q] || m_ft2Called[q]) continue;
        m_ft2Called[q]=true;
        const int n0=q*rate*15/4;
        const QDateTime psq=ps.addMSecs(q*3750);
        if(segHi <= segLo) {
          if(q==0) showStatusMessage(QString("FT2: no FT2 dial known on %1, nothing to decode").arg(m_ft8Band));
        } else if(m_bWTransmitting || m_nTx15-m_nTxAtQuarter[q] > 1) {
          showStatusMessage(QString("FT2: period %1 skipped, WS transmitted").arg(psq.toString("HH:mm:ss.zz")));
          std::fprintf(stderr, "[qmap-ft8] FT2: period %s skipped, WS transmitted\n", psq.toString("HH:mm:ss.zz").toLatin1().constData());
        } else if(fcMovedAt >= 0 && fcMovedAt >= 25*q-1) {     // moved in or after this quarter (-1 = never)
          showStatusMessage(QString("FT2: period %1 skipped, the stream moved").arg(psq.toString("HH:mm:ss.zz")));
          std::fprintf(stderr, "[qmap-ft8] FT2: period %s skipped, the stream moved\n", psq.toString("HH:mm:ss.zz").toLatin1().constData());
        } else if(k > n0) {
          m_ft8->decodePeriod(WideMode::FT2, datcom_.d4 + 2*n0, k-n0, rate, datcom_.fcenter*1.0e6, psq, segLo, segHi);
        }
      }
    }
    if(m_modeFT8 && !waiting && ihsym >= 93 && !m_ft8Called) {
      m_ft8Called=true;
      if(m_bWTransmitting || m_nTx15 > 3) {
        showStatusMessage(QString("FT8: period %1 skipped, WS transmitted").arg(ps.toString("HH:mm:ss")));
      } else if(fcMovedAt >= 0 && !earlyMoveFT8) {
        showStatusMessage(QString("FT8: period %1 skipped, the stream moved").arg(ps.toString("HH:mm:ss")));
        std::fprintf(stderr, "[qmap-ft8] FT8: period %s skipped, the stream moved (fcenter %.6f MHz)\n",
                     ps.toString("HH:mm:ss").toLatin1().constData(), datcom_.fcenter);
      } else {
        if(earlyMoveFT8)
          std::fprintf(stderr, "[qmap-ft8] FT8: period %s decoded from %.1f s on, the stream moved at its start\n",
                       ps.toString("HH:mm:ss").toLatin1().constData(), double(silentK)/rate);
        m_ft8->decodePeriod(WideMode::FT8, datcom_.d4, k, rate, datcom_.fcenter*1.0e6, ps,
                            0.0, 0.0, earlyMoveFT8 ? silentK : 0);
      }
    }
    soundInThread.m_dataSinkBusy=false;
    return;
  }

  bool bCallDecoder=false;
  if(ihsym < m_hsymStop) m_decode_called=false;
  if(ihsym==m_hsymStop and !m_decode_called) bCallDecoder=true; //Decode at t=58.5 s
  if(ihsym==130) bCallDecoder=true;
  if(m_bAlso30 and (ihsym==200)) bCallDecoder=true;
  if(ihsym==330) bCallDecoder=true;
  if(ihsym==ihsym0) bCallDecoder=false;

  ihsym0=ihsym;
  if(bCallDecoder) {
    if(ihsym==m_hsymStop) m_decode_called=true;
    datcom_.nagain=0;
    datcom_.nhsym=ihsym;
    decode();                                           //Prepare to start the decoder
    if(ihsym==m_hsymStop) {
      m_nTx30a=0;
      m_nTx30b=0;
      m_nTx60=0;
    }
  }
  soundInThread.m_dataSinkBusy=false;
}

void MainWindow::showSoundInError(const QString& errorMsg)
 {QMessageBox::critical(this, tr("Error in SoundIn"), errorMsg);}

void MainWindow::showStatusMessage(const QString& statusMsg)
{
  if (m_player && !m_player->audible() && !m_playMsg) return;   // keep "waiting for the next full ... period"
  statusBar()->showMessage(statusMsg);
}

void MainWindow::showPlaybackStatus(const QString& t)           // the player's own messages
{
  m_playMsg = true;
  showStatusMessage(t);
  m_playMsg = false;
}

void MainWindow::on_actionSettings_triggered()
{
  DevSetup dlg(this);
  dlg.m_myCall=m_myCall;
  dlg.m_myGrid=m_myGrid;
  dlg.m_astroFont=m_astroFont;
  dlg.m_myCallColor=m_myCallColor;
  dlg.m_colorMyCall=m_colorMyCall;
  dlg.m_colorDxCall=m_colorDxCall;
  dlg.m_colorBandFox=m_colorBandFox;
  dlg.m_colorBandCq=m_colorBandCq;
  dlg.m_colorBandOther=m_colorBandOther;
  dlg.m_decodeBg=m_decodeBg;
  dlg.m_decodeText=m_decodeText;
  dlg.m_colorScheme=m_colorScheme;
  dlg.m_saveDir=m_saveDir;
  dlg.m_azelDir=m_azelDir;
  dlg.m_fCal=m_fCal;
  dlg.m_fAdd=m_fAdd;
  dlg.m_network=m_network;
  dlg.m_udpPort=m_udpPort;
  dlg.m_dB=m_dB;
  dlg.m_sampleRateModeOrZero=m_sampleRateModeOrZero;
  dlg.m_linradHost=m_linradHost;
  dlg.m_linradTcpPort=m_linradTcpPort;
  dlg.m_livecqEnabled = m_livecqEnabled;    //liveCQ
  dlg.m_livecqOfficial = m_livecqOfficial;  //liveCQ
  dlg.m_livecqN6NU = m_livecqN6NU;          //liveCQ
  dlg.m_livecqCustom = m_livecqCustom;      //liveCQ
  dlg.m_livecqW3szAppId = m_livecqW3szAppId;  //liveCQ
  dlg.m_otherUrl=m_otherUrl;  //liveCQ
  dlg.m_spotPSK=m_spotPSK;
  dlg.m_spotPSKTcpIp=m_spotPSKTcpIp;
  dlg.m_instanceId=m_instanceId;
  dlg.m_configName=m_configName;
  dlg.m_iqInput=m_iqInput;
  dlg.m_flexHost=m_flexHost;
  dlg.m_flexRate=m_flexRate;
  dlg.m_flexPan=m_flexPan;
  dlg.m_flexCentres=m_flexCentres;
  dlg.m_flexSlice=m_flexSlice;
  dlg.m_agHost=m_agHost;
  dlg.m_rtlSerial=m_rtlSerial;
  dlg.m_rtlGain=m_rtlGain;
  dlg.m_rtlDirect=m_rtlDirect;
  dlg.m_rtlPpm=m_rtlPpm;
  dlg.m_playPpm=m_playPpm;
  dlg.m_playSerial=m_playSerial;
  dlg.m_playAgc=m_playAgc;
  dlg.m_playGr=m_playGr;
  dlg.m_playLna=m_playLna;
  dlg.m_sdrDialHz=m_rtlDialHz;
  dlg.m_sdrFollowWs=m_sdrFollowWs;
  dlg.m_xvtrIf=m_xvtrIf;
  dlg.m_xvtrFadd=m_xvtrFadd;
  dlg.m_focusSdrFreq=m_settingsAtFrequency;
  m_settingsAtFrequency=false;
  dlg.initDlg();
  if(dlg.exec() == QDialog::Accepted) {
    m_myCall=dlg.m_myCall;
    m_myGrid=dlg.m_myGrid;
    m_astroFont=dlg.m_astroFont;
    m_myCallColor=dlg.m_myCallColor;
    m_colorMyCall=dlg.m_colorMyCall;
    m_colorDxCall=dlg.m_colorDxCall;
    m_colorBandFox=dlg.m_colorBandFox;
    m_colorBandCq=dlg.m_colorBandCq;
    m_colorBandOther=dlg.m_colorBandOther;
    m_decodeBg=dlg.m_decodeBg;
    m_decodeText=dlg.m_decodeText;
    m_colorScheme=dlg.m_colorScheme;
    applyDecodePalette();
    refreshDxHighlight();   // recolor the rows already in the window
    if (m_bandmap_window) m_bandmap_window->setEntryColors(m_colorBandFox, m_colorBandCq, m_colorBandOther);
    if(m_astro_window && m_astro_window->isVisible()) m_astro_window->setFontSize(m_astroFont);
    ui->actionFind_Delta_Phi->setEnabled(false);
    m_saveDir=dlg.m_saveDir;
    m_azelDir=dlg.m_azelDir;
    m_fCal=dlg.m_fCal;
    m_fAdd=dlg.m_fAdd;
    soundInThread.setFadd(m_fAdd);
    m_wide_graph_window->setFcal(m_fCal);
    m_network=dlg.m_network;
    m_udpPort=dlg.m_udpPort;
    m_dB=dlg.m_dB;
    m_sampleRateModeOrZero=dlg.m_sampleRateModeOrZero;
    m_linradHost=dlg.m_linradHost;
    m_linradTcpPort=dlg.m_linradTcpPort;
    m_livecqEnabled=dlg.m_livecqEnabled;
    m_livecqOfficial=dlg.m_livecqOfficial;
    m_livecqN6NU=dlg.m_livecqN6NU;
    m_livecqCustom=dlg.m_livecqCustom;
    m_livecqW3szAppId=dlg.m_livecqW3szAppId;
    m_otherUrl=dlg.m_otherUrl;
    m_spotPSK=dlg.m_spotPSK;
    // the client keeps its UDP or TCP/IP connection, so a change starts a new one
    if (dlg.m_spotPSKTcpIp != m_spotPSKTcpIp) m_pskReporter.reset();
    m_spotPSKTcpIp=dlg.m_spotPSKTcpIp;
    m_instanceId=dlg.m_instanceId;
    m_configName=dlg.m_configName;
    if (dlg.m_iqInput != m_iqInput || dlg.m_flexHost != m_flexHost || dlg.m_flexRate != m_flexRate
        || dlg.m_flexPan != m_flexPan || dlg.m_flexCentres != m_flexCentres
        || dlg.m_flexSlice != m_flexSlice || dlg.m_rtlSerial != m_rtlSerial
        || dlg.m_rtlGain != m_rtlGain || dlg.m_rtlDirect != m_rtlDirect
        || dlg.m_playSerial != m_playSerial
        || (!m_playInput && (dlg.m_playAgc != m_playAgc || dlg.m_playGr != m_playGr || dlg.m_playLna != m_playLna))
        || dlg.m_rtlPpm != m_rtlPpm || dlg.m_playPpm != m_playPpm)
      showStatusMessage(tr("SDR setup changed: restart WS-MAP to use the new input"));
    m_iqInput=dlg.m_iqInput;
    m_flexHost=dlg.m_flexHost;
    m_flexRate=dlg.m_flexRate;
    m_flexPan=dlg.m_flexPan;
    m_flexCentres=dlg.m_flexCentres;
    m_flexSlice=dlg.m_flexSlice;
    m_agHost=dlg.m_agHost;
    m_radio_panel_window->setAntennaGeniusAddress(m_agHost);   // live, no restart
    m_rtlSerial=dlg.m_rtlSerial;
    m_rtlGain=dlg.m_rtlGain;
    m_rtlDirect=dlg.m_rtlDirect;
    m_rtlPpm=dlg.m_rtlPpm;
    m_playPpm=dlg.m_playPpm;
    m_playSerial=dlg.m_playSerial;
    // A running RSP takes a new gain at once (the Radio panel follows).
    if (m_playInput && (dlg.m_playAgc != m_playAgc || dlg.m_playGr != m_playGr || dlg.m_playLna != m_playLna)) {
      if (m_playPanel) m_playPanel->setGain(dlg.m_playAgc, dlg.m_playGr, dlg.m_playLna);
      m_playInput->setGain(dlg.m_playAgc, dlg.m_playGr, dlg.m_playLna);
    }
    m_playAgc=dlg.m_playAgc;
    m_playGr=dlg.m_playGr;
    m_playLna=dlg.m_playLna;
    // the frequency and the transverter table apply now, no restart
    m_xvtrIf=dlg.m_xvtrIf;
    m_xvtrFadd=dlg.m_xvtrFadd;
    if (dlg.m_sdrDialHz != m_rtlDialHz) setSdrDial(dlg.m_sdrDialHz, dlg.m_sdrFollowWs);
    else setSdrDial(m_rtlDialHz, true);   // a new table retunes; the band's Fadd over the single one just set
    m_sdrFollowWs=dlg.m_sdrFollowWs;
    ui->actionFollow_WS->setChecked(m_sdrFollowWs);
    updateWindowTitle();
    if (m_wide_graph_window) m_wide_graph_window->setInstanceLabel(m_instanceId, m_configName);
    publishConfigNameToMeta();
    updatePSKReporter();
    soundInThread.setScale(m_dB);

    if(dlg.m_restartSoundIn) {
      soundInThread.quit();
      soundInThread.wait(1000);
      soundInThread.setNetwork(m_network);
      soundInThread.setRate(96000.0);
      soundInThread.setNrx(1);
      soundInThread.start(QThread::HighestPriority);
    }

    if (ui->fAddComboBox->isVisible()) {
      ui->fAddComboBox->setItemText(0, QString::number(m_fAdd));
      ui->fAddComboBox->setCurrentIndex(0);
    }
  }
}

// Move an RTL-SDR / SDRplay window to dial hz. A dial WS-MAP was given (Frequency
// menu, Settings) stops it following WS until Frequency > Follow WS is ticked again.
void MainWindow::setSdrDial(qint64 hz, bool followWs, bool fromWs)
{
  if (hz <= 0) return;
  if (!followWs && m_sdrFollowWs) {
    m_sdrFollowWs = false;
    ui->actionFollow_WS->setChecked(false);
  }
  const int rate = qmap_runtime::activeRateHz();
  const int span = m_wide_graph_window ? 1000 * m_wide_graph_window->spanKhz() : 0;
  // WS's dial moved inside the window, centered on the dial: wait for the
  // next period, so no decode is split by a retune (guiUpdate applies it).
  if (fromWs && m_sdrCenterDial && m_sdrCentreHz && (m_rtlInput || m_playInput)
      && flexbands::segmentInside(quint64(hz), quint64(m_sdrCentreHz), rate, span)) {
    if (hz != m_sdrPendingHz) {
      m_sdrPendingHz = hz;
      m_sdrPendingPeriod = QDateTime::currentMSecsSinceEpoch() / 1000 / m_TRperiod;
    }
    m_rtlDialHz = hz;
    return;
  }
  m_sdrPendingHz = 0;
  m_rtlDialHz = hz;
  const qint64 tune = sdrTuneFor(hz);
  if (m_rtlInput || m_playInput) {
    // The window's centre, set here (the inputs' own band rule knows no span):
    // the dial itself, or the band rule with the dial's segment in the flat
    // part of the window and inside the span shown.
    const qint64 centre = m_sdrCenterDial ? hz
        : qint64(flexbands::panCentre(quint64(hz), rate, 0, quint64(m_sdrCentreHz), span));
    m_sdrCentreHz = centre;
    const qint64 centreTune = centre - (hz - tune);     // transverter: on the IF
    const flexbands::Band* b = flexbands::bandFor(quint64(hz));
    m_sdrTuneText += tr(" - window %1 - %2 MHz, center %3 (%4)")
        .arg((centre - rate / 2) / 1e6, 0, 'f', 3).arg((centre + rate / 2) / 1e6, 0, 'f', 3)
        .arg(centre / 1e6, 0, 'f', 3)
        .arg(m_sdrCenterDial ? tr("the dial")
             : (b && quint64(centre) == flexbands::autoCentre(*b, rate)) ? tr("%1 band start").arg(QLatin1String(b->name))
             : centre == hz ? tr("the dial") : tr("kept"));
    std::fprintf(stderr, "[qmap] %s\n", m_sdrTuneText.toUtf8().constData());
    showStatusMessage(m_sdrTuneText);
    if (m_rtlInput) { m_rtlInput->setCenter(quint64(centreTune)); m_rtlInput->setDial(quint64(tune)); }
    if (m_playInput) { m_playInput->setCenter(quint64(centreTune)); m_playInput->setDial(quint64(tune)); }
  }
  if (m_playPanel) m_playPanel->setTuning(hz, tune);
  // The Flex gets the dial itself, not the transverter IF: the radio's own
  // XVTR settings put it on the IF. Ignored unless we own the panadapter.
  if (m_flexInput) m_flexInput->setDial(quint64(hz));
}

// Behind a transverter (Settings > SDR setup > Transverter) the SDR sits on the
// IF: dial - its band's Fadd, and that Fadd puts the RF on the spectrum. A band
// not ticked there: the dial itself and the single Fadd, as before.
qint64 MainWindow::sdrTuneFor(qint64 hz)
{
  if (!m_rtlInput && !m_playInput) return hz;
  const QMap<int, double> ticked = xvtrbands::parse(m_xvtrFadd);
  const int base = xvtrbands::bandFor(ticked, hz);
  const double fadd = base ? ticked.value(base) : m_fAdd;
  soundInThread.setFadd(fadd);
  const qint64 tune = base ? hz - qint64(std::llround(fadd * 1e6)) : hz;

  // Say what was decided: with a transverter the SDR does not move between
  // bands on one IF, only the Fadd does, so nothing else shows which row (if
  // any) is in use (DL1SUZ 2026-11-03: the spectrum stayed on 432 MHz).
  auto mhz = [](qint64 f) {
    QString t = QString::number(f / 1e6, 'f', 6);
    while (t.endsWith('0') && t.indexOf('.') < t.size() - 4) t.chop(1);
    return t;
  };
  QString row;
  int n = 0;
  const xvtrbands::Band* b = xvtrbands::bands(&n);
  for (int i = 0; i < n && row.isEmpty(); ++i)
    if (b[i].base == base) row = QLatin1String(b[i].name);
  m_sdrTuneText = base
    ? tr("Dial %1 MHz: IF %2 MHz + Fadd %3 (%4 transverter)")
        .arg(mhz(hz), mhz(tune), QString::number(fadd, 'g', 10), row)
    : tr("Dial %1 MHz: no transverter row, Fadd %2")
        .arg(mhz(hz), QString::number(fadd, 'g', 10));
  return tune;
}

// File > Write log file: stderr to wsmap.log (main.cpp starts it), live.
void MainWindow::on_actionWrite_log_file_triggered(bool checked)
{
  m_logFile = checked;
  if (!checked) {
    wsmaplog::stop();
    showStatusMessage(tr("Log file off"));
  } else if (wsmaplog::start()) {
    showStatusMessage(tr("Writing %1").arg(QDir::toNativeSeparators(wsmaplog::path())));
  } else {
    showStatusMessage(tr("No log file: this WS-MAP's diagnostics already go to a console or a file"));
  }
}

void MainWindow::on_actionFollow_WS_triggered(bool checked)
{
  m_sdrFollowWs = checked;   // ticked: WS's next dial (or its current one) moves the window
}

void MainWindow::on_actionEnter_frequency_triggered()
{
  m_settingsAtFrequency = true;
  on_actionSettings_triggered();
}

void MainWindow::on_monitorButton_clicked()                  //Monitor
{
  if (m_player) stopPlayback("stopped, live input again");   // Monitor is off while playing
  if(m_monitoring or m_loopall) {
    m_monitoring=false;
    soundInThread.setMonitoring(false);
    m_loopall=false;
  } else {
    m_monitoring=true;
    soundInThread.setMonitoring(true);
    m_diskData=false;
  }
}

void MainWindow::on_actionLinrad_triggered()                 //Linrad palette
{
  if(m_wide_graph_window) m_wide_graph_window->setPalette("Linrad");
}

void MainWindow::on_actionCuteSDR_triggered()                //CuteSDR palette
{
  if(m_wide_graph_window) m_wide_graph_window->setPalette("CuteSDR");
}

void MainWindow::on_actionAFMHot_triggered()
{
  if(m_wide_graph_window) m_wide_graph_window->setPalette("AFMHot");
}

void MainWindow::on_actionBlue_triggered()
{
  if(m_wide_graph_window) m_wide_graph_window->setPalette("Blue");
}

void MainWindow::on_actionRelease_Notes_triggered()
{
  QDesktopServices::openUrl (QUrl {"https://wsjt-x-improved.sourceforge.io/Release_Notes.txt"});
}

void MainWindow::on_actionUser_Guide_triggered()             //Display manual
{
  // in the language picked in WS (same --rig-name), English when there is
  // no such guide online; the same lookup as WS's Help > WS User Guide
  if (!m_manual) m_manual = new DisplayManual {new QNetworkAccessManager {this}, this};
  m_manual->display_html_url (QUrl {"https://wsjt-x-improved.sourceforge.io/"}, "wsmap-main"
                              , DisplayManual::ws_ui_language (qmap_runtime::g_rig_name));
}

void MainWindow::on_actionAbout_triggered()                  //Display "About"
{
  CAboutDlg dlg(this);
  dlg.exec();
}

void MainWindow::keyPressEvent( QKeyEvent *e )                //keyPressEvent
{
  switch(e->key())
  {
  case Qt::Key_F6:
    if(e->modifiers() & Qt::ShiftModifier) {
      on_actionDecode_remaining_files_in_directory_triggered();
    }
    break;
  case Qt::Key_F11:
    if(e->modifiers() & Qt::ShiftModifier) {
    } else {
      int n0=m_wide_graph_window->DF();
      int n=(n0 + 10000) % 5;
      if(n==0) n=5;
      m_wide_graph_window->setDF(n0-n);
    }
    break;
  case Qt::Key_F12:
    if(e->modifiers() & Qt::ShiftModifier) {
    } else {
      int n0=m_wide_graph_window->DF();
      int n=(n0 + 10000) % 5;
      if(n==0) n=5;
      m_wide_graph_window->setDF(n0+n);
    }
    break;
  }
}

// Click-to-work: relays a callsign-overlay click into the mem_qmap
// shared segment so WSJT-X can populate DX Call and Fsked.
void MainWindow::handleCallsignClick(const QString& call, double freq_khz,
                                     const QString& grid, const QString& mode,
                                     int even_period, double fsked_khz,
                                     bool start_qso)
{
  if (!ui->actionSync_WSJTX->isChecked()) return;
  if (mode == "FT8" || mode == "FT4" || mode == "FT2" || mode == "JTTY" || mode == "RTTY") {   // a wide-mode decode
    handleWideClick(call, freq_khz, grid, mode, even_period, start_qso);
    return;
  }
  if (call.isEmpty()) {
    DXcall = "";  // Reset click-to-work callsign highlighting
    if (m_wide_graph_window) m_wide_graph_window->updateActiveCallsign("");
    refreshDxHighlight();
    return;
  }
  // Absolute RF in Hz. datcom_.fcenter is the QMAP wide-mode centre.
  const double click_khz = (fsked_khz >= 0) ? fsked_khz : freq_khz;
  const qint64 rf_hz =
      static_cast<qint64>(datcom_.fcenter) * 1000000LL +
      static_cast<qint64>(click_khz * 1000.0 + 0.5);
  mem_qmap.lock();
  // Bump the sequence so WSJT-X's edge detector trips on the next tick.
  decodes_.click_seq += 1;
  std::memset(decodes_.click_callsign, 0, sizeof(decodes_.click_callsign));
  std::memset(decodes_.click_grid,     0, sizeof(decodes_.click_grid));
  std::memset(decodes_.click_mode,     0, sizeof(decodes_.click_mode));
  const QByteArray cb = call.toUtf8();
  std::memcpy(decodes_.click_callsign, cb.constData(),
              std::min<size_t>(cb.size(), sizeof(decodes_.click_callsign) - 1));
  decodes_.click_rf_hz = rf_hz;
  decodes_.click_even_period = (even_period >= 0) ? even_period : 0;
  const QByteArray gb = grid.toUtf8();
  std::memcpy(decodes_.click_grid, gb.constData(),
              std::min<size_t>(gb.size(), sizeof(decodes_.click_grid) - 1));
  const QByteArray mb = mode.toUtf8();
  std::memcpy(decodes_.click_mode, mb.constData(),
              std::min<size_t>(mb.size(), sizeof(decodes_.click_mode) - 1));
  // Start-QSO intent: 1 on a double click so WSJT-X also enables Tx.
  decodes_.click_start_qso = start_qso ? 1 : 0;
  // Push the full struct so WSJT-X sees the click fields on its next
  // memcpy in. Other fields are unchanged (managed by the decode flow).
  std::memcpy(static_cast<char*>(mem_qmap.data()), &decodes_, sizeof(decodes_));
  mem_qmap.unlock();
  // Highlight the clicked call on the waterfall. updateActiveCallsign
  // sweeps is_active ONLY, so every label repaints by its TRUE status:
  // the new call turns red and any previously-selected call reverts to
  // its real color (green CQ / default). The old approach re-added the
  // previous call via addDecodeLabel with is_cq=false, which stomped its
  // CQ flag and left it unable to paint green again. The band map paints
  // by is_cq alone (no selection color), so it needs no update here --
  // only that its is_cq is no longer clobbered.
  DXcall = call;
  m_wide_graph_window->updateActiveCallsign(DXcall);
  refreshDxHighlight();
}

// FT8/FT4-wide click: WS gets the station's own RF (not the Fsked column) and
// sets its dial and offsets itself. Inside a Fox region the click means the
// Fox: WS gets its lowest stream, in normal mode (see WS's applyWideClick).
void MainWindow::handleWideClick(const QString& call, double freq_khz, const QString& grid,
                                 const QString& mode, int even_period, bool start_qso)
{
  const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
  double rf = std::floor(datcom_.fcenter)*1.0e6 + freq_khz*1000.0;
  QString c = (call == "FOX") ? QString() : call;
  const double base = m_ft8cfg.foxDetect ? m_fox.foxBase(rf, call, nowMs) : 0.0;
  if (base > 0.0) {
    rf = base;
    if (c.isEmpty()) c = m_fox.foxCall(rf, nowMs);
  }
  sendWideClick(c, qRound64(rf), grid, mode, even_period, start_qso, c.isEmpty() ? 2 : 1, base > 0.0);
  if (mode == "JTTY" && m_jttychat_window) m_jttychat_window->followChannel(rf);
  if (mode == "RTTY" && m_rttychat_window) m_rttychat_window->followChannel(rf);
  if (!c.isEmpty()) {
    DXcall = c;
    m_wide_graph_window->updateActiveCallsign(DXcall);
    refreshDxHighlight();
  }
}

// A waterfall click away from any decode: tune WS there, no call.
void MainWindow::handleTuneClick(double freq_khz)
{
  if (!ui->actionSync_WSJTX->isChecked()) return;
  if (!m_modeFT8 && !m_modeFT4 && !m_modeFT2 && !m_modeJTTY && !m_modeRTTY) return;
  handleWideClick(QString(), freq_khz, QString(), m_modeFT8 ? "FT8" : m_modeFT4 ? "FT4" : m_modeFT2 ? "FT2" : "JTTY", -1, false);
}

void MainWindow::sendWideClick(const QString& call, qint64 rf_hz, const QString& grid, const QString& mode,
                               int even_period, bool start_qso, int kind, bool fox)
{
  mem_qmap.lock();
  decodes_.click_seq += 1;
  std::memset(decodes_.click_callsign, 0, sizeof(decodes_.click_callsign));
  std::memset(decodes_.click_grid,     0, sizeof(decodes_.click_grid));
  std::memset(decodes_.click_mode,     0, sizeof(decodes_.click_mode));
  const QByteArray cb = call.toUtf8();
  std::memcpy(decodes_.click_callsign, cb.constData(),
              std::min<size_t>(cb.size(), sizeof(decodes_.click_callsign) - 1));
  decodes_.click_rf_hz = rf_hz;
  decodes_.click_even_period = (even_period >= 0) ? even_period : 0;
  const QByteArray gb = grid.toUtf8();
  std::memcpy(decodes_.click_grid, gb.constData(),
              std::min<size_t>(gb.size(), sizeof(decodes_.click_grid) - 1));
  const QByteArray mb = mode.toUtf8();
  std::memcpy(decodes_.click_mode, mb.constData(),
              std::min<size_t>(mb.size(), sizeof(decodes_.click_mode) - 1));
  decodes_.click_start_qso = start_qso ? 1 : 0;
  std::memcpy(static_cast<char*>(mem_qmap.data()), &decodes_, sizeof(decodes_));
  const QmapClickExt ext {decodes_.click_seq, kind, m_ft8cfg.clickOffset, fox ? 1 : 0};
  std::memcpy(static_cast<char*>(mem_qmap.data()) + sizeof(decodes_) + sizeof(QmapReverse),
              &ext, sizeof(ext));
  mem_qmap.unlock();
}

bool MainWindow::parseDecodeLine(const QString& t, QString& sender, double& freq_khz,
                                 double& fsked_khz, QString& grid, QString& mode,
                                 int& even_period, bool& is_cq)
{
  // Decode line format (whitespace-separated, after trim()):
  //   "<HHMMSS> <freq_kHz> <fQSO_kHz> <DT> <SNR> <mode> <message>"
  //   e.g. "000100  177.771  176.3   2.48  -15  60A  CQ K1JT FN20"
  sender.clear(); grid.clear(); mode.clear();
  freq_khz = -1.0; fsked_khz = -1.0; even_period = -1; is_cq = false;
  const QStringList cols = QString(t).split(QRegularExpression("\\s+"), SkipEmptyParts);
  if (cols.size() < 7) return false;
  bool ok = false;
  freq_khz = cols[1].toDouble(&ok);        // column 2 (frx): where the signal landed
  if (!ok) return false;
  bool fok = false;
  fsked_khz = cols[2].toDouble(&fok);      // column 3 (fsked): sked QSO channel
  if (!fok) fsked_khz = -1.0;              // unknown -> click falls back to frx
  // Message starts at column 6 (0-indexed). For "CQ X Y..." sender is X
  // (one past CQ and past any CQ modifier: "CQ DX", "CQ POTA", "CQ EU",
  // "CQ 599" - a modifier has no digit inside letters, a callsign does);
  // else sender is the second token of the directed message (one past
  // recipient).
  static const QRegularExpression callish("^(<?)([A-Z0-9]{1,4}/)?[A-Z0-9]{1,3}[0-9][A-Z0-9]{0,3}[A-Z](/[A-Z0-9]+)?(>?)$");
  int sender_idx = -1;
  if (cols[6] == "CQ" && cols.size() >= 8) {
    is_cq = true;
    int i = 7;
    if (!callish.match(cols[i]).hasMatch() && cols.size() >= 9 && callish.match(cols[i + 1]).hasMatch()) ++i;
    sender = cols[i]; sender_idx = i;
  } else if (cols.size() >= 8) {
    sender = cols[7]; sender_idx = 7;
    // A Fox in DXpedition mode: "K1ABC RR73; W9XYZ <KH7Z> -11" -- the Fox
    // is the hashed call. Hashed calls lose their brackets; one jt9 could
    // not resolve ("<...>") takes the call of the Fox region it sits in.
    if (sender == "RR73;" && cols.size() >= 10) { sender = cols[9]; sender_idx = 9; }
    if (sender.size() >= 3 && sender.startsWith('<') && sender.endsWith('>')) {
      sender = sender.mid(1, sender.size() - 2);
      if (sender == "...") {
        const double rf = std::floor(datcom_.fcenter)*1.0e6 + freq_khz*1000.0;
        sender = m_fox.foxCall(rf, QDateTime::currentMSecsSinceEpoch());
        if (sender.isEmpty() && m_ft8cfg.foxDetect && sender_idx == 9) sender = "FOX";
      }
    }
  }
  // Grid is the token right after the sender when it looks like a 4- or
  // 6-char Maidenhead locator (CQ messages usually carry one; replies omit).
  if (sender_idx >= 0 && cols.size() > sender_idx + 1) {
    static const QRegularExpression grid_re("^[A-R][A-R][0-9][0-9]([A-X][A-X])?$");
    if (grid_re.match(cols[sender_idx + 1]).hasMatch() && cols[sender_idx + 1] != "RR73") grid = cols[sender_idx + 1];
  }
  // Mode is column 5 (0-indexed): the Q65 sub-mode designator ("60A" etc).
  mode = cols[5].trimmed();
  // Even/odd Tx-sequence parity. Period = leading digits of the mode token;
  // cols[0] is HHMMSS (q65b.f90 stamps the 2nd Q65-30 half-minute :30, so
  // the two 30s periods inside one minute resolve to OPPOSITE parity).
  {
    int nd = 0;
    while (nd < mode.size() && mode[nd].isDigit()) ++nd;
    int period = mode.left(nd).toInt();
    if (mode == "FT8") period = 15;         // FT8-wide lines: 15 s slots
    bool tok_ok = false;
    const int hhmmss = cols[0].toInt(&tok_ok);
    const int sod = (hhmmss / 10000) * 3600
                  + ((hhmmss / 100) % 100) * 60
                  + (hhmmss % 100);
    if (tok_ok && mode == "FT4") {
      // 7.5 s slots: even = first half of each 15 s (the second half is
      // stamped :07 / :22 / :37 / :52, see Ft8Wide::stamp).
      even_period = ((sod % 15) < 7) ? 1 : 0;
    } else if (tok_ok && mode == "FT2") {
      // 3.75 s slots, stamped :00 :03 :07 :11: the quarter is the nearest
      // multiple of 3.75 (floor would put :11 in the wrong one), even = 0 / 2.
      even_period = (std::lround((sod % 15) / 3.75) % 2 == 0) ? 1 : 0;
    } else if (tok_ok && period > 0) {
      even_period = (((sod / period) % 2) == 0) ? 1 : 0;
    }
  }
  return !sender.isEmpty();
}

void MainWindow::handleDecodeLineClick(const QString& line, bool start_qso)
{
  QString sender, grid, mode;
  double freq_khz = -1.0, fsked_khz = -1.0;
  int even_period = -1;
  bool is_cq = false;
  if (!parseDecodeLine(line.trimmed(), sender, freq_khz, fsked_khz, grid, mode,
                       even_period, is_cq)) return;
  handleCallsignClick(sender, freq_khz, grid, mode, even_period, fsked_khz, start_qso);
}

void MainWindow::bumpDF(int n)                                  //bumpDF()
{
  if(n==11) {
    int n0=m_wide_graph_window->DF();
    int n=(n0 + 10000) % 5;
    if(n==0) n=5;
    m_wide_graph_window->setDF(n0-n);
  }
  if(n==12) {
    int n0=m_wide_graph_window->DF();
    int n=(n0 + 10000) % 5;
    if(n==0) n=5;
    m_wide_graph_window->setDF(n0+n);
  }
}

bool MainWindow::eventFilter(QObject *object, QEvent *event)  //eventFilter()
{
  // Click on a decoded-text line == clicking that callsign on the waterfall.
  // Single click (MouseButtonPress) transfers only; double click also
  // enables Tx to start the QSO.
  if (object == ui->decodedTextBrowser->viewport()
      && (event->type() == QEvent::MouseButtonPress
          || event->type() == QEvent::MouseButtonDblClick)) {
    QMouseEvent *me = static_cast<QMouseEvent *>(event);
    if (me->button() == Qt::LeftButton) {
      QTextCursor cur = ui->decodedTextBrowser->cursorForPosition(me->pos());
      handleDecodeLineClick(cur.block().text(),
                            event->type() == QEvent::MouseButtonDblClick);
    }
    return false;
  }
  // Only the WideGraph installs this filter for key routing; don't route
  // the decoded-text viewport's keys (scroll/copy) into keyPressEvent.
  if (event->type() == QEvent::KeyPress
      && object != ui->decodedTextBrowser->viewport()) {
    //Use the event in parent using its keyPressEvent()
    QKeyEvent *keyEvent = static_cast<QKeyEvent *>(event);
    MainWindow::keyPressEvent(keyEvent);
    return QObject::eventFilter(object, event);
  }
  return QObject::eventFilter(object, event);
}

void MainWindow::createStatusBar()                           //createStatusBar
{
  lab1 = new QLabel("Receiving");
  lab1->setAlignment(Qt::AlignHCenter);
  lab1->setMinimumSize(QSize(110,10));
  lab1->setStyleSheet("QLabel{background-color: #00ff00}");
  lab1->setFrameStyle(QFrame::Panel | QFrame::Sunken);
  statusBar()->addWidget(lab1);

  lab2 = new QLabel("");
  lab2->setAlignment(Qt::AlignHCenter);
  lab2->setMinimumSize(QSize(80,10));
  lab2->setFrameStyle(QFrame::Panel | QFrame::Sunken);
  statusBar()->addWidget(lab2);

  lab3 = new QLabel("");
  lab3->setAlignment(Qt::AlignHCenter);
  lab3->setMinimumSize(QSize(60,10));
  lab3->setFrameStyle(QFrame::Panel | QFrame::Sunken);
  statusBar()->addWidget(lab3);

  lab4 = new QLabel("");
  lab4->setAlignment(Qt::AlignHCenter);
  lab4->setMinimumSize(QSize(80,10));
  lab4->setFrameStyle(QFrame::Panel | QFrame::Sunken);
  statusBar()->addWidget(lab4);

  lab5 = new QLabel("");
  lab5->setAlignment(Qt::AlignHCenter);
  lab5->setMinimumSize(QSize(100,10));
  lab5->setFrameStyle(QFrame::Panel | QFrame::Sunken);
  lab5->setStyleSheet("");
  statusBar()->addWidget(lab5);

  lab8 = new QLabel("");
  lab8->setAlignment(Qt::AlignHCenter);
  lab8->setMinimumSize(QSize(70,10));
  lab8->setFrameStyle(QFrame::Panel | QFrame::Sunken);
  lab8->setStyleSheet("");
  statusBar()->addWidget(lab8);
}

void MainWindow::on_tolSpinBox_valueChanged(int i)             //tolSpinBox
{
  static int ntol[] = {10,20,50,100,200,500,1000};
  m_tol=ntol[i];
  m_wide_graph_window->setTol(m_tol);
  ui->labTol1->setText(QString::number(ntol[i]));
}

void MainWindow::on_actionExit_triggered()                     //Exit()
{
  close ();
}

void MainWindow::closeEvent (QCloseEvent * e)
{
  if (m_gui_timer) m_gui_timer->stop ();
  m_wide_graph_window->saveSettings();
  if (m_bandmap_window) { m_bandmap_window->markShutdown(); m_bandmap_window->saveSettings(); }
  if (m_jttychat_window) { m_jttychat_window->markShutdown(); m_jttychat_window->saveSettings(); }
  if (m_rttychat_window) { m_rttychat_window->markShutdown(); m_rttychat_window->saveSettings(); }
  if (m_radio_panel_window) { m_radio_panel_window->markShutdown(); m_radio_panel_window->saveSettings(); }
  // Capture Astro visibility BEFORE closing it -- writeSettings runs
  // later (destructor), when isVisible() is already false.
  m_astroOpen = m_astro_window && m_astro_window->isVisible();
  if (m_astro_window) m_astro_window->close ();
  if (m_wide_graph_window) m_wide_graph_window->close ();
  QMainWindow::closeEvent (e);
}

void MainWindow::msgBox(QString t)                             //msgBox
{
  msgBox0.setText(t);
  msgBox0.exec();
}

void MainWindow::on_actionAstro_Data_triggered()             //Display Astro
{
  if (m_astro_window ) m_astro_window->show();
}

void MainWindow::on_actionWide_Waterfall_triggered()      //Display Waterfalls
{
  m_wide_graph_window->show();
}

void MainWindow::on_actionBand_Map_triggered()            //Display Band Map
{
  m_bandmap_window->show();
  m_bandmap_window->raise();
  m_bandmap_window->activateWindow();
}

void MainWindow::on_actionRadio_panel_triggered()          //Display Radio panel
{
  // Full / Compact / Mini is picked in the panel itself (Uwe)
  m_radio_panel_window->show();
  m_radio_panel_window->raise();
  m_radio_panel_window->activateWindow();
}

void MainWindow::on_actionJTTY_Chat_triggered()           //Display JTTY Chat
{
  m_jttychat_window->show();
  m_jttychat_window->raise();
  m_jttychat_window->activateWindow();
}

void MainWindow::on_actionRTTY_Chat_triggered()           //Display RTTY Chat
{
  m_rttychat_window->show();
  m_rttychat_window->raise();
  m_rttychat_window->activateWindow();
}

// Wide modes: the input thread hands over each complete 15 s period. Save
// All writes it at once. Save Decoded holds it until the next one arrives:
// its decodes come in during the period or just after it (jt9 runs at
// ~14 s), and it is written if anything was decoded in that time.
void MainWindow::onPeriodComplete(QByteArray iq, int rate, double fcenterMHz, qint64 startSecs)
{
  if (m_saveDecoded && !m_pendingIq.isEmpty() && m_wideDecodes > m_pendingDecodes)
    writeWidePeriod(m_pendingIq, m_pendingRate, m_pendingFcenter, m_pendingStart, m_pendingModes);
  m_pendingIq.clear();
  if (m_saveAll) {
    writeWidePeriod(iq, rate, fcenterMHz, startSecs, wideModeBits());
  } else if (m_saveDecoded) {
    m_pendingIq = iq;
    m_pendingRate = rate;
    m_pendingModes = wideModeBits();
    m_pendingFcenter = fcenterMHz;
    m_pendingStart = startSecs;
    m_pendingDecodes = m_periodDecodes;
  }
  m_periodDecodes = m_wideDecodes;
}

// The .qm layout of save_qm.f90 (8-bit I/Q scaled to an RMS of 10, overrange
// set to 0), named yyMMdd_hhmmss.qm, with the rate in nxtra(1), the period in
// seconds in nxtra(2), its start second in nxtra(3) and the wide modes on
// (wideModeBits) in nxtra(4); read_qm tells such a file from a 60 s Q65 one
// by nxtra(2). Written on a pool thread: up to 7.7 MB at 256 kHz.
void MainWindow::writeWidePeriod(const QByteArray& iq, int rate, double fcenterMHz, qint64 startSecs, int modes)
{
  const QDateTime t = QDateTime::fromSecsSinceEpoch(startSecs, Qt::UTC);
  QDir dir(m_saveDir);
  if (!dir.exists()) dir.mkpath(".");
  const QString fname = m_saveDir + "/" + t.toString("yyMMdd_hhmmss") + ".qm";
  const QByteArray prog = (m_revision + QString(24, ' ')).left(24).toLatin1();
  const QByteArray call = (m_myCall + QString(12, ' ')).left(12).toLatin1();
  const QByteArray grid = (m_myGrid + QString(6, ' ')).left(6).toLatin1();
  const qint32 nutc = t.time().hour() * 100 + t.time().minute();
  const qint32 period = m_TRperiod;
  const qint32 second = t.time().second();
  QtConcurrent::run([=] {
    const float* d = reinterpret_cast<const float*>(iq.constData());
    const int n = iq.size() / int(sizeof(float));      // I and Q values
    if (n < 2) return;
    double sq = 0.0;
    for (int i = 0; i < n; ++i) sq += double(d[i]) * d[i];
    const double rms = std::sqrt(sq / n);
    const float fac0 = rms > 0.0 ? float(10.0 / rms) : 1.0f;
    QByteArray id1(n, '\0');
    for (int i = 0; i < n; ++i) {
      const float x = fac0 * d[i];
      if (std::fabs(x) <= 127.0f) id1[i] = char(qint8(std::lround(x)));
    }
    QFile f(fname);
    if (!f.open(QIODevice::WriteOnly)) {
      std::fprintf(stderr, "[qmap] cannot write %s\n", fname.toLocal8Bit().constData());
      return;
    }
    const qint32 zero = 0, ia = 1, ib = n / 2;
    const qint32 nxtra[15] = {rate, period, second, modes};
    f.write(prog.constData(), 24);
    f.write(call.constData(), 12);
    f.write(grid.constData(), 6);
    f.write(reinterpret_cast<const char*>(&fcenterMHz), 8);
    f.write(reinterpret_cast<const char*>(&nutc), 4);
    for (int i = 0; i < 4; ++i) f.write(reinterpret_cast<const char*>(&zero), 4);   // ntx30a, ntx30b, ndop00, ndop58
    f.write(reinterpret_cast<const char*>(&ia), 4);
    f.write(reinterpret_cast<const char*>(&ib), 4);
    f.write(reinterpret_cast<const char*>(&fac0), 4);
    f.write(reinterpret_cast<const char*>(nxtra), sizeof(nxtra));
    f.write(id1);
  });
}

// A wide-mode recording (QmPlayer::probe) is played as a stream: Monitor
// goes off and the input thread takes its datagrams from QmPlayer, from
// this file on through the rest of its folder, in the even or odd period it
// was recorded in. Decodes are shown as live ones, but go to
// neither WS nor PSK Reporter, and LiveCQ gets them flagged as from disk.
// False if the file is not a wide-mode recording.
bool MainWindow::startPlayback(const QString& fname, bool remaining)
{
  const QmPlayer::Info info = QmPlayer::probe(fname);
  if (!info.ok) return false;

  // The files to play: just this one (Open, Open Next) or the rest of the folder (Open remaining).
  QStringList files;
  const QFileInfo fi(fname);
  if (remaining) {
    const QStringList names = fi.dir().entryList(QStringList() << "*.qm", QDir::Files, QDir::Name);
    for (int i = names.indexOf(fi.fileName()); i >= 0 && i < names.size(); ++i)
      files << fi.dir().filePath(names[i]);
  } else {
    files << fname;
  }

  // Already playing: queue behind it, gapless (rate and modes are those of the running playback).
  if (m_player && m_player->append(files)) {
    m_diskData = false;
    showStatusMessage("Playback: " + fi.fileName() + " queued");
    return true;
  }

  stopPlayback();
  const int rate = qmap_runtime::activeRateHz();
  if (info.rate != rate) {
    const QString t = QString("%1 was recorded at %2 kHz; WS-MAP runs at %3 kHz - start it at %2 kHz to play it")
                          .arg(QFileInfo(fname).fileName()).arg(info.rate / 1000).arg(rate / 1000);
    showStatusMessage(t);
    // Not modal: --open test runs must not stall on it.
    auto* box = new QMessageBox(QMessageBox::Warning, "Open File", t, QMessageBox::Ok, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->show();
    return true;
  }
  if (info.modes && info.modes != wideModeBits()) {
    m_modeRTTY = info.modes & 16;
    setWideMode(info.modes & 1, info.modes & 2, info.modes & 4, info.modes & 8);
  }
  m_player = new QmPlayer(files, m_fAdd, m_dB, this);
  const QDir dir = fi.dir();
  connect(m_player, &QmPlayer::playing, this, [this, dir](const QString& file, const QDateTime& rec, const QDateTime& at, bool odd) {
    m_path = dir.filePath(file);              // Open Next: the file after the one playing
    // The status message is what shows: it hides lab1 until the next one.
    auto plays = [this, file, rec, at] {
      lab1->setStyleSheet("QLabel{background-color: #66ff66}");
      lab1->setText(" " + file + "  ");
      showPlaybackStatus(QString("Playback: %1 (recorded %2) plays since %3")
                             .arg(file, rec.toString("HH:mm:ss"), at.toString("HH:mm:ss")));
    };
    const qint64 wait = QDateTime::currentDateTimeUtc().msecsTo(at);
    if (wait > 1000) {
      const QString t = QString("%1: waiting for the next full %2 period (%3)")
                            .arg(file, odd ? "odd" : "even", at.toString("HH:mm:ss"));
      lab1->setStyleSheet("QLabel{background-color: #ffff99}");
      lab1->setText(" Waiting ");                           // short; the full text goes to the whole status line
      statusBar()->setStyleSheet("QStatusBar{color: red; font-weight: bold;}");
      showPlaybackStatus("Playback: " + t);
      QTimer::singleShot(int(wait), m_player, plays);
    } else {
      plays();
    }
  });
  connect(m_player, &QmPlayer::finished, this, [this] {
    m_playEnding = true;                       // Monitor button back to normal at once
    QPointer<QmPlayer> guard(m_player);
    // The last period's decodes come in seconds after its last sample (jt9 ~14 s into
    // the period, up to 10 s of runtime): keep the playback state until they are in.
    QTimer::singleShot(15000, this, [this, guard] {
      if (guard && m_player == guard) stopPlayback("no more recordings in the folder");
    });
  });
  m_diskData = false;
  m_monitoring = false;                       // Monitor stays off while a recording plays
  soundInThread.setMonitoring(false);
  ui->monitorButton->setStyleSheet(m_pbmonitor_style3);
  QmPlayer* const p = m_player;
  soundInThread.setPlayback([p](char* buf, int maxBytes) { return p->pop(buf, maxBytes); });
  return true;
}

void MainWindow::stopPlayback(const QString& why)
{
  if (!m_player) return;
  soundInThread.setPlayback(nullptr);
  m_player->deleteLater();
  m_player = nullptr;
  lab1->setStyleSheet("");
  lab1->setText("");
  ui->monitorButton->setStyleSheet("");
  m_playEnding = false;
  statusBar()->clearMessage();
  statusBar()->setStyleSheet("");
  if (!why.isEmpty()) showStatusMessage("Playback " + why);
}

void MainWindow::on_actionOpen_QMAP_data_directory_triggered()
{
  QDesktopServices::openUrl (QUrl::fromLocalFile (QDir {m_dataDir}.absolutePath()));
}

void MainWindow::on_actionOpen_triggered()                     //Open File
{
  stopPlayback();
  m_monitoring=false;
  soundInThread.setMonitoring(m_monitoring);
  if (m_wide_graph_window) m_wide_graph_window->clearDecodeLabels();
  QString fname;
  fname=QFileDialog::getOpenFileName(this, "Open File", m_path,
                                     "EME65/WS-MAP Files (*.iq *.qm)");
  if(fname != "") {
    m_path=fname;
    int i;
    i=qMax(fname.indexOf(".iq") - 11, fname.indexOf(".qm") - 11);
    if(i>=0) {
      lab1->setStyleSheet("QLabel{background-color: #66ff66}");
      lab1->setText(" " + fname.mid(i,15) + " ");
    }
    if(m_monitoring) on_monitorButton_clicked();
    m_diskData=true;
    int dbDgrd=0;
    int iret=4;
    if(m_path.indexOf(".iq")>0) {
      getfile(fname, dbDgrd);
    } else if (startPlayback(fname)) {
      iret = 0;
    } else {
      read_qm_(fname.toLatin1(), &iret, fname.length());
    }
    if(iret > 0) diskDat(iret);
    ui->monitorButton->setStyleSheet(m_pbmonitor_style3);  // Monitor button color
  }
}

void MainWindow::on_actionOpen_next_in_directory_triggered()   //Open Next
{
  if (m_wide_graph_window) m_wide_graph_window->clearDecodeLabels();
  int i,len;
  QFileInfo fi(m_path);
  QStringList list;
  if(m_path.indexOf(".iq")>0) {
    list= fi.dir().entryList().filter(".iq");
  } else {
    list= fi.dir().entryList().filter(".qm");
  }
  for (i = 0; i < list.size()-1; ++i) {
    if(i==list.size()-2) m_loopall=false;
    len=list.at(i).length();
    if(list.at(i)==m_path.right(len)) {
      int n=m_path.length();
      QString fname=m_path.replace(n-len,len,list.at(i+1));
      m_path=fname;
      int i;
      i=qMax(fname.indexOf(".iq") - 11, fname.indexOf(".qm") - 11);
      if(i>=0 && !m_player) {
        lab1->setStyleSheet("QLabel{background-color: #66ff66}");
        lab1->setText(" " + fname.mid(i,len) + " ");
      }
      if(!m_player) m_diskData=true;
      int dbDgrd=0;
      int iret=4;
      if(m_path.indexOf(".iq")>0) {
        getfile(fname, dbDgrd);
      } else if (startPlayback(fname, m_loopall)) {
        iret = 0;
        m_loopall = false;
      } else {
        read_qm_(fname.toLatin1(), &iret, fname.length());
      }
      if(iret > 0) diskDat(iret);
      return;
    }
  }
}
                                                   //Open all remaining files
void MainWindow::on_actionDecode_remaining_files_in_directory_triggered()
{
  m_loopall=true;
  on_actionOpen_next_in_directory_triggered();
}

void MainWindow::diskDat(int iret)                                   //diskDat()
{
  int ia=0;
  int ib=400;
  if(iret==1) ib=202;
  m_bDiskDatBusy=true;
  double hsym;
  //These may be redundant??
  m_diskData=true;
  datcom_.newdat=1;
  m_nTx30a=datcom_.ntx30a;
  m_nTx30b=datcom_.ntx30b;
  hsym=0.15*96000.0;                   //Samples per Q65-30x half-symbol or Q65-60x quarter-symbol
  for(int i=ia; i<ib; i++) {           // Do the half-symbol FFTs
    int k = i*hsym + 0.5;
    if(k > 60*96000) break;
    dataSink(k);
    qApp->processEvents();             // Allow the waterfall to update
    while(m_decoderBusy) {
      qApp->processEvents();           // Wait for an early decode to finish
    }
  }
  m_bDiskDatBusy=false;
  // --exit-after-decode: the post-diskDat fallback is no longer
  // needed — the disk-load path always runs decode() after the
  // half-symbol loop, and decoderFinished() is the single canonical
  // quit trigger for both disk-load and wire-mode.
}

void MainWindow::decoderFinished()
{
  // Decoder kernel just returned. Capture elapsed first so the log
  // tap below reflects the actual q65c_ wall-time, not whatever
  // mainwindow housekeeping runs after.
  const qint64 decoder_ms =
      m_decoderTimer.isValid() ? m_decoderTimer.elapsed() : -1;

  m_startAnother=m_loopall;
  decodes_.nQDecoderDone=1;
  decodes_.kHzRequested=0;
  if(m_diskData) decodes_.nQDecoderDone=2;
  mem_qmap.lock();
  decodes_.nWDecoderBusy=ipc_wsjtx[3];                   //Prevent overwriting values
  decodes_.nWTransmitting=ipc_wsjtx[4];                  //written here by WSJT-X
  m_bWTransmitting=decodes_.nWTransmitting>0;
  // A double-click's start-QSO intent must not outlive the click. WSJT-X
  // consumes a click within 100 ms of it being written; if click_seq has
  // not moved since the PREVIOUS push here, the click is a full period old
  // and long acted on (or discarded), so the flag has done its job. Clear
  // it before re-pushing the struct, or a stale double-click sits in the
  // segment as "start QSO" for as long as QMAP runs.
  if (decodes_.click_seq==m_lastPushedClickSeq) decodes_.click_start_qso=0;
  m_lastPushedClickSeq=decodes_.click_seq;
  memcpy((char*)ipc_wsjtx, &decodes_, sizeof(decodes_)); //Send decodes and flags to WSJT-X
  mem_qmap.unlock();
  // guiUpdate()'s own once-per-second block is the usual place lab1
  // gets repainted from m_bWTransmitting, but that tick is gated on
  // QMAP's half-symbol clock (nsec) and can stall independently of
  // whether WSJT-X has actually stopped transmitting -- leaving the
  // yellow "WSJT-X Transmitting" indicator stuck even after the shared
  // nWTransmitting flag has already cleared. Clear it here immediately
  // instead of waiting on that tick; the fuller "Receiving ..." status
  // text (nrx/khsym-dependent) still refreshes normally within the
  // next second via guiUpdate() once monitoring resumes.
  if (!m_bWTransmitting) {
    if (m_monitoring) {
      lab1->setStyleSheet("QLabel{background-color: #00ff00}");
      lab1->setText("Receiving");
    } else if (!m_diskData && !m_player) {
      lab1->setStyleSheet("");
      lab1->setText("");
    }
  }
  QString t1;
  t1=t1.asprintf(" %.1f s  %d/%d ", 0.15*datcom2_.nhsym, decodes_.ndecodes, decodes_.ncand);
  lab4->setText(t1);
  decodeBusy(false);

  // The per-cycle heartbeat [qmap-ft8] has always had, for the Q65/JT65
  // decoder. A log without it cannot distinguish "ran every period and found
  // nothing" from "never ran": both are silence. It also dates the last
  // healthy period, which is what a "stopped decoding" report needs.
  // DL1SUZ, 2026-10-31.
  std::fprintf(stderr, "[wsmap] Q65 %04d: %.1f s, %d candidates, %d decodes "
                       "in %.1f s, center %.6f MHz, window %d-%d kHz, submode %d\n",
               datcom2_.nutc, 0.15*datcom2_.nhsym, decodes_.ncand,
               decodes_.ndecodes, decoder_ms/1000.0, datcom2_.fcenter,
               datcom2_.nfa, datcom2_.nfb, datcom2_.nBaseSubmode);

  // Regression-harness taps. Both run only when --decode-log /
  // --exit-after-decode were passed on argv; in normal interactive
  // use this whole block is no-ops.
  //
  // 1) Append "# decoder_ms=<n> ndecodes=<n> rate=<hz>" to the decode
  //    log. Lets the harness display real kernel time (separate from
  //    QProcess wall-clock, which in wire mode is dominated by the
  //    TR-boundary wait). decoder_ms > TR period = bad — overlaps the
  //    next decode cycle.
  // 2) Schedule QApplication::quit() 50 ms after the first decoder
  //    cycle completes (whether or not it produced a decode). Quitting
  //    here unifies the disk-load and wire-mode paths — disk would
  //    have decoded and exited via the per-line tap before, wire
  //    needed this fallback. m_harnessQuitScheduled prevents double-
  //    firing on a TR-30 file that runs a second cycle before quit
  //    actually lands.
  if (!qmap_runtime::g_decode_log_path.isEmpty()) {
    QFile log(qmap_runtime::g_decode_log_path);
    if (log.open(QIODevice::Append | QIODevice::Text)) {
      QTextStream s(&log);
      s << QString("# decoder_ms=%1 ndecodes=%2 rate=%3\n")
             .arg(decoder_ms)
             .arg(decodes_.ndecodes)
             .arg(qmap_runtime::activeRateHz());
    }
  }
  // Wire mode has three decoder triggers per TR-60 cycle (ihsym=130
  // / 330 / 390). The Q65-30 burst typically lands in the 330 cycle
  // (full 30 s window with WAV[0..49.5] buffered); the 130 cycle
  // sees only WAV[0..19.5] and may miss the burst. Quit ASAP on a
  // successful decode, otherwise wait until the last cycle of the
  // TR period (m_hsymStop, ~58.5 s past minute) before giving up.
  // Disk-load runs the decoder once per file, so quit on its first
  // decoderFinished regardless.
  const bool wire_last_chance =
      m_lastDecodeTriggerNhsym >= m_hsymStop;
  const bool should_quit =
      qmap_runtime::g_exit_after_decode && !m_harnessQuitScheduled &&
      (m_diskData || decodes_.ndecodes > 0 || wire_last_chance);
  if (should_quit) {
    m_harnessQuitScheduled = true;
    // When the kernel produced decodes, the GUI's decoded-text-browser
    // append (which is where the --decode-log tap lives) runs on a
    // later main-thread tick than this slot. At 96 kHz that's ~50 ms.
    // At 256 kHz the wider FFT cycle pushes everything out and the
    // append can lag 200+ ms. Wait longer so the decode line lands in
    // the log file before we exit. No-decode path stays fast.
    const int quit_delay_ms = (decodes_.ndecodes > 0) ? 750 : 50;
    QTimer::singleShot(quit_delay_ms, qApp, &QCoreApplication::quit);
  }

  if(m_bDecodeAgain) {
    datcom_.nhsym=390;
    datcom_.nagain=1;
    m_bDecodeAgain=false;
    decode();
  }
}

void MainWindow::on_actionDelete_all_iq_files_in_SaveDir_triggered()
{
  int i;
  QString fname;
  int ret = QMessageBox::warning(this, "Confirm Delete",
      "Are you sure you want to delete all *.iq and *.qm files in\n" +
       QDir::toNativeSeparators(m_saveDir) + " ?",
       QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
  if(ret==QMessageBox::Yes) {
    QDir dir(m_saveDir);
    QStringList files=dir.entryList(QDir::Files);
    QList<QString>::iterator f;
    for(f=files.begin(); f!=files.end(); ++f) {
      fname=*f;
      i=(fname.indexOf(".iq"));
      if(i==11) dir.remove(fname);
      i=(fname.indexOf(".qm"));
      if(i==11 or i==13) dir.remove(fname);   // Q65 yyMMdd_hhmm.qm, wide modes yyMMdd_hhmmss.qm
    }
  }
}

void MainWindow::on_actionNone_triggered()                    //Save None
{
  m_saveAll=false;
  m_saveDecoded=false;
  lab5->setStyleSheet("");
  lab5->setText("");
}

void MainWindow::on_actionSave_decoded_triggered()
{
  m_saveDecoded=true;
  m_saveAll=false;
  lab5->setStyleSheet("QLabel{background-color: #ffff00}");
  lab5->setText("Save decoded");
}

void MainWindow::on_actionSave_all_triggered()
{
  m_saveAll=true;
  m_saveDecoded=false;
  lab5->setStyleSheet("QLabel{background-color: #ffff00}");
  lab5->setText("Save all");
}

void MainWindow::on_DecodeButton_clicked()                    //Decode request
{
  if(!m_decoderBusy) {
    datcom_.newdat=0;
    datcom_.nagain=1;
    if(m_bAlso30 and m_nTx30a<5) {
      datcom_.nhsym=200;                   //Decode the first half-minute
      if(m_nTx30b<5) m_bDecodeAgain=true;  //Queue up decoding of the seciond half minute
    }
    decode();
  }
}

void MainWindow::freezeDecode(int n)                          //freezeDecode()
{
  if(n==3) {
    decodes_.kHzRequested=m_wide_graph_window->QSOfreq();
    mem_qmap.lock();
    ipc_wsjtx[5]=decodes_.kHzRequested;
    mem_qmap.unlock();
    return;
  }
  if(n==2) {
    ui->tolSpinBox->setValue(5);
    datcom_.ntol=m_tol;
    datcom_.mousedf=0;
  } else {
    ui->tolSpinBox->setValue(qMin(3,ui->tolSpinBox->value()));
    datcom_.ntol=m_tol;
  }
  m_nDoubleClicked++;
  if(!m_decoderBusy) {
    datcom_.nagain=1;
    datcom_.newdat=0;
    on_DecodeButton_clicked();
  }
}

void MainWindow::decode()                                       //decode()
{
  if(m_modeFT8 || m_modeFT4 || m_modeFT2 || m_modeJTTY || m_modeRTTY) {
    showStatusMessage(wideLabel() + ": decoding runs automatically every period");
    return;
  }
  if(m_decoderBusy) {
    // This skip was silent, and it looks exactly like "it stopped decoding
    // while the waterfall kept running": a decode that overruns the TR period
    // swallows the next trigger, and the one after that, with nothing in the
    // log. Say so, with how long the running one has been going.
    // DL1SUZ, 2026-10-31.
    std::fprintf(stderr, "[wsmap] decode skipped: previous one still running "
                         "after %.1f s\n",
                 m_decoderTimer.isValid() ? m_decoderTimer.elapsed()/1000.0
                                          : -1.0);
    return;  //Don't attempt decode if decoder already busy
  }
  decodeBusy(true);
  m_decodeFcenter = datcom_.fcenter;   // the period's centre, for its decodes (they arrive later)
  QString fname="           ";
  if(datcom_.nagain==0 && (!m_diskData)) {
    qint64 ms = QDateTime::currentMSecsSinceEpoch() % 86400000;
    int imin=ms/60000;
    int ihr=imin/60;
    imin=imin % 60;
    datcom_.nutc=100*ihr + imin;
  }

  datcom_.mousedf=m_wide_graph_window->DF() + m_fCal;
  datcom_.mousefqso=m_wide_graph_window->QSOfreq();
  datcom_.fselected=datcom_.mousefqso + 0.001*datcom_.mousedf;
  datcom_.ndiskdat=0;
  if(m_diskData) {
    datcom_.ndiskdat=1;
    int i0=qMax(m_path.indexOf(".iq"),m_path.indexOf(".qm"));
    if(i0>0) {
      fname=m_path.mid(i0-11,11);
    }
  }

  int ispan=int(m_wide_graph_window->fSpan());
  if(ispan%2 == 1) ispan++;
  int ifc=int(1000.0*(datcom_.fcenter - int(datcom_.fcenter))+0.5);
  int nfa=m_wide_graph_window->nStartFreq();
  int nfb=nfa+ispan;
  int nfshift=nfa + ispan/2 - ifc;

  datcom_.nfa=nfa;
  datcom_.nfb=nfb;
  datcom_.nfcal=m_fCal;
  datcom_.nfshift=nfshift;
  datcom_.ntol=m_tol;
  m_nutc0=datcom_.nutc;
  datcom_.nfsample=qmap_runtime::activeRateHz();    //was: 96000 hardcoded
  datcom_.nBaseSubmode=m_modeQ65;
  datcom_.max_drift=ui->sbMaxDrift->value();
  datcom_.offset=ui->sbOffset->value();
  // CFOM (self-Doppler IQ pre-shift) gate. Polled per-decode-cycle from
  // the Astro window's checkbox; the Fortran side (qmapa.f90) skips the
  // call to cfom() when nCFOM == 0 so the 96 kHz baseline path stays
  // byte-identical to upstream.
  datcom_.nCFOM = (m_astro_window && m_astro_window->isCFOMEnabled()) ? 1 : 0;
  datcom_.ndepth=1;
  if(datcom_.nagain==1)   datcom_.ndepth=3;

  QString mcall=(m_myCall+"            ").mid(0,12);
  QString mgrid=(m_myGrid+"            ").mid(0,6);

  memcpy(datcom_.mycall, mcall.toLatin1(), 12);
  memcpy(datcom_.mygrid, mgrid.toLatin1(), 6);
  if(m_diskData) {
    memcpy(datcom_.datetime, fname.toLatin1(), 11);
  } else {
    memcpy(datcom_.datetime, m_dateTime.toLatin1(), 11);
  }
  datcom_.ntx30a=m_nTx30a;
  datcom_.ntx30b=m_nTx30b;
  datcom_.ntx60=m_nTx60;

  datcom_.nsave=0;
  if(m_saveDecoded) datcom_.nsave=1;
  if(m_saveAll) datcom_.nsave=2;

  datcom_.n60=m_n60;
  datcom_.junk1=1234;                                     //Check for these values in m65
  datcom_.junk2=5678;
  datcom_.bAlso30=m_bAlso30;
  datcom_.ndop00=m_dop00;
  datcom_.ndop58=m_dop58;

  char *to = (char*) datcom2_.d4;
  char *from = (char*) datcom_.d4;
  memcpy(to, from, sizeof(datcom_));    //Copy the full datcom_ common block into datcom2_

  datcom_.ndiskdat=0;

  if((!m_bAlso30 and (datcom2_.nhsym==330)) or (m_bAlso30 and (datcom2_.nhsym==130))) {
    decodes_.ndecodes=0;    //Start the decode cycle with a clean slate
    m_fetched=0;
  }
  decodes_.ncand=0;
  decodes_.nQDecoderDone=0;

  m_saveFileName="NoSave";
  if(!m_diskData) {
    QDateTime t = QDateTime::currentDateTimeUtc();
    m_dateTime=t.toString("yyMMdd_hhmm");
    QDir dir(m_saveDir);
    if (!dir.exists()) dir.mkpath(".");
    m_saveFileName=m_saveDir + "/" + m_dateTime + ".qm";
  }

  bool bSkipDecode=false;
  //No need to call decoder for first half, if we transmitted in the first half:
  if((datcom2_.nhsym<=200) and (m_nTx30a>5)) bSkipDecode=true;
  //No need to call decoder at 330, if we transmitted in 2nd half:
  if((datcom2_.nhsym==330) and (m_nTx30b>5)) bSkipDecode=true;
  //No need to call decoder at all, if we transmitted in a 60 s submode.
  if(m_nTx60>5) bSkipDecode=true;

  if(bSkipDecode) {
    decodeBusy(false);
    return;
  }

  int len1=m_saveFileName.length();
  int len2=m_revision.length();

  memcpy(savecom_.revision, m_revision.toLatin1(), len2);
  memcpy(savecom_.saveFileName, m_saveFileName.toLatin1(),len1);

  ui->actionExport_wav_file_at_fQSO->setEnabled(m_diskData);
  m_lastDecodeTriggerNhsym = datcom_.nhsym;
  m_decoderTimer.start();
  watcher3.setFuture(QtConcurrent::run (q65c_));
  decodeBusy(true);
}

void MainWindow::on_EraseButton_clicked()
{
  ui->decodedTextBrowser->clear();
  lab4->clear();
  m_nline=0;
}

void MainWindow::mousePressEvent(QMouseEvent *event)    // mouse press events
{
  if(ui->EraseButton->hasFocus()) {                             // Erase button
    if (event->button() & Qt::RightButton) {
      DXcall = "";
      if (m_wide_graph_window) m_wide_graph_window->updateActiveCallsign("");
      refreshDxHighlight();
    }
    ui->EraseButton->clearFocus();
  }
}

// Background color rules for one decoded-text row. Applied when the line is
// appended, and re-applied by refreshDxHighlight() when the DX Call selection
// changes -- keep this the single home of the rules so the two never drift.
QBrush MainWindow::decodeRowBackground(const QString& t) const
{
  QBrush bg {m_decodeBg};
  if(t.mid(36,2)=="30") bg=QBrush(Qt::yellow);
  if(t.indexOf(m_myCall)>10 and m_myCallColor==1) bg=QBrush(QColor(255,102,102));
  if(t.indexOf(m_myCall)>10 and m_myCallColor==2) bg=QBrush(Qt::green);
  if(t.indexOf(m_myCall)>10 and m_myCallColor==3) bg=QBrush(Qt::cyan);
  if(t.indexOf(m_myCall)>10 and m_myCallColor==4) bg=QBrush(m_colorMyCall);   // Settings > Colors "custom"
  // The DX call as a whole word anywhere in the message - also first or last
  // ("EA5OL N6NU R-10", "CQ EA5OL"), which the bare " call " test missed.
  const QString msg = " " + t.mid(42).simplified() + " ";
  if(!t.contains(" " + m_myCall + " ") && DXcall != "" && msg.contains(" " + DXcall + " ")) bg=QBrush(m_colorDxCall);
  return bg;
}

// Foreground for one decode row: highlighted rows get an auto-contrast color
// so the text stays readable on every scheme (black on light rows, white on
// dark); plain rows take the scheme's text color.
QColor MainWindow::decodeRowForeground(const QString& t) const
{
  const QColor bg = decodeRowBackground(t).color();
  if (bg != m_decodeBg)
  {
    // Luma, not HSL lightness: pure blue must read as dark (white text on
    // it) -- lightnessF() puts blue at 0.5 and would pick black. The weights
    // are x1000, so luma runs 0..255000; the dark/light split is the classic
    // half-of-255 threshold, i.e. < 128000.
    const int luma = 299 * bg.red() + 587 * bg.green() + 114 * bg.blue();
    return luma < 128000 ? QColor(255,255,255) : QColor(0,0,0);
  }
  return m_decodeText;
}

// The browser's base colors follow the scheme. Without this a dark system
// appearance hands Qt's dark palette to the browser and light text vanishes
// on the scheme's row backgrounds.
void MainWindow::applyDecodePalette()
{
  QPalette pal = ui->decodedTextBrowser->palette();
  pal.setColor(QPalette::Base, m_decodeBg);
  pal.setColor(QPalette::Text, m_decodeText);
  ui->decodedTextBrowser->setPalette(pal);
}

// Paint one decode row. QTextBlockFormat::setForeground() is stored but NOT
// used to draw the text -- Qt draws with the char format's foreground, else
// the palette Text -- so the foreground must also go in via mergeCharFormat
// (proven by pixel count on Qt 5.15 and 6.11). The block-format foreground
// stays as the "already colored" key refreshDxHighlight's skip test reads.
void MainWindow::setRowColors(QTextBlock const& block, QBrush const& bg, QColor const& fg)
{
  QTextCursor cursor(block);
  QTextBlockFormat f = block.blockFormat();
  f.setBackground(bg);
  f.setForeground(fg);
  cursor.setBlockFormat(f);
  cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
  QTextCharFormat cf;
  cf.setForeground(fg);
  cursor.mergeCharFormat(cf);
}

// Recolor every row already in the decoded-text window against the current
// DX Call, so a selection change (a local click or the WSJT-X mirror) moves
// the light-red highlight on history instead of only on future decodes.
void MainWindow::refreshDxHighlight()
{
  // Only the rows whose color changes, in one edit block (one relayout).
  QTextDocument* doc = ui->decodedTextBrowser->document();
  QTextCursor cursor(doc);
  cursor.beginEditBlock();
  for (QTextBlock block = doc->firstBlock(); block.isValid(); block = block.next()) {
    // The summary spans carry their own colors (gray band, black text) in
    // their char format -- recoloring them would clobber that.
    if (block.text().contains(" decodes  (")) continue;
    const QBrush bg = decodeRowBackground(block.text());
    const QBrush fg {decodeRowForeground(block.text())};
    const QTextBlockFormat f = block.blockFormat();
    if (f.background() == bg && f.foreground() == fg) continue;
    setRowColors(block, bg, fg.color());
  }
  cursor.endEditBlock();
}

void MainWindow::decodeBusy(bool b)                             //decodeBusy()
{
  m_decoderBusy=b;
  ui->DecodeButton->setEnabled(!b);
  if(!b) ui->DecodeButton->setStyleSheet("");
  if(b) ui->DecodeButton->setStyleSheet(m_pbdecoding_style1);
  ui->actionOpen->setEnabled(!b);
  ui->actionOpen_next_in_directory->setEnabled(!b);
  ui->actionDecode_remaining_files_in_directory->setEnabled(!b);
}

// QSO-sequence position of a directed message, from the payload word the RX
// decoder produced. Everything here is inferred from decoded RF -- LiveCQ
// reports what came off the air, nothing else.
static void classifyPayload(const QString& payloadIn, int* slot, bool* is73, bool* isRR73)
{
  const QString payload = payloadIn.trimmed().toUpper();
  *slot = 0; *is73 = false; *isRR73 = false;
  if (payload == "RR73")      { *slot = 4; *isRR73 = true; }
  else if (payload == "RRR")    *slot = 4;
  else if (payload == "73")   { *slot = 5; *is73 = true; }
  else if (payload.size() >= 3 && payload[0] == 'R'
           && (payload[1] == '-' || payload[1] == '+')) *slot = 3;
  else if (payload.startsWith('-') || payload.startsWith('+')) *slot = 2;
  else if (QRegularExpression("^[A-R]{2}[0-9]{2}$").match(payload).hasMatch()) *slot = 1;
}

// PSK Reporter: WS-MAP spots its own decodes with the shared client from
// Network/ (as WS and EME65 do); WS no longer spots them on its behalf.
// Off until enabled in Setup, and only with a valid My Call and My Grid.
void MainWindow::updatePSKReporter()
{
  if (!m_spotPSK || m_myCall.size() < 3 || m_myGrid.size() < 4) {
    m_pskReporter.reset();
    return;
  }
  if (!m_pskReporter) {
    m_pskReporter.reset(new PSKReporter {
      {m_spotPSKTcpIp,
       QCoreApplication::applicationDirPath() + "/eclipse.txt",
       QString {"WS-MAP v" + QCoreApplication::applicationVersion()}.simplified()}
    });
  }
  m_pskReporter->setLocalStation(m_myCall.toUpper(), m_myGrid.toUpper(), "N/A", "N/A (WS-MAP)");
}

void MainWindow::spotToPSKReporter(QString const& sender, QString const& grid, qint64 rf_hz,
                                   QString const& mode, int snr, QString const& hhmmss, bool is_cq)
{
  if (!m_pskReporter || m_diskData || m_player) return;         // live decodes only
  if (grid.isEmpty() && !is_cq) return;                         // a locator or a CQ, as WS spotted them
  if (sender.compare(m_myCall, Qt::CaseInsensitive) == 0) return;  // never spot ourselves
  const QTime t {hhmmss.mid(0,2).toInt(), hhmmss.mid(2,2).toInt(), hhmmss.mid(4,2).toInt()};
  const QDateTime now = QDateTime::currentDateTimeUtc();
  QDateTime when {now.date(), t, Qt::UTC};
  if (when > now.addSecs(60)) when = when.addDays(-1);          // decoded just before midnight
  m_pskReporter->addRemoteStation(sender, grid, static_cast<Radio::Frequency>(rf_hz), mode, snr, when);
}

void MainWindow::CreateLiveCQ(QStringList cqliveText)
{
  // Disk decodes upload for everyone now, carrying the flags disk bit; the
  // server hides them by default and sendLiveCQData routes them to N6NU only.
  // This replaces the old W3SZ/DL3WDG callsign whitelist, which silently
  // dropped every other operator's file replays -- and, conversely, let those
  // two upload disk decodes UNFLAGGED to all destinations.
  if (cqliveText.size() == 0) return;

  QStringList cqliveFinalText;
  QStringList oldFile;
  bool ok;
  int freqOffset = ui->sbOffset->value();
  QStringList bandInfo;
  bandInfo = ui->labFreq->text().split(".",SkipEmptyParts);
  QString bandFreq = bandInfo.at(0);
  QString theDate = ui->labUTC->text().trimmed().mid(0,12);
  QList<QStringList> decodeList;
  bool strOK = false;

  for (const QString &item : cqliveText) {
    QString line = " ";
    QStringList thePostLine;
    line = line.repeated(100);  //.replace("<","").replace(">","");
    QStringList thePieces;
    thePieces = item.split(" ",SkipEmptyParts);
    int rxFreq = 0.0;
    if (thePieces.size() < 9) continue;
    const QString w6 = thePieces.at(6).trimmed().toUpper();
    const bool isCQtype = (w6 == "CQ" || w6 == "QRZ" || w6 == "CQV" || w6 == "CQH" || w6 == "QRT");
    // A valid callsign as the first message word is a DIRECTED message with
    // that word as the addressee: "K1JT W7GJ RR73".
    const bool isDir = !isCQtype && testCall(w6);
    if((isCQtype || isDir) && m_myCall.length() >=3 && m_myGrid.length()>=4  ) {
      try {
        //extract Fsked freq and format to 3 digits no decimals
        QString theMsg;
        QString theCall;
        QString theGrid;
        QStringList thekHz;
        int nWords=thePieces.length();
        QString thePayload;         // last message word of a DIR, if any
        if(nWords==9) {
          // Handle CQ CALL (or TOCALL CALL) messages without a third word
          if(thePieces.at(6).isEmpty() or thePieces.at(7).isEmpty() or thePieces.at(8).isEmpty()) continue;
          theCall = thePieces.at(7);
          bool isCall = testCall(theCall);
          if(!isCall) continue;
          theGrid = "--";
          theMsg = thePieces.at(6) + " " + theCall;
          thekHz = thePieces.at(8).split(".");
          rxFreq = freqOffset + thekHz.at(1).toInt(&ok);
        // int rxFreq = freqOffset + 100 * thekHz.at(1).toInt(&ok);
          if (!ok) continue;
        } else if(nWords==10) {
          // Handle CQ CALL GRID --or-- CQ XXX CALL
          if(thePieces.at(6).isEmpty() or thePieces.at(7).isEmpty() or thePieces.at(8).isEmpty() or thePieces.at(9).isEmpty()) continue;
          // Test for callsign at thePieces.at(7)
          theCall = thePieces.at(7);
          bool isCall = testCall(theCall);
          // Handle CQ CALL GRID (or TOCALL CALL X, X = grid or exchange)
          if(isCall) {
            if (isDir) {
              thePayload = thePieces.at(8);
              theGrid = "--";            // set below only if X is a real grid
              theMsg = thePieces.at(6) + " " + theCall + " " + thePayload;
            } else {
              theGrid = thePieces.at(8);
              theMsg = thePieces.at(6) + " " + theCall + " " + theGrid;
            }
          }
          // Handle CQ XXX CALL
          else {
            if (isDir) continue;         // DIR sender must be a callsign
            theCall = thePieces.at(8);
            isCall = testCall(theCall);
            if(!isCall) continue;
            theGrid = "--";
            theMsg = thePieces.at(6) + " " + theCall;
          }
          thekHz = thePieces.at(9).split(".");
          rxFreq = freqOffset + thekHz.at(1).toInt(&ok);
        // int rxFreq = freqOffset + 100 * thekHz.at(1).toInt(&ok);
          if (!ok) continue;
          // Handle CQ XXX CALL GRID
        } else if (nWords==11) {
           if (isDir) continue;          // no four-word directed shape
           if(thePieces.at(6).isEmpty() or thePieces.at(7).isEmpty() or thePieces.at(8).isEmpty() or thePieces.at(9).isEmpty() or thePieces.at(10).isEmpty()) continue;
          theCall = thePieces.at(8);
          bool isCall = testCall(theCall);
          if(!isCall) continue;
          theGrid = thePieces.at(9);
          theMsg = thePieces.at(6) + " " + theCall + " " + theGrid;
          thekHz = thePieces.at(10).split(".");
          rxFreq = freqOffset + thekHz.at(1).toInt(&ok);
        // int rxFreq = freqOffset + 100 * thekHz.at(1).toInt(&ok);
          if (!ok) continue;
        }
        else continue;
        strOK = true;
        int skedFreq;
        QString skedFreqString;
        if (rxFreq <= freqOffset + 500) {
          skedFreq = thekHz.at(0).toInt(&ok);
        } else {
          skedFreq = thekHz.at(0).toInt(&ok) + 1;
          rxFreq=rxFreq - 1000;
        }
        skedFreqString = QString::number(skedFreq).rightJustified(3,'0');
        QString mode = "0 Q65-" + thePieces.at(5);
        line.insert(0,bandFreq + "." + skedFreqString);
        line.insert(10,QString::number(rxFreq));
        line.insert(15,"0");
        line.insert(18,thePieces.at(0));
        line.insert(26,thePieces.at(3));
        line.insert(32,thePieces.at(4));
        line.insert(36,theMsg);
        line.insert(55,mode);
        line.insert(67,m_myGrid.toUpper());
        line.insert(74,"Q");
        line.insert(76,theDate);
        line.insert(88,m_myCall.toUpper());
        cqliveFinalText << line.trimmed();
        //qDebug () << "cqliveFinalText is: " << cqliveFinalText;

        thePostLine.insert(0, bandFreq + "." + skedFreqString);  //skedfreq
        thePostLine.insert(1, QString::number(rxFreq)); //rxfreq
        thePostLine.insert(2, "--"); //rpol
        thePostLine.insert(3,thePieces.at(0)); //utc HHmmSS
        thePostLine.insert(4,thePieces.at(3)); //dt
        thePostLine.insert(5, thePieces.at(4)); //dB
        thePostLine.insert(6, "Q65-" + thePieces.at(5)); //Q65 submode
        // Flags: one char, ASCII 48 + 6 bits -- QSO-sequence position
        // inferred by the RX decoder from the received message shape, plus
        // the disk-input bit.
        int slot = 0; bool is73 = false, isRR73 = false;
        if (isDir) {
          classifyPayload(thePayload, &slot, &is73, &isRR73);
          if (slot == 1) theGrid = thePayload.toUpper();
        } else {
          slot = 6;                      // CQ-family = Tx6 shape
        }
        const int flagsVal = slot | ((m_diskData || m_player) ? 8 : 0) | (is73 ? 16 : 0) | (isRR73 ? 32 : 0);
        thePostLine.insert(7, isDir ? QString("DIR") : w6); //msg type
        thePostLine.insert(8, theCall); //dx call
        thePostLine.insert(9, theGrid); //dx grid
        thePostLine.insert(10, m_myGrid.toUpper()); //myGrid
        thePostLine.insert(11, theDate);  //the date
        thePostLine.insert(12, m_myCall.toUpper()); //myCall
        thePostLine.insert(13, "--"); //txpol
        thePostLine.insert(14, isDir ? w6 : QString()); //tocall (addressee)
        thePostLine.insert(15, QString(QChar(48 + flagsVal))); //flags char
        decodeList.append(thePostLine);
        //qDebug () << "thePostLine is: " << thePostLine;
      }
      catch (const std::exception& e) {
          // Handle standard C++ exceptions
          QMessageBox::critical(this, "Exception", "Exception at line 1116 MainWindow::CreateLiveCQ " + QString::fromStdString(e.what())); 
      }
      catch (...) {
          // Handle any other type of exception
          QMessageBox::critical(this, "Exception", "Unknown Exception at line 1121 MainWindow::CreateLiveCQ"); 
      }
  }
}
  if(strOK) {
  sendLiveCQData(decodeList);
  }
}

bool MainWindow::testCall(QString w)
{
// Check "callsign" to see if it could be a valid standard callsign or a valid
// compound callsign.
// Return a logical "call ok" indicator.
  if(w.indexOf('.') >= 0) return false;
  if(w.indexOf('+') >= 0) return false;
  if(w.indexOf('-') >= 0) return false;
  if(w.indexOf('?') >= 0) return false;
  w = w.replace('<',"");
  w = w.replace('>',""); 
  int n1=w.length();
  if(n1 > 11) return false;
  //qDebug() << "Line 1186 w is: " << w << " and i0 is: " << i0 << " and n1 is: " << n1 << " and call is: " << w;
  QString bc = QString();
  QStringList wSplit = w.split("/");
  if(wSplit.length() > 1) {
    if(wSplit.at(0).length() > wSplit.at(1).length()) {
      bc = wSplit.at(0);
    }
    else {
      bc = wSplit.at(1);
    }
  }
  else {
    bc = w;
  }
  int nbc=bc.trimmed().length();
  if(nbc > 8) return false;  //Base call should have no more than 8 characters  e.g. YW18FIFA

// One of first two characters (c1 or c2) must be a letter
  if((!bc[0].isLetter()) && (!bc[1].isLetter())) return false;
// Real calls don't start with Q, but we'll allow the placeholder
// callsign QU1RK to be considered a standard call:
  if(bc[0]=='Q' && bc.mid(0,5) != "QU1RK") return false;

// Must have a digit in 2nd or 3rd or 4th position
  int i1=0;
  if(bc[1].isDigit()) i1=1;
  if(bc[2].isDigit()) i1=2;
  if(bc[3].isDigit()) i1=3;
  if(i1==0) return false;

// Callsign must have a suffix of 1-4 letters e.g. YW18FIFA
  if(i1==nbc) return false;
  int n=0;
  QChar j=QChar();
  for (int i=i1+1; i<=nbc-1; ++i) {
     j=bc[i];
     if(j<QChar('A') || j > QChar('Z')) return false;
     n=n+1;
  }
  if(n >= 1 && n <= 4) return true;
  
  return false;  
}

void MainWindow::sendLiveCQData(QList<QStringList>decodeList)
{
  if (decodeList.size() == 0) return;
  if (!m_livecqEnabled) return;
  // Independent destinations: one decode fans out to every enabled URL.
  // Custom is inert unless its URL parses as http(s).
  QStringList urls;
  if (m_livecqOfficial) urls << w3szUrlAddr;
  if (m_livecqN6NU) urls << n6nuUrlAddr;
  if (m_livecqCustom && m_otherUrl.trimmed().startsWith("http")) urls << m_otherUrl.trimmed();
  if (urls.isEmpty()) return;

  if (!m_livecqNAM) m_livecqNAM = new QNetworkAccessManager(this);

  // Base call: "<VK2CMP/P>" -> "VK2CMP" (longest '/' part, brackets dropped).
  auto baseCall = [](QString c) {
    c = c.remove('<').remove('>').trimmed().toUpper();
    QString best;
    for (const QString &p : c.split('/')) if (p.size() > best.size()) best = p;
    return best;
  };
  const QString myBase = baseCall(m_myCall);

  for (const QStringList &thePostLine : decodeList) {
    // Never spot ourselves: with high power the own transmit leaks into the
    // receiver and decodes (VK2CMP 11-28). WS and the PSK Reporter path have
    // the same guard.
    if (baseCall(thePostLine.at(8)) == myBase) continue;

    QString utcdatetimestringOriginal = thePostLine.at(11) + " " + thePostLine.at(3);
    QDateTime utcdatetimeUTC = QDateTime::fromString(utcdatetimestringOriginal, "yyyy MMM dd  HHmmss");
    utcdatetimeUTC.setTimeSpec((Qt::UTC));
    QString utcdatetimeUTCString = utcdatetimeUTC.toString("yyyy-MM-ddTHH:mm:ss");
    utcdatetimeUTCString = utcdatetimeUTCString + "Z";

    const QString tocall = thePostLine.size() > 14 ? thePostLine.at(14) : QString();
    const QString flagsCh = thePostLine.size() > 15 ? thePostLine.at(15) : QString();
    const bool lineIsDir = !tocall.isEmpty();
    const bool lineIsDisk = flagsCh.size() == 1 && ((flagsCh.at(0).unicode() - 48) & 8) != 0;
    QString postString =  "skedfreq=" + thePostLine.at(0) + "&rxfreq=" + thePostLine.at(1) + "&rpol=" + thePostLine.at(2) + "&dt="  +  thePostLine.at(4) + "&dB="  + thePostLine.at(5) + "&msgtype="  +  thePostLine.at(7) + (lineIsDir ? "&tocall=" + tocall : QString()) + "&callsign="  +  thePostLine.at(8) + "&grid="  +  thePostLine.at(9) + "&mode="  +  thePostLine.at(6) + "&utcdatetime="  +  utcdatetimeUTCString + "&spotter="  +  thePostLine.at(12) + "&spottergrid=" +  thePostLine.at(10)  + "&band=" + QString::number(int(m_decodeFcenter > 0.0 ? m_decodeFcenter : datcom_.fcenter)) + "&txpol=" + thePostLine.at(13);
    const QString flagsParam = flagsCh.isEmpty()
        ? QString() : "&flags=" + QString::fromLatin1(QUrl::toPercentEncoding(flagsCh));

    // W3SZ and DL3WDG develop the w3sz site together and feed it disk
    // replays -- the standing exception the old whitelist encoded. It
    // survives the uniform policy for DISK CQ-type rows only: directed
    // messages stay N6NU-only for everyone (w3sz is live-CQ-only by the
    // 2026-08-12 ownership model), and both operators' disk uploads to N6NU
    // are flagged and hidden like anyone else's.
    const QString myUp = m_myCall.trimmed().toUpper();
    const bool w3szDiskOp = (myUp == "W3SZ" || myUp == "DL3WDG");
    for (const QString &u : urls) {
      if ((lineIsDir || lineIsDisk) && !u.contains("livecq.n6nu.org")) {
        if (!(lineIsDisk && !lineIsDir && w3szDiskOp)) continue;
      }
      // w3sz.com gets the program name chosen in Settings: QMAP with the QMAP
      // User-Agent, exactly as before the re-branding, or WSMAP.
      const bool legacyW3sz = u.contains("w3sz.com") && m_livecqW3szAppId == "QMAP";
      // flags is N6NU-protocol only; other destinations get requests
      // byte-identical to the pre-flag client.
      QByteArray postByteArray = (postString
          + (u.contains("livecq.n6nu.org") ? flagsParam : QString())
          + "&apptype=" + (legacyW3sz ? "QMAP" : "WSMAP")).toUtf8();
      QNetworkRequest request{QUrl{u}};
      request.setRawHeader("User-Agent", legacyW3sz ? "QMAP v0.5" : "WSMAP v0.5");
      request.setRawHeader("X-Custom-User-Agent", legacyW3sz ? "QMAP v0.5" : "WSMAP v0.5");
      request.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
      request.setTransferTimeout(15000);   // don't let a hung server queue requests
#endif
      QNetworkReply *reply = m_livecqNAM->post(request,postByteArray);
      QObject::connect(reply, &QNetworkReply::finished, this, &MainWindow::handleReply);
    }
  }
}

void MainWindow::handleReply()
{
  try {
    QNetworkReply *reply = qobject_cast<QNetworkReply*>(sender());
    if (reply->error() == QNetworkReply::NoError) {
		qDebug() << reply->readAll();
    } else {
		qDebug() << reply->errorString();
    }
    reply->deleteLater();
  }
    catch (const std::exception& e) {
        // Handle standard C++ exceptions
        QMessageBox::critical(this, "Exception", "Exception at line 1188 MainWindow::handleReply " + QString::fromStdString(e.what()));   
    }
    catch (...) {
        // Handle any other type of exception
        QMessageBox::critical(this, "Exception", "Unknown Exception at line 1193 MainWindow::handleReply");   
    }
}


//------------------------------------------------------------- //guiUpdate()
void MainWindow::guiUpdate()
{
  int khsym=0;

  QStringList cqliveText;  //liveCQ

  qint64 ms = QDateTime::currentMSecsSinceEpoch() % 86400000;
  int nsec=ms/1000;

  // Wide modes save from the input thread's copy of each period (q65c's
  // save_qm writes only the 60 s Q65 buffer at 96 kHz).
  soundInThread.setPeriodCopy((m_saveAll || m_saveDecoded) && !m_diskData && !m_player
                              && (m_modeFT8 || m_modeFT4 || m_modeFT2 || m_modeJTTY || m_modeRTTY));

  if(m_monitoring) {
    if(m_saveAll or m_saveDecoded) {
      ui->monitorButton->setStyleSheet(m_pbmonitor_style2);
    } else {
      ui->monitorButton->setStyleSheet(m_pbmonitor_style);
    }
  } else {
    ui->monitorButton->setStyleSheet((m_player && !m_playEnding) ? m_pbmonitor_style3 : "");
  }

  m_wide_graph_window->updateFreqLabel();

  // An SDRplay on AGC holds its gain while WS transmits (SdrplayInput).
  if (m_playInput) {
    mem_qmap.lock();
    bool const keyed=!m_player && ipc_wsjtx[4]>0;
    mem_qmap.unlock();
    m_playInput->setTransmitting(keyed);
  }

  // Reverse channel: mirror WSJT-X's DX Call selection. When the operator
  // changes or clears DX Call over there, follow it here -- the red decode
  // label on the waterfall and the light-red rows in the decoded text both
  // track the new selection. Edge-detected via dxcall_seq; mirroring never
  // relays a click back, so there is no feedback loop.
  if (ui->actionSync_WSJTX->isChecked() && mem_qmap.isAttached()) {
    QmapReverse rev;
    mem_qmap.lock();
    std::memcpy(&rev, static_cast<char*>(mem_qmap.data()) + sizeof(decodes_),
                sizeof(rev));
    mem_qmap.unlock();
    if (rev.dxcall_seq != m_lastRxDxcallSeq) {
      m_lastRxDxcallSeq = rev.dxcall_seq;
      rev.dxcall[sizeof(rev.dxcall)-1] = 0;
      const QString rxCall = QString::fromUtf8(rev.dxcall).trimmed();
      if (rxCall != DXcall) {
        DXcall = rxCall;
        if (m_wide_graph_window) m_wide_graph_window->updateActiveCallsign(DXcall);
        refreshDxHighlight();
      }
    }
  }

  // WS's FlexRadio slice: following SmartSDR, stream the panadapter WS works
  // on (a slice letter set for this instance in Settings goes first).
  if (m_flexInput && m_flexPan != QLatin1String("own") && mem_qmap.isAttached()) {
    QmapFlexSlice fs;
    mem_qmap.lock();
    std::memcpy(&fs, static_cast<char*>(mem_qmap.data()) + sizeof(decodes_) + sizeof(QmapReverse)
                + sizeof(QmapClickExt) + sizeof(QmapDial), sizeof(fs));
    mem_qmap.unlock();
    fs.ws_slice[sizeof(fs.ws_slice) - 1] = 0;
    m_flexInput->setWsSlice(QString::fromLatin1(fs.ws_slice).trimmed());
  }

  // WS's dial, for an input that knows none of its own (RTL-SDR, SDRplay, and
  // a Flex on our own panadapter): the window follows it. Following SmartSDR's
  // panadapter we take the band from its TX slice instead, so not there.
  if ((m_rtlInput || m_playInput || (m_flexInput && m_flexPan == QLatin1String("own")))
      && m_sdrFollowWs && mem_qmap.isAttached()) {
    QmapDial dial;
    mem_qmap.lock();
    std::memcpy(&dial, static_cast<char*>(mem_qmap.data()) + sizeof(decodes_)
                + sizeof(QmapReverse) + sizeof(QmapClickExt), sizeof(dial));
    mem_qmap.unlock();
    const qint64 hz = qint64(dial.dial_khz) * 1000;
    if (dial.dial_khz > 0 && hz != m_rtlDialHz) setSdrDial(hz, true, true);
    // A dial that waited (Keep WS's dial in the center): the period turned.
    if (m_sdrPendingHz && QDateTime::currentMSecsSinceEpoch() / 1000 / m_TRperiod != m_sdrPendingPeriod) {
      const qint64 p = m_sdrPendingHz;
      m_sdrPendingHz = 0;
      setSdrDial(p, true);
    }

    // No dial at all: no WS is connected to this instance's segment, so a band
    // change in WS never arrives and nothing would say so (DL1SUZ 2026-11-03).
    // WS writes its dial every tick while connected, so 15 s of none is real.
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (dial.dial_khz > 0) {
      if (m_noWsDialShown) std::fprintf(stderr, "[qmap] Follow WS: WS's dial arrives again\n");
      m_noWsDialSince = 0;
      m_noWsDialShown = 0;
    } else if (!m_noWsDialSince) {
      m_noWsDialSince = now;
    } else if (now - m_noWsDialSince > 15000 && (!m_noWsDialShown || now - m_noWsDialShown > 60000)) {
      const QString t = tr("Follow WS is on, but no dial comes from WS for WS-MAP instance %1. In WS check "
                           "Decode > Connect WS with WS-MAP/EME65 and Decode > WS-MAP/EME65 source "
                           "(Auto = instance 1), or pick a frequency in the Frequency menu.").arg(m_instanceId);
      if (!m_noWsDialShown) std::fprintf(stderr, "[qmap] %s\n", t.toUtf8().constData());
      showStatusMessage(t);
      m_noWsDialShown = now;
    }
  } else {
    m_noWsDialSince = 0;   // not following (or no SDR of ours): nothing to miss
    m_noWsDialShown = 0;
  }

  if(m_startAnother and !m_bDiskDatBusy) {
    m_startAnother=false;
    on_actionOpen_next_in_directory_triggered();
  }

  QString t1;
  if(decodes_.ndecodes > m_fetched) {
    doLiveCQ = true;
    while(m_fetched<decodes_.ndecodes) {
      QString t=QString::fromLatin1(decodes_.result[m_fetched]);
      QString t2=QString::fromLatin1(decodes2_.result2[m_fetched]);
      if(m_UTC0!="" and m_UTC0!=t.left(4)) {
        t1="-";
        ui->decodedTextBrowser->append(t1.repeated(60));
        m_nline++;
        setRowColors(ui->decodedTextBrowser->document()->lastBlock(), QBrush(m_decodeBg), m_decodeText);
      }
      m_UTC0=t.left(4);
      t=t.trimmed();
      t2=t2.trimmed();            //liveCQ
      QString t3 = t + " " + t2;  //liveCQ
      cqliveText.append(t3);      //liveCQ
      ui->decodedTextBrowser->append(t);
      {
        QString sender, grid, mode;
        double freq_khz = -1.0, fsked_khz = -1.0;
        int even_period = -1;
        bool is_cq = false;
        if (parseDecodeLine(t, sender, freq_khz, fsked_khz, grid, mode,
                            even_period, is_cq)) {
          is_active = (DXcall == sender);
          // The line's kHz belong to the MHz of the decoded period, not the live one
          // (see m_decodeFcenter): labels only on that band, spots with its MHz.
          const double fcDecode = m_decodeFcenter > 0.0 ? m_decodeFcenter : datcom_.fcenter;
          if (std::floor(fcDecode) == std::floor(datcom_.fcenter)) {
            m_wide_graph_window->addDecodeLabel(freq_khz, sender, is_cq, grid, is_active, mode, even_period, fsked_khz);
            m_bandmap_window->addEntry(freq_khz, sender, is_cq, grid, is_active, mode, even_period, fsked_khz);
          }
          // PSK Reporter gets the sked dial (the station at 1500 Hz), as WS sent it before
          const QStringList cols = t.split(QRegularExpression {"\\s+"}, SkipEmptyParts);
          if (fsked_khz >= 0.0 && cols.size() > 4)
            spotToPSKReporter(sender, grid, qint64(std::floor(fcDecode)) * 1000000 + qRound64(fsked_khz * 1000.0),
                              "Q65", cols[4].toInt(), cols[0], is_cq);
        }
      }
      if (!qmap_runtime::g_decode_log_path.isEmpty()) {
        QFile log(qmap_runtime::g_decode_log_path);
        if (log.open(QIODevice::Append | QIODevice::Text)) {
          QTextStream s(&log);
          s << t << "\n";
        }
      }
      m_fetched++;
      m_nline++;
      setRowColors(ui->decodedTextBrowser->document()->lastBlock(), decodeRowBackground(t), decodeRowForeground(t));
    }
  }
  if(doLiveCQ) {
    if(cqliveText.size() != 0) {
      CreateLiveCQ(cqliveText);  //liveCQ
      doLiveCQ = false;
    }
  }

  t1="";
  t1=t1.asprintf("%.3f",datcom_.fcenter);
  ui->labFreq->setText(t1);

  if(nsec != m_sec0) {                                     //Once per second
    {
      // WS lists us under Decode > WS-MAP/EME65 source. The ID we started with:
      // a new one takes effect after a restart.
      static int const id = m_instanceId;
      static source_presence::Publisher presence;
      QString name {"WS-MAP"};
      if (!qmap_runtime::g_rig_name.isEmpty()) name += " - " + qmap_runtime::g_rig_name;
      if (!m_configName.isEmpty() && m_configName != qmap_runtime::g_rig_name) name += " " + m_configName;
      presence.publish(id, source_presence::Source, name);
    }

    static int n60z=99;
    m_n60=nsec%60;

// See if WSJT-X is transmitting
    int itest[5];
    mem_qmap.lock();
    memcpy(&itest, (char*)ipc_wsjtx, 20);
    mem_qmap.unlock();
    if(itest[4]>0) {
      m_WSJTX_TRperiod=itest[4];
      m_bWTransmitting=true;
      if(m_WSJTX_TRperiod==30 and m_n60<30) m_nTx30a++;
      if(m_WSJTX_TRperiod==30 and m_n60>=30) m_nTx30b++;
      if(m_WSJTX_TRperiod==60) m_nTx60++;
    } else {
      m_bWTransmitting=false;
    }

    if((m_n60<n60z) and !m_diskData) {
      m_nTx30a=0;
      m_nTx30b=0;
      m_nTx60=0;
    }
    n60z=m_n60;
    {
      static int n15z=99;
      const int n15=nsec%15;
      if(n15<n15z and !m_diskData) m_nTx15=0;
      n15z=n15;
      if(m_bWTransmitting) m_nTx15++;
    }

    if(m_pctZap>30.0) {
      lab2->setStyleSheet("QLabel{background-color: #ff0000}");
    } else {
      lab2->setStyleSheet("");
    }

    if(m_monitoring and !m_bWTransmitting) {
      lab1->setStyleSheet("QLabel{background-color: #00ff00}");
      m_nrx=soundInThread.nrx();
      khsym=soundInThread.mhsym();
      QString t;
      if(m_network) {
        if(m_nrx==-1) t="F1";
        if(m_nrx==1) t="I1";
        if(m_nrx==-2) t="F2";
        if(m_nrx==+2) t="I2";
      } else {
        if(m_nrx==1) t="S1";
        if(m_nrx==2) t="S2";
      }
      if(khsym==m_hsym0) {
        t="Nil";
        lab1->setStyleSheet("QLabel{background-color: #ffc0cb}");
      }
      lab1->setText("Receiving " + t);
      // Put the Nil edges in the log. A stalled session and a healthy one
      // looked identical in wsmap.log, because on a network bridge nothing
      // else writes a line once the decoder is running: a log from a session
      // that "stopped decoding" held only the startup banner, which cannot
      // say whether the stream died, when, or whether it came back.
      // DL1SUZ, 2026-10-31.
      const bool stalled = (khsym==m_hsym0);
      if(stalled != m_streamStalled) {
        m_streamStalled = stalled;
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        const QByteArray now =
            QDateTime::currentDateTimeUtc().toString("HH:mm:ss").toUtf8();
        if(stalled) {
          m_stallSinceMs = nowMs;
          if(m_streamSeen) {
            std::fprintf(stderr, "[wsmap] %sZ stream stalled: no new IQ, "
                                 "half-symbol counter stuck at %d\n",
                         now.constData(), int(khsym));
          } else {
            std::fprintf(stderr, "[wsmap] %sZ no IQ from the bridge yet\n",
                         now.constData());
          }
        } else {
          if(m_stallSinceMs > 0) {
            std::fprintf(stderr, "[wsmap] %sZ IQ flowing again after %.0f s, "
                                 "half-symbol %d\n",
                         now.constData(), (nowMs - m_stallSinceMs)/1000.0,
                         int(khsym));
          }
          if(khsym > 0) m_streamSeen = true;
        }
      }
    } else if(m_bWTransmitting) {
      lab1->setStyleSheet("QLabel{background-color: #ffff00}");  //Yellow
      lab1->setText("WS Transmitting");
    } else if(!m_diskData && !m_player) {
      lab1->setStyleSheet("");
      lab1->setText("");
    }

    datcom_.mousefqso=m_wide_graph_window->QSOfreq();
    QDateTime t = QDateTime::currentDateTimeUtc();
    m_astro_window->astroUpdate(t, m_myGrid, m_azelDir, m_xavg);
    QString utc = t.date().toString(" yyyy MMM dd \n") + t.time().toString();
    ui->labUTC->setText(utc);
    m_hsym0=khsym;
    m_sec0=nsec;
    if(m_n60==0) m_dop00=datcom_.ndop00;
    if(m_n60==58) m_dop58=datcom_.ndop00;
  }
}

void MainWindow::on_actionQ65A_triggered()
{
  m_modeQ65=1;
   ui->actionAlso_Q65_30x->setText("Also Q65-30A");
  lab3->setStyleSheet("QLabel{background-color: #ffb266}");
  lab3->setText("Q65-60A");
}

void MainWindow::on_actionQ65B_triggered()
{
  m_modeQ65=2;
  ui->actionAlso_Q65_30x->setText("Also Q65-30A");
  lab3->setStyleSheet("QLabel{background-color: #b2ff66}");
  lab3->setText("Q65-60B");
}

void MainWindow::on_actionQ65C_triggered()
{
  m_modeQ65=3;
  ui->actionAlso_Q65_30x->setText("Also Q65-30B");
  lab3->setStyleSheet("QLabel{background-color: #66ffff}");
  lab3->setText("Q65-60C");
}

void MainWindow::on_actionQ65D_triggered()
{
  m_modeQ65=4;
  ui->actionAlso_Q65_30x->setText("Also Q65-30C");
  lab3->setStyleSheet("QLabel{background-color: #d9b3ff}");
  lab3->setText("Q65-60D");
}

void MainWindow::on_actionQ65E_triggered()
{
  m_modeQ65=5;
  ui->actionAlso_Q65_30x->setText("Also Q65-30D");
  lab3->setStyleSheet("QLabel{background-color: #ff66ff}");
  lab3->setText("Q65-60E");
}


void MainWindow::on_NBcheckBox_toggled(bool checked)
{
  m_NB=checked;
  ui->NBslider->setEnabled(m_NB);
}

void MainWindow::on_NBslider_valueChanged(int n)
{
  m_NBslider=n;
}

bool MainWindow::isGrid4(QString g)
{
  if(g.length()!=4) return false;
  if(g.mid(0,1)<'A' or g.mid(0,1)>'R') return false;
  if(g.mid(1,1)<'A' or g.mid(1,1)>'R') return false;
  if(g.mid(2,1)<'0' or g.mid(2,1)>'9') return false;
  if(g.mid(3,1)<'0' or g.mid(3,1)>'9') return false;
  return true;
}

void MainWindow::on_actionQuick_Start_Guide_to_Q65_triggered()
{
  QDesktopServices::openUrl (QUrl {"https://wsjt.sourceforge.io/Q65_Quick_Start.pdf"});
}

void MainWindow::on_actionQuick_Start_Guide_to_WSJT_X_2_7_and_QMAP_triggered()
{
  QDesktopServices::openUrl (QUrl {"https://wsjt.sourceforge.io/Quick_Start_WSJT-X_2.7_QMAP.pdf"});
}

void MainWindow::on_actionAlso_Q65_30x_toggled(bool b)
{
  m_bAlso30=b;
}


void MainWindow::on_sbMaxDrift_valueChanged(int n)
{
  if(n==0) ui->sbMaxDrift->setStyleSheet("");
  if(n==5) ui->sbMaxDrift->setStyleSheet("QSpinBox { background-color: #ffff82; }");
  if(n>=10) ui->sbMaxDrift->setStyleSheet("QSpinBox { background-color: #ffff00; }");
}

void MainWindow::on_actionExport_wav_file_at_fQSO_triggered()
{
  datcom_.newdat=0;
  datcom_.nagain=2;
  decode();
}

void MainWindow::on_actionExport_wav_file_at_fQSO_30a_triggered()
{
  datcom_.newdat=0;
  datcom_.nagain=3;
  decode();
}

void MainWindow::on_actionExport_wav_file_at_fQSO_30b_triggered()
{
  datcom_.newdat=0;
  datcom_.nagain=4;
  decode();
}

void MainWindow::on_actionFadd_controls_triggered()
{
  if (ui->actionFadd_controls->isChecked()) {
    ui->fAddComboBox->setVisible(true);
    ui->fAdd_label->setVisible(true);
    ui->pbSet->setVisible(true);
    ui->pbAdd->setVisible(true);
  } else {
    ui->fAddComboBox->setVisible(false);
    ui->fAdd_label->setVisible(false);
    ui->pbSet->setVisible(false);
    ui->pbAdd->setVisible(false);
  }
}

void MainWindow::on_fAddComboBox_activated()
{
  if (ui->fAddComboBox->isVisible() && ui->fAddComboBox->currentText() != "") {
    m_fAdd=ui->fAddComboBox->currentText().toDouble();
    soundInThread.setFadd(m_fAdd);
    ui->decodedTextBrowser->append("Setting Fadd to " + QString::number(m_fAdd) + " MHz");
  }
}

void MainWindow::on_pbSet_clicked()
{
  m_fAdd=ui->fAddComboBox->currentText().toDouble();
  soundInThread.setFadd(m_fAdd);
  ui->decodedTextBrowser->append("Setting Fadd to " + QString::number(m_fAdd) + " MHz");
}

void MainWindow::on_pbAdd_clicked()
{
  m_fAdd=ui->fAddComboBox->currentText().toDouble();
  if (ui->fAddComboBox->currentText() != "") {
    QFile g("fadd.txt");
    if(g.open(QIODevice::Text | QIODevice::Append)) {
      QString addedEntry = (ui->fAddComboBox->currentText());
      QTextStream out(&g);
      out << addedEntry <<
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
          endl
#else
          Qt::endl
#endif
          ;
      g.close();
      if (ui->fAddComboBox->findText(addedEntry) < 0) ui->fAddComboBox->addItem (QString::number(m_fAdd));
      ui->decodedTextBrowser->append("Adding " + QString::number(m_fAdd) + " to file fadd.txt");
    }
  }
}

// ---------------------------------------------------------------- FT8 wide

double MainWindow::ft8CentreFor(const QString& band) const
{
  const double v = m_ft8BandCentre.value(band, -1.0);
  if (v >= 0.0) return v;                             // the user's centre, or 0 = bridge centre
  double a = Ft8Wide::autoCentreHz(band, m_ft8cfg.widthHz);
  if (a <= 0.0) return 0.0;                           // no table entry: the bridge centre
  // Auto: keep the window inside the stream (e.g. a 96 kHz stream tuned elsewhere).
  const double fc = datcom_.fcenter*1.0e6;
  const double half = 0.5*qmap_runtime::activeRateHz(), w = 0.5*m_ft8cfg.widthHz;
  if (w < half) a = std::max(fc - half + w, std::min(fc + half - w, a));
  return a;
}

void MainWindow::updateFt8Window()
{
  if (datcom_.fcenter <= 0.0) return;
  const QString band = Ft8Wide::bandOf(datcom_.fcenter*1.0e6, qmap_runtime::activeRateHz());
  const double c = ft8CentreFor(band);
  if (band == m_ft8Band && c == m_ft8cfg.centerHz) return;
  const bool bandChanged = band != m_ft8Band;
  m_ft8Band = band;
  m_ft8cfg.centerHz = c;
  m_ft8->setConfig(m_ft8cfg);
  if (m_wide_graph_window) m_wide_graph_window->setDecodeWindow(c/1.0e6);   // 0: the stream centre
  if (bandChanged)
    showStatusMessage(QString("%1 window %2: %3").arg(wideLabel(), band.isEmpty() ? "(no band)" : band,
                      c > 0.0 ? QString("%1 MHz").arg(c/1.0e6, 0, 'f', 4) : QString("bridge centre")));
}

QString MainWindow::wideLabel() const
{
  QStringList m;
  if (m_modeFT8) m << "FT8";
  if (m_modeFT4) m << "FT4";
  if (m_modeFT2) m << "FT2";
  if (m_modeJTTY) m << (m_jttyContest ? "JTTY-contest" : "JTTY");
  if (m_modeRTTY) m << (m_rttyContest ? "RTTY-contest" : "RTTY");
  if (m.isEmpty()) m << "FT8";
  return QString("%1 wide %2 kHz").arg(m.join('+')).arg(m_ft8cfg.widthHz/1000.0, 0, 'f', 0);
}

void MainWindow::on_actionFT4_wide_triggered(bool checked)
{
  setWideMode(m_modeFT8, checked, m_modeFT2, m_modeJTTY);
}

void MainWindow::on_actionFT2_wide_triggered(bool checked)
{
  setWideMode(m_modeFT8, m_modeFT4, checked, m_modeJTTY);
}

void MainWindow::on_actionJTTY_wide_triggered(bool checked)
{
  setWideMode(m_modeFT8, m_modeFT4, m_modeFT2, checked);
}

// RTTY wide runs beside the other wide modes like JTTY wide; setWideMode
// takes it from m_modeRTTY rather than a fifth argument.
void MainWindow::on_actionRTTY_wide_triggered(bool checked)
{
  m_modeRTTY=checked;
  setWideMode(m_modeFT8, m_modeFT4, m_modeFT2, m_modeJTTY);
}

void MainWindow::on_actionJTTY_contest_triggered(bool checked)
{
  m_jttyContest=checked;
  if (m_wide_graph_window) m_wide_graph_window->setJttyContest(checked);
  if(m_modeJTTY) { updateJttyWindow(); lab3->setText(wideLabel()); }
}

// RTTY's own contest switch: the RTTY skimmer and the RTTY brackets take the
// band's contest segments (20 m 14.0805-14.150) instead of the everyday ones.
void MainWindow::on_actionRTTY_contest_triggered(bool checked)
{
  m_rttyContest=checked;
  if (m_wide_graph_window) m_wide_graph_window->setRttyContest(checked);
  if(m_modeRTTY) { updateJttyWindow(); lab3->setText(wideLabel()); }
}

void MainWindow::setWideMode(bool ft8, bool ft4, bool ft2, bool jtty)
{
  m_modeFT8=ft8;
  m_modeFT4=ft4;
  m_modeFT2=ft2;
  m_modeJTTY=jtty;
  const bool on = ft8 || ft4 || ft2 || jtty || m_modeRTTY;
  {
    // The decode list's header: wide lines carry the mode where Q65 lines carry
    // the Q65 submode (DG2YCB 2026-10-21). The .ui title is the Q65 one.
    static const QString q65Title = ui->groupBox->title();
    ui->groupBox->setTitle(on ? QString(q65Title).replace("Q65-", "Mode") : q65Title);
  }
  if(ui->actionFT8_wide->isChecked()!=ft8) ui->actionFT8_wide->setChecked(ft8);
  if(ui->actionFT4_wide->isChecked()!=ft4) ui->actionFT4_wide->setChecked(ft4);
  if(ui->actionFT2_wide->isChecked()!=ft2) ui->actionFT2_wide->setChecked(ft2);
  if(ui->actionJTTY_wide->isChecked()!=jtty) ui->actionJTTY_wide->setChecked(jtty);
  if(ui->actionRTTY_wide->isChecked()!=m_modeRTTY) ui->actionRTTY_wide->setChecked(m_modeRTTY);
  if(ui->actionJTTY_contest->isChecked()!=m_jttyContest) ui->actionJTTY_contest->setChecked(m_jttyContest);
  if(ui->actionRTTY_contest->isChecked()!=m_rttyContest) ui->actionRTTY_contest->setChecked(m_rttyContest);
  if(!jtty && m_jtty.wide) { m_jtty.wide->stop(); m_jtty.clear(); }
  if(!m_modeRTTY && m_rtty.wide) { m_rtty.wide->stop(); m_rtty.clear(); }
  if(!jtty && m_jttychat_window) m_jttychat_window->clearAll();
  if(!m_modeRTTY && m_rttychat_window) m_rttychat_window->clearAll();
  if(on) {
    for (QAction* a : {ui->actionQ65A, ui->actionQ65B, ui->actionQ65C, ui->actionQ65D, ui->actionQ65E})
      a->setChecked(false);
    m_TRperiod=15;                       // the buffer stays 15 s; FT4 decodes its two halves
    m_ft8Called=false;
    m_ft4Called1=m_ft4Called2=false;
    for(int q=0; q<4; ++q) { m_ft2Called[q]=false; m_ft2Started[q]=false; }
    m_nTx15=0;
    if(jtty) m_jtty.lastK=0;
    if(m_modeRTTY) m_rtty.lastK=0;
    if(jtty || m_modeRTTY) updateJttyWindow();
    lab3->setStyleSheet("QLabel{background-color: #b3d9ff}");
    lab3->setText(wideLabel());
    showStatusMessage(m_ft8->jt9Executable().isEmpty()
                      ? wideLabel() + ": jt9 NOT found - set its path in FT8 wide settings"
                      : wideLabel() + ": on, decoding every period");
    ui->actionAlso_Q65_30x->setEnabled(false);
  } else {
    m_TRperiod=60;
    // Restore the Q65 label/submode the user had before.
    if(m_modeQ65==1) on_actionQ65A_triggered();
    if(m_modeQ65==2) on_actionQ65B_triggered();
    if(m_modeQ65==3) on_actionQ65C_triggered();
    if(m_modeQ65==4) on_actionQ65D_triggered();
    if(m_modeQ65==5) on_actionQ65E_triggered();
    if(m_modeQ65==1) ui->actionQ65A->setChecked(true);
    if(m_modeQ65==2) ui->actionQ65B->setChecked(true);
    if(m_modeQ65==3) ui->actionQ65C->setChecked(true);
    if(m_modeQ65==4) ui->actionQ65D->setChecked(true);
    if(m_modeQ65==5) ui->actionQ65E->setChecked(true);
    ui->actionAlso_Q65_30x->setEnabled(true);
  }
  if (m_wide_graph_window) {
    m_wide_graph_window->setWideTune(on);
    m_wide_graph_window->setDecodeWindow(on ? m_ft8cfg.centerHz/1.0e6 : 0.0);
  }
  soundInThread.setPeriod(m_TRperiod);
}

void MainWindow::on_actionFT8_wide_triggered(bool checked)
{
  setWideMode(checked, m_modeFT4, m_modeFT2, m_modeJTTY);
}

// The JTTY slices follow the stream's band: around the band's JTTY dial
// (dial - 0.2 .. dial + 3 kHz, one or two slices), or the RTTY contest span
// with the contest option (20 m 14.080-14.150, ~27 slices), clipped to the
// IQ stream. Unchanged windows are a no-op in JttyWide.
void MainWindow::updateJttyWindow()
{
  const int rate=qmap_runtime::activeRateHz();
  const double fc=datcom_.fcenter*1.0e6;
  for (TextSkim* s : {&m_jtty, &m_rtty}) {
    const bool rtty = s == &m_rtty;
    if(!s->wide || !(rtty ? m_modeRTTY : m_modeJTTY)) continue;
    // RTTY: around WS's RTTY dial, or the contest ranges (Ft8Wide::rttyRangesHz);
    // a band without an RTTY dial in WS (6 m and up) gets no RTTY slices.
    QList<QPair<double, double>> ranges;
    if(rtty) {
      ranges = Ft8Wide::rttyRangesHz(m_ft8Band, m_rttyContest);
      if(ranges.isEmpty()) { s->wide->stop(); continue; }
    } else {
      double lo=0.0, hi=0.0;
      if(!(m_jttyContest && Ft8Wide::jttyContestHz(m_ft8Band, &lo, &hi))) {
        const double dial=Ft8Wide::jttyDialHz(m_ft8Band);
        if(dial <= 0.0) { s->wide->stop(); continue; }
        lo=dial-200.0; hi=dial+3000.0;
      }
      ranges << qMakePair(lo, hi);
    }
    for (auto& r : ranges) {                       // clipped to the IQ stream
      r.first=std::max(r.first, fc-rate/2.0+1000.0);
      r.second=std::min(r.second, fc+rate/2.0-1000.0);
    }
    s->wide->setWindows(ranges, rate, fc);
  }
}

// Who sent a JTTY line: "... DE CALL ..." names the sender, a CQ names it
// after the CQ, and a complete line that is just a callsign is that station
// (not while it is still coming in: "KO6FHW" may become "KO6FHW DE WG0Y").
QString MainWindow::jttySender(const QString& text, bool* is_cq, bool complete)
{
  static const QRegularExpression callre("^([A-Z0-9]{1,4}/)?[A-Z0-9]{1,3}[0-9][A-Z0-9]{0,3}[A-Z](/[A-Z0-9]+)?$");
  const QStringList w = text.toUpper().split(QRegularExpression("\\s+"), SkipEmptyParts);
  if (is_cq) *is_cq = false;
  for (int i = 0; i + 1 < w.size(); ++i)
    if (w[i] == "DE" && callre.match(w[i+1]).hasMatch()) return w[i+1];
  if (!w.isEmpty() && (w[0] == "CQ" || w[0] == "QRZ")) {
    for (int i = 1; i < w.size(); ++i) if (callre.match(w[i]).hasMatch()) { if (is_cq) *is_cq = true; return w[i]; }
  }
  if (complete && w.size() == 1 && callre.match(w[0]).hasMatch()) return w[0];
  return QString();
}

void MainWindow::onJttyUpdate(TextSkim& s, const JttyUpdate& u)
{
  const QString key = QString("%1|%2|%3").arg(s.mode()).arg(u.slice).arg(u.id);
  if (u.eom) ++m_wideDecodes;
  const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
  JttyMsg& m = s.msgs[key];
  m.rfHz = u.rfLoHz + u.f1Hz;
  m.text = u.text;
  m.msgMs = u.startMs + qint64(u.tsync*1000.0);
  m.lastMs = nowMs;
  m.slice = u.slice;
  const bool rtty = s.mode() == "RTTY";
  // RTTY: a signal near a slice edge is decoded by both overlapping slices,
  // with slightly different text (no FEC). The copies are one message: the
  // lower slice's counts, the other one is a twin.
  auto isTwin = [&s, &key, &m] () {
    for (auto it = s.msgs.cbegin(); it != s.msgs.cend(); ++it)
      if (it.key() != key && it->slice < m.slice && std::fabs(it->rfHz - m.rfHz) < 40.0
          && std::llabs(it->msgMs - m.msgMs) < 4000) return true;
    return false;
  };
  // Drop what the worker lost at a buffer restart (no end of message).
  for (auto it = s.msgs.begin(); it != s.msgs.end();) {
    if (it.key() != key && nowMs - it->lastMs > 60000) {
      if (s.chat) s.chat->liveDone(it.key());
      it = s.msgs.erase(it);
    } else ++it;
  }
  // The chat window shows a message growing: JTTY on a confirmed channel;
  // RTTY everywhere, mangled or not - the RTTY console is raw, operators read
  // calls out of it (Andreas 2026-10-22). Only the spotting below is gated.
  if (s.chat) {
    if (u.eom) s.chat->liveDone(key);
    else if (rtty ? !isTwin() : confirmedAt(s, m.rfHz, nowMs)) s.chat->liveText(key, m.rfHz, m.text);
  }
  if (!u.eom) return;
  // Complete: once per message, not once per overlapping slice.
  if (rtty && isTwin()) { s.msgs.remove(key); return; }
  for (auto it = s.msgs.cbegin(); it != s.msgs.cend(); ++it) {
    if (it.key() == key) continue;
    if (it->text == m.text && std::fabs(it->rfHz - m.rfHz) < 40.0 && std::llabs(it->msgMs - m.msgMs) < 4000) {
      s.msgs.remove(key);
      return;
    }
  }
  // Keep the finished message a little, so the other slice's copy is seen as a duplicate.
  m.lastMs = nowMs - 50000;

  JttyHeld h;
  h.msgMs = m.msgMs; h.rfHz = m.rfHz; h.text = m.text; h.slice = u.slice;
  h.sender = jttySender(h.text, &h.is_cq, true);
  // RTTY: every complete message goes to the console now; jttyShow (gated)
  // only spots the confirmed ones.
  if (rtty && s.chat) s.chat->addMessage(h.rfHz, h.msgMs, h.sender, h.text, h.is_cq);
  // Nothing a person typed: no run of three letters or digits.
  static const QRegularExpression wordish("[A-Z0-9]{3}");
  if (!wordish.match(h.text.toUpper()).hasMatch()) return;

  // Expire old evidence.
  for (int i = s.stations.size() - 1; i >= 0; --i)
    if (nowMs - s.stations[i].lastMs > 600000) s.stations.removeAt(i);
  for (int i = s.held.size() - 1; i >= 0; --i)
    if (nowMs - s.held[i].msgMs > 600000) {
      std::fprintf(stderr, "[qmap-%s] expired %.4f %s\n", s.mode().toLower().toUtf8().constData(),
                   s.held[i].rfHz / 1e6, s.held[i].text.toUtf8().constData());
      s.held.removeAt(i);
    }
  bool callTwice = false;   // RTTY habit: "CQ TEST DL1ABC DL1ABC", "UA3DX 599 014 014"
  // Every callsign in the text is evidence for this frequency (exchanges
  // and chat rarely say "DE": "N4MIO FM06", "WB1EVU 008 KD4JRX K").
  {
    static const QRegularExpression callre("^([A-Z0-9]{1,4}/)?[A-Z0-9]{1,3}[0-9][A-Z0-9]{0,3}[A-Z](/[A-Z0-9]+)?$");
    QStringList calls;
    for (const QString& w : h.text.toUpper().split(QRegularExpression("\\s+"), SkipEmptyParts)) {
      if (!callre.match(w).hasMatch()) continue;
      if (calls.contains(w)) callTwice = true; else calls << w;
    }
    for (const QString& call : calls) {
      bool found = false;
      for (JttyStation& st : s.stations) {
        if (st.call == call && std::fabs(st.rfHz - h.rfHz) < 100.0) { st.count++; st.lastMs = nowMs; st.rfHz = h.rfHz; found = true; break; }
      }
      if (!found) { JttyStation st; st.call = call; st.rfHz = h.rfHz; st.lastMs = nowMs; st.count = 1; s.stations.append(st); }
    }
  }
  // One frame carries at most one atom (<= 13 characters: "TU XXXXXX CQ",
  // "599 2782 1023"); anything longer took two frames with a consistent
  // continuation, which a false decode does not produce.
  // RTTY has no frames and no FEC (garbage of any length): there a message
  // vouches for itself when it carries the same callsign twice.
  const bool multiFrame = s.mode() == "RTTY" ? callTwice : h.text.size() > 13;
  // Activity confirms a channel too: a third complete message within
  // 100 Hz in three minutes. A weak station whose call rarely comes
  // through whole (fragments like "CQ KD ... N30") is still a station;
  // false decodes are scattered over the span and do not pile up like that.
  // Not for RTTY: a steady non-RTTY signal (beacon, data modes near 14.100)
  // gives fragments at the same spot again and again ("BDD", "XPX", "BRN",
  // 2026-10-22), so there only a callsign twice confirms a channel.
  int recentHere = 0;
  for (const JttyHeld& o : s.held)
    if (std::fabs(o.rfHz - h.rfHz) < 100.0 && h.msgMs - o.msgMs < 180000) ++recentHere;
  const bool active = s.mode() != "RTTY" && recentHere >= 2;
  if (multiFrame || active || confirmedAt(s, h.rfHz, nowMs)) {
    // A confirmed channel also vouches for what was held there.
    for (int i = 0; i < s.held.size();) {
      if (std::fabs(s.held[i].rfHz - h.rfHz) < 100.0) { jttyShow(s, s.held[i]); s.held.removeAt(i); } else ++i;
    }
    jttyShow(s, h);
  } else {
    std::fprintf(stderr, "[qmap-%s] held %.4f %s\n", s.mode().toLower().toUtf8().constData(),
                 h.rfHz / 1e6, h.text.toUtf8().constData());
    s.held.append(h);
  }
}

// A channel is confirmed when some callsign has been decoded there at
// least twice within the evidence window (or, in onJttyUpdate, by three
// complete messages there within three minutes).
bool MainWindow::confirmedAt(const TextSkim& sk, double rfHz, qint64 nowMs) const
{
  for (const JttyStation& s : sk.stations)
    if (s.count >= 2 && std::fabs(s.rfHz - rfHz) < 100.0 && nowMs - s.lastMs <= 600000) return true;
  return false;
}

// The chat window's channel list: confirmed stations grouped by frequency
// (within 150 Hz), most recently heard first.
void MainWindow::jttyPublishChannels(TextSkim& sk)
{
  if (!sk.chat) return;
  QList<JttyChat::Channel> channels;
  QList<JttyStation> sorted = sk.stations;
  std::sort(sorted.begin(), sorted.end(), [](const JttyStation& a, const JttyStation& b) { return a.lastMs > b.lastMs; });
  for (const JttyStation& s : sorted) {
    if (s.count < 2) continue;
    bool placed = false;
    for (JttyChat::Channel& c : channels)
      if (std::fabs(c.rfHz - s.rfHz) <= 150.0) { if (!c.calls.contains(s.call)) c.calls << s.call; placed = true; break; }
    if (!placed) { JttyChat::Channel c; c.rfHz = s.rfHz; c.calls << s.call; channels << c; }
  }
  sk.chat->setChannels(channels);
}

void MainWindow::jttyShow(TextSkim& s, const JttyHeld& h)
{
  const double baseMHz = std::floor(datcom_.fcenter);
  const double freq_khz = (h.rfHz - baseMHz*1.0e6)/1000.0;
  const QDateTime t = QDateTime::fromMSecsSinceEpoch(h.msgMs, Qt::UTC);
  const QString st = t.toString("HHmmss");
  const QString line = QString("%1 %2 %3 %4 %5  %6  %7")
      .arg(st).arg(freq_khz, 8, 'f', 3).arg(freq_khz - 1.5, 7, 'f', 1).arg(0.0, 6, 'f', 2).arg(0, 4)
      .arg(s.mode()).arg(h.text);
  // RTTY text is raw (no FEC) and stays out of the decode list: it goes to
  // the RTTY Chat window and the log only (Andreas 2026-10-22).
  if (s.mode() != "RTTY") {
    ui->decodedTextBrowser->append(line);
    setRowColors(ui->decodedTextBrowser->document()->lastBlock(), decodeRowBackground(line), decodeRowForeground(line));
    m_nline++;
  }
  {
    QFile f(wideDecodeLog(m_instanceId));
    if(f.open(QIODevice::Append | QIODevice::Text)) { f.write((t.toString("yyMMdd_HHmmss") + " " + line.mid(7) + "\n").toUtf8()); }
  }
  if (s.chat) {
    if (s.mode() != "RTTY") s.chat->addMessage(h.rfHz, h.msgMs, h.sender, h.text, h.is_cq);   // RTTY: added unconditionally in onJttyUpdate
    jttyPublishChannels(s);
  }
  if (!h.sender.isEmpty()) {
    const QString mode = s.mode();   // JTTY or RTTY
    m_wide_graph_window->addDecodeLabel(freq_khz, h.sender, h.is_cq, QString(), DXcall==h.sender, mode, -1, freq_khz-1.5, false);
    m_bandmap_window->addEntry(freq_khz, h.sender, h.is_cq, QString(), DXcall==h.sender, mode, -1, freq_khz-1.5, false);
    spotToPSKReporter(h.sender, QString(), qRound64(h.rfHz), mode, 0, st, h.is_cq);
    Ft8Decode d;
    d.utc = st; d.snr = 0; d.dt = 0.0; d.rfHz = h.rfHz; d.slice = h.slice; d.msg = h.text; d.mode = mode;
    if (!m_player) m_ft8->publish(QList<Ft8Decode>() << d, t);      // -> WS (Active Stations); not a recording
  }
}

void MainWindow::on_actionFT8_wide_settings_triggered()
{
  QDialog dlg(this);
  dlg.setWindowTitle("FT8 wide settings");
  QFormLayout* form = new QFormLayout(&dlg);
  // Window centre for the band the stream is on now; stored per band and
  // recalled on band change (m_ft8BandCentre).
  const QString band = Ft8Wide::bandOf(datcom_.fcenter*1.0e6, qmap_runtime::activeRateHz());
  const double stored = m_ft8BandCentre.value(band, -1.0);
  QComboBox* centreMode = new QComboBox(&dlg);
  centreMode->addItem(QString("Auto (%1)").arg(Ft8Wide::autoCentreHz(band, m_ft8cfg.widthHz) > 0.0
                      ? QString("%1 MHz").arg(Ft8Wide::autoCentreHz(band, m_ft8cfg.widthHz)/1.0e6, 0, 'f', 4) : QString("bridge centre")));
  centreMode->addItem("Bridge centre (follows the stream)");
  centreMode->addItem("Manual");
  centreMode->setCurrentIndex(stored < 0.0 ? 0 : stored == 0.0 ? 1 : 2);
  centreMode->setEnabled(!band.isEmpty());
  QDoubleSpinBox* center = new QDoubleSpinBox(&dlg);
  center->setRange(0.0, 20000.0); center->setDecimals(4); center->setSuffix(" MHz");
  center->setSingleStep(0.001);   // arrows: 1 kHz (Qt's default step is a whole MHz)
  center->setValue((stored > 0.0 ? stored : m_ft8cfg.centerHz > 0.0 ? m_ft8cfg.centerHz : datcom_.fcenter*1.0e6)/1.0e6);
  center->setEnabled(stored > 0.0);
  connect(centreMode, QOverload<int>::of(&QComboBox::currentIndexChanged), center,
          [center](int i) { center->setEnabled(i == 2); });
  QSpinBox* width = new QSpinBox(&dlg);
  width->setRange(5, 48); width->setSuffix(" kHz"); width->setValue(int(m_ft8cfg.widthHz/1000.0));   // "max. 48 kHz" (Uwe)
  QSpinBox* depth = new QSpinBox(&dlg);
  depth->setRange(1, 3); depth->setValue(m_ft8cfg.depth);
  QSpinBox* workers = new QSpinBox(&dlg);
  workers->setRange(0, 64); workers->setSpecialValueText("auto (cores)"); workers->setValue(m_ft8cfg.workers);
  QLineEdit* jt9 = new QLineEdit(m_ft8cfg.jt9Path, &dlg);
  jt9->setPlaceholderText(m_ft8->jt9Executable().isEmpty() ? "jt9 not found - enter its full path" : m_ft8->jt9Executable());
  form->addRow(band.isEmpty() ? QString("Window centre (no stream)") : QString("Window centre (%1)").arg(band), centreMode);
  form->addRow("", center);
  form->addRow("Window width", width);
  form->addRow("Decode depth (jt9 -d)", depth);
  form->addRow("Worker processes", workers);
  form->addRow("jt9 executable", jt9);
  QCheckBox* fox = new QCheckBox("Mark Fox-style stations (DXpedition messages)", &dlg);
  fox->setChecked(m_ft8cfg.foxDetect);
  fox->setToolTip("<html><head/><body><p>Marks a Fox in orange in the Wide Graph and the Band Map: it sends<br/>"
                  "DXpedition-mode messages (\"K1ABC RR73; W9XYZ <KH7Z> -11\") or<br/>"
                  "several streams under one call in the same period.<br/>"
                  "Marking only: a click does not put WS in Hound mode. In the normal<br/>"
                  "FT8 segment such a station is mostly MSHV multi-answer, worked in<br/>"
                  "normal mode; for a real F/H DXpedition switch Hound on in WS.</p></body></html>");
  form->addRow(fox);
  QComboBox* offset = new QComboBox(&dlg);
  offset->addItem("Auto (1500; Hound set in WS: Rx 500 / Tx 1500)", 0);
  offset->addItem("1500 Hz", 1500);
  offset->addItem("500 Hz", 500);
  offset->setCurrentIndex(std::max(0, offset->findData(m_ft8cfg.clickOffset)));
  offset->setToolTip("<html><head/><body><p>Where a click in the Wide Graph puts the station in WS's passband.<br/>"
                     "WS keeps its standard dial when the station fits, otherwise it<br/>"
                     "steps the dial in 3 kHz.</p></body></html>");
  form->addRow("Click tunes WS", offset);
  QLabel* note = new QLabel("Slices of 4.5 kHz with 500 Hz overlap, one jt9 per slice. "
                            "Depth 3 costs about twice depth 2; a Pi 5 keeps up with 48 kHz at depth 2.", &dlg);
  note->setWordWrap(true);
  form->addRow(note);
  QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
  form->addRow(buttons);
  connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
  if(dlg.exec()!=QDialog::Accepted) return;
  if (!band.isEmpty())
    m_ft8BandCentre[band] = centreMode->currentIndex() == 0 ? -1.0
                          : centreMode->currentIndex() == 1 ? 0.0 : center->value()*1.0e6;
  m_ft8cfg.widthHz=width->value()*1000.0;
  m_ft8cfg.depth=depth->value();
  m_ft8cfg.workers=workers->value();
  m_ft8cfg.jt9Path=jt9->text().trimmed();
  m_ft8cfg.foxDetect=fox->isChecked();
  m_ft8cfg.clickOffset=offset->currentData().toInt();
  m_ft8Band.clear();                   // apply the band's (new) centre now
  if(m_modeFT8 || m_modeFT4 || m_modeFT2 || m_modeJTTY || m_modeRTTY) updateFt8Window();
  if(!m_ft8cfg.foxDetect) m_fox.clear();
  m_ft8->setConfig(m_ft8cfg);
  if(m_modeFT8 || m_modeFT4 || m_modeFT2 || m_modeJTTY || m_modeRTTY) lab3->setText(wideLabel());
}

void MainWindow::onFt8Decodes(const QList<Ft8Decode>& list, const QDateTime& periodStart,
                              const QString& mode, int slices, double wallSec, double cpuSec)
{
  Q_UNUSED(slices);
  if (!list.isEmpty()) ++m_wideDecodes;
  // Even period = first 15 s slot of each half minute (WSJT-X convention);
  // for FT4 the first 7.5 s half. The stamp rounds :07.5 to :08 so the
  // second FT4 half parses as odd (see parseDecodeLine).
  // The MHz of THIS period's stream: with WS hopping bands the decodes arrive
  // after the stream has moved, and the live centre put 20 m stations at
  // "7075 kHz" on 40 m (DG2YCB 2026-10-20). Only decodes from the band on
  // screen go to the waterfall labels and the Band Map.
  const double fcPeriodMHz = (!list.isEmpty() && list.first().fcenterHz > 0.0)
                             ? list.first().fcenterHz/1.0e6 : datcom_.fcenter;
  const double baseMHz = std::floor(fcPeriodMHz);
  const bool onScreenBand = baseMHz == std::floor(datcom_.fcenter);
  const QString st = Ft8Wide::stamp(periodStart);
  const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
  if (m_ft8cfg.foxDetect && mode == "FT8") m_fox.update(list, nowMs);
  QString all;
  if (list.size()>0) ui->decodedTextBrowser->append(
      QString("<span style='background-color:#e3e3e3; color:#000000;'>%1  %2  %3  %4 decodes  (%5 s, %6 CPU-s)</span>")
          .arg(st)
          .arg(Ft8Wide::bandOf(fcPeriodMHz*1.0e6, qmap_runtime::activeRateHz()))   // the band they came from
          .arg(mode)
          .arg(list.size())
          .arg(wallSec, 0, 'f', 1)
          .arg(cpuSec, 0, 'f', 1)
      );
  m_nline++;
  for (const Ft8Decode& d : list) {
    // Same column layout as the Q65 lines, so parseDecodeLine() -- and with
    // it the Messages-window click, the Wide Graph labels and the band map --
    // works unchanged: "<HHMMSS> <freq_kHz> <fsked_kHz> <DT> <SNR> <mode> <msg>".
    // fsked = the dial that puts this station at 1500 Hz audio.
    const double freq_khz=(d.rfHz - baseMHz*1.0e6)/1000.0;
    const QString line = QString("%1 %2 %3 %4 %5  %6  %7")
        .arg(st)
        .arg(freq_khz, 8, 'f', 3)
        .arg(freq_khz - 1.5, 7, 'f', 1)
        .arg(d.dt, 6, 'f', 2)
        .arg(d.snr, 4)
        .arg(mode)
        .arg(d.msg);
    ui->decodedTextBrowser->append(line);
    {
      // Colored on arrival like the Q65 rows (light red for the DX call):
      // before, only a DX Call change colored FT8/FT4 rows, later ones stayed white.
      setRowColors(ui->decodedTextBrowser->document()->lastBlock(), decodeRowBackground(line), decodeRowForeground(line));
    }
    m_nline++;
    all += periodStart.toString("yyMMdd_HHmmss") + " " + line.mid(7) + "\n";   // truncated like the display (Ft8Wide::stamp)
    QString sender, grid, mode;
    double fkhz=-1.0, fsked=-1.0; int even_period=-1; bool is_cq=false;
    if (parseDecodeLine(line.trimmed(), sender, fkhz, fsked, grid, mode, even_period, is_cq)) {
      const bool fox = m_ft8cfg.foxDetect && d.mode == "FT8" && m_fox.isFoxDecode(d.rfHz, d.msg, nowMs);
      if (onScreenBand) {
        m_wide_graph_window->addDecodeLabel(fkhz, sender, is_cq, grid, DXcall==sender, mode, even_period, fsked, fox);
        m_bandmap_window->addEntry(fkhz, sender, is_cq, grid, DXcall==sender, mode, even_period, fsked, fox);
      }
      if (sender != "FOX") spotToPSKReporter(sender, grid, qRound64(d.rfHz), mode, d.snr, st, is_cq);
    }
  }
  if (!m_player) m_ft8->publish(list, periodStart);      // -> WS (Active Stations); not a recording
  if(!all.isEmpty()) {
    QFile f(wideDecodeLog(m_instanceId));
    if(f.open(QIODevice::Append | QIODevice::Text)) { f.write(all.toUtf8()); }
  }
  // Deliberately NOT sent to LiveCQ: its model is Q65/JT65 EME.
}
