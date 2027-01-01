#include "devsetup.h"
#include "mainwindow.h"
#include "flexinput.h"
#include "rtlinput.h"
#include "sdrplayinput.h"
#include "FlexBands.h"
#include "xvtrbands.h"
#include "qt_helpers.hpp"      // SkipEmptyParts for Qt 5.12 (QString::) and 5.15 (Qt::)
#include <QHeaderView>
#include <QColorDialog>
#include <QNetworkDatagram>
#include <QTableWidgetItem>
#include <QStandardItemModel>
#include <QUdpSocket>
#include <QTextStream>
#include <QDebug>
#include <cstdio>

//----------------------------------------------------------- DevSetup()
DevSetup::DevSetup(QWidget *parent) :	QDialog(parent)
{
  ui.setupUi(this);	//setup the dialog form
  m_restartSoundIn=false;
}

DevSetup::~DevSetup()
{
}

// EME65's named schemes: each sets the decode window's theme (base color +
// text color) plus the five accent colors. Highlighted rows take an
// auto-contrast foreground so text stays readable on every scheme. "Classic"
// is WS-MAP's own pre-presets look -- as in EME65, the classic preset must
// reproduce exactly what users already had.
void DevSetup::applyColorPreset(QString const& name)
{
  if (name == "Custom") return;   // no fixed values, no-op -- as in EME65
  if (name == "Classic") {
    m_decodeBg = QColor(255,255,255); m_decodeText = QColor(0,0,0);
    m_colorMyCall = QColor(255,102,102); m_colorDxCall = QColor(255,215,225);
    m_colorBandFox = QColor(255,150,30); m_colorBandCq = QColor(80,220,80);
    m_colorBandOther = QColor(230,230,230);
  } else if (name == "Black on white") {
    m_decodeBg = QColor(255,255,255); m_decodeText = QColor(0,0,0);
    m_colorMyCall = QColor(128,128,128); m_colorDxCall = QColor(180,180,180);
    // The Band Map paints on black and fades old entries toward 0.35 gray
    // (89): the pens must stay lighter than that or entries go dim and the
    // age cue runs backwards.
    m_colorBandFox = QColor(255,255,255); m_colorBandCq = QColor(210,210,210);
    m_colorBandOther = QColor(160,160,160);
  } else if (name == "White on Blue") {
    m_decodeBg = QColor(0,0,128); m_decodeText = QColor(255,255,255);
    m_colorMyCall = QColor(200,200,230); m_colorDxCall = QColor(140,140,180);
    m_colorBandFox = QColor(255,255,255); m_colorBandCq = QColor(200,200,230);
    m_colorBandOther = QColor(140,140,180);
  }
  // A named preset puts the custom my-call color in play: without this
  // the Station combo's legacy "red/green/cyan" keeps painting the my-call
  // rows and the preset appears to do nothing. But a user who switched
  // "Highlight My Call" OFF (0) stays off -- only fold 1-3 into custom.
  if (m_myCallColor != 0) {
    m_myCallColor = 4;
    ui.myCallColor->setCurrentIndex(4);
  }
}

