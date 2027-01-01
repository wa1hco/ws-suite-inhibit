#include "widegraph.h"
#include "sample_rates.h"
#include <algorithm>
#include <cmath>
#include <QCheckBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <QVBoxLayout>
#include "SettingsGroup.hpp"
#include "ui_widegraph.h"
#include "globals.h"

extern int g_sampleRate;

WideGraph::WideGraph (QString const& settings_filename, QWidget * parent)
  : QDialog {parent},
    ui {new Ui::WideGraph},
    m_settings_filename {settings_filename}
{
  ui->setupUi(this);
  setWindowTitle("Wide Graph");
  setWindowFlags(Qt::WindowCloseButtonHint | Qt::WindowMinimizeButtonHint);
  installEventFilter(parent); //Installing the filter
  ui->widePlot->setCursor(Qt::CrossCursor);
  setMaximumWidth(2048);
  setMaximumHeight(880);
  ui->widePlot->setMaximumHeight(800);
  m_bIQxt=false;
  connect(ui->widePlot, SIGNAL(freezeDecode1(int)),this,
          SLOT(wideFreezeDecode(int)));
  connect(ui->widePlot, &CPlotter::waterfallDoubleClicked,
          this,         &WideGraph::waterfallDoubleClicked);
  // Click-to-work: relay CPlotter's callsignClicked up to MainWindow.
  connect(ui->widePlot, &CPlotter::callsignClicked,
          this,         &WideGraph::callsignClicked);
  // Past-period decode: relay CPlotter's pastPeriodClicked up to MainWindow.
  connect(ui->widePlot, &CPlotter::zoomRequested, this, &WideGraph::zoomView);
  connect(ui->widePlot, &CPlotter::panRequested, this, &WideGraph::panView);
  connect(ui->widePlot, &CPlotter::pastPeriodClicked,
          this,         &WideGraph::pastPeriodClicked);

  //Restore user's settings
  QSettings settings {m_settings_filename, QSettings::IniFormat};
  {
    SettingsGroup g {&settings, "MainWindow"}; // historical reasons
    setGeometry (settings.value ("WideGraphGeom", QRect {45,30,1023,340}).toRect ());
  }
  SettingsGroup g {&settings, "WideGraph"};
  ui->widePlot->setPlotZero(settings.value("PlotZero", 20).toInt());
  ui->widePlot->setPlotGain(settings.value("PlotGain", 0).toInt());
  ui->zeroSpinBox->setValue(ui->widePlot->getPlotZero());
  ui->gainSpinBox->setValue(ui->widePlot->getPlotGain());
  int n = settings.value("FreqSpan",60).toInt();
  int w = settings.value("PlotWidth",1000).toInt();
  // Span floor 50, not 60: the span also sets the wideband decode window
  // (decode() derives nfa/nfb from it), so an operator with nothing above
  // 50 kHz narrows both the display and the decoder's scan. 3.0.1 had no
  // floor at all; 60 slipped in with the 192 kHz sample-rate work.
  // The range first: the spin box's .ui maximum would clamp a saved span
  // above 190 kHz (128 kHz: 125, 256 kHz: 250).
  setFreqSpanLimits(50, maxFreqSpanKHz(g_sampleRate));
  ui->freqSpanSpinBox->setValue(n);
  n = ui->freqSpanSpinBox->value();
  updateSpanFromSpinbox();

  extern int g_sampleRate;          // at top of widegraph.cpp
  ui->widePlot->setNSpan(n);
  double sr_kHz = g_sampleRate / 1000.0;   // 96, 128, 192 or 256
  int sr_display = int(sr_kHz + 0.5);
  ui->srValueLabel->setText(QString::number(sr_display));
  int nbpp = int(n * g_activeNfft / (w * sr_kHz) + 0.5);
  if (nbpp < 1) nbpp = 1;                  // safety
  ui->widePlot->setBinsPerPixel(nbpp);
  m_nbppDecode = nbpp;
  m_waterfallAvg = settings.value("WaterfallAvg",10).toInt();
  ui->waterfallAvgSpinBox->setValue(m_waterfallAvg);
  ui->freqOffsetSpinBox->setValue(settings.value("FreqOffset",0).toInt());
  m_zoomSpanKhz = settings.value("ViewSpanKhz", 0.0).toDouble();
  m_zoomCenterKhz = settings.value("ViewCenterKhz", 0.0).toDouble();
  m_viewPending = m_zoomSpanKhz > 0.0;
  // Restore the last clicked/tuned DF (the marker position in the zoomed
  // waterfall) so it survives a restart instead of resetting to 0.
  ui->widePlot->m_DF = settings.value("DF", 0).toInt();
  m_bForceCenterFreq=settings.value("ForceCenterFreqBool",false).toBool();
  m_dForceCenterFreq=settings.value("ForceCenterFreqMHz",144.125).toDouble();
  ui->cbFcenter->setChecked(m_bForceCenterFreq);
  ui->fCenterLineEdit->setText(QString::number(m_dForceCenterFreq));
  m_bLockTxRx=settings.value("LockTxRx",false).toBool();
  ui->cbLockTxRx->setChecked(m_bLockTxRx);

  // Decoded-callsign overlay (N6NU 2026-05-12). Mirrors QMAP feature.
  // INI keys: WideGraph/decode_labels_enabled (default true),
  //           WideGraph/decode_label_periods (default 5).
  m_decodeLabelsEnabled = settings.value("decode_labels_enabled", true).toBool();
  m_decodeLabelPeriods  = settings.value("decode_label_periods", 5).toInt();
  if (m_decodeLabelPeriods < 1) m_decodeLabelPeriods = 1;
  if (m_decodeLabelPeriods > 5) m_decodeLabelPeriods = 5;
  // Overlay transparency preset. Snap stored value to one of the
  // three offered presets so a hand-edited INI can't desync the
  // View menu's checked state.
  m_decodeLabelAlpha = settings.value("decode_label_alpha", 255).toInt();
  if      (m_decodeLabelAlpha <= 187) m_decodeLabelAlpha = 175;
  else if (m_decodeLabelAlpha <= 210) m_decodeLabelAlpha = 200;
  else if (m_decodeLabelAlpha <= 237) m_decodeLabelAlpha = 220;
  else                                m_decodeLabelAlpha = 255;
  if (ui && ui->widePlot) ui->widePlot->setDecodeLabelAlpha(m_decodeLabelAlpha);
  {
    const int fs = settings.value("decode_label_font_size",
                                  static_cast<int>(DecodeLabelFontSize::Normal)).toInt();
    if (fs == 7 || fs == 8 || fs == 10 || fs == 12) {
      m_decodeFontSize = static_cast<DecodeLabelFontSize>(fs);
    } else {
      m_decodeFontSize = DecodeLabelFontSize::Normal;
    }
    if (ui && ui->widePlot) ui->widePlot->setDecodeLabelFontSize(m_decodeFontSize);
  }
  {
    const int pos = settings.value("decode_label_position",
                                   static_cast<int>(DecodeLabelPosition::BelowTop)).toInt();
    if      (pos == static_cast<int>(DecodeLabelPosition::Bottom))
      m_decodeLabelPosition = DecodeLabelPosition::Bottom;
    else if (pos == static_cast<int>(DecodeLabelPosition::BelowTop))
      m_decodeLabelPosition = DecodeLabelPosition::BelowTop;
    else
      m_decodeLabelPosition = DecodeLabelPosition::Top;
    if (ui && ui->widePlot) ui->widePlot->setDecodeLabelPosition(m_decodeLabelPosition);
  }
  connect(&m_ageTimer, &QTimer::timeout, this, &WideGraph::ageDecodeLabels);
  m_ageTimer.start(1000);   // 1 Hz prune

  // -- Decoded-callsign overlay controls -- QMAP port (DG2YCB 2026-05-13)
  // Three widgets appended to the existing horizontalLayout_3 row
  // (FreqSpan / WaterfallAvg / etc.) so they share the same line:
  //   [? Show callsigns]  [age N x TR]  [Clear]
  // Persisted to the .ini under [WideGraph]/{decode_labels_enabled,
  // decode_label_periods}.
  {
    auto* showCb = new QCheckBox("Show callsigns", this);
    showCb->setObjectName("decodeLabelShowCb");
    showCb->setChecked(m_decodeLabelsEnabled);
    showCb->setToolTip("<html><head/><body><p>Overlay decoded callsigns on the waterfall at "
                       "their decoded frequency. Q65 labels render "
                       "yellow, JT65 labels cyan. Uncheck to hide all "
                       "labels (existing entries are cleared).</p></body></html>");
    connect(showCb, &QCheckBox::toggled,
            this, &WideGraph::setDecodeLabelsEnabled);
    // Keep the row checkbox in sync when the View-menu mirror flips it.
    connect(this, &WideGraph::decodeLabelsEnabledChanged,
            showCb, &QCheckBox::setChecked);

    auto* ageSpin = new QSpinBox(this);
    ageSpin->setObjectName("decodeLabelAgeSpin");
    ageSpin->setRange(1, 5);
    ageSpin->setValue(m_decodeLabelPeriods);
    ageSpin->setSuffix(" x TR");
    ageSpin->setToolTip("<html><head/><body><p>How many TR periods a decoded callsign label "
                        "stays on the waterfall after its last fresh "
                        "decode. Default 5 = 5 minutes for Q65-60.</p></body></html>");
    connect(ageSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) {
                m_decodeLabelPeriods = v;
                ageDecodeLabels();   // immediate sweep with new lifetime
            });

    auto* clearBtn = new QPushButton("Clear", this);
    clearBtn->setObjectName("decodeLabelClearBtn");
    clearBtn->setToolTip("<html><head/><body><p>Remove all decoded callsign labels from the "
                         "waterfall. Existing decodes will re-appear "
                         "if EME65 decodes them again.</p></body></html>");
    connect(clearBtn, &QPushButton::clicked, this, [this]() {
        m_decodeLabels.clear();
        if (ui && ui->widePlot) ui->widePlot->setDecodeLabels(m_decodeLabels);
    });

    // Insert into the existing controls row (horizontalLayout_3) just
    // before its trailing stretch, so the new widgets share the line
    // with FreqSpan/WaterfallAvg instead of wrapping below.
    if (auto* row = findChild<QHBoxLayout*>("horizontalLayout_3")) {
      row->addWidget(showCb);
      row->addWidget(ageSpin);
      row->addWidget(clearBtn);
    } else {
      // Fallback: own row appended to inner verticalLayout.
      auto* row2 = new QHBoxLayout;
      row2->setContentsMargins(0, 0, 0, 0);
      row2->addWidget(showCb);
      row2->addWidget(ageSpin);
      row2->addWidget(clearBtn);
      row2->addStretch();
      if (auto* inner = findChild<QVBoxLayout*>("verticalLayout")) {
        inner->addLayout(row2);
      }
    }
  }
}

