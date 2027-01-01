// -*- Mode: C++ -*-
#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <memory>
#include <QMainWindow>
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QLabel>
#include <QThread>
#include <QThreadPool>
#include <QAtomicInt>
#include <vector>
#include <QProcess>
#include <QProgressBar>
#include <QTimer>
#include <QDateTime>
#include <QList>
#include <QAudioDeviceInfo>
#include <QStringList>
#include <QScopedPointer>
#include <QDir>
#include <QProgressDialog>
#include <QAbstractSocket>
#include <QHostAddress>
#include <QPointer>
#include <QSet>
#include <QVector>
#include <QScrollBar>
#include <QQueue>
#include <QFuture>
#include <QFutureWatcher>
#include <QFileSystemWatcher>
#include <QTextBlock>

#include "MultiGeometryWidget.hpp"
#include "NonInheritingProcess.hpp"
#include "Audio/AudioDevice.hpp"
#include "commons.h"
#include "Radio.hpp"
#include "models/Modes.hpp"
#include "models/FrequencyList.hpp"
#include "Configuration.hpp"
#include "WSPR/WSPRBandHopping.hpp"
#include "Transceiver/Transceiver.hpp"
#include "DisplayManual.hpp"
#include "Network/PSKReporter.hpp"
#include "lib/conv/ConversationalCallsignReporter.hpp"
#include "Network/Cloudlog.hpp"
#include "logbook/logbook.h"
#include "astro.h"
#include "widgets/QSYMessageCreator.h"
#include "widgets/QSYMessage.h"
#include "widgets/qsymonitor.h"
#include "MessageBox.hpp"
#include "Network/NetworkAccessManager.hpp"
#include "Audio/TxAudioQueue.hpp"
#include "Audio/TxRequest.hpp"
#include "Modulator/JttyTxStream.hpp"
#include "widgets/JttyDraftAcceptanceTracker.hpp"
#include "widgets/JttyN1mmOutput.hpp"
#include "lib/psk/psk_modem.hpp"

namespace Rtty { class Decoder; class RttyModem; }   // C++17 like JTTY: only mainwindow_jtty.cpp sees them
namespace Psk { class Decoder; }
namespace Cw { class Decoder; class CwModem; }

#define NUM_JT4_SYMBOLS 206                //(72+31)*2, embedded sync
#define NUM_JT65_SYMBOLS 126               //63 data + 63 sync
#define NUM_JT9_SYMBOLS 85                 //69 data + 16 sync
#define NUM_WSPR_SYMBOLS 162               //(50+31)*2, embedded sync
#define NUM_MSK144_SYMBOLS 144             //s8 + d48 + s8 + d80
#define NUM_Q65_SYMBOLS 85                 //63 data + 22 sync
#define NUM_FT8_SYMBOLS 79
#define NUM_SUPERFOX_SYMBOLS 153
#define NUM_FT4_SYMBOLS 105
#define NUM_FT2_SYMBOLS 105
#define NUM_FST4_SYMBOLS 160             //240/2 data + 5*8 sync
#define NUM_CW_SYMBOLS 250
#define MAX_NUM_SYMBOLS 250
#define TX_SAMPLE_RATE 48000
#define NRING 3456000
#define MAX_HOUNDS_IN_QUEUE 10

// extern int volatile itone[MAX_NUM_SYMBOLS];   //Audio tones for all Tx symbols
// extern int volatile icw[NUM_CW_SYMBOLS];	    //Dits for CW ID

//--------------------------------------------------------------- MainWindow
namespace Ui {
  class MainWindow;
}

class QNetworkAccessManager;
class QProcessEnvironment;
class QSharedMemory;
class QSplashScreen;
class QSettings;
class QLineEdit;
class QFont;
class QHostInfo;
class EchoGraph;
class FastGraph;
class WideGraph;
class LogQSO;
class Transceiver;
class MessageAveraging;
class ActiveStations;
class FoxLogWindow;
class CabrilloLogWindow;
class ColorHighlighting;
class MessageClient;
class QTime;
class WSPRBandHopping;
class HelpTextWindow;
class EQSL;
class WSPRNet;
class SoundOutput;
class Modulator;
class SoundInput;
class Detector;
class SampleDownloader;
class MultiSettings;
class EqualizationToolsDialog;
class DecodedText;
class Cloudlog;
class MMTTYIF;
class WsTxLink;
class WsDialLink;

