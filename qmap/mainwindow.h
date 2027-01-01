#ifndef MAINWINDOW_H
#define MAINWINDOW_H
#include <QtGui>
#include <QtWidgets>
#include <QPointer>
#include <QScopedPointer>
#include <QLabel>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <memory>
#include "getfile.h"
#include "soundin.h"
#include "signalmeter.h"
#include "commons.h"
#include "ft8wide.h"
#include "jttywide.h"
#include "flexinput.h"
#include "rtlinput.h"
#include "sdrplayinput.h"
#include "sleep.h"
#include <QtConcurrent/QtConcurrent>

#define NFFT 32768
#define NSMAX 5760000

//--------------------------------------------------------------- MainWindow
namespace Ui {
  class MainWindow;
}

class QTimer;
class Astro;
class WideGraph;
class BandMap;
class RadioPanel;
class JttyChat;
class QNetworkAccessManager;
class PSKReporter;
class DisplayManual;

class QmPlayer;
class MainWindow : public QMainWindow
{
  Q_OBJECT

public:
  // settings_filename empty = default applicationDirPath/qmap.ini.
  // Non-empty = explicit INI path (multi-instance via --config <path>).
  // Same path is shared with Astro and WideGraph so all settings live
  // in the one INI.
  explicit MainWindow(QString const& settings_filename = {},
                      QWidget *parent = 0);
  ~MainWindow();
  bool m_network;

public slots:
  void showSoundInError(const QString& errorMsg);
  void showStatusMessage(const QString& statusMsg);
  void dataSink(int k);
  void diskDat(int iret);
  void decoderFinished();
  void freezeDecode(int n);
  void guiUpdate();

private:
  virtual void keyPressEvent (QKeyEvent *) override;
  virtual bool eventFilter (QObject *, QEvent *) override;
  virtual void closeEvent (QCloseEvent *) override;

private slots:
  void on_monitorButton_clicked();
  void on_actionExit_triggered();
  void on_actionRelease_Notes_triggered();
  void on_actionUser_Guide_triggered();
  void on_actionAbout_triggered();
  void on_actionLinrad_triggered();
  void on_actionCuteSDR_triggered();
  void on_tolSpinBox_valueChanged(int arg1);
  void on_actionAstro_Data_triggered();
  void on_actionWide_Waterfall_triggered();
  void on_actionBand_Map_triggered();
  void on_actionRadio_panel_triggered();
  void on_actionOpen_QMAP_data_directory_triggered();
  void on_actionOpen_triggered();
  void on_actionOpen_next_in_directory_triggered();
  void on_actionDecode_remaining_files_in_directory_triggered();
  void on_actionDelete_all_iq_files_in_SaveDir_triggered();
  void on_actionNone_triggered();
  void on_actionSave_all_triggered();
  void on_DecodeButton_clicked();
  void decode();
  void on_actionFT8_wide_triggered(bool checked);
  void on_actionFT4_wide_triggered(bool checked);
  void on_actionFT2_wide_triggered(bool checked);
  void on_actionJTTY_wide_triggered(bool checked);
  void on_actionJTTY_contest_triggered(bool checked);
  void on_actionRTTY_contest_triggered(bool checked);
  void on_actionRTTY_wide_triggered(bool checked);
  void on_actionJTTY_Chat_triggered();
  void on_actionRTTY_Chat_triggered();
  void on_actionFT8_wide_settings_triggered();
  void onFt8Decodes(const QList<Ft8Decode>& list, const QDateTime& periodStart,
                    const QString& mode, int slices, double wallSec, double cpuSec);
  void decodeBusy(bool b);
  void onPeriodComplete(QByteArray iq, int rate, double fcenterMHz, qint64 startSecs);
  bool startPlayback(const QString& fname, bool remaining = false);
  void stopPlayback(const QString& why = QString());
  void showPlaybackStatus(const QString& t);          // <-- neu
  void on_EraseButton_clicked();
  void bumpDF(int n);
  void handleCallsignClick(const QString& call, double freq_khz, const QString& grid,
                           const QString& mode, int even_period, double fsked_khz,
                           bool start_qso);
  void handleDecodeLineClick(const QString& line, bool start_qso);
  void handleTuneClick(double freq_khz);
  void on_actionSettings_triggered();
  void on_actionWrite_log_file_triggered(bool checked);
  void on_actionFollow_WS_triggered(bool checked);
  void on_actionEnter_frequency_triggered();
  void on_NBcheckBox_toggled(bool checked);
  void on_NBslider_valueChanged(int value);
  void on_actionAFMHot_triggered();
  void on_actionBlue_triggered();
  void on_actionQ65A_triggered();
  void on_actionQ65B_triggered();
  void on_actionQ65C_triggered();
  void on_actionQ65D_triggered();
  void on_actionQ65E_triggered();
  void on_actionQuick_Start_Guide_to_Q65_triggered();
  void on_actionQuick_Start_Guide_to_WSJT_X_2_7_and_QMAP_triggered();
  void on_actionAlso_Q65_30x_toggled(bool b);
  void on_sbMaxDrift_valueChanged(int arg1);
  void on_actionSave_decoded_triggered();
  void on_actionExport_wav_file_at_fQSO_triggered();
  void on_actionExport_wav_file_at_fQSO_30a_triggered();
  void on_actionExport_wav_file_at_fQSO_30b_triggered();
  void on_actionFadd_controls_triggered();
  void on_fAddComboBox_activated();
  void on_pbSet_clicked();
  void on_pbAdd_clicked();
  void handleReply(); //liveCQ
  void mousePressEvent(QMouseEvent *event) override;

private:
  bool parseDecodeLine(const QString& t, QString& sender, double& freq_khz,
                       double& fsked_khz, QString& grid, QString& mode,
                       int& even_period, bool& is_cq);
  void updateWindowTitle();
  void publishConfigNameToMeta();
  QBrush decodeRowBackground(const QString& t) const;
  QColor decodeRowForeground(const QString& t) const;
  void applyDecodePalette();
  void setRowColors(QTextBlock const& block, QBrush const& bg, QColor const& fg);
  void refreshDxHighlight();