WideGraph::~WideGraph()
{
  saveSettings();
  delete ui;
}

void WideGraph::resizeEvent(QResizeEvent* )                    //resizeEvent()
{
  if(!size().isValid()) return;
  int w = size().width();
  int h = size().height();
  ui->labFreq->setGeometry(QRect(w-256,h-100,227,41));
}

void WideGraph::saveSettings()
{
  //Save user's settings
  QSettings settings {m_settings_filename, QSettings::IniFormat};
  {
    SettingsGroup g {&settings, "MainWindow"}; // for historical reasons
    settings.setValue ("WideGraphGeom", geometry());
  }
  SettingsGroup g {&settings, "WideGraph"};
  settings.setValue("PlotZero",ui->widePlot->m_plotZero);
  settings.setValue("PlotGain",ui->widePlot->m_plotGain);
  settings.setValue("PlotWidth",ui->widePlot->plotWidth());
  settings.setValue("FreqSpan",ui->freqSpanSpinBox->value());
  settings.setValue("WaterfallAvg",ui->waterfallAvgSpinBox->value());
  settings.setValue("FreqOffset",ui->freqOffsetSpinBox->value());   // the plotter's is the view's when zoomed
  settings.setValue("ViewSpanKhz",m_zoomSpanKhz);
  settings.setValue("ViewCenterKhz",m_zoomCenterKhz);
  settings.setValue("DF",ui->widePlot->m_DF);
  settings.setValue("ForceCenterFreqBool",m_bForceCenterFreq);
  settings.setValue("ForceCenterFreqMHz",m_dForceCenterFreq);
  settings.setValue("LockTxRx",m_bLockTxRx);
  settings.setValue("decode_labels_enabled", m_decodeLabelsEnabled);
  settings.setValue("decode_label_periods",  m_decodeLabelPeriods);
  settings.setValue("decode_label_alpha",    m_decodeLabelAlpha);
  settings.setValue("decode_label_font_size", static_cast<int>(m_decodeFontSize));
  settings.setValue("decode_label_position", static_cast<int>(m_decodeLabelPosition));
}