void DevSetup::initDlg()
{
  ui.myCallEntry->setText(m_myCall);
  ui.myGridEntry->setText(m_myGrid);
  ui.astroFont->setValue(m_astroFont);
  ui.myCallColor->addItems({"","red","green","cyan","custom"});
  ui.myCallColor->setCurrentIndex(m_myCallColor);
  // Settings > Colors tab: each swatch opens a QColorDialog; the my-call
  // rows paint with m_colorMyCall when the Station combo says "custom".
  auto swatch = [](QPushButton* b, QColor const& c) {
    b->setStyleSheet(QString("background-color: %1; border: 1px solid #808080;").arg(c.name()));
  };
  struct ColorRow { QPushButton* btn; QColor* value; QString title; };
  const QVector<ColorRow> colorRows {
    {ui.btnColorDecodeBg,   &m_decodeBg,      tr("Decode window background color")},
    {ui.btnColorDecodeText, &m_decodeText,    tr("Decode window text color")},
    {ui.btnColorMyCall,    &m_colorMyCall,    tr("My Call highlight color")},
    {ui.btnColorDxCall,    &m_colorDxCall,    tr("DX Call highlight color")},
    {ui.btnColorBandFox,   &m_colorBandFox,   tr("Band Map FOX color")},
    {ui.btnColorBandCq,    &m_colorBandCq,    tr("Band Map CQ color")},
    {ui.btnColorBandOther, &m_colorBandOther, tr("Band Map other-stations color")}};
  // The preset combo: set before connecting, so seeding it fires nothing.
  // It opens on the saved scheme, so the dialog says which one is active.
  const QStringList kSchemes {"Classic", "Black on white", "White on Blue", "Custom"};
  ui.colorPresetComboBox->addItems(kSchemes);
  ui.colorPresetComboBox->setCurrentText(kSchemes.contains(m_colorScheme) ? m_colorScheme : "Custom");
  connect(ui.colorPresetComboBox, &QComboBox::currentTextChanged, this,
          [this, colorRows, swatch](QString const&) {
    m_colorScheme = ui.colorPresetComboBox->currentText();
    applyColorPreset(ui.colorPresetComboBox->currentText());
    for (const ColorRow& r : colorRows) swatch(r.btn, *r.value);
  });
  for (const ColorRow& r : colorRows) {
    swatch(r.btn, *r.value);
    connect(r.btn, &QPushButton::clicked, this, [this, r, swatch] {
      const QColor picked = QColorDialog::getColor(*r.value, this, r.title);
      if (picked.isValid()) {
        *r.value = picked;
        // A manual pick means the colors no longer match any named preset.
        m_colorScheme = "Custom";
        if (ui.colorPresetComboBox->currentText() != "Custom") {
          ui.colorPresetComboBox->blockSignals(true);
          ui.colorPresetComboBox->setCurrentText("Custom");
          ui.colorPresetComboBox->blockSignals(false);
        }
      }
      swatch(r.btn, *r.value);
    });
  }
  connect(ui.btnColorsDefault, &QPushButton::clicked, this, [this, colorRows, swatch] {
    applyColorPreset("Classic");   // the defaults = WS-MAP's pre-presets colors
    m_colorScheme = "Classic";
    for (const ColorRow& r : colorRows) swatch(r.btn, *r.value);
    ui.colorPresetComboBox->blockSignals(true);
    ui.colorPresetComboBox->setCurrentText("Classic");
    ui.colorPresetComboBox->blockSignals(false);
  });
  ui.saveDirEntry->setText(m_saveDir);
  ui.azelDirEntry->setText(m_azelDir);
  ui.fCalSpinBox->setValue(m_fCal);
  ui.faddEntry->setText(QString::number(m_fAdd,'f',3));
  ui.sbPort->setValue(m_udpPort);
  ui.sb_dB->setValue(m_dB);
  // Sample-rate mode: 0 = Auto (combo index 0); other values map to
  // 96/128/192/256 kHz combo indices 1/2/3/4. Anything outside the
  // known set falls back to Auto.
  switch (m_sampleRateModeOrZero) {
    case  96000: ui.cbSampleRateMode->setCurrentIndex(1); break;
    case 128000: ui.cbSampleRateMode->setCurrentIndex(2); break;
    case 192000: ui.cbSampleRateMode->setCurrentIndex(3); break;
    case 256000: ui.cbSampleRateMode->setCurrentIndex(4); break;
    default:     ui.cbSampleRateMode->setCurrentIndex(0); break;
  }
  ui.cbSampleRateMode->setToolTip(tr("<html><head/><body><p>IQ sample rate. Network: 'Auto' detects it "
      "from the bridge's TCP handshake at startup; manual values override (rates above 96 kHz need a "
      "wide-capable bridge build, --linrad-rate &lt;hz&gt;). Built-in RTL-SDR and SDRplay: the width "
      "of their window, 'Auto' = 192 kHz. Restart WS-MAP to apply.</p></body></html>"));
  ui.leLinradHost->setText(m_linradHost);
  ui.sbLinradTcpPort->setValue(m_linradTcpPort);
  ui.otherUrlBox->setText(m_otherUrl);
  ui.gbLiveCQ->setChecked(m_livecqEnabled);
  ui.cbSpotPSK->setChecked(m_spotPSK);
  ui.cbSpotPSKTcpIp->setChecked(m_spotPSKTcpIp);
  ui.cbLiveCQOfficial->setChecked(m_livecqOfficial);
  ui.cbLiveCQN6NU->setChecked(m_livecqN6NU);
  ui.cbLiveCQCustom->setChecked(m_livecqCustom);
  ui.cbLiveCQW3SZAppId->setCurrentText(m_livecqW3szAppId);
  ui.cbLiveCQW3SZAppId->setEnabled(m_livecqOfficial);
  // the program name for w3sz.com only matters while that destination is on
  connect(ui.cbLiveCQOfficial, &QCheckBox::toggled, ui.cbLiveCQW3SZAppId, &QComboBox::setEnabled);
  ui.sbInstanceId->setValue(m_instanceId);
  ui.leConfigName->setText(m_configName);

  // SDR setup: the saved radio stays selectable while discovery has not seen
  // it yet; every FlexRadio that announces itself on the LAN is added live.
  ui.cbSdrInput->setItemData(0, QStringLiteral("network"));
  if (m_iqInput == "flex") {
    addFlexRadio(m_flexHost, m_flexHost.isEmpty() ? tr("first one found") : m_flexHost, true, QString(), true);
    ui.cbSdrInput->setCurrentIndex(1);
  }
  // A FlexRadio by its address, for one discovery cannot see (another subnet,
  // a routed VPN: the UDP 4992 broadcast does not cross routers).
  ui.cbSdrInput->addItem(QStringLiteral("FlexRadio  ") + tr("at the address below"), QStringLiteral("flex:@"));
  ui.leSdrFlexHost->setText(m_iqInput == "flex" ? m_flexHost : QString());
  ui.cbSdrFlexRate->setCurrentIndex(m_flexRate == 96000 ? 1 : 0);
  ui.cbSdrFlexPan->setCurrentIndex(m_flexPan == "own" ? 1 : 0);
  {
    const int s = m_flexSlice.isEmpty() ? 0 : ui.cbSdrFlexSlice->findText(m_flexSlice);
    ui.cbSdrFlexSlice->setCurrentIndex(s > 0 ? s : 0);
    ui.leSdrFlexAg->setText(m_agHost);
  }
  // RTL-SDR dongles: listed when the library and a dongle are found; else one
  // grayed entry says why not. The dongle WS-MAP streams from cannot report its
  // USB strings while open, so a nameless one stands for the saved dongle.
  {
    const QString problem = RtlInput::libraryProblem();
    const QList<RtlInput::Dongle> list = problem.isEmpty() ? RtlInput::dongles() : QList<RtlInput::Dongle>();
    int pick = -1;
    for (const RtlInput::Dongle& g : list) {
      const bool ours = m_iqInput == "rtl" && (g.serial.isEmpty() || g.serial == m_rtlSerial);
      const QString serial = g.serial.isEmpty() && ours ? m_rtlSerial : g.serial;
      const QString label = g.serial.isEmpty() && ours
          ? (m_rtlSerial.isEmpty() ? tr("first dongle found") : QStringLiteral("SN ") + m_rtlSerial) + tr("  (streaming now)")
          : g.label;
      ui.cbSdrInput->addItem(QStringLiteral("RTL-SDR  ") + label, QStringLiteral("rtl:") + serial);
      if (ours && pick < 0) pick = ui.cbSdrInput->count() - 1;
    }
    if (m_iqInput == "rtl" && pick < 0) {
      ui.cbSdrInput->addItem(QStringLiteral("RTL-SDR  ") + (m_rtlSerial.isEmpty() ? tr("first dongle found")
                             : QStringLiteral("SN ") + m_rtlSerial) + tr("  (not found now)"),
                             QStringLiteral("rtl:") + m_rtlSerial);
      pick = ui.cbSdrInput->count() - 1;
    }
    if (list.isEmpty()) {
      ui.cbSdrInput->addItem(QStringLiteral("RTL-SDR  ") + (problem.isEmpty() ? tr("(no dongle found)")
                                                                              : QStringLiteral("(%1)").arg(problem)),
                             QStringLiteral("rtl-none"));
      if (auto* model = qobject_cast<QStandardItemModel*>(ui.cbSdrInput->model()))
        if (QStandardItem* item = model->item(ui.cbSdrInput->count() - 1)) item->setEnabled(false);
    }
    if (pick >= 0) ui.cbSdrInput->setCurrentIndex(pick);
    ui.cbSdrRtlGain->addItem(tr("AGC"), -1);
    for (int g : RtlInput::gainSteps())
      ui.cbSdrRtlGain->addItem(QStringLiteral("%1 dB").arg(g / 10.0, 0, 'f', 1), g);
    const int gi = ui.cbSdrRtlGain->findData(m_rtlGain);
    ui.cbSdrRtlGain->setCurrentIndex(gi >= 0 ? gi : 0);
    ui.cbSdrRtlDirect->setChecked(m_rtlDirect);
    ui.sbSdrRtlPpm->setValue(m_rtlPpm);
  }
  // SDRplay receivers, the same way. The API lists only RSPs no program has
  // selected, so the one WS-MAP streams from stands in from the setting.
  {
    const QString problem = SdrplayInput::apiProblem();
    const QList<SdrplayInput::Rsp> list = problem.isEmpty() ? SdrplayInput::devices() : QList<SdrplayInput::Rsp>();
    int pick = -1;
    for (const SdrplayInput::Rsp& r : list) {
      ui.cbSdrInput->addItem(QStringLiteral("SDRplay  ") + r.label, QStringLiteral("sdrplay:") + r.serial);
      if (m_iqInput == "sdrplay" && pick < 0 && (m_playSerial.isEmpty() || r.serial == m_playSerial))
        pick = ui.cbSdrInput->count() - 1;
    }
    if (m_iqInput == "sdrplay" && pick < 0) {
      ui.cbSdrInput->addItem(QStringLiteral("SDRplay  ") + (m_playSerial.isEmpty() ? tr("first RSP found")
                             : QStringLiteral("SN ") + m_playSerial) + tr("  (streaming now)"),
                             QStringLiteral("sdrplay:") + m_playSerial);
      pick = ui.cbSdrInput->count() - 1;
    }
    if (list.isEmpty() && m_iqInput != "sdrplay") {
      ui.cbSdrInput->addItem(QStringLiteral("SDRplay  ") + (problem.isEmpty() ? tr("(no RSP found)")
                                                                              : QStringLiteral("(%1)").arg(problem)),
                             QStringLiteral("sdrplay-none"));
      if (auto* model = qobject_cast<QStandardItemModel*>(ui.cbSdrInput->model()))
        if (QStandardItem* item = model->item(ui.cbSdrInput->count() - 1)) item->setEnabled(false);
    }
    if (pick >= 0) ui.cbSdrInput->setCurrentIndex(pick);
    ui.cbSdrPlayAgc->setChecked(m_playAgc);
    ui.sbSdrPlayGr->setValue(m_playGr);
    ui.sbSdrPlayLna->setValue(m_playLna);
    ui.sbSdrPlayPpm->setValue(m_playPpm);
    ui.sbSdrPlayGr->setEnabled(!m_playAgc);
    connect(ui.cbSdrPlayAgc, &QCheckBox::toggled, ui.sbSdrPlayGr, [this](bool on) { ui.sbSdrPlayGr->setEnabled(!on); });
  }
  // Where an RTL-SDR / SDRplay window goes without WS, or with Follow WS off.
  // Typing a frequency or picking a band turns Follow WS off.
  auto mhzText = [](qint64 hz) {
    QString t = QString::number(hz / 1e6, 'f', 6);
    while (t.endsWith('0') && t.indexOf('.') < t.size() - 4) t.chop(1);
    return t;
  };
  ui.leSdrFreq->setText(m_sdrDialHz > 0 ? mhzText(m_sdrDialHz) : QString());
  ui.cbSdrFollowWs->setChecked(m_sdrFollowWs);
  connect(ui.leSdrFreq, &QLineEdit::textEdited, this, [this] { ui.cbSdrFollowWs->setChecked(false); });
  connect(ui.cbSdrBand, QOverload<int>::of(&QComboBox::activated), this, [this, mhzText](int i) {
    if (i <= 0) return;
    const QByteArray name = ui.cbSdrBand->itemText(i).section(' ', 0, 0).toLatin1();
    if (const flexbands::Band* b = flexbands::bandNamed(name.constData())) {
      ui.leSdrFreq->setText(mhzText(qint64(b->dial)));
      ui.cbSdrFollowWs->setChecked(false);
    }
    ui.cbSdrBand->setCurrentIndex(0);
  });
  if (m_focusSdrFreq) {
    ui.ioTabWidget->setCurrentWidget(ui.tabSdr);
    ui.leSdrFreq->setFocus();
    ui.leSdrFreq->selectAll();
  }
  // Only the selected input's box is shown: both at once do not fit the tab.
  auto flexSelected = [this] {
    const QString in = ui.cbSdrInput->currentData().toString();
    ui.gbSdrFlex->setVisible(!in.startsWith("rtl") && !in.startsWith("sdrplay"));
    ui.gbSdrFlex->setEnabled(in.startsWith("flex:"));
    ui.gbSdrRtl->setVisible(in.startsWith("rtl"));
    ui.gbSdrRtl->setEnabled(in.startsWith("rtl:"));
    ui.gbSdrPlay->setVisible(in.startsWith("sdrplay"));
    ui.gbSdrPlay->setEnabled(in.startsWith("sdrplay:"));
    ui.gbSdrFreq->setVisible(in.startsWith("rtl") || in.startsWith("sdrplay"));
    ui.gbSdrXvtr->setVisible(in.startsWith("rtl") || in.startsWith("sdrplay"));
  };
  connect(ui.cbSdrInput, QOverload<int>::of(&QComboBox::currentIndexChanged), this, flexSelected);
  // The address field shows the radio picked; typing an address picks "at the address below".
  connect(ui.cbSdrInput, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
    const QString in = ui.cbSdrInput->currentData().toString();
    if (in.startsWith("flex:") && in != "flex:@") ui.leSdrFlexHost->setText(in.mid(5));
  });
  connect(ui.leSdrFlexHost, &QLineEdit::textEdited, this, [this] {
    const int i = ui.cbSdrInput->findData(QStringLiteral("flex:@"));
    if (i >= 0) ui.cbSdrInput->setCurrentIndex(i);
  });
  flexSelected();
  fillFlexBands();
  // Transverter: one row per band, ticked = through a transverter with its own Fadd.
  {
    const QMap<int, double> ticked = xvtrbands::parse(m_xvtrFadd);
    int n = 0;
    const xvtrbands::Band* b = xvtrbands::bands(&n);
    ui.tblSdrXvtr->setRowCount(n);
    for (int r = 0; r < n; ++r) {
      auto* band = new QTableWidgetItem(QStringLiteral("%1  (%2)").arg(QLatin1String(b[r].name)).arg(b[r].base));
      band->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
      band->setCheckState(ticked.contains(b[r].base) ? Qt::Checked : Qt::Unchecked);
      band->setData(Qt::UserRole, b[r].base);
      auto* fadd = new QTableWidgetItem(ticked.contains(b[r].base)
                                          ? QString::number(ticked.value(b[r].base), 'g', 12) : QString());
      ui.tblSdrXvtr->setItem(r, 0, band);
      ui.tblSdrXvtr->setItem(r, 1, fadd);
    }
    ui.tblSdrXvtr->verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 6);
    ui.tblSdrXvtr->resizeColumnsToContents();
    ui.leSdrXvtrIf->setText(m_xvtrIf > 0.0 ? QString::number(m_xvtrIf, 'g', 12) : QString());
    connect(ui.pbSdrXvtrFill, &QPushButton::clicked, this, [this] { fillXvtr(false); });
    connect(ui.tblSdrXvtr, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
      if (item->column() == 0 && item->checkState() == Qt::Checked) fillXvtr(true);
    });
  }
  connect(ui.cbSdrFlexRate, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { fillFlexBands(); });
  connect(ui.cbSdrFlexPan, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { updateFlexRadios(); });
  m_discovery = new QUdpSocket(this);
  if (m_discovery->bind(QHostAddress(QHostAddress::AnyIPv4), 4992,
                        QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
    connect(m_discovery, &QUdpSocket::readyRead, this, [this] {
      while (m_discovery->hasPendingDatagrams()) {
        const QNetworkDatagram dg = m_discovery->receiveDatagram();
        FlexInput::Radio r;
        if (FlexInput::parseDiscovery(dg.data(), dg.senderAddress(), r))
          addFlexRadio(r.ip, r.label, r.usable, r.reason, r.freeSlot);
      }
    });
  }
}