class MainWindow
  : public MultiGeometryWidget<3, QMainWindow>
{
  Q_OBJECT;

public:
  using Frequency = Radio::Frequency;
  using FrequencyDelta = Radio::FrequencyDelta;
  using Mode = Modes::Mode;
  using SpecOp = Configuration::SpecialOperatingActivity;

  explicit MainWindow(QDir const& temp_directory, bool multiple, MultiSettings *,
                      QSharedMemory *shdmem, unsigned downSampleFactor,
                      QSplashScreen *, QProcessEnvironment const&,
                      QWidget *parent = nullptr);
  ~MainWindow();

  int decoderBusy () const {return m_decoderBusy;}

public slots:
  void showSoundInError(const QString& errorMsg);
  void showSoundOutError(const QString& errorMsg);
  void showStatusMessage(const QString& statusMsg);
  void dataSink(qint64 frames);
  void fastSink(qint64 frames);
  void tci_mod_active(bool on) {m_tci_mod_active = on;}
  void diskDat();
  void freezeDecode(int n);
  void guiUpdate();
  void doubleClickOnCall (Qt::KeyboardModifiers);
  void doubleClickOnCall2(Qt::KeyboardModifiers);
  void doubleClickOnFoxQueue(Qt::KeyboardModifiers);
  void doubleClickOnFoxInProgress(Qt::KeyboardModifiers modifiers);
  void readFromStdout();
  void p1ReadFromStdout();
  void setXIT(int n, Frequency base = 0u);
  void setFreq4(int rxFreq, int txFreq);
  void msgAvgDecode2();
  void fastPick(int x0, int x1, int y);
  void skedFreq(double sf);

private:
  void change_layout (std::size_t) override;
  void keyPressEvent (QKeyEvent *) override;
  void closeEvent(QCloseEvent *) override;
  void childEvent(QChildEvent *) override;
  bool eventFilter(QObject *, QEvent *) override;
  void showQSYMessage(QString message);
  void applyQmapClickMode(QString mode);
  void setQmapClickAudioFreq(int hz);

private slots:
  void initialize_fonts ();
  void ScrollBarPosition(int n);
  void overlayCallsignClicked(QString call, int freq_hz, bool decoded_even_period, QString grid);
  void on_actionUse_Dark_Style_triggered (bool checked);
  void on_actionBand_Buttons_triggered ();
  void on_actionVHF_UHF_Buttons_triggered ();
  void on_actionShow_PSK_button_triggered ();
  void on_pb160_clicked();
  void on_pb80_clicked();
  void on_pb60_clicked();
  void on_pb40_clicked();
  void on_pb30_clicked();
  void on_pb20_clicked();
  void on_pb17_clicked();
  void on_pb15_clicked();
  void on_pb12_clicked();
  void on_pb10_clicked();
  void on_pb8_clicked();
  void on_pb6_clicked();
  void on_pb2_clicked();
  void on_pb70_clicked();
  void on_pb50_clicked();
  void on_pb4_clicked();
  void on_pb144_clicked();
  void on_pb220_clicked();
  void on_pb432_clicked();
  void on_pb902_clicked();
  void on_pb23_clicked();
  void on_pb13_clicked();
  void on_pb9_clicked();
  void on_pb5G_clicked();
  void on_pb10G_clicked();
  void on_pb24G_clicked();
  void check_band_limits();
  void check_msk144_TRperiod();
  void check_button_color();
  void stopWRTimeout();
  void stopWCTimeout();
  void bandHoppingTimer();
  void bhSelectMode(QString const& mode);
  void bandHopping();
  void on_houndButton_clicked(bool checked);
  void on_cbHoldTxFreq_clicked (bool);
  void on_ft8Button_clicked();
  void on_ft4Button_clicked();
  void on_jttyButton_clicked();
  void on_msk144Button_clicked();
  void on_q65Button_clicked();
  void on_jt65Button_clicked();
  void on_pskButton_clicked();
  void on_echoButton_clicked();
  void on_pb15A_clicked();
  void on_pb15C_clicked();
  void on_pb30B_clicked();
  void on_pb60C_clicked();
  void on_pb60D_clicked();
  void on_pb60E_clicked();
  void on_tx1_editingFinished();
  void on_tx2_editingFinished();
  void on_tx3_editingFinished();
  void on_tx4_editingFinished();
  void on_tx5_currentTextChanged (QString const&);
  void on_tx6_editingFinished();
  void on_actionSettings_triggered();
  void on_monitorButton_clicked (bool);
  void on_actionAbout_triggered();
  void on_autoButton_clicked (bool);
  void on_stopTxButton_clicked();
  void on_stopButton_clicked();
  void on_pbBandHopping_clicked();
  void on_actionAccept_QMAP_click_events_triggered();
  void on_actionRelease_Notes_triggered();
  void on_actionWS_Home_Page_triggered();
  void on_actionHV_Instances_Guide_triggered();
//  void on_actionOnline_User_Guide_triggered();
//  void on_actionLocal_User_Guide_triggered();
  void on_actionWSJT_X_User_Guide_triggered();
  void on_actionFT8_DXpedition_Mode_User_Guide_triggered();
  void on_actionSuperFox_User_Guide_triggered();
  void on_actionQSG_FST4_triggered();
  void on_actionQSG_Q65_triggered();
  void on_actionQSG_X250_M3_triggered();
  void on_actionQuick_Start_Guide_to_WSJT_X_2_7_and_QMAP_triggered();
  void on_actionDownload_EME_Ephemeris_Chart_triggered();
  void on_actionKeyboard_shortcuts_triggered();
  void on_actionSpecial_mouse_commands_triggered();
  void on_actionRecommended_Audio_Settings_triggered();
  void on_actionRig_Control_Errors_triggered();
  void on_actionCopyright_Notice_triggered();
  void on_actionSolve_FreqCal_triggered();
  void on_actionWide_Waterfall_triggered();
  void on_actionOpen_triggered();
  void on_actionOpen_next_in_directory_triggered();
  void on_actionDecode_remaining_files_in_directory_triggered();
  void on_actionDelete_all_wav_files_in_SaveDir_triggered();
  void on_actionOpen_log_directory_triggered ();
  void on_actionNone_triggered();
  void on_actionSave_all_triggered();
  void on_actionDefault_event_logging_triggered();
  void on_actionDiagnostic_mode_triggered();
  void on_actionDisable_event_logging_triggered();
  void on_actionSWL_Mode_triggered (bool checked);
  void on_DecodeButton_clicked (bool);
  void decode();
  void decodeBusy(bool b);
  void on_EraseButton_clicked();
  void band_activity_cleared ();
  void rx_frequency_activity_cleared ();
  void on_txFirstCheckBox_stateChanged(int arg1);
  void set_dateTimeQSO(int m_ntx);
  void set_ntx(int n);
  void on_txrb1_toggled(bool status);
  void on_txrb1_doubleClicked ();
  void on_txrb2_toggled(bool status);
  void on_txrb3_toggled(bool status);
  void on_txrb4_toggled(bool status);
  void on_txrb4_doubleClicked ();
  void on_txrb5_toggled(bool status);
  void on_txrb5_doubleClicked ();
  void on_txrb6_toggled(bool status);
  void on_txb1_clicked();
  void on_txb1_doubleClicked ();
  void on_txb2_clicked();
  void on_txb3_clicked();
  void on_txb4_clicked();
  void on_txb4_doubleClicked ();
  void on_txb5_clicked();
  void on_txb5_doubleClicked ();
  void on_txb6_clicked();
  void on_lookupButton_clicked();
  void on_addButton_clicked();
  void on_ignoreButton_clicked();
  void on_comboBoxCQ_activated ();
  void on_DX_Call_Button_clicked (bool checked);
  void wheelEvent(QWheelEvent *event) override;
  void mousePressEvent(QMouseEvent *event) override;
  void on_dxCallEntry_textChanged (QString const&);
  void on_dxGridEntry_textChanged (QString const&);
  void on_dxCallEntry_editingFinished();
  void on_dxCallEntry_returnPressed ();
  void on_genStdMsgsPushButton_clicked();
  void on_logQSOButton_clicked();
  void read_txLog();
  void on_actionErase_Tx_Log_triggered();
  void read_ignoreList();
  void addCallsignToignoreList();
  void on_actionErase_Ignore_List_triggered();
  void read_ALLCALL7();
  void remove_old_files(const QString &directoryPath, int daysOld);
  void on_actionJT9_triggered();
  void on_actionJT65_triggered();
  void on_actionJT4_triggered();
  void on_actionFT2_triggered();
  void on_actionFT4_triggered();
  void on_actionFT8_triggered();
  void on_actionFST4_triggered();
  void on_actionFST4W_triggered();
  void on_TxFreqSpinBox_valueChanged(int arg1);
  void on_actionSave_decoded_triggered();
  void on_actionQuickDecode_toggled (bool);
  void on_actionMediumDecode_toggled (bool);
  void on_actionDeepestDecode_toggled (bool);

  //ft8md
  void on_actionDecFT8cycles1_triggered();
  void on_actionDecFT8cycles2_triggered();
  void on_actionDecFT8cycles3_triggered();
  void on_actionRXfLow_triggered();
  void on_actionRXfMedium_triggered();
  void on_actionRXfHigh_triggered();
  void on_actionClaimQmapClicks_toggled(bool checked);
  void on_actionQmapSource1_triggered();
  void on_actionQmapSource2_triggered();
  void on_actionQmapSource3_triggered();
  void on_actionQmapSource4_triggered();
  void on_actionMTAuto_triggered();
  void on_actionMT1_triggered();
  void on_actionMT2_triggered();
  void on_actionMT3_triggered();
  void on_actionMT4_triggered();
  void on_actionMT5_triggered();
  void on_actionMT6_triggered();
  void on_actionMT7_triggered();
  void on_actionMT8_triggered();
  void on_actionMT9_triggered();
  void on_actionMT10_triggered();
  void on_actionMT11_triggered();
  void on_actionMT12_triggered();
  void on_actionFT8SensMin_toggled(bool checked);
  void on_actionlowFT8thresholds_toggled(bool checked);
  void on_actionFT8subpass_toggled(bool checked);
  void on_actionStartTwoStage_toggled(bool checked);
  void on_actionStartThreeStage_toggled(bool checked);
  void on_actionStartEarly_toggled(bool checked);
  void on_actionStartNormal_toggled(bool checked);
  void on_actionStartLate_toggled(bool checked);
  void on_actionFT8WidebandDXCallSearch_toggled(bool checked);
  void on_actionUse_multithreaded_FT8_decoder_triggered(bool checked);
  //ft8md

  void bumpFqso(int n);
  void on_actionErase_ALL_TXT_triggered();
  void on_reset_cabrillo_log_action_triggered ();
  void on_actionErase_wsjtx_log_adi_triggered();
  void on_actionErase_WSPR_hashtable_triggered();
  void on_actionErase_list_of_Q65_callers_triggered();
  void on_actionExport_Cabrillo_log_triggered();
  void exportEmeCabrillo();
  void startTx2();
  void startP1();
  void stopTx();
  void stopTx2();
  void on_rptSpinBox_valueChanged(int n);
  void killFile();
  void on_tuneButton_clicked (bool);
  void on_pbR2T_clicked();
  void on_pbT2R_clicked();
  void acceptQSO (QDateTime const&, QString const& call, QString const& grid
                  , Frequency dial_freq, QString const& mode
                  , QString const& rpt_sent, QString const& rpt_received
                  , QString const& tx_power, QString const& comments
                  , QString const& name, QDateTime const& QSO_date_on, QString const& operator_call
                  , QString const& my_call, QString const& my_grid
                  , QString const& exchange_sent, QString const& exchange_rcvd
                  , QString const& propmode, QString const& satellite
                  , QString const& sat_mode
                  , QString const& freqRx, QByteArray const& ADIF);
  void on_bandComboBox_currentIndexChanged (int index);
  void on_bandComboBox_editTextChanged (QString const& text);
  void on_bandComboBox_activated (int index);
  void on_readFreq_clicked();
  void on_RxFreqSpinBox_valueChanged(int n);
  void on_outAttenuation_valueChanged (int);
  void rigOpen ();
  void handle_transceiver_update (Transceiver::TransceiverState const&);
  void handle_transceiver_failure (QString const& reason);
  void handle_leavingSettings();
  void on_actionAstronomical_data_toggled (bool);
  void on_actionQSYMessage_Creator_triggered();
  void on_actionQSY_Monitor_triggered();
  void alertQSYmessage();
  void on_actionShort_list_of_add_on_prefixes_and_suffixes_triggered();
  void band_changed (Frequency);
  void monitor (bool);
  void end_tuning ();
  void stop_tuning ();
  void stopTuneATU();
  void auto_tx_mode(bool);
  void on_actionMessage_averaging_triggered();
  void on_actionActiveStations_triggered();
  void on_contest_log_action_triggered ();
  void on_fox_log_action_triggered ();
  void on_actionColors_triggered();
  void on_actionInclude_averaging_toggled (bool);
  void on_actionInclude_correlation_toggled (bool);
  void on_actionEnable_AP_DXcall_toggled (bool);
  void on_actionAuto_Clear_Avg_toggled (bool);
  void VHF_features_enabled(bool b);
  void on_sbSubmode_valueChanged(int n);
  void on_cbSendMsg_toggled(bool b);
  void on_cbShMsgs_toggled(bool b);
  void on_cbSWL_toggled(bool b);
  void on_cbTx6_toggled(bool b);
  void on_cbMenus_toggled(bool b);
  void on_cbCQonly_toggled(bool b);
  void on_cbAutoSeq_toggled(bool b);
  void networkError (QString const&);
  void on_ClrAvgButton_clicked();
  void on_actionWSPR_triggered();
  void on_syncSpinBox_valueChanged(int n);
  void on_TxPowerComboBox_currentIndexChanged(int);
  void on_sbTxPercent_valueChanged(int n);
  void on_cbUploadWSPR_Spots_toggled(bool b);
  void WSPR_config(bool b);
  void uploadWSPRSpots (bool direct_post = false, QString const& decode_text = QString {});
  void TxAgain();
  void uploadResponse(QString const& response);
  void on_WSPRfreqSpinBox_valueChanged(int n);
  void on_sbFST4W_RxFreq_valueChanged(int n);
  void on_sbFST4W_FTol_valueChanged(int n);
  void on_pbTxNext_clicked(bool b);
  void on_actionEcho_Graph_triggered();
  void on_actionEcho_triggered();
  void on_actionFast_Graph_triggered();
  void fast_decode_done();
  void on_actionMeasure_reference_spectrum_triggered();
  void on_actionErase_reference_spectrum_triggered();
  void on_actionMeasure_phase_response_triggered();
  void on_sbTR_valueChanged (int);
  void on_sbTR_FST4W_valueChanged (int);
  void on_sbFtol_valueChanged (int);
  void on_cbFast9_clicked(bool b);
  void on_sbCQTxFreq_valueChanged(int n);
  void on_cbCQTx_toggled(bool b);
  void on_actionMSK144_triggered();
  void on_actionFSK441_triggered();
  void on_actionPI4_triggered();
  void fsk441_click (QString const& line);
  void fsk441_autoseq (QString const& line);
  void on_actionQ65_triggered();
  void on_actionFreqCal_triggered();
  void splash_done ();
  void on_measure_check_box_stateChanged (int);
  void on_sbNlist_valueChanged(int n);
  void on_sbNslots_valueChanged(int n);
  void on_sbF_Low_valueChanged(int n);
  void on_sbF_High_valueChanged(int n);
  void chk_FST4_freq_range();
  void on_pbFoxReset_clicked();
  void on_pbFreeText_clicked();
  void FoxReset(QString reason);
  void on_comboBoxHoundSort_activated (int index);
  void not_GA_warning_message ();
  void checkMSK144ContestType();
  void on_pbBestSP_clicked();
  void on_RoundRobin_currentTextChanged(QString text);
  void setTxMsg(int n);
  bool stdCall(QString const& w);
  void remote_configure (QString const& mode, quint32 frequency_tolerance, QString const& submode
                         , bool fast_mode, quint32 tr_period, quint32 rx_df, QString const& dx_call
                         , QString const& dx_grid, bool generate_messages);
  void callSandP2(int nline);
  void refreshHoundQueueDisplay();
  void queueActiveWindowHound2(QString text);
  void update_tx5(const QString &qsy_text);
  void reply_tx5(const QString &qsy_text);
  void setQSYMessageCreatorStatus(const bool &QSYMessageCreatorValue);
  void on_rbFixedTone_toggled(bool b);
  void on_rbEchoMessage_toggled(bool b);
  void on_rbEchoCW_toggled(bool b);
  void on_leEchoMessage_textChanged();

private:
  Q_SIGNAL void initializeAudioOutputStream (QAudioDeviceInfo,
      unsigned channels, unsigned msBuffered) const;
  Q_SIGNAL void stopAudioOutputStream () const;
  Q_SIGNAL void startAudioInputStream (QAudioDeviceInfo const&,
      int framesPerBuffer, AudioDevice * sink,
      unsigned downSampleFactor, AudioDevice::Channel) const;
  Q_SIGNAL void suspendAudioInputStream () const;
  Q_SIGNAL void resumeAudioInputStream () const;
  Q_SIGNAL void startDetector (AudioDevice::Channel) const;
  Q_SIGNAL void FFTSize (unsigned) const;
  Q_SIGNAL void detectorClose () const;
  Q_SIGNAL void finished () const;
  Q_SIGNAL void transmitFrequency (double) const;
  Q_SIGNAL void endTransmitMessage (bool quick = false) const;
  Q_SIGNAL void tune (bool = true) const;
  Q_SIGNAL void sendMessage (QString mode, unsigned symbolsLength,
      double framesPerSymbol, double frequency, double toneSpacing,
      SoundOutput *, AudioDevice::Channel = AudioDevice::Mono,
      bool synchronize = true, bool fastMode = false, double dBSNR = 99.,
                             double TRperiod=60.0) const;   // FT2's 3.75 s; as int it reached the Modulator as Echo's 3
  Q_SIGNAL void outAttenuationChanged (qreal) const;
  Q_SIGNAL void toggleShorthand () const;
  Q_SIGNAL void reset_audio_input_stream (bool report_dropped_frames) const;

private:
  void logChanged();
  void set_mode (QString const& mode);
  void astroUpdate ();
  void updateRadioCwMode (bool leave = false);
  void writeAllTxt(QString message);
  void auto_sequence (DecodedText const& message, unsigned start_tolerance, unsigned stop_tolerance);
  void trim_view (bool b);
  void foxTest();
  void setColorHighlighting();
  void chkFT4();
  bool elide_tx1_not_allowed () const;
  void apply_tx1_state ();   // derive tx1/txb1 enabled state: m_tx1Wanted vs. forced (contest/pileup) state
  void readWidebandDecodes();
  QString activeStationsBand() const;
  void showQ65QsoCount();
  qint64 wideClickDial (qint64 rf_hz, QString const& mode, int target);
  void applyWideClick (QString const& call, qint64 rf_hz, bool even, QString const& grid,
                       QString const& mode, int offset_hz, bool fox, bool start_qso);
  void switchQmapSource(int newId);
  void listQmapSources();
  void attachQmap();   // Decode > Connect WS with WS-MAP/EME65 on / off
  // WS -> WS double-click relay (Decode menu; DL1SUZ)
  void setupWsRelayActions();
  bool attachWsRelay();
  void sendWsRelayClick(QString const& line, Qt::KeyboardModifiers modifiers);
  void pollWsRelay();
  QAction* m_actionWsRelaySend {nullptr};
  QAction* m_actionWsRelayAccept {nullptr};
  QString m_wsRelayLine;   // set while a relayed double-click is replayed
  // Decode > One Tx at a time with other WS instances (TxLink, VK2CMP)
  void setTxLink(bool on);
  QAction* m_actionTxLink {nullptr};
  WsTxLink* m_txLink {nullptr};
  // Decode > Send my dial / Follow the dial of another WS (V follows H, N1AV)
  void setDialLink();
  void pickDialFollow();
  void followDial(QString const& who, quint64 hz);
  QAction* m_actionDialLinkSend {nullptr};
  QAction* m_actionDialLinkFollow {nullptr};
  WsDialLink* m_dialLink {nullptr};
  QString m_dialFollowName;      // sender name, spaces as '_'
  bool m_dialFollowOtherBand {false};
  quint64 m_dialFollowLastHz {0};   // last dial taken from the sender
  void detachQmap();
  void publishDxToQmap();   // reverse channel: DX Call+Grid -> mem_qmap for MAP65/QMAP clients
  void configActiveStations();
  void sfox_tx();
  bool play_DXcall = false;
  bool play_Wanted = false;
  bool inSettings = false;

  QProcessEnvironment const& m_env;
  NetworkAccessManager m_network_manager;
  bool m_valid;
  QSplashScreen * m_splash;
  QString m_revision;
  bool m_multiple;
  MultiSettings * m_multi_settings;
  QPushButton * m_configurations_button;
  QSettings * m_settings;
  QScopedPointer<Ui::MainWindow> ui;

  Configuration m_config;
  LogBook m_logBook;            // must be after Configuration construction
  Cloudlog m_cloudlog;
  WSPRBandHopping m_WSPR_band_hopping;
  bool m_WSPR_tx_next;
  MessageBox m_rigErrorMessageBox;
  QScopedPointer<SampleDownloader> m_sampleDownloader;
  QScopedPointer<EqualizationToolsDialog> m_equalizationToolsDialog;

  QScopedPointer<WideGraph> m_wideGraph;
  QScopedPointer<EchoGraph> m_echoGraph;
  QScopedPointer<FastGraph> m_fastGraph;
  QScopedPointer<LogQSO> m_logDlg;
  QScopedPointer<Astro> m_astroWidget;
  QScopedPointer<QSYMessageCreator> m_QSYMessageCreatorWidget;
  QScopedPointer<QSYMessage> m_QSYMessageWidget;
  QScopedPointer<QSYMonitor> m_qsymonitorWidget;
  QScopedPointer<HelpTextWindow> m_shortcuts;
  QScopedPointer<HelpTextWindow> m_prefixes;
  QScopedPointer<HelpTextWindow> m_mouseCmnds;
  QScopedPointer<MessageAveraging> m_msgAvgWidget;
  QScopedPointer<ActiveStations> m_ActiveStationsWidget;
  QScopedPointer<FoxLogWindow> m_foxLogWindow;
  QScopedPointer<CabrilloLogWindow> m_contestLogWindow;
  QScopedPointer<ColorHighlighting> m_colorHighlighting;
  Transceiver::TransceiverState m_rigState;
  Frequency  m_lastDialFreq;
  QString m_lastBand;
  QString m_lastCallsign;
  Frequency  m_dialFreqRxWSPR;  // best guess at WSPR QRG
  bool m_QSYMessageCreatorValue = false;
  bool m_qsymonitorValue = false;

  Detector * m_detector;
  unsigned m_FFTSize;
  SoundInput * m_soundInput;
  Modulator * m_modulator;
  SoundOutput * m_soundOutput;
  int m_rx_audio_buffer_frames;
  int m_tx_audio_buffer_frames;
  int m_rx_audio_buffer_frames_active {0};  // size the capture stream was last opened with
  bool m_rx_audio_buffer_restart_pending {false};
  int rxAudioBufferFrames () const;
  void startSoundcardInputStream ();
  void applyRxAudioBufferSize ();
  QThread m_audioThread;

  qint64  m_msErase;
  qint64  m_secBandChanged;
  qint64  m_msDecStarted; //ft8md
  qint64  m_freqMoon;
  qint64  m_fullFoxCallTime;
  qint64  m_msEchoTxStart=0;

  Frequency m_freqNominal;
  bool m_rxQsyPending {false};  // setRig during Tx could not move the Rx dial; do it when PTT drops
  // Settling-window echo filter after WS sets a dial (rigEchoStale)
  Frequency m_rigSetHz {0};      // the dial WS sent to the rig (0 = no set pending)
  Frequency m_rigSetOldHz {0};   // the rig's dial before that command: an echo of it is stale
  qint64 m_rigSetMs {0};         // when the command went out (start of the settling window)
  bool rigEchoStale (Frequency rig_hz);
  Frequency m_freqNominalPeriod;
  Frequency m_freqTxNominal;
  quint64 m_msk144basefreq;
  quint64 m_msk144oldfreq;
  quint64  m_mslastTX;   //ft8md
  qint32  m_nlasttx;     //ft8md
  qint32  m_lapmyc;      //ft8md
  Astro::Correction m_astroCorrection;
  bool m_reverse_Doppler;
  bool m_cwRadioActive {false};   // "Own Echo (CW with radio)": Astro DopplerMethod 6
  qint32 m_cwRadioOffsetHz {0};   // dial shift applied at the USB-D <-> CW switch
  QString m_cwRadioPrevMode;      // WS mode to return to when leaving DopplerMethod 6

  double  m_tRemaining;
  double  m_TRperiod;
  double  m_fSpread;
  double  m_s6;
  double  m_fDither;
  double  m_fAudioShift;
  double  m_skedFreq;

  float   m_DTtol;
  float   m_t0;
  float   m_t1;
  float   m_t0Pick;
  float   m_t1Pick;
  float   m_fCPUmskrtd;
  float   m_tEcho=0;

  qint32  m_waterfallAvg;
  qint32  m_ntx;
  bool m_gen_message_is_cq;
  bool m_send_RR73;
  qint32  m_timeout;
  qint32  m_XIT;
  qint32  m_setftx;
  qint32  m_ndepth;
  qint32  m_ncandthin; //ft8md

  //ft8md
  qint32  m_nFT8Cycles;
  qint32  m_nFT8SWLCycles;
  qint32  m_nFT8RXfSens;
  qint32  m_ft8threads;
  qint32  m_ft8Sensitivity;
  qint32  m_ft8DecoderStart;
  qint32  m_nsecBandChanged;
  qint32  m_nFT4depth;
  //ft8md

  qint32  m_qmapSubscribeId {1};
  bool    m_qmapConnected {true};
  bool    m_iHoldQmapClaim {false};
  bool    m_qmapClaimOk {true};
  qint32  m_qmapClaimTimeoutSec {10};

  qint32  m_sec0;
  qint32  m_RxLog;
  qint32  m_nutc0;
  qint32  m_ntr;
  qint32  m_tx;
  quint64  m_mslastMon;
  int     m_addtx;
  quint32 m_delay;
  qint32  m_hsym;
  qint32  m_nsps;
  qint32  m_hsymStop;
  qint32  m_inGain;
  qint32  m_ncw;
  qint32  m_secID;
  qint32  m_idleMinutes;
  qint32  m_nSubMode;
  qint32  m_nclearave;
  qint32  m_minSync;
  qint32  m_dBm;
  qint32  m_nWSPRdecodes;
  qint32  m_k0;
  qint32  m_kdone;
  qint32  m_nPick;
  FrequencyList_v2_101::const_iterator m_frequency_list_fcal_iter;
  qint32  m_nTx73;
  qint32  m_UTCdisk;
  QDateTime    m_UTCdiskDateTime;
  qint32  m_wait;
  qint32  m_isort;
  qint32  m_max_dB;
  qint32  m_nDXped=0;
  qint32  m_nSortedHounds=0;
  qint32  m_nHoundsCalling=0;
  qint32  m_Nlist=12;
  qint32  m_Nslots=5;
  qint32  m_Nslots0=0;
  qint32  m_nFoxMsgTimes[5]={0,0,0,0,0};
  qint32  m_tAutoOn;
  qint32  m_tFoxTx=0;
  qint32  m_tFoxTx0=0;
  qint32  m_maxStrikes=3;      //Max # of repeats: 3 strikes and you're out
  qint32  m_maxFoxWait=3;      //Max wait time for expected Hound replies
  qint32  m_foxCQtime=10;      //CQs at least every 5 minutes
  qint32  m_tFoxTxSinceCQ=999; //Fox Tx cycles since most recent CQ
  qint32  m_nFoxFreq;          //Audio freq at which Hound received a call from Fox
  qint32  m_nSentFoxRrpt=0;    //Serial number for next R+rpt Hound will send to Fox
  qint32  m_kin0=0;
  qint32  m_earlyDecode=41;
  qint32  m_earlyDecode2=47;
  qint32  m_nDecodes=0;
  qint32  m_maxPoints=-1;
  qint32  m_latestDecodeTime=-1;
  qint32  m_points=-99;
  qint32  m_score=0;
  qint32  m_fDop=0;
  qint32  m_echoSec0=0;
  qint32  m_fetched=0;
  qint32  m_position;

  bool    m_btxok;		//True if OK to transmit
  bool    m_diskData;
  bool    m_loopall;
  bool    m_decoderBusy;
  bool    m_txFirst;
  bool    m_auto;
  bool    m_restart;
  bool    m_startAnother;

  // start ft8md
  bool    m_FT8EarlyStart;   
  bool    m_FT8WideDxCallSearch; 
  bool    m_skipTx1;
  bool    m_swl; 
  bool    m_filter;
  bool    m_agcc;
  bool    m_hint;
  bool	  m_multithreadFT8; 
  bool 	  m_houndMode;
  bool    m_commonFT8b;
  bool	  m_manualDecode;   
  bool	  m_modeChanged;   
  bool    m_bMyCallStd;
  bool    m_bHisCallStd;
  bool    m_multInst;
  bool    m_bandChanged;
  bool 	  m_lasthint; 
  // end ft8md

  bool    m_saveDecoded;
  bool    m_saveAll;
  bool    m_widebandDecode;
  bool    m_call3Modified;
  bool    m_dataAvailable;
  bool    m_bDecoded;
  bool    m_noSuffix;
  bool    m_decodedText2;
  bool    m_sentFirst73;
  bool	  m_tci_mod_active;
  bool    m_tci;
  bool    m_tci_audio;
  // Decode-stall watchdog, see checkDecodeStall()
  qint64  m_msLastDataSink {0};
  qint64  m_msLastDecode {0};
  qint64  m_msLastStallFix {0};
  double  m_stallTRperiod {0.0};
  int     m_currentMessageType;
  QString m_currentMessage;
  int     m_lastMessageType;
  QString m_lastMessageSent;
  QString m_tBlankLine;
  bool    m_bShMsgs;
  bool    m_bSWL;
  bool    m_uploadWSPRSpots;
  bool    m_uploading;
  bool    m_grid6;
  bool    m_tuneup;
  bool    m_bTxTime;
  bool    m_rxDone;
  bool    m_bSimplex; // not using split even if it is available
  bool    m_bEchoTxOK;
  bool    m_bTransmittedEcho;
  bool    m_bEchoTxed;
  bool    m_bFastMode;
  bool    m_bFast9;
  bool    m_bFastDecodeCalled;
  bool    m_bDoubleClickAfterCQnnn;
  bool    m_tx1Wanted {true};   // user intent for Tx1 (double-click toggle); survives modes and restarts
  bool    m_bRefSpec;
  bool    m_bClearRefSpec;
  bool    m_bTrain;
  bool    m_bUseRef;
  bool    m_bFastDone;
  bool    m_bAltV;
  bool    m_bNoMoreFiles {false};
  bool    m_bDoubleClicked;
  bool    m_bCallingCQ;
  bool    m_bAutoReply;
  QString m_lastloggedcall; //ft8md
  bool    m_bCheckedContest;
  bool    m_bWarnedSplit=false;
  bool    m_bTUmsg;
  bool    m_bBestSPArmed=false;
  bool    m_bOK_to_chk=false;
  bool    m_bSentReport=false;
  bool    m_qsoLogged=false;
  bool    m_logInitNeeded=false;
  bool    m_discard_decoded_hounds_this_cycle=false;     
   // if something changes, like frequency, discard decoded messages that may be in-flight.

  SpecOp  m_specOp;

  enum
    {
      CALLING,
      REPLYING,
      REPORT,
      ROGER_REPORT,
      ROGERS,
      SIGNOFF
    }
    m_QSOProgress;        //State machine counter

  enum {CALL, GRID, DXCC, MULT};

  int			m_ihsym;
  int			m_nzap;
  int			m_npts8;
  float		m_px;
  float   m_pxmax;
  float		m_df3;
  int			m_iptt0;
  bool		m_btxok0;
  int			m_nsendingsh;
  double	m_onAirFreq0;
  bool		m_first_error;
  // TCI rig failures: quiet reopen loop, see rigFailure() / rigRetryTick()
  QTimer* m_rigRetryTimer = nullptr;
  int     m_rigRetries = 0;
  int     m_rigFailureSeq = 0;
  qint64  m_rigFailureMs = 0;
  void    rigRetryTick ();
  char    m_msg[100][80];
  int     m_fsk441_nsym = 0;        // tones in the current FSK441 Tx message
  struct Fsk441Line {               // one decoded FSK441 line, tokenised
    QString call;                     // most frequent callsign-shaped word (CQ in front counts double)
    int call_votes = 0;               // how often it was seen (with the CQ bonus)
    QStringList calls;                // every callsign-shaped word seen
    QString grid;
    int ping_rpt = 0;                 // the line's own ping class 26..59
    int his_rpt = 0;                  // a report inside the text, with or without R
    bool cq = false, mine = false, report = false, r_report = false, rrrr = false, s73 = false;
  };
  Fsk441Line fsk441_parse (QString const& line) const;
  void fsk441_select_tx (int ntx);
  int fsk441_tones (QString const& message);
  QString m_fsk441_partner;         // Auto Seq: what has been received from him so far
  bool m_fsk441_gotHis = false, m_fsk441_gotMine = false, m_fsk441_gotReport = false,
       m_fsk441_gotR = false, m_fsk441_gotRRRR = false, m_fsk441_done = false;
  void    fsk441_decode (short const * d2, int kdone, int nutc, bool pick, float t0, float t1, int ftol);
  // PI4 (lib/pi4, MSHV port): runs on the single thread of m_pi4_pool, see
  // decode(). The decoder keeps MSHV averaging state in a thread_local
  // instance, so exactly one worker thread must ever touch it.
  void    pi4_decode (short const * d2, int npts, int nutc, int ftol, int nfqso, bool skip,
                      int pad, float dtCorr, int * nmsg = nullptr);
  QThreadPool m_pi4_pool;          // maxThreadCount(1), PI4 worker only
  short   m_pi4_preroll[2*12000];  // last 2 s of the previous period. MSHV's sync lag window
                                   // ends at dtx ~6.6 s; measured: 3 s pre-roll leaves no
                                   // margin for a beacon that starts at :00 (fails at >=3 s),
                                   // 2 s keeps ~3.5 s for beacons starting late
  bool    m_pi4_prerollValid = false;
  qint64  m_pi4_lastSinkMs = 0;
  QAtomicInt m_pi4_clearAvg {0};   // Clear Avg button -> reset the decoder's averaging
  // disk-import rolling state (file seconds, not wall clock):
  std::vector<short> m_pi4_hist;   // last 60 s of the imported file
  double  m_pi4_fileSec = 0.0;     // file time reached by m_pi4_hist
  int     m_pi4_slotDone = -1;     // file second of the last processed slot
  int     m_pi4_slot0 = -1;        // file second of first slot; -1 = derive from import UTC
  bool    m_pi4_diskPrev = false;  // disk decode active last period?
  // File > Open reads only 30 s; in PI4 the whole file is kept and every
  // complete frame in it is decoded (see decode()):
  std::vector<short> m_pi4_file;   // the whole file, 12 kHz
  double  m_pi4_fileSod = -1.0;    // file start, seconds of the day from its name; -1 unknown
  std::vector<short> m_pi4_work;   // copy of m_pi4_file for the PI4 worker
  double  m_pi4_workSod = -1.0;

  // labels in status bar
  QLabel tx_status_label;
  // Latest TX Inhibit state, mirrored here so guiUpdate() can report the
  // physical PTT state rather than the sequencer's intent. See docs/TX_INHIBIT.md.
  bool m_tx_inhibited {false};
  void paint_inhibit_badge ();
  QString m_tx_inhibit_holder;     // station named in the current hold, if any
  bool m_tx_inhibit_warned {false};      // "not reachable" already reported?
  quint16 m_tx_inhibit_warned_port {0};  // port that warning referred to
  QLabel config_label;
  QLabel mode_label;
  QLabel last_tx_label;
  QLabel auto_tx_label;
  QLabel band_hopping_label;
  QLabel ndecodes_label;
  QProgressBar progressBar;
  QLabel watchdog_label;

  QFileSystemWatcher * fsWatcher;

  QFuture<void> m_wav_future;
  QFutureWatcher<void> m_wav_future_watcher;
  QFutureWatcher<void> watcher3;
  QFutureWatcher<QString> m_saveWAVWatcher;

  NonInheritingProcess proc_jt9;
  NonInheritingProcess p1;
  NonInheritingProcess p3;

  QProcess p2;
  QProcess p4;

  WSPRNet *wsprNet;
  EQSL *Eqsl;

  QTimer m_guiTimer;
  QTimer stopWRTimer;               //Wait & Reply
  QTimer stopWCTimer;               //Wait & Call
  QTimer ptt1Timer;                 //StartTx delay
  QTimer ptt0Timer;                 //StopTx delay
  QTimer logQSOTimer;
  QTimer killFileTimer;
  QTimer tuneButtonTimer;
  QTimer uploadTimer;
  QTimer tuneATU_Timer;
  QTimer TxAgainTimer;
  QTimer minuteTimer;
  QTimer splashTimer;
  QTimer p1Timer;

  QString m_path;
  QString m_baseCall;
  QString m_hisCall;
  QString m_hisGrid;
  QString m_appDir;
  QString m_cqStr;
  QString m_palette;
  QString m_dateTime;
  QString m_mode;
  QString m_modeTx;//ft8md
  QString m_fnameWE;            // save path without extension
  QString m_rpt;
  QString m_nextRpt;
  QString m_rptSent;
  QString m_rptRcvd;
  QString m_qsoStart;
  QString m_qsoStop;
  QStringList m_cmndP1;
  QString m_msgSent0;
  QString m_calls;
  QString m_CQtype;
  QString m_opCall;
  QString m_houndCallers;        //Sorted list of Hound callers
  QString m_fm0;
  QString m_fm1;
  QString m_xSent;               //Contest exchange sent
  QString m_xRcvd;               //Contest exchange received
  QString m_currentBand;
  QString m_currentBandPeriod;
  QString m_nextCall;
  QString m_nextGrid;
  QString m_fileDateTime;
  QString m_inQSOwith;
  QString m_BestCQpriority;
  QString m_deCall;
  QString m_deGrid;
  QString m_freeTextMsg;
  QString m_freeTextMsg0;
  // Rows of the Active Stations list, indexed by the clicked row. Was 50
  // (QMAP's Q65 segment holds 50 lines); a 48 kHz FT8/FT4 window keeps well
  // over 100 stations inside the age window, and readWidebandDecodes wrote
  // past the end -- WSJT-X died silently after some minutes (2026-09-09).
  static constexpr int kMaxActiveRows = 1000;
  QString m_ready2call[kMaxActiveRows];
  QString m_callers[50];
  // Q65 Pileup mode: base call of every station decoded -> the Rx period
  // (UTC time / TR period) it was last decoded in. A Q65 transmission carries
  // the copied flag when its DX call was decoded in the period right before it.
  QHash<QString, qint64> m_q65PileupDecodedPeriod;
  qint64 m_q65TxStartMs {0};   // when the current Q65 tones were generated
  int m_q65TxFlag {0};         // flag bit carried by the current Q65 tones
  bool m_q65FlagLate {false};  // the copy was decoded after this Tx started
  // Q65 Pileup mode: callers whose latest decode carried the copied flag ('#')
  QSet<QString> m_q65PileupCopiedCallers;

  QSet<QString> m_pfx;
  QSet<QString> m_sfx;

  struct FoxQSO       //Everything we need to know about QSOs in progress (or recently logged).
  {
    QString grid;       //Hound's declared locator
    QString sent;       //Report sent to Hound
    QString rcvd;       //Report received from Hound
    qint32  ncall;      //Number of times report sent to Hound
    qint32  nRR73;      //Number of times RR73 sent to Hound
    qint32  tFoxRrpt;   //m_tFoxTx (Fox Tx cycle counter) when R+rpt was received from Hound
    qint32  tFoxTxRR73; //m_tFoxTx when RR73 was sent to Hound
  };

  QMap<QString,FoxQSO> m_foxQSO;       //Key = HoundCall, value = parameters for QSO in progress
  QMap<QString,QString> m_loggedByFox; //Key = HoundCall, value = logged band
  QMap<QString,qint32> m_annotated_callsigns;  //Key = HoundCall, value = provided by api call

  struct FixupQSO       //Info for fixing Fox's log from file "FoxQSO.txt"
  {
    QString grid;       //Hound's declared locator
    QString sent;       //Report sent to Hound
    QString rcvd;       //Report received from Hound
    QDateTime QSO_time;
  };
  QMap<QString,FixupQSO> m_fixupQSO;       //Key = HoundCall, value = info for QSO in progress

  struct ActiveCall
  {
    QString grid4;
    QString bands;
    qint32 az;
    qint32 points;
  };
  QMap<QString,ActiveCall> m_activeCall;   //Key = callsign, value = grid4, az, points for ARRL_DIGI

  struct EMECall
  {
    QString grid4;
    double frx;
    double fsked;
    qint32 nsnr;
    qint32 t;
    bool worked;
    bool ready2call;
    QString submode;
    qint64 dial_hz {0};    // EME65 rows: WS's dial for the station, exact
  };
  QMap<QString,EMECall> m_EMECall;


  struct RecentCall
  {
    qint64 dialFreq;
    qint32 audioFreq;
    qint32 snr;
    qint32 decodeTime;
    bool   txEven;
    bool   ready2call;
  };
  QMap<QString,RecentCall> m_recentCall;   //Key = callsign, value = snr, dialFreq, audioFreq, decodeTime
  struct ARRL_logged
  {
    QDateTime time;
    QString band;
    qint32 points;
  };
  QList<ARRL_logged> m_arrl_log;

  QQueue<QString> m_houndQueue;        //Selected Hounds available for starting a QSO
  QQueue<QString> m_foxQSOinProgress;  //QSOs in progress: Fox has sent a report
  QQueue<qint64>  m_foxRateQueue;

  QDateTime m_dateTimeQSOOn;
  QDateTime m_dateTimeLastTX;
  QDateTime m_dateTimeSentTx3;
  QDateTime m_dateTimeRcvdRR73;
  QDateTime m_dateTimeBestSP;
  QDateTime m_dateTimeSeqStart;        //Nominal start time of Rx sequence about to be decoded

  QSharedMemory *mem_jt9;
  QString m_QSOText;
  unsigned m_downSampleFactor;
  QThread::Priority m_audioThreadPriority;
  bool m_bandEdited;
  bool m_splitMode;
  bool m_monitoring=false;
  bool m_echoRunning=false;
  bool m_tx_when_ready;
  bool m_transmitting;
  bool m_tune;
  bool m_tx_watchdog;           // true when watchdog triggered
  bool m_block_pwr_tooltip;
  bool m_PwrBandSetOK;
  bool m_bDisplayedOnce;
  Frequency m_lastMonitoredFrequency;
  double m_toneSpacing;
  int m_firstDecode;
  QProgressDialog m_optimizingProgress;
  QTimer m_heartbeat;
  MessageClient * m_messageClient;
  PSKReporter m_psk_Reporter;
  Conversational::CallsignReporter m_conversationalReporter;
  Conversational::CallerTracker m_conversationalCallers;   // fills an empty DX Call
  bool m_conversationalReportingSuppressed {false};
  QNetworkAccessManager * m_livecqNAM = nullptr;  //liveCQ uploads (lazily created)
  QHash<QString, qint64> m_livecqSent;  //liveCQ floor: callsign -> last TR period uploaded
  QSet<QString> m_livecqHeardBy;  //liveCQ: stations that decoded MY call in the aging window
  QSet<QString> m_livecqHeardByRf;  //liveCQ: stations whose "#" flag to me others decoded
  QHash<QString, qint64> m_q65FlagHeardMe;  //Q65 "#" to me decoded here: sender -> Rx period
  QSet<QString> m_heardMeRf;        //stations shown as having copied me, proven by "#"
  QTimer m_livecqQueryTimer;      //liveCQ: single-shot, re-armed by armLiveCQPoll()
  DisplayManual m_manual;
  QHash<QString, QVariant> m_pwrBandTxMemory; // Remembers power level by band
  QHash<QString, QVariant> m_pwrBandTuneMemory; // Remembers power level by band for tuning
  QByteArray m_geometryNoControls;
  QVector<double> m_phaseEqCoefficients;
  bool m_block_udp_status_updates;
  bool m_useDarkStyle;

  //---------------------------------------------------- private functions
  void readSettings();
  void set_application_font (QFont const&);
  void setDecodedTextFont (QFont const&);
  void writeSettings();
  void createStatusBar();
  void update_inhibit_status ();
  void updateStatusBar();
  void genStdMsgs(QString rpt, bool unconditional = false);
  void genCQMsg();
  void clearDX ();
  void lookup();
  void ba2msg(QByteArray ba, char* message);
  void msgtype(QString t, QLineEdit* tx);
  void stub();
  void statusChanged();
  void fixStop();
  void checkDecodeStall();
  bool shortList(QString callsign) const;
  void transmit (double snr = 99.);
  void rigFailure (QString const& reason);
  void pskSetLocal ();
  void pskPost(DecodedText const& decodedtext);
  void liveCQPost(DecodedText const& decodedtext);  //liveCQ pile-up upload
  void updateLiveCQHeardBy();  //liveCQ: poll who decoded me, mark green checks
  Q_SIGNAL void dxRespondedToMe (QString const& call);   // View > Heard by: "responding"
  Q_SIGNAL void qsoLoggedWith (QString const& call);     // View > Heard by: done with this DX
  void armLiveCQPoll();        //liveCQ: schedule the next poll on the period grid
  void displayDialFrequency ();
  void transmitDisplay (bool);
  // dedupe=true only on the two decode-ARRIVAL paths (see processMessage).
  void processMessage(DecodedText const& message, Qt::KeyboardModifiers = Qt::NoModifier,
                      bool dedupe = false);
  void replyToCQ (QTime, qint32 snr, float delta_time, quint32 delta_frequency, QString const& mode, QString const& message_text, bool low_confidence, quint8 modifiers);
  void locationChange(QString const& location);
  void replayDecodes ();
  void postDecode (bool is_new, QString const& message);
  void postWSPRDecode (bool is_new, QStringList message_parts);
  void enable_DXCC_entity (bool on);
  void switch_mode (Mode);
  void WSPR_scheduling ();
  void freqCalStep();
  void setRig (Frequency = 0);  // zero frequency means no change
  void WSPR_history(Frequency dialFreq, int ndecodes);
  QString beacon_start_time (int n = 0);
  QString WSPR_message();
  void fast_config(bool b);
  void CQTxFreq();
  void useNextCall();
  void abortQSO();
  void updateRate();
  void write_all(QString txRx, QString message, QDateTime const& rxTime = QDateTime {});
  bool isWorked(int itype, QString key, float fMHz=0, QString="");

  QString save_wave_file (QString const& name
                          , short const * data
                          , int samples
                          , QString const& my_callsign
                          , QString const& my_grid
                          , QString const& mode
                          , qint32 sub_mode
                          , Frequency frequency
                          , QString const& his_call
                          , QString const& his_grid) const;
  void hound_reply ();
  QString sortHoundCalls(QString t, int isort, int max_dB);
  void rm_tb4(QString houndCall);
  void read_wav_file (QString const& fname);
  void decodeDone ();
  bool subProcessFailed (QProcess *, int exit_code, QProcess::ExitStatus);
  void subProcessError (QProcess *, QProcess::ProcessError);
  void statusUpdate () const;
  void update_watchdog_label ();
  void invalidate_frequencies_filter ();
  void on_the_minute ();
  void add_child_to_event_filter (QObject *);
  void remove_child_from_event_filter (QObject *);
  void setup_status_bar (bool vhf);
  void tx_watchdog (bool triggered);
  qint64  nWidgets(QString t);
  void displayWidgets(qint64 n);
  QChar current_submode () const; // returns QChar {0} if submode is not appropriate
  void write_transmit_entry (QString const& file_name);
  void selectHound(QString t, bool bTopQueue);
  void removeHoundFromCallingList(QString callsign);
  void houndCallers();
  void updateFoxQSOsInProgressDisplay();
  void foxQueueTopCallCommand();
  void foxRxSequencer(QString msg, QString houndCall, QString rptRcvd);
  void foxTxSequencer();
  void foxGenWaveform(int i,QString fm);
  void writeFoxQSO (QString const& msg);
  void update_foxLogWindow_rate();
  void to_jt9(qint32 n, qint32 istart, qint32 idone);
  bool is77BitMode () const;
  QString getTransmittedSymbols() const;
  void cease_auto_Tx_after_QSO ();
  Q_SLOT void ARRL_Digi_Display();
  void ARRL_Digi_Update(DecodedText dt);
  void activeWorked(QString call, QString band);
  void refreshPileupList();
  int q65Nsps() const;
  int q65PileupTxFlag() const;
  qint64 q65RxPeriod(DecodedText const& decodedtext) const;
  void updateHeardMeRf();
  void genQ65Tx(char* message, char* msgsent, int iflag);
  QString userAgent();
  void handleVerifyMsg(int status, QDateTime ts, QString callsign, QString code, unsigned int hz, QString const &response);
  void writeFoxTxMsgs();
#ifdef FOX_OTP
  QString foxOTPcode();
#endif

  // JTTY, K1JT's keyboard mode from WSJT-X 3.2 -- see mainwindow_jtty.cpp.
public:
  enum class JttyTxRejectReason
  {
    Empty,
    EncodingFailed,
    QueueFull,
    BackendRejected,
    Aborted,
    NotAvailable
  };
  Q_ENUM(JttyTxRejectReason)

#ifdef WIN32
  void initMMTTY(quint16 port);
  MMTTYIF *getMmttyIf() const;
#endif
  void set_mode_from_command_line(const QString& mode, bool lock_mode = false);

  // JTTY text submission is asynchronous. The returned request id is completed
  // by jttyTextAccepted/jttyTextRejected, then by jttyTextCompleted once the
  // session carrying it has drained.
  qint64 submitJttyText(QString message);
  void updateJttyDecodeHeadings();
  int jttySnrForSelectedWord(QString const& word, bool leftPane) const;
  int jttyStreamColorIndex(float frequency);
  int jttyRxColorIndex();
  int jttyLineColorIndex(int& stored, float frequency, bool live);
  static constexpr int jttyHitDx {1};       // insertJttyDisplayLine(): DX Call or DX Grid in the line
  static constexpr int jttyHitMyCall {2};   // insertJttyDisplayLine(): My Call in the line
  int insertJttyDisplayLine(QTextCursor& cursor, QString const& display,
                            int colorIndex, bool isCQ,
                            QFont const& font, QColor const& defaultFg);
  QString jttyDxAlertKey() const;        // DX Call + DX Grid the alert looks for
  bool playJttyAlert(bool myCall);       // MyCall.wav / DXcall.wav, each at most every 10 s
  QString m_jttyDxAlertKey;              // key of the last All Decodes render
  qint64 m_jttyDxAlertMs {0};
  qint64 m_jttyMyCallAlertMs {0};
  void reportConversationalCalls(QString const& mode, QVector<Conversational::DecodedMessage> const& messages);
  void feedConversationalCallLabels(QString const& mode, QVector<Conversational::DecodedMessage> const& messages);
  void fillDxCallWithCaller(Conversational::Observation const& obs);

  Q_SIGNAL void jttyTextAccepted(qint64 requestId) const;
  Q_SIGNAL void jttyTextRejected(qint64 requestId, JttyTxRejectReason reason) const;
  Q_SIGNAL void jttyTextCompleted(qint64 requestId) const;
  Q_SIGNAL void jttySessionDrained(qint64 sessionId) const;

private:
  Q_SIGNAL void startJttyStream (TxEvidence::TxRequest, SoundOutput *);
  Q_SIGNAL void endJttyStream () const;

  void setupJtty();
  void readJttySettings();
  void writeJttySettings();
  QString jttyAllTxtMessage(QString const& message) const;
  void finishJttyDecodeUi();
  Q_SLOT void on_actionJTTY_triggered();
  Q_SLOT void on_actionRTTY_triggered();
  Q_SLOT void on_actionPSK31_triggered();
  Q_SLOT void on_actionCW_triggered();
  // JTTY, RTTY, PSK31 and CW share the keyboard-mode controls, decode panes and buffer handling
  bool conversationalMode() const {return m_mode == "JTTY" || m_mode == "RTTY" || m_mode == "PSK31" || m_mode == "CW";}
  Q_SLOT void on_cbIncludeTime_toggled(bool b);
  Q_SLOT void on_comboBoxJttyStyle_currentIndexChanged(int index);
  Q_SLOT void on_comboBoxSubmode_currentIndexChanged(int index);
  Q_SLOT void on_comboBoxDecoder_currentIndexChanged(int index);
  void updateCwDecoderBox();
  Q_SLOT void on_cbNF_toggled(bool on);
  Q_SLOT void on_sbSquelch_valueChanged(int val);
  void updateConversationalSubmodeControls();
  Q_SLOT void on_RxFreqSpinBox_2_valueChanged(int n);
  Q_SLOT void on_TxFreqSpinBox_2_valueChanged(int n);
  Q_SLOT void on_sbFtol_2_valueChanged (int n);
  Q_SLOT void on_pbR2T_2_clicked();
  Q_SLOT void on_pbT2R_2_clicked();
  Q_SLOT void on_pbSendMessage_clicked();
  Q_SLOT void on_Tx_Message_returnPressed();
  Q_SLOT void on_pbF1_clicked();
  Q_SLOT void on_pbF2_clicked();
  Q_SLOT void on_pbF3_clicked();
  Q_SLOT void on_pbF4_clicked();
  Q_SLOT void on_pbF5_clicked();
  Q_SLOT void on_pbF6_clicked();
  Q_SLOT void on_pbF7_clicked();
  Q_SLOT void on_pbF8_clicked();
  void jttyDecodeAgainAt(float secondsAgo);
  void jtty_tx(QString message);
  void submitJttyDraft(QString message);
#ifdef WIN32
  void logText(const QString &text);
  void handleMmttyTxString(QString message);
  void handleMmttyStartTx();
  void handleMmttyStopTx();
  void handleMmttyAbortTx();
  void handleMmttyJttyAccepted(qint64 requestId);
  void handleMmttyJttyRejected(qint64 requestId, JttyTxRejectReason reason);
  void handleMmttyJttyCompleted(qint64 requestId);
  void handleMmttyJttySessionDrained(qint64 sessionId);
  void completeMmttyJttyOutput(bool drained = false);
  void startPendingMmttyJttyTx();
  QString jttyRejectReasonText(JttyTxRejectReason reason) const;
#endif
  void execute_jtty_tx(qint64 requestId, QString message);
  void execute_jtty_tones(qint64 requestId, QString const& message,
                          int const itone[], int nsym);
  void execute_rtty_tx(qint64 requestId, QString message);
  void execute_psk_tx(qint64 requestId, QString message, bool isFinal = true);
  bool enqueuePskTxChunk(bool first, bool useTciAudio);
  void feedPskTxChunk();
  void updatePskBrowserDecoder();
  bool psk_decode(int k, int istart0 = -1, int istop = -1);
  void execute_cw_tx(qint64 requestId, QString message, bool isFinal = true);
  bool enqueueCwTxChunk(bool first, bool useTciAudio);
  void feedCwTxChunk();
  bool cw_decode(int k, int istart0 = -1, int istop = -1);
  void cwDecodeRecording(int start, int stop, bool newSession);
  int jttyWpmForSelectedWord(QString const& word, bool leftPane) const;
  // 48 kHz transmit audio of a JTTY or RTTY message into the shared queue
  // (sound card or TCI PCM); m_nsym_jtty must already describe its length.
  void enqueueJttyPcm(qint64 requestId, QString const& message, QVector<qint16> const& samples);
  void advanceJttyTxQueueEpoch();
  qint64 jttyTxCommittedSamples() const;
  void completeJttyTxEnqueue(qint64 requestId, QString const& message,
                             TxAudioQueueProgress progress, bool newSession,
                             bool useTciAudio);
  void recordAcceptedJttyTextRequest(qint64 requestId, qint64 endSample);
  QVector<qint64> takeCompletedJttyTextRequests(TxAudioQueueEpoch epoch,
                                                qint64 totalAtDrain);
  void clearAcceptedJttyTextRequests(TxAudioQueueEpoch epoch);
  void handleJttyContestSerial(QString const& message);
  void abort_jtty_tx();
  void interruptJttyTx();
  void rejectPendingJttyTciMessages(JttyTxRejectReason reason);
  void onJttyBackendDrained(TxAudioQueueDrainState drain);
  void onJttyBackendEnqueueAccepted(qint64 enqueueId, qint64 sampleCount,
                                    TxAudioQueueProgress progress);
  void onJttyBackendEnqueueFailed(TxAudioQueueEpoch epoch, qint64 enqueueId);
  void handleJttyTxWatchdog();
  void resetJttyTxState();
  void startJttyTxWatchdog(int durationMs);
  void jtty_save_wav();
  bool jtty_key_struck(QKeyEvent * e);
  bool sendJttyFunctionKey(int index);
  bool jtty_decode(int k, int istart0 = -1, int istop = -1);
  void renderJttyAllFreqLines();
  void renderJttyQsoLines();
  void jtty_again();
  void flushJttyDecodeLines();
  QString jtty_msg_expand(QString msg);


#ifdef WIN32
  MMTTYIF * m_mmttyif {nullptr};
#endif
  bool m_modeLocked {false};
  QScopedPointer<TxAudioQueue> m_jttyTxQueue {new TxAudioQueue};
  JttyTxStream * m_jttyTxStream {new JttyTxStream {*m_jttyTxQueue}};
  qint32 m_nsym_jtty {0};
  QTimer m_jttyTxWatchdog;
  bool m_jttyTxActive {false};
  bool m_jttyTxUsesTciAudio {false};
  TxAudioQueueEpoch m_jttyTxQueueEpoch {};
  TxAudioQueueProgress m_jttyTxQueueProgress {};
  struct PendingJttyTciMessage
  {
    TxAudioQueueEpoch epoch;
    qint64 enqueueId;
    qint64 requestId;
    qint64 sampleCount;
    QString message;
    bool newSession;
  };
  QVector<PendingJttyTciMessage> m_pendingJttyTciMessages;
  struct AcceptedJttyTxRequest
  {
    TxAudioQueueEpoch epoch;
    qint64 requestId;
    qint64 endSample;
  };
  QVector<AcceptedJttyTxRequest> m_acceptedJttyTxRequests;
  JttyDraftAcceptanceTracker m_jttyDraftAcceptanceTracker;
  qint64 m_jttyTxRequestId {0};
  int m_jttyMessageStyle {0};            // Jtty::MessageStyle of the F1-F8 set shown
  int jttyGridLength() const;
  int m_jttyHisCallSnr = -10;            // SNR of the decode picked as DX call, for %R; reset when the DX call changes
  qint64 m_jttyTciEnqueueId {0};
  struct JttyQsoLine
  {
    qint64 messageId {0};
    float frequency {0.f};
    QString text;
    float sequenceStart {0.f};
    QDateTime messageStartUtc;
    int snr {-10};
    int colorIndex {-1};
  };
  QVector<JttyQsoLine> m_jttyQsoLines;
  QTextBlock m_jttyQsoGroupStart;
  QTextBlock m_jttyQsoGroupEnd;
  int m_jttyQsoGroupEndPosition {-1};
  bool m_jttyQsoRenderedLowerCase {false};
  bool m_jttyQsoRenderedIncludeTime {false};
  bool jttyLowerCase () const;         // Lower case checked and shown (JTTY, RTTY, PSK)
  QString jttyCaseForMode (QString t) const;   // PSK as typed, the other modes upper case
  struct JttyDecodeLine
  {
    qint64 messageId {0};
    float frequency {0.f};
    QString text;
    float sequenceStart {0.f};
    QDateTime messageStartUtc;
    bool complete {false};
    bool written {false};
    int snr {-10};                       // of the message's first frame
    QDateTime allTxtTime;                // message start, for ALL.TXT
    int colorIndex {-1};
    QString dxAlertKey;                  // DX Call/Grid this line already alerted for
    bool myCallAlerted {false};          // this line already played the My Call alert
  };
  QVector<JttyDecodeLine> m_jttyAllFreqLines;
  QHash<int, int> m_jttyStreamColorByBucket;
  QHash<int, quint64> m_jttyStreamLastUsed;
  quint64 m_jttyStreamColorClock {0};
  QString m_rttySubmode {"RTTY-45"};
  double m_rttyBaud {45.4545};
  double m_rttyShift {170.0};
  int m_rttySquelch {0};
  QString m_pskSubmode {"PSK31"};
  double m_pskBaud {31.25};
  bool m_pskQpsk {false};
  bool m_pskReverse {false};
  int m_pskSquelch {5};
  int m_jttyFtol {20};    // F Tol of the JTTY window, kept per mode
  int m_rttyFtol {50};
  int m_pskFtol {20};
  int& conversationalFtol ();
  QString m_cwSubmode {"CW-20"};
  int m_cwWpm {20};
  bool m_cwReverse {false};
  int m_cwSquelch {-20};   // Cw::Decoder::squelchOff: Off
  QString m_cwRxDecoder {QStringLiteral("DeepCW")};   // "DeepCW" or "GT"
  QHash<qint64, int> m_cwWpmByMessageId;
  std::shared_ptr<Rtty::Decoder> m_rttyDecoder;   // made in setupJtty (the deleter comes with it)
  std::shared_ptr<Rtty::RttyModem> m_rttyTxModem; // RTTY transmit (WA4YA's lib/rtty modulator), ditto
  std::unique_ptr<Psk::PskModem> m_pskTxModem;
  std::shared_ptr<Psk::Decoder> m_pskDecoder;
  std::shared_ptr<Cw::CwModem> m_cwTxModem;
  std::shared_ptr<Cw::Decoder> m_cwDecoder;
  bool m_cwTxStreaming {false};
  TxAudioQueueEpoch m_cwTxStreamEpoch {};
  qint64 m_cwTxStreamRequestId {0};
  qint64 m_cwTxStreamTotal {0};
  QString m_cwTxStreamMessage;
  bool m_cwTxStreamNewSession {false};
  std::vector<float> m_cwTxChunkBuffer;
  QTimer* m_cwTxFeedTimer {nullptr};
  int m_lastPskK = -1;
  bool m_pskForceReset {false};
  bool m_cwForceReset {false};
  int m_cwRecordStart {-1};   // >= 0: cw_decode decodes [start, m_cwRecordStop) in one go
  int m_cwRecordStop {0};
  bool m_cwRecordBusy {false};   // a recording is being decoded: live CW decodes wait
  bool m_rttyForceReset {false};         // next RTTY session starts the decoder afresh (mode switch, Decode again)
  bool m_pskTxStreaming {false};
  TxAudioQueueEpoch m_pskTxStreamEpoch {};
  qint64 m_pskTxStreamRequestId {0};
  qint64 m_pskTxStreamTotal {0};
  qint64 m_pskTxPendingOffset {0};
  QString m_pskTxStreamMessage;
  bool m_pskTxStreamNewSession {false};
  QVector<qint16> m_pskTxPendingSamples;
  QTimer* m_pskTxFeedTimer {nullptr};
  int m_jttyLastAllFreqsK = -1;          // detects a restarted decode (new WAV, or "decode again")
  qint32 m_jttyLastSavedWavK0 = -1;      // m_k0 at last JTTY WAV save; skips saving unchanged audio again
  qint64 m_jttyLastSavedPeriod = -1;     // period (by the clock) of the last end-of-period WAV save
  QTextBlock m_jttyAllFreqsGroupStart;   // start of decodedTextBrowser's currently-growing group
#ifdef WIN32
  Jtty::N1mmOutput m_mmttyJttyOutput;
#endif
};

extern int killbyname(const char* progName);
extern void getDev(int* numDevices,char hostAPI_DeviceName[][50],
                   int minChan[], int maxChan[],
                   int minSpeed[], int maxSpeed[]);
extern int next_tx_state(int pctx);

#endif // MAINWINDOW_H