void WideGraph::addDecodeLabel(double freq_khz, const QString& callsign,
                               bool is_jt65, bool mode_reliable,
                               bool freq_reliable,
                               bool is_cq, bool cq_reliable, bool is_active,
                               const QString& grid)
{
  if (callsign.isEmpty()) return;
  if (!m_decodeLabelsEnabled) return;
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  for (auto& lab : m_decodeLabels) {
    if (lab.callsign == callsign) {
      lab.last_seen_ms = now;
      // Only overwrite when this decode actually carried a grid -- a
      // later decode of the same station without one (e.g. past the
      // grid-exchange stage of a QSO) shouldn't blank out a grid we
      // already have for click-to-work purposes.
      if (!grid.isEmpty()) lab.grid = grid;
      // Only overwrite freq when the caller has sub-kHz precision.
      // The "&" bandmap tap only has 3-char integer-kHz precision
      // (display.f90 cfreq0 is character(3) — no ndf field), so it
      // would otherwise stomp on a precise "!" tick that already
      // includes ndf, leaving the tick up to ~500 Hz off the signal.
      if (freq_reliable) lab.freq_khz = freq_khz;
      // Only overwrite the mode flag when the caller knows for sure.
      // The "&" bandmap-line tap has no cmode in its payload, so it
      // would otherwise stomp on an authoritative JT65 mark from the
      // "!" decoder tap and flip the label color.
      if (mode_reliable) lab.is_jt65 = is_jt65;
      // Same idiom for is_cq — only the "!" decoder tap sees the
      // message body and knows whether it was a CQ. The "&" bandmap
      // tap has no message text and passes cq_reliable=false so it
      // doesn't stomp a green-bg CQ mark with a stale "not CQ".
      if (cq_reliable) lab.is_cq = is_cq;
      // Always resync -- the caller recomputes this fresh from the current
      // DX Call box on every decode, so an existing label must track it
      // too (otherwise a station that stops being the active DX call
      // stays stuck red until a brand-new DecodeLabel happens to be
      // created for some other callsign).
      lab.is_active = is_active;
      ++lab.hits;
      if (ui && ui->widePlot) ui->widePlot->setDecodeLabels(m_decodeLabels);
      return;
    }
  }
  if (m_decodeLabels.size() >= kDecodeLabelMax) {
    m_decodeLabels.removeFirst();
  }
  m_decodeLabels.append(DecodeLabel{freq_khz, callsign, now, 1, is_jt65, is_cq, is_active, grid});
  if (ui && ui->widePlot) ui->widePlot->setDecodeLabels(m_decodeLabels);
}