// One FlexRadio in the SDR setup input list, keyed by address; a radio
// announces itself about once a second, so an entry also follows its state.
// Following SmartSDR needs a SmartSDR station on it; an own panadapter needs a
// free client slot.
namespace {
  constexpr int kFollowOk = Qt::UserRole + 1, kOwnOk = Qt::UserRole + 2, kReason = Qt::UserRole + 3;
}

void DevSetup::addFlexRadio(const QString& ip, const QString& label, bool followOk,
                            const QString& reason, bool ownOk)
{
  const QString key = QStringLiteral("flex:") + ip;
  int i = ui.cbSdrInput->findData(key);
  if (i < 0 && !ip.isEmpty() && ui.cbSdrInput->findData(QStringLiteral("flex:")) >= 0
      && m_flexHost.isEmpty()) i = ui.cbSdrInput->findData(QStringLiteral("flex:"));
  const QString text = QStringLiteral("FlexRadio  ") + label;
  if (i < 0) {
    ui.cbSdrInput->addItem(text, key);
    i = ui.cbSdrInput->count() - 1;
  } else {
    ui.cbSdrInput->setItemText(i, text);
    ui.cbSdrInput->setItemData(i, key);
  }
  ui.cbSdrInput->setItemData(i, followOk, kFollowOk);
  ui.cbSdrInput->setItemData(i, ownOk, kOwnOk);
  ui.cbSdrInput->setItemData(i, reason, kReason);
  updateFlexRadios();
}