  Ui::MainWindow *ui;
  QString m_appDir;
  QString m_dataDir;    // writable per-user dir (AppData/Local/QMAP): inis at root, instance-<ID>/ work files
  QString m_settings_filename;
  QScopedPointer<Astro> m_astro_window;
  QScopedPointer<WideGraph> m_wide_graph_window;
  QScopedPointer<BandMap> m_bandmap_window;
  QScopedPointer<RadioPanel> m_radio_panel_window;
  QScopedPointer<JttyChat> m_jttychat_window;
  QScopedPointer<JttyChat> m_rttychat_window;   // RTTY-wide's own: raw RTTY text never mixes with JTTY's
  QPointer<QTimer> m_gui_timer;
  qint32  m_waterfallAvg;
  qint32  m_DF;
  qint32  m_tol;
  qint32  m_astroFont;
  bool    m_astroOpen=true;      //Astro window open/closed state, persisted
  qint32  m_fCal;
  qint32  m_sec0;
  qint32  m_nutc0;
  qint32  m_nrx;
  qint32  m_hsym0;
  // IQ-stream health, for the log. "Receiving Nil" (the pink label) means the
  // half-symbol counter has not advanced for a second, i.e. the stream has
  // stalled -- exactly the state a "it stopped decoding" report describes.
  // Until now that showed only in the GUI. DL1SUZ, 2026-10-31.
  bool    m_streamStalled=false;  // last known stall state, for edge detection
  bool    m_streamSeen=false;     // the counter has advanced at least once
  qint64  m_stallSinceMs=0;       // when the current stall began
  qint32  m_paInDevice;
  qint32  m_udpPort;
  qint32  m_NBslider;
  qint32  m_TRperiod;
  qint32  m_modeQ65;
  // FT8 / FT4 wide modes (see ft8wide.h): mode-exclusive with Q65, 15 s
  // buffer; FT4 decodes the two 7.5 s halves. Both may be on at once.
  bool    m_modeFT8=false;
  bool    m_modeFT4=false;
  bool    m_modeFT2=false;             // FT2: four 3.75 s quarters, slices around the FT2 dial only
  bool    m_ft8Called=false;           // one FT8 decode per 15 s period
  bool    m_ft4Called1=false;          // FT4 first half decoded
  bool    m_ft4Called2=false;          // FT4 second half decoded
  bool    m_ft2Called[4]={false,false,false,false};   // FT2 quarter decoded
  bool    m_ft2Started[4]={false,false,false,false};  // quarter begun (Tx baseline taken)
  qint32  m_nTx15=0;                   // WSJT-X Tx seconds in the current 15 s period
  qint32  m_nTxAtHalf=0;               // m_nTx15 when the first FT4 half was decoded
  qint32  m_nTxAtQuarter[4]={0,0,0,0}; // m_nTx15 when each FT2 quarter began
  Ft8Wide* m_ft8=nullptr;
  // JTTY-wide and RTTY-wide (jttywide.h): a streaming decoder per slice -
  // jttyskim around the band's JTTY dial, rttyskim around its RTTY frequency,
  // either across the RTTY contest span with the contest option. They run
  // side by side, each with its own slices and message state.
  bool     m_modeJTTY=false;
  bool     m_modeRTTY=false;
  bool     m_jttyContest=false;
  bool     m_rttyContest=false;     // Mode > RTTY contest window: the RTTY contest segments
  struct JttyMsg { double rfHz=0.0; QString text; qint64 msgMs=0, lastMs=0; int slice=0; };
  // False-decode gate: the decoder's search over many slices passes a random
  // one-frame message now and then (bogus "CQ 9P9XAF CQ", "TU X CQ", "599 n n",
  // punctuation). A message is shown only when it is longer than one frame
  // or its frequency is a confirmed channel: a callsign decoded twice there
  // within ten minutes. Until then it is held, and released (with its own
  // time stamp) once the channel confirms; unconfirmed ones expire silently.
  struct JttyHeld { qint64 msgMs=0; double rfHz=0.0; QString text, sender; bool is_cq=false; int slice=0; };
  struct JttyStation { QString call; double rfHz=0.0; qint64 lastMs=0; int count=0; };
  struct TextSkim {                    // one keyboard-mode skimmer and its messages
    JttyWide* wide=nullptr;
    JttyChat* chat=nullptr;            // this skimmer's chat window (JTTY Chat / RTTY Chat)
    int lastK=0;                       // IQ frames of the period already fed
    QHash<QString, JttyMsg> msgs;      // "mode|slice|id" -> message in progress
    QList<JttyHeld>    held;
    QList<JttyStation> stations;
    QString mode() const { return wide ? wide->label() : QString(); }
    void clear() { msgs.clear(); held.clear(); stations.clear(); lastK=0; }
  };
  TextSkim m_jtty, m_rtty;
  bool confirmedAt(const TextSkim& s, double rfHz, qint64 nowMs) const;
  void jttyShow(TextSkim& s, const JttyHeld& h);
  void jttyPublishChannels(TextSkim& s);
  void     updateJttyWindow();
  void     onJttyUpdate(TextSkim& s, const JttyUpdate& u);
  static QString jttySender(const QString& text, bool* is_cq, bool complete);
  Ft8WideConfig m_ft8cfg;
  FoxTracker m_fox;                    // Fox regions from the FT8 decodes (option FT8FoxDetect)
  // Decode-window centre per band: -1 = Auto (Ft8Wide::autoCentreHz), 0 = the
  // bridge's stream centre, else the user's centre in Hz. A band without an
  // entry is Auto. INI [Common] FT8CenterHz_<band>.
  QMap<QString, double> m_ft8BandCentre;
  QString m_ft8Band;                   // band of the current stream
  // The stream centre (MHz) when decode() started: the Q65/JT65 decodes of that
  // period arrive seconds later, after a band hop of WS's (DG2YCB 2026-10-20).
  double  m_decodeFcenter {0.0};
  double  ft8CentreFor(const QString& band) const;
  void    updateFt8Window();          // follow the stream's band
  void    handleWideClick(const QString& call, double freq_khz, const QString& grid,
                          const QString& mode, int even_period, bool start_qso);
  void    sendWideClick(const QString& call, qint64 rf_hz, const QString& grid, const QString& mode,
                        int even_period, bool start_qso, int kind, bool fox);
  void    setWideMode(bool ft8, bool ft4, bool ft2, bool jtty);
  QString wideLabel() const;
  qint32  m_dB;
  qint32  m_sampleRateModeOrZero=0;    // 0 = Auto (Linrad TCP detect); else forced rate Hz
  qint32  m_linradTcpPort=49812;       // Linrad parameter-server TCP port (auto-detect handshake)
  // SDR setup: "network" (bridge / Linrad over UDP) or "flex" (built-in
  // FlexRadio input attached to SmartSDR). Read at startup; restart to apply.
  QString m_iqInput="network";
  QString m_flexHost;
  qint32  m_flexRate=192000;
  QString m_flexPan="follow";      // "follow" SmartSDR's panadapter, or "own"
  QString m_flexCentres;           // own: manual centres per band
  QString m_flexSlice;             // slice to follow, "" = the TX slice
  QString m_agHost;                // Antenna Genius for the Radio panel, "" = none
  FlexInput* m_flexInput=nullptr;
  RtlInput* m_rtlInput=nullptr;
  QString m_rtlSerial;             // "rtl" input: the dongle's USB serial, "" = the first one
  qint32  m_rtlGain=-1;            // tenths of a dB, -1 = AGC
  bool    m_rtlDirect=true;        // HF direct sampling below 25 MHz, automatic
  double  m_rtlPpm=0.0;            // frequency correction, + = shows stations too low
  qint64  m_rtlDialHz=0;           // the dial the window is placed for (WS's or entered), kept
  bool    m_sdrFollowWs=true;      // Frequency > Follow WS: WS's dial moves the window
  double  m_xvtrIf=0.0;            // Settings > SDR setup > Transverter: IF (MHz), fills the table
  QString m_xvtrFadd;              // ... ticked bands, "144=116;432=404" (xvtrbands.h)
  bool    m_logFile=true;          // File > Write log file (wsmap.log)
  bool    m_settingsAtFrequency=false;  // Frequency > Enter frequency: open Settings there
  void    setSdrDial(qint64 hz, bool followWs, bool fromWs = false);  // move the RTL-SDR / SDRplay window
  bool    m_sdrCenterDial=false;   // Frequency > Keep WS's dial in the center (SM4GGC)
  QAction* m_actCenterDial=nullptr;
  qint64  m_sdrCentreHz=0;         // the window's centre now (RF), 0 = not placed yet
  qint64  m_sdrPendingHz=0;        // a dial from WS waiting for the next period, 0 = none
  qint64  m_sdrPendingPeriod=0;    // ... the period it came in
  qint64  sdrTuneFor(qint64 hz);   // ... where it tunes for dial hz (transverter IF), sets Fadd
  QString m_sdrTuneText;           // ... what it decided, for the log and the status bar
  qint64  m_noWsDialSince=0;       // Follow WS on but no dial from WS since (ms), 0 = we have one
  qint64  m_noWsDialShown=0;       // ... when the warning was last shown (ms), 0 = not yet
  SdrplayInput* m_playInput=nullptr;
  class SdrplayPanel* m_playPanel=nullptr;   // its Radio panel (owned by the Radio window)
  QString m_playSerial;            // "sdrplay" input: the RSP's serial, "" = the first one
  bool    m_playAgc=false;         // the API's IF AGC (off: it pumps the floor every FT8 period)
  qint32  m_playGr=40;             // IF gain reduction (dB) while the AGC is off
  qint32  m_playLna=2;             // LNA state (2: gain sweep 2026-10-14)
  double  m_playPpm=0.0;           // frequency correction, + = shows stations too low
  QString m_iqSourceName;               // title bar: "FlexRadio FLEX-8600 \"Garage\"", empty = network
  qint32  m_instanceId=1;              // 1-4, clamped on read; default 1
  QString m_configName="";             // free-text label, e.g. "1296 CQ"
  qint32  m_fetched=0;
  qint32  m_lastRxDxcallSeq=0;
  qint32  m_hsymStop=390;              // 390*0.15 = 58.5 s
  qint32  m_nTx30a=0;
  qint32  m_nTx30b=0;
  qint32  m_nTx60=0;
  qint32  m_nDoubleClicked=0;
  qint32  m_nline=0;
  qint32  m_WSJTX_TRperiod=0;
  qint32  m_dop00=0;
  qint32  m_dop58=0;
  qint32  m_n60;