void WideGraph::updateActiveCallsign(const QString& call)
{
  // Called whenever the DX Call box changes (typed or via any of the
  // click-to-work paths, which all funnel through dxCallEntry->setText).
  // Re-derives is_active for every existing label immediately, instead of
  // waiting for each station's next decode -- otherwise the old call
  // stays red and the newly-selected one doesn't turn red until both
  // happen to decode again.
  bool changed = false;
  for (auto& lab : m_decodeLabels) {
    const bool active = !call.isEmpty() && lab.callsign == call;
    if (lab.is_active != active) {
      lab.is_active = active;
      changed = true;
    }
  }
  if (changed && ui && ui->widePlot) ui->widePlot->setDecodeLabels(m_decodeLabels);
}

void WideGraph::clearDecodeLabels()
{
  if (m_decodeLabels.isEmpty()) return;
  m_decodeLabels.clear();
  if (ui && ui->widePlot) ui->widePlot->setDecodeLabels(m_decodeLabels);
}

void WideGraph::ageDecodeLabels()
{
  if (m_decodeLabels.isEmpty()) return;
  const double trp = (m_TRperiod > 0) ? m_TRperiod : 60.0;
  const qint64 ttl_ms = static_cast<qint64>(trp * m_decodeLabelPeriods * 1000.0);
  const qint64 cutoff = QDateTime::currentMSecsSinceEpoch() - ttl_ms;
  const int    before = m_decodeLabels.size();
  m_decodeLabels.erase(
      std::remove_if(m_decodeLabels.begin(), m_decodeLabels.end(),
                     [cutoff](const DecodeLabel& l) {
                         return l.last_seen_ms < cutoff;
                     }),
      m_decodeLabels.end());
  if (m_decodeLabels.size() != before && ui && ui->widePlot) {
    ui->widePlot->setDecodeLabels(m_decodeLabels);
  }
}

void WideGraph::setDecodeLabelsEnabled(bool on)
{
  if (m_decodeLabelsEnabled == on) return;
  m_decodeLabelsEnabled = on;
  if (!on) {
    m_decodeLabels.clear();
    if (ui && ui->widePlot) ui->widePlot->setDecodeLabels(m_decodeLabels);
  }
  // Persist immediately so the choice survives a crash before saveSettings runs.
  QSettings settings {m_settings_filename, QSettings::IniFormat};
  SettingsGroup g {&settings, "WideGraph"};
  settings.setValue("decode_labels_enabled", on);
  emit decodeLabelsEnabledChanged(on);
}

void WideGraph::setDecodeLabelAlpha(int alpha)
{
  // Snap to the three offered presets so a stale or hand-edited INI
  // can't break the View menu's exclusive group.
  if      (alpha <= 187) alpha = 175;
  else if (alpha <= 210) alpha = 200;
  else if (alpha <= 237) alpha = 220;
  else                   alpha = 255;
  if (m_decodeLabelAlpha == alpha) return;
  m_decodeLabelAlpha = alpha;
  if (ui && ui->widePlot) ui->widePlot->setDecodeLabelAlpha(alpha);
  QSettings settings {m_settings_filename, QSettings::IniFormat};
  SettingsGroup g {&settings, "WideGraph"};
  settings.setValue("decode_label_alpha", alpha);
}