void DevSetup::updateFlexRadios()
{
  const bool own = ui.cbSdrFlexPan->currentIndex() == 1;
  auto* model = qobject_cast<QStandardItemModel*>(ui.cbSdrInput->model());
  for (int i = 0; i < ui.cbSdrInput->count(); ++i) {
    const QString data = ui.cbSdrInput->itemData(i).toString();
    if (!data.startsWith("flex:") || data == "flex:@") continue;
    const bool ok = ui.cbSdrInput->itemData(i, own ? kOwnOk : kFollowOk).toBool();
    const QString why = own ? tr("No free client slot on this radio")
                            : ui.cbSdrInput->itemData(i, kReason).toString();
    ui.cbSdrInput->setItemData(i, ok ? QString() : why, Qt::ToolTipRole);
    if (model)
      if (QStandardItem* item = model->item(i))
        item->setEnabled(ok || i == ui.cbSdrInput->currentIndex());
  }
}

// One row per band: its name, the manual centre (editable, empty = Auto) and
// the Auto window for the chosen rate. Edits survive a rate change.
void DevSetup::fillFlexBands()
{
  QHash<QString, QString> manual;
  if (ui.tblSdrFlexBands->rowCount() == 0) {
    for (const QString& kv : m_flexCentres.split(';', SkipEmptyParts)) {
      const int eq = kv.indexOf('=');
      if (eq > 0) manual.insert(kv.left(eq).trimmed(), kv.mid(eq + 1).trimmed());
    }
  } else {
    for (int r = 0; r < ui.tblSdrFlexBands->rowCount(); ++r)
      manual.insert(ui.tblSdrFlexBands->item(r, 0)->text(),
                    ui.tblSdrFlexBands->item(r, 1)->text().trimmed());
  }
  const int rate = ui.cbSdrFlexRate->currentIndex() == 1 ? 96000 : 192000;
  int n = 0;
  const flexbands::Band* bands = flexbands::bands(&n);
  ui.tblSdrFlexBands->setRowCount(n);
  for (int r = 0; r < n; ++r) {
    const flexbands::Band& b = bands[r];
    const QString name = QString::fromLatin1(b.name);
    auto* band = new QTableWidgetItem(name);
    band->setFlags(Qt::ItemIsEnabled);
    auto* centre = new QTableWidgetItem(manual.value(name));
    centre->setToolTip(tr("Empty = Auto. A centre in MHz always wins on this band."));
    const uint64_t c = flexbands::autoCentre(b, rate);
    auto* window = new QTableWidgetItem(QStringLiteral("%1 - %2")
                                          .arg((c - rate / 2) / 1e6, 0, 'f', 3)
                                          .arg((c + rate / 2) / 1e6, 0, 'f', 3));
    window->setFlags(Qt::ItemIsEnabled);
    ui.tblSdrFlexBands->setItem(r, 0, band);
    ui.tblSdrFlexBands->setItem(r, 1, centre);
    ui.tblSdrFlexBands->setItem(r, 2, window);
  }
  ui.tblSdrFlexBands->verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 6);
  ui.tblSdrFlexBands->resizeColumnsToContents();
  ui.tblSdrFlexBands->setColumnWidth(1, qMax(ui.tblSdrFlexBands->columnWidth(1),
                                             fontMetrics().horizontalAdvance(QStringLiteral("0000.000000")) + 12));
}