  double  m_fAdd;
  double  m_xavg;

  bool    m_monitoring;
  bool    m_diskData;
  bool    m_loopall;
  bool    m_decoderBusy=false;
  bool    m_restart;
  bool    m_startAnother;
  bool    m_saveAll;
  bool    m_saveDecoded;
  bool    m_NB;
  bool    m_decode_called=false;
  bool    m_bAlso30=true;
  bool    m_bDiskDatBusy=false;
  bool    m_bWTransmitting=false;
  int     m_lastPushedClickSeq=-1;   // click_seq as of the previous periodic push to WSJT-X
  bool    m_bDecodeAgain=false;
  
  // LiveCQ destinations are independent checkboxes; each CQ decode fans
  // out to every enabled URL. Custom is inert while m_otherUrl is empty.
  bool    m_livecqEnabled = true;   //liveCQ master switch
  bool    m_livecqOfficial = false; //liveCQ -> w3sz.com
  bool    m_livecqN6NU = true;      //liveCQ -> livecq.n6nu.org
  QString m_livecqW3szAppId {"QMAP"};  //liveCQ program name reported to w3sz.com
  bool    m_livecqCustom = false;   //liveCQ -> m_otherUrl
  QString m_otherUrl="";    //liveCQ
  QString w3szUrlAddr="https://w3sz.com/livecq_update.php"; //liveCQ
  QString n6nuUrlAddr="https://livecq.n6nu.org/api/livecq_update"; //liveCQ
  QNetworkAccessManager* m_livecqNAM = nullptr; //liveCQ (created on first upload)
  DisplayManual* m_manual = nullptr;  // Help > User Guide (created on first use)
  bool    m_spotPSK = false;        // spot own decodes to PSK Reporter (off until enabled)
  bool    m_spotPSKTcpIp = false;   // ... over TCP/IP instead of UDP
  std::unique_ptr<PSKReporter> m_pskReporter;   // only while spotting is enabled