void WideGraph::setDecodeLabelFontSize(DecodeLabelFontSize sz)
{
  if (m_decodeFontSize == sz) return;
  m_decodeFontSize = sz;
  if (ui && ui->widePlot) ui->widePlot->setDecodeLabelFontSize(sz);
  QSettings settings {m_settings_filename, QSettings::IniFormat};
  SettingsGroup g {&settings, "WideGraph"};
  settings.setValue("decode_label_font_size", static_cast<int>(sz));
}

void WideGraph::setDecodeLabelPosition(DecodeLabelPosition p)
{
  if (m_decodeLabelPosition == p) return;
  m_decodeLabelPosition = p;
  if (ui && ui->widePlot) ui->widePlot->setDecodeLabelPosition(p);
  QSettings settings {m_settings_filename, QSettings::IniFormat};
  SettingsGroup g {&settings, "WideGraph"};
  settings.setValue("decode_label_position", static_cast<int>(p));
}

void WideGraph::dataSink2(float s[], int nkhz, int ihsym, int ndiskdata,
                          uchar lstrong[])
{
  static std::vector<float> splot;
  float swide[2048];
  float smax;
  double df;
  int nbpp = ui->widePlot->binsPerPixel();      // the view's; the decode window's is m_nbppDecode
  static int n=0;
  static int nkhz0=-999;
  static int ntrz=0;
    
  m_nkhz = nkhz;
  if (m_viewPending && ui->widePlot->plotWidth() > 1) {
    m_viewPending = false;
    applyView();
  }
  if ((int)splot.size() != g_activeNfft)
    splot.assign(g_activeNfft, 0.0f);
  df = double(g_sampleRate) / double(g_activeNfft);
  if(nkhz != nkhz0) {
    ui->widePlot->setNkhz(nkhz);                   //Why do we need both?
    ui->widePlot->SetCenterFreq(nkhz);             //Why do we need both?
    ui->widePlot->setFQSO(nkhz,true);
    nkhz0 = nkhz;
  }

  //Average spectra over specified number, m_waterfallAvg
  if (n==0) {
    for (int i=0; i<g_activeNfft; i++)
      splot[i]=s[i];
  } else {
    for (int i=0; i<g_activeNfft; i++)
      splot[i] += s[i];
  }
  n++;

  if (n>=m_waterfallAvg) {
    for (int i=0; i<g_activeNfft; i++)
        splot[i] /= n;                       //Normalize the average
    n=0;

    int w = ui->widePlot->plotWidth();
    qint64 sf = nkhz + ui->widePlot->freqOffset() - 0.5*w*nbpp*df/1000.0;   // the view's offset
    if (sf != ui->widePlot->startFreq())
        ui->widePlot->SetStartFreq(sf);

    int i0 = (g_activeNfft/2)
           + (ui->widePlot->startFreq() - nkhz + 1.27046 + 0.001*m_fCal) * 1000.0/df
           + 0.5;

    // Clamp i0 into [0, g_activeNfft-1]
    if (i0 < 0) i0 = 0;
    if (i0 > g_activeNfft-1) i0 = g_activeNfft-1;

    int i = i0;

    // How many bins can we safely consume?
    int maxBins = g_activeNfft - 1 - i0;
    int maxCols = maxBins > 0 ? maxBins / nbpp : 0;
    if (maxCols > 2048) maxCols = 2048;

    for (int j = 0; j < maxCols; ++j) {
        smax = 0.0f;
        for (int k = 0; k < nbpp; ++k) {
            ++i;
            if (i >= g_activeNfft) break;
            if (splot[i] > smax) smax = splot[i];
        }
        swide[j] = smax;

        int li = 1 + i/32;
        // assume lstrong has length at least g_activeNfft/32+2; still guard:
        if (li >= 0 && li < /* lstrong length */ 2048 && lstrong[li] != 0)
            swide[j] = -smax;
    }

    // Optionally zero any remaining swide entries if j < 2048
    for (int j = maxCols; j < 2048; ++j)
        swide[j] = 0.0f;


// Time according to this computer
    qint64 ms = QDateTime::currentMSecsSinceEpoch() % 86400000;
    int ntr = (ms/1000) % m_TRperiod;

    if((ndiskdata && ihsym <= m_waterfallAvg) || (!ndiskdata && ntr<ntrz)) {
      for (int i=0; i<2048; i++) {
        swide[i] = 1.e30;
      }
      for (int i=0; i<g_activeNfft; i++) {
        splot[i] = 1.e30;
      }
    }
    ntrz=ntr;
    ui->widePlot->draw(swide,i0,splot.data());
  }
}

void WideGraph::on_freqOffsetSpinBox_valueChanged(int f)
{
  if (m_zoomSpanKhz > 0.0) return;           // zoomed: the view keeps its own center
  ui->widePlot->SetFreqOffset(f);
}

