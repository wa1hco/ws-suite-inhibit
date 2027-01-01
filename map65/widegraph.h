#ifndef WIDEGRAPH_H
#define WIDEGRAPH_H

#include <QDialog>
#include <QList>
#include <QString>
#include <QTimer>

#include "decode_label.h"

namespace Ui {
  class WideGraph;
}

class WideGraph : public QDialog
{
  Q_OBJECT

public:
  explicit WideGraph (QString const& settings_filename, QWidget * parent = nullptr);
  ~WideGraph();

  void   dataSink2(float s[], int nkhz, int ihsym, int ndiskdata,
                   uchar lstrong[]);
  int    QSOfreq();
  int    nSpan();
  int    nStartFreq();
  float  fSpan();
  void   saveSettings();
  void   setDF(int n);
  int    DF();
  int    Tol();
  void   setTol(int n);
  void   setFcal(int n);
  void   setPalette(QString palette);
  void   setMode65(int n);
  // Past-period decode: forward the View-menu toggle to CPlotter.
  void   setPastEnabled(bool b);
  void   setPeriod(int n);
  void   setDecodeFinished();
  double fGreen();
  void   rx570();
  void   tx570();
  void   updateFreqLabel();
  void   enableSetRxHardware(bool b);
  void   setFreqSpanLimits(int min, int max);
  void   updateSpanFromSpinbox(); 


  // Decoded-callsign overlay (N6NU 2026-05-12, port of QMAP feature).
  // mainwindow calls addDecodeLabel for each decoded line (after
  // parsing the freq + sender callsign out of the "!"-prefix line);
  // the list ages out after m_decodeLabelPeriods ? TR period of no
  // refresh and gets pushed to the plotter for rendering.
  // mode_reliable=false: caller has no authoritative mode (e.g. "&"
  // bandmap line, where display.f90 writes no cmode). On dedup, the
  // existing label's is_jt65 is preserved. For brand-new labels the
  // caller's is_jt65 is used as a best-guess seed.
  // freq_reliable=false: caller only has integer-kHz precision (e.g.
  // "&" bandmap line — cfreq0 is 3 chars, no ndf). On dedup, the
  // existing label's freq_khz is preserved so a precise "!" tick
  // is not stomped by a later imprecise "&" refresh.
  void   addDecodeLabel(double freq_khz, const QString& callsign,
                        bool is_jt65, bool mode_reliable = true,
                        bool freq_reliable = true,
                        bool is_cq = false, bool cq_reliable = false,
                        bool is_active = false,
                        const QString& grid = QString());
  void   clearDecodeLabels();
  // Immediately re-derives which label (if any) is the active DX Call
  // highlight. Call whenever dxCallEntry's text changes.
  void   updateActiveCallsign(const QString& call);
  bool   decodeLabelsEnabled() const { return m_decodeLabelsEnabled; }
  void   setDecodeLabelsEnabled(bool on);
  // Overlay transparency. View menu offers None=255 / Medium=200 /
  // High=175; persisted in [WideGraph]/decode_label_alpha.
  int    decodeLabelAlpha() const { return m_decodeLabelAlpha; }
  void   setDecodeLabelAlpha(int alpha);

  // Overlay font size. View menu offers Small=7 / Normal=8 (default) /
  // Medium=10 / Large=12; persisted in [WideGraph]/decode_label_font_size.
  DecodeLabelFontSize decodeLabelFontSize() const { return m_decodeFontSize; }
  void   setDecodeLabelFontSize(DecodeLabelFontSize sz);

  // Overlay anchor position. View menu offers Top (legacy) and Bottom
  // (above divider); persisted in [WideGraph]/decode_label_position.
  DecodeLabelPosition decodeLabelPosition() const { return m_decodeLabelPosition; }
  void   setDecodeLabelPosition(DecodeLabelPosition p);