  float   m_pctZap;

  int     m_myCallColor;
  // [Colors] in wsmap.ini (Settings > Colors tab). m_colorMyCall paints the
  // my-call rows when m_myCallColor == 4 ("custom"); the defaults are the
  // colors hard-coded before the section existed.
  QColor  m_colorMyCall;
  QColor  m_colorDxCall;
  QColor  m_colorBandFox;
  QColor  m_colorBandCq;
  QColor  m_colorBandOther;
  // The decode window's theme: the scheme's base and text colors.
  QColor  m_decodeBg   {Qt::white};
  QColor  m_decodeText {Qt::black};
  QString m_colorScheme {"Custom"};   // active scheme; saved as [Colors] scheme=

  QRect   m_wideGraphGeom;

  QLabel* lab1;                            // labels in status bar
  QLabel* lab2;                            // labels in status bar
  QLabel* lab3;                            // labels in status bar
  QLabel* lab4;
  QLabel* lab5;
  QLabel* lab6;
  QLabel* lab7;                   //Why still needed?
  QLabel* lab8;

  QMessageBox msgBox0;

  QFutureWatcher<void> watcher3;     //For decoder

  // Stopwatch around QtConcurrent::run(q65c_) — measures the actual
  // Fortran decoder kernel time (FFT + Q65 inner). Wall-clock from
  // decode() to decoderFinished(). The harness reads this via
  // "# decoder_ms=<n>" lines in the --decode-log file. Useful
  // separately from "did this decode at all" because at 256 kHz the
  // wider FFT / longer kernel can approach the TR-30 period budget.
  QElapsedTimer m_decoderTimer;
  bool          m_harnessQuitScheduled = false;
  // ihsym value that triggered the current decoder run (set in
  // decode(), read in decoderFinished). The harness quit gate uses
  // it to decide whether to wait for further cycles in the TR
  // period or call it done. Three decoder triggers per TR-60 cycle:
  // 130 (=19.5 s), 330 (=49.5 s), 390 (=58.5 s, m_hsymStop). On a
  // 130/330 cycle that decoded nothing, we wait for the next one;
  // on the 390 cycle we always quit (last chance).
  int           m_lastDecodeTriggerNhsym = 0;