void WideGraph::on_freqSpanSpinBox_valueChanged(int)
{
    updateSpanFromSpinbox();
}

void WideGraph::setFreqSpanLimits(int min, int max)
{
    ui->freqSpanSpinBox->setMinimum(min);
    ui->freqSpanSpinBox->setMaximum(max);

    int v = ui->freqSpanSpinBox->value();
    if (v < min) ui->freqSpanSpinBox->setValue(min);
    if (v > max) ui->freqSpanSpinBox->setValue(max);
}

void WideGraph::on_waterfallAvgSpinBox_valueChanged(int n)
{
  m_waterfallAvg = n;
}

void WideGraph::on_zeroSpinBox_valueChanged(int value)
{
  ui->widePlot->setPlotZero(value);
}

void WideGraph::on_gainSpinBox_valueChanged(int value)
{
  ui->widePlot->setPlotGain(value);
}

void WideGraph::keyPressEvent(QKeyEvent *e)
{  
  // View keys, after a click or a wheel step in the waterfall: + / - zoom
  // around the middle, Left / Right a tenth of the view (Shift: half),
  // Page Up / Down a whole view, Home = back to the decode window.
  const double span = ui->widePlot->m_fSpan;
  const double step = (e->modifiers() & Qt::ShiftModifier) ? 0.5*span : 0.1*span;
  switch(e->key())
  {
  case Qt::Key_Plus: case Qt::Key_Equal: zoomView(0.5, 1);  return;
  case Qt::Key_Minus:                    zoomView(0.5, -1); return;
  case Qt::Key_Left:                     panView(-step);    return;
  case Qt::Key_Right:                    panView(step);     return;
  case Qt::Key_PageUp:                   panView(span);     return;
  case Qt::Key_PageDown:                 panView(-span);    return;
  case Qt::Key_Home:                     resetView();       return;
  case Qt::Key_F11:
    emit f11f12(11);
    break;
  case Qt::Key_F12:
    emit f11f12(12);
    break;
  default:
    e->ignore();
  }
}

int WideGraph::QSOfreq()
{
  return ui->widePlot->fQSO();
}

int WideGraph::nSpan()
{
  return ui->widePlot->m_nSpan;
}

// The decode window: what Span and Offset select, whatever the view shows.
// Unzoomed the two are the same, and these read the plotter as they always
// did.
float WideGraph::fSpan()
{
  if (m_zoomSpanKhz <= 0.0) return ui->widePlot->m_fSpan;
  const double df = double(g_sampleRate) / double(g_activeNfft);
  return float(ui->widePlot->plotWidth() * m_nbppDecode * df / 1000.0);
}

int WideGraph::nStartFreq()
{
  if (m_zoomSpanKhz <= 0.0) return ui->widePlot->startFreq();
  return int(m_nkhz + ui->freqOffsetSpinBox->value() - 0.5*fSpan());
}

void WideGraph::setCenterEditable(bool on)
{
  m_centerEditable = on;
  ui->fCenterLineEdit->setEnabled(on || m_bForceCenterFreq);
  ui->fCenterLineEdit->setToolTip(on ? tr("FlexRadio: the receivers' center frequency (MHz). "
                                          "Type a new one and press Enter to retune.")
                                     : QString());
}

void WideGraph::setForceCenterAllowed(bool on)
{
  ui->cbFcenter->setEnabled(on);
  ui->cbFcenter->setToolTip(on ? QString()
                               : tr("<html><head/><body><p>Attached to SmartSDR: the center frequency is "
                                    "SmartSDR's H panadapter. Tune or drag that panadapter in SmartSDR; "
                                    "a forced center here would only shift the numbers on the scale.</p></body></html>"));
}

void WideGraph::setCenterMHz(double mhz)
{
  m_dForceCenterFreq = mhz;
  ui->fCenterLineEdit->setText(QString::number(mhz, 'f', 6).remove(QRegularExpression("0+$")).remove(QRegularExpression("\\.$")));
}

int WideGraph::binsPerPixelFor(double span_khz) const
{
  const int w = std::max(1, ui->widePlot->plotWidth());
  const int nbpp = int(span_khz * g_activeNfft / (w * (g_sampleRate / 1000.0)) + 0.5);
  return std::max(1, nbpp);
}