  qint32 m_qsoFreq;

signals:
  void freezeDecode2(int n);
  void waterfallDoubleClicked(bool lower, double freq_khz);   // relayed from CPlotter
  // The center frequency field was edited (MHz): the built-in FlexRadio
  // input moves its receivers there.
  void centerFreqEdited(double mhz);
  void f11f12(int n);
  // Mirror toggle: WideGraph row checkbox ? MainWindow View menu.
  void   decodeLabelsEnabledChanged(bool on);
  // Click-to-work: relayed up from CPlotter::callsignClicked. MainWindow
  // connects this to handleCallsignClick.
  void   callsignClicked(const QString& call, double freq_khz, bool is_jt65, const QString& grid, bool start_qso);
  // Past-period decode: relayed up from CPlotter::pastPeriodClicked.
  void   pastPeriodClicked(const QString& tag);

public slots:
  void wideFreezeDecode(int n);
  void initIQplus();

private slots:
  void ageDecodeLabels();

protected:
  virtual void keyPressEvent( QKeyEvent *e );
  // View: zoom and pan the wideband waterfall, as in WS-MAP. The picture
  // only -- the decode window stays what Span and Offset say.
  void zoomView(double x_frac, int steps);
  void panView(double delta_khz);
  void resetView();
  void applyView();
public:
  // The built-in FlexRadio with panadapters of its own: the center frequency
  // field is its dial, editable without "Force Center Freq".
  void setCenterEditable(bool on);
  // Attached to SmartSDR the center is its H panadapter's: "Force Center
  // Freq" could only mislabel the scale, so it is greyed out (N1AV).
  void setForceCenterAllowed(bool on);
  // The center frequency set from elsewhere (the Radio panel): the field
  // and the value the Wide Graph keeps and saves.
  void setCenterMHz(double mhz);
protected:
  int  binsPerPixelFor(double span_khz) const;
  void resizeEvent(QResizeEvent* event);

private slots:
  void on_waterfallAvgSpinBox_valueChanged(int arg1);
  void on_freqSpanSpinBox_valueChanged(int arg1);
  void on_freqOffsetSpinBox_valueChanged(int arg1);
  void on_zeroSpinBox_valueChanged(int arg1);
  void on_gainSpinBox_valueChanged(int arg1);
  void on_autoZeroPushButton_clicked();
  void on_cbFcenter_stateChanged(int arg1);
  void on_fCenterLineEdit_editingFinished();
  void on_pbSetRxHardware_clicked();
  void on_cbSpec2d_toggled(bool checked);
  void on_cbLockTxRx_stateChanged(int arg1);

private:
  Ui::WideGraph * ui;
  QString m_settings_filename;
public:
  bool   m_bForceCenterFreq;
  bool   m_bLockTxRx;
public:
  qint32 m_mult570;
  qint32 m_mult570Tx;
  double m_dForceCenterFreq;
  double m_cal570;
  double m_TxOffset;
private:
  bool   m_bIQxt;
  qint32 m_waterfallAvg;
  qint32 m_fCal;
  qint32 m_mode65;
  qint32 m_TRperiod=60;
  // View (zoomView). 0 = no zoom: the waterfall shows the decode window.
  // Otherwise the kHz shown and the view's center, as an offset from the
  // stream center like Offset's. Span presets 5/10/20/30/48/96/192 kHz.
  double m_zoomSpanKhz = 0.0;
  double m_zoomCenterKhz = 0.0;
  int    m_nbppDecode = 1;              // bins per pixel of the decode window (Span)
  bool   m_centerEditable = false;      // setCenterEditable()
  int    m_nkhz = 0;                    // stream center, integer kHz (dataSink2)
  bool   m_viewPending = false;         // a saved view, applied once the plot has its width

  // Decoded-callsign overlay state.
  QList<DecodeLabel> m_decodeLabels;
  bool   m_decodeLabelsEnabled {true};
  int    m_decodeLabelPeriods  {5};   // disappear after N×TRperiod of no decode
  // Overlay opacity preset (0..255). UI offers None=255 / Medium=200 /
  // High=175 in the View menu.
  int    m_decodeLabelAlpha    {255};
  // Overlay font size (Small=7 / Normal=8 default / Medium=10 / Large=12).
  DecodeLabelFontSize m_decodeFontSize {DecodeLabelFontSize::Normal};
  DecodeLabelPosition m_decodeLabelPosition {DecodeLabelPosition::Top};
  QTimer m_ageTimer;
  static constexpr int kDecodeLabelMax = 200;
};

extern int set570(double freq_MHz);

#endif // WIDEGRAPH_H