  QString m_path;
  QString m_pbdecoding_style1;
  QString m_pbmonitor_style;
  QString m_pbmonitor_style2;
  QString m_pbmonitor_style3;
  QString m_pbAutoOn_style;
  QString m_myCall;
  QString m_myGrid;
  QString m_hisCall;
  QString m_hisGrid;
  QString m_saveDir;
  QString m_azelDir;
  QString m_linradHost="127.0.0.1";    // Bridge host for Linrad UDP+TCP
  QString m_palette;
  QString m_dateTime;
  QString m_mode;
  QString m_UTC0="";
  QString m_revision;
  QString m_saveFileName;
  // Wide-mode saving (onPeriodComplete): Save Decoded holds one period back
  // until its decodes are in.
  void writeWidePeriod(const QByteArray& iq, int rate, double fcenterMHz, qint64 startSecs, int modes);
  // The wide modes on, as recorded in a period file: 1 FT8, 2 FT4, 4 FT2, 8 JTTY, 16 RTTY.
  int wideModeBits() const
  { return (m_modeFT8 ? 1 : 0) | (m_modeFT4 ? 2 : 0) | (m_modeFT2 ? 4 : 0) | (m_modeJTTY ? 8 : 0) | (m_modeRTTY ? 16 : 0); }
  QmPlayer* m_player = nullptr;        // playing wide-mode recordings (startPlayback)
  bool m_playMsg = false;              // true while the player's own status message is set
  bool m_playEnding = false;           // the last sample is out, the decoders still deliver
  QByteArray m_pendingIq;
  int m_pendingRate = 0;
  int m_pendingModes = 0;
  double m_pendingFcenter = 0.0;
  qint64 m_pendingStart = 0;
  quint64 m_wideDecodes = 0;           // wide decodes and complete text messages so far
  quint64 m_pendingDecodes = 0;        // ... when the held period began
  quint64 m_periodDecodes = 0;         // ... when the last period ended