// Zoom around x_frac (0..1 across the view): the frequency there stays put.
// Steps walk the presets WS-MAP offers (5 10 20 30 48 96 192 kHz); out past
// the decode window's width the view is the decode window again.
void WideGraph::zoomView(double x_frac, int steps)
{
  static const double presets[] = {5, 10, 20, 30, 48, 96, 192};
  const double span0 = ui->widePlot->m_fSpan;          // what is shown now
  const double c0 = m_zoomSpanKhz > 0.0 ? m_zoomCenterKhz : ui->freqOffsetSpinBox->value();
  // Compared in bins per pixel, the picture's real step: on a narrow window
  // neighbors like 48 and 50 kHz come out the same and must be skipped.
  double span = span0;
  for (int s = 0; s < std::abs(steps); ++s) {
    const int nb = binsPerPixelFor(span);
    double next = span;
    if (steps > 0) {
      for (double p : presets) if (binsPerPixelFor(p) < nb) next = p;  // largest preset below
    } else {
      for (int i = int(sizeof presets / sizeof presets[0]) - 1; i >= 0; --i)
        if (binsPerPixelFor(presets[i]) > nb) next = presets[i];       // smallest preset above
    }
    span = next;
  }
  if (binsPerPixelFor(span) >= m_nbppDecode) { resetView(); return; }   // as wide as the decode window
  const double f = c0 + (x_frac - 0.5)*span0;          // under the cursor
  m_zoomSpanKhz = span;
  m_zoomCenterKhz = f - (x_frac - 0.5)*span;
  applyView();
}

void WideGraph::panView(double delta_khz)
{
  if (m_zoomSpanKhz <= 0.0) {                          // pan from the decode window as shown
    m_zoomSpanKhz = ui->widePlot->m_fSpan;
    m_zoomCenterKhz = ui->freqOffsetSpinBox->value();
  }
  m_zoomCenterKhz += delta_khz;
  applyView();
}

void WideGraph::resetView()
{
  m_zoomSpanKhz = 0.0;
  m_zoomCenterKhz = 0.0;
  applyView();
}

// The plotter shows the view: its bins per pixel and its offset. The view
// stays inside the stream; unzoomed it is Span and Offset as always.
void WideGraph::applyView()
{
  int nbpp = m_nbppDecode;
  int offset = ui->freqOffsetSpinBox->value();
  QString title = tr("Wide Graph");
  if (m_zoomSpanKhz > 0.0 && binsPerPixelFor(m_zoomSpanKhz) >= m_nbppDecode) {
    m_zoomSpanKhz = 0.0;                               // as wide as the decode window: no zoom
    m_zoomCenterKhz = 0.0;
  }
  if (m_zoomSpanKhz > 0.0) {
    nbpp = binsPerPixelFor(m_zoomSpanKhz);
    const double df = double(g_sampleRate) / double(g_activeNfft);
    const double shown = ui->widePlot->plotWidth() * nbpp * df / 1000.0;
    const double edge = std::max(0.0, 0.5*(g_sampleRate / 1000.0) - 0.5*shown);
    m_zoomCenterKhz = std::max(-edge, std::min(edge, m_zoomCenterKhz));
    offset = int(std::lround(m_zoomCenterKhz));
    title = tr("Wide Graph - view %1 kHz (decoding %2 kHz, Home = back)")
                .arg(shown, 0, 'f', 0).arg(fSpan(), 0, 'f', 0);
  }
  setWindowTitle(title);
  ui->widePlot->setBinsPerPixel(nbpp);
  ui->widePlot->SetFreqOffset(offset);
  if (m_nkhz) {
    // Recenter on the offset just set, and place the picture now -- the
    // waterfall's own update (dataSink2) only comes with the next spectra,
    // and never for a file that has finished playing.
    ui->widePlot->SetCenterFreq(-1);
    const double df = double(g_sampleRate) / double(g_activeNfft);
    ui->widePlot->SetStartFreq(qint64(m_nkhz + offset - 0.5*ui->widePlot->plotWidth()*nbpp*df/1000.0));
  }
  ui->widePlot->UpdateOverlay();
  ui->widePlot->update();
}

void WideGraph::wideFreezeDecode(int n)
{
  emit freezeDecode2(n);
}

void WideGraph::setTol(int n)
{
  ui->widePlot->m_tol=n;
  ui->widePlot->DrawOverlay();
  ui->widePlot->update();
}

int WideGraph::Tol()
{
  return ui->widePlot->m_tol;
}

void WideGraph::setDF(int n)
{
  ui->widePlot->m_DF=n;
  ui->widePlot->DrawOverlay();
  ui->widePlot->update();
}

void WideGraph::setFcal(int n)
{
  m_fCal=n;
  ui->widePlot->setFcal(n);
}

void WideGraph::setDecodeFinished()
{
  ui->widePlot->DecodeFinished();
}

int WideGraph::DF()
{
  return ui->widePlot->m_DF;
}

void WideGraph::on_autoZeroPushButton_clicked()
{
   int nzero=ui->widePlot->autoZero();
   ui->zeroSpinBox->setValue(nzero);
}