// Fadd = band start - IF on the ticked bands; onlyEmpty: those without a Fadd yet.
void DevSetup::fillXvtr(bool onlyEmpty)
{
  bool ok = false;
  const double ifMhz = ui.leSdrXvtrIf->text().trimmed().replace(',', '.').toDouble(&ok);
  if (!ok || ifMhz <= 0.0) return;
  for (int r = 0; r < ui.tblSdrXvtr->rowCount(); ++r) {
    QTableWidgetItem* band = ui.tblSdrXvtr->item(r, 0);
    QTableWidgetItem* fadd = ui.tblSdrXvtr->item(r, 1);
    if (!band || !fadd || band->checkState() != Qt::Checked) continue;
    if (onlyEmpty && !fadd->text().trimmed().isEmpty()) continue;
    fadd->setText(QString::number(band->data(Qt::UserRole).toInt() - ifMhz, 'g', 12));
  }
}

//------------------------------------------------------- accept()
void DevSetup::accept()
{
  // Called when OK button is clicked.
  // Check to see whether SoundInThread must be restarted,
  // and save user parameters.

  m_myCall=ui.myCallEntry->text();
  m_myGrid=ui.myGridEntry->text();
  m_astroFont=ui.astroFont->value();
  m_myCallColor=ui.myCallColor->currentIndex();
  m_saveDir=ui.saveDirEntry->text();
  m_azelDir=ui.azelDirEntry->text();
  m_fCal=ui.fCalSpinBox->value();
  m_fAdd=ui.faddEntry->text().toDouble();
  m_udpPort=ui.sbPort->value();
  m_dB=ui.sb_dB->value();
  switch (ui.cbSampleRateMode->currentIndex()) {
    case 1: m_sampleRateModeOrZero =  96000; break;
    case 2: m_sampleRateModeOrZero = 128000; break;
    case 3: m_sampleRateModeOrZero = 192000; break;
    case 4: m_sampleRateModeOrZero = 256000; break;
    default: m_sampleRateModeOrZero = 0; break;   // Auto
  }
  m_linradHost=ui.leLinradHost->text().trimmed();
  if(m_linradHost.isEmpty()) m_linradHost = "127.0.0.1";
  m_linradTcpPort=ui.sbLinradTcpPort->value();
  m_otherUrl=ui.otherUrlBox->text().trimmed();
  m_livecqEnabled=ui.gbLiveCQ->isChecked();
  m_spotPSK=ui.cbSpotPSK->isChecked();
  m_spotPSKTcpIp=ui.cbSpotPSKTcpIp->isChecked();
  m_livecqOfficial=ui.cbLiveCQOfficial->isChecked();
  m_livecqN6NU=ui.cbLiveCQN6NU->isChecked();
  m_livecqCustom=ui.cbLiveCQCustom->isChecked();
  m_livecqW3szAppId=ui.cbLiveCQW3SZAppId->currentText();
  m_instanceId=ui.sbInstanceId->value();
  m_configName=ui.leConfigName->text().trimmed();
  const QString input = ui.cbSdrInput->currentData().toString();
  m_iqInput = input.startsWith("flex:") ? QStringLiteral("flex")
            : input.startsWith("rtl:")  ? QStringLiteral("rtl")
            : input.startsWith("sdrplay:") ? QStringLiteral("sdrplay") : QStringLiteral("network");
  if (m_iqInput == "flex") m_flexHost = input == "flex:@" ? ui.leSdrFlexHost->text().trimmed() : input.mid(5);
  if (m_iqInput == "rtl") m_rtlSerial = input.mid(4);
  m_rtlGain = ui.cbSdrRtlGain->currentData().toInt();
  m_rtlDirect = ui.cbSdrRtlDirect->isChecked();
  m_rtlPpm = ui.sbSdrRtlPpm->value();
  if (m_iqInput == "sdrplay") m_playSerial = input.mid(8);
  m_playAgc = ui.cbSdrPlayAgc->isChecked();
  m_playGr = ui.sbSdrPlayGr->value();
  m_playLna = ui.sbSdrPlayLna->value();
  m_playPpm = ui.sbSdrPlayPpm->value();
  bool ok = false;
  const double mhz = ui.leSdrFreq->text().trimmed().replace(',', '.').toDouble(&ok);
  if (ok && mhz >= 0.01 && mhz <= 50000.0) m_sdrDialHz = qint64(mhz * 1e6 + 0.5);   // RF behind a transverter
  m_sdrFollowWs = ui.cbSdrFollowWs->isChecked();
  m_flexRate = ui.cbSdrFlexRate->currentIndex() == 1 ? 96000 : 192000;
  m_flexPan = ui.cbSdrFlexPan->currentIndex() == 1 ? QStringLiteral("own") : QStringLiteral("follow");
  m_flexSlice = ui.cbSdrFlexSlice->currentIndex() > 0 ? ui.cbSdrFlexSlice->currentText() : QString();
  m_agHost = ui.leSdrFlexAg->text().trimmed();
  QStringList centres;
  for (int r = 0; r < ui.tblSdrFlexBands->rowCount(); ++r) {
    bool ok = false;
    const double mhz = ui.tblSdrFlexBands->item(r, 1)->text().trimmed().toDouble(&ok);
    if (ok && mhz > 0.0)
      centres << QStringLiteral("%1=%2").arg(ui.tblSdrFlexBands->item(r, 0)->text())
                                        .arg(mhz, 0, 'f', 6);
  }
  m_flexCentres = centres.join(';');
  QMap<int, double> ticked;
  for (int r = 0; r < ui.tblSdrXvtr->rowCount(); ++r) {
    QTableWidgetItem* band = ui.tblSdrXvtr->item(r, 0);
    bool ok = false;
    const double fadd = ui.tblSdrXvtr->item(r, 1)->text().trimmed().replace(',', '.').toDouble(&ok);
    if (band->checkState() == Qt::Checked && ok) ticked.insert(band->data(Qt::UserRole).toInt(), fadd);
  }
  m_xvtrFadd = xvtrbands::format(ticked);
  const double ifMhz = ui.leSdrXvtrIf->text().trimmed().replace(',', '.').toDouble(&ok);
  m_xvtrIf = ok && ifMhz > 0.0 ? ifMhz : 0.0;
  QDialog::accept();
}