  QDateTime m_dateTimeSeqStart;        //Nominal start time of Rx sequence about to be decoded
  QHash<QString,bool> m_worked;
  SignalMeter *xSignalMeter;
  SoundInThread soundInThread;             //Instantiate the audio threads
  bool doLiveCQ = true;  //liveCQ
  QFile *cqlfi;          //liveCQ

  //---------------------------------------------------- private functions
  void readSettings();
  void writeSettings();
  void createStatusBar();
  void updateStatusBar();
  void msgBox(QString t);
  bool isGrid4(QString g);
  void CreateLiveCQ(QStringList cqliveText);           //liveCQ
  void sendLiveCQData(QList<QStringList> decodeList);  //liveCQ
  void updatePSKReporter();
  void spotToPSKReporter(QString const& sender, QString const& grid, qint64 rf_hz,
                         QString const& mode, int snr, QString const& hhmmss, bool is_cq);
  bool testCall(QString callsign); //liveCQ
};

extern void getfile(QString fname, bool xpol, int idInt);
extern void save_iq(QString fname);
extern int killbyname(const char* progName);

extern "C" {
//----------------------------------------------------- C and Fortran routines
  void symspec_(int* k, int* ndiskdat, int* nb, int* m_NBslider, int* nfsample,
                float* px, float s[], int* nkhz, int* nhsym,
                int* nzap, float* slimit, uchar lstrong[]);

  void astrosub00_ (int* nyear, int* month, int* nday, double* uth, int* nfreq,
                    const char* mygrid, int* ndop00, int len1);

  void q65c_();

  void all_done_();

  void zaptx_(float d4[], int* k0, int* k);

  void save_qm_(const char* fname, const char* prog_id, const char* mycall, const char* mygrid,
                float d4[], int* ntx30a, int* ntx30b, double* fcenter, int* nutc,
                int* dop00, int* dop58, int len1, int len2, int len3, int len4);

  void read_qm_(const char* fname, int* iret, int len);

  }

#endif // MAINWINDOW_H
