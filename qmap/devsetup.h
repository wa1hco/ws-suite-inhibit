#ifndef DEVSETUP_H
#define DEVSETUP_H

#include <QDialog>
#include <QColor>

class QUdpSocket;
#include "ui_devsetup.h"

class DevSetup : public QDialog
{
  Q_OBJECT
public:
  DevSetup(QWidget *parent=0);
  ~DevSetup();

  void initDlg();
  qint32  m_fCal;
  qint32  m_udpPort;
  qint32  m_astroFont;
  qint32  m_dB;
  // 0 = "auto" (detect via Linrad TCP handshake at startup),
  // any positive value = forced rate in Hz (overrides auto).
  // Persisted as qmap.ini [Linrad]/sample_rate_mode = "auto" | "<hz>".
  qint32  m_sampleRateModeOrZero;
  // Linrad endpoint: host (UDP+TCP) and TCP parameter-server port.
  // Persisted as qmap.ini [Linrad]/host and [Linrad]/tcp_port. UDP
  // data port is m_udpPort above ([Common]/UDPport). Restart QMAP to
  // apply changes — main.cpp's startup probe and WideGraph's late-
  // probe both read these from the file at construction time.
  QString m_linradHost;
  qint32  m_linradTcpPort;

  double  m_fAdd;
  double  m_TxOffset;

  bool    m_network;
  bool    m_restartSoundIn;

  int     m_myCallColor;
  // Settings > Colors tab, [Colors] in wsmap.ini. m_colorMyCall paints the
  // my-call rows when m_myCallColor == 4 ("custom").
  QColor  m_colorMyCall;
  QColor  m_colorDxCall;
  QColor  m_colorBandFox;
  QColor  m_colorBandCq;
  QColor  m_colorBandOther;
  QColor  m_decodeBg;      // scheme: decode window base color
  QColor  m_decodeText;    // scheme: decode window text color
  QString m_colorScheme {"Custom"};   // active scheme; saved as [Colors] scheme=

  QString m_myCall;
  QString m_myGrid;
  QString m_saveDir;
  QString m_azelDir;

  // LiveCQ destinations are independent: any combination of Official /
  // N6NU / Custom may be enabled and each CQ decode fans out to all of
  // them. Custom is inert while m_otherUrl is empty.
  QString m_otherUrl;      //liveCQ
  bool m_livecqEnabled;    //liveCQ master switch
  bool m_spotPSK = false;  // spot own decodes to PSK Reporter
  bool m_spotPSKTcpIp = false;  // ... over TCP/IP instead of UDP
  bool m_livecqOfficial;   //liveCQ -> w3sz.com
  QString m_livecqW3szAppId;  //liveCQ program name reported to w3sz.com
  bool m_livecqN6NU;       //liveCQ -> livecq.n6nu.org
  bool m_livecqCustom;     //liveCQ -> m_otherUrl

  // Multi-instance identity (qmap/MULTI_INSTANCE_DESIGN.md Phase 1).
  qint32  m_instanceId;   // 1-4
  QString m_configName;
  // SDR setup tab: where the IQ comes from. "network" = SDR bridge / Linrad
  // over UDP (as before); "flex" = the built-in FlexRadio input, attached to
  // SmartSDR on the radio at m_flexHost. Persisted in [Radio]; restart to apply.
  QString m_iqInput {"network"};
  QString m_flexHost;
  qint32  m_flexRate {192000};
  QString m_flexPan {"follow"};        // "follow" SmartSDR's panadapter, or "own"
  QString m_flexCentres;               // own: manual centres, "20m=14.150;6m=50.250"
  QString m_flexSlice;                 // slice to follow, "" = the TX slice, else "A".."H"
  QString m_agHost;                    // Antenna Genius "host[:port]", "" = none
  QString m_rtlSerial;                 // "rtl": the dongle's USB serial, "" = the first one
  qint32  m_rtlGain {-1};              // tenths of a dB, -1 = AGC
  bool    m_rtlDirect {true};          // HF direct sampling below 25 MHz, automatic
  double  m_rtlPpm {0.0};              // frequency correction, + = shows stations too low
  QString m_playSerial;                // "sdrplay": the RSP's serial, "" = the first one
  bool    m_playAgc {false};           // the API's IF AGC (off: it pumps the floor every FT8 period)
  qint32  m_playGr {40};               // IF gain reduction (dB) while the AGC is off
  qint32  m_playLna {2};               // LNA state (2: gain sweep 2026-10-14)
  double  m_playPpm {0.0};             // frequency correction, + = shows stations too low
  qint64  m_sdrDialHz {0};             // RTL-SDR / SDRplay: the dial the window is placed for
  bool    m_sdrFollowWs {true};        // ... moved by WS's dial while this is set
  bool    m_focusSdrFreq {false};      // open on the SDR tab's Frequency field
  double  m_xvtrIf {0.0};              // transverter IF (MHz) the Fadd per band is filled from
  QString m_xvtrFadd;                  // ticked bands, "144=116;432=404" (xvtrbands.h)

public slots:
  void accept();

private:
  void applyColorPreset(QString const& name);
  void addFlexRadio(const QString& ip, const QString& label, bool followOk,
                    const QString& reason, bool ownOk);
  void updateFlexRadios();             // gray out by the panadapter choice
  void fillFlexBands();                // the band table, for the chosen rate
  void fillXvtr(bool onlyEmpty);       // Fadd = band start - IF on the ticked bands
  QUdpSocket* m_discovery {nullptr};   // FlexRadio discovery broadcasts (UDP 4992)
  int r,g,b,r0,g0,b0,r1,g1,b1,r2,g2,b2,r3,g3,b3;
  Ui::DialogSndCard ui;
};

#endif // DEVSETUP_H