void WideGraph::setPalette(QString palette)
{
  ui->widePlot->setPalette(palette);
}

void WideGraph::setPastEnabled(bool b)             //setPastEnabled()
{
  ui->widePlot->setPastEnabled(b);
}

void WideGraph::setMode65(int n)
{
  m_mode65=n;
  ui->widePlot->setMode65(n);
}

void WideGraph::on_cbFcenter_stateChanged(int n)
{
  m_bForceCenterFreq = (n!=0);
  if(m_bForceCenterFreq) {
    ui->fCenterLineEdit->setEnabled(true);
    ui->pbSetRxHardware->setEnabled(true);
  } else {
    ui->fCenterLineEdit->setEnabled(m_centerEditable);
    ui->pbSetRxHardware->setDisabled(true);
  }
}

void WideGraph::on_fCenterLineEdit_editingFinished()
{
  m_dForceCenterFreq=ui->fCenterLineEdit->text().toDouble();
  emit centerFreqEdited(m_dForceCenterFreq);
}

void WideGraph::on_pbSetRxHardware_clicked()
{
  int iret=set570(m_mult570*(1.0+0.000001*m_cal570)*m_dForceCenterFreq);
  if(iret != 0) {
    QMessageBox mb;
    if(iret==-1) mb.setText("Failed to open Si570.");
    if(iret==-2) mb.setText("Frequency out of permitted range.");
    mb.exec();
  }
}

void WideGraph::initIQplus()
{
  int iret=set570(288.0);
  if(iret != 0) {
    QMessageBox mb;
    if(iret==-1) mb.setText("Failed to open Si570.");
    if(iret==-2) mb.setText("Frequency out of permitted range.");
    mb.exec();
  } else {
    on_pbSetRxHardware_clicked();
  }
}

void WideGraph::on_cbSpec2d_toggled(bool b)
{
  ui->widePlot->set2Dspec(b);
}

double WideGraph::fGreen()
{
  return ui->widePlot->fGreen();
}

void WideGraph::setPeriod(int n)
{
  m_TRperiod=n;
}

void WideGraph::on_cbLockTxRx_stateChanged(int n)
{
  m_bLockTxRx = (n!=0);
  ui->widePlot->setLockTxRx(m_bLockTxRx);
}

void WideGraph::rx570()
{
  double f=m_mult570*(1.0+0.000001*m_cal570)*m_dForceCenterFreq;
  int iret=set570(f);
  if(iret != 0) {
    QMessageBox mb;
    if(iret==-1) mb.setText("Failed to open Si570.");
    if(iret==-2) mb.setText("Frequency out of permitted range.");
    mb.exec();
  }
}

void WideGraph::tx570()
{
  if(m_bForceCenterFreq) setFcenter(m_dForceCenterFreq);
  m_bIQxt=true;
  double f=ui->widePlot->txFreq();
//  double f1=m_mult570Tx*(1.0+0.000001*m_cal570) * f;
  double f1=m_mult570Tx*(1.0+0.000001*m_cal570) * (f - m_TxOffset);

  int iret=set570(f1);
  if(iret != 0) {
    QMessageBox mb;
    if(iret==-1) mb.setText("Failed to open Si570.");
    if(iret==-2) mb.setText("Frequency out of permitted range.");
    mb.exec();
  }
}

void WideGraph::updateFreqLabel()
{
  auto rxFreq = QString {"%1"}.arg (ui->widePlot->rxFreq (), 10, 'f', 6);
  auto txFreq = QString {"%1"}.arg (ui->widePlot->txFreq (), 10, 'f', 6);
  rxFreq.insert (rxFreq.size () - 3, '.');
  txFreq.insert (txFreq.size () - 3, '.');
  ui->labFreq->setText (QString {"Rx:  %1\nTx:  %2"}.arg (rxFreq, txFreq));
}

void WideGraph::enableSetRxHardware(bool b)
{
  ui->pbSetRxHardware->setEnabled(b);
}

void WideGraph::updateSpanFromSpinbox()
{
    int n = ui->freqSpanSpinBox->value();

    // Update NSpan
    ui->widePlot->setNSpan(n);

    // Recompute bins-per-pixel
    int w = ui->widePlot->plotWidth();
    int nbpp = int(n * g_activeNfft / (w * (g_sampleRate / 1000.0)) + 0.5);
    if (nbpp < 1) nbpp = 1;

    if (w > 0) {
        m_nbppDecode = nbpp;                 // the decode window; the view may differ
        applyView();
    }

    // setBinsPerPixel only stores the value; the frequency scale is
    // renumbered in DrawOverlay, which nothing else triggers on a span
    // change -- without this the old numbering stands until the next
    // unrelated redraw (click, resize, QSY).
    ui->widePlot->UpdateOverlay();
    ui->widePlot->update();
}


