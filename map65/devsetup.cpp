#include "devsetup.h"
#include "mainwindow.h"
#include "sample_rates.h"
#include <QTextStream>
#include <QDebug>
#include <cstdio>
#include <portaudio.h>
#include <vector>
#include <QApplication>
#include <QColorDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QStringList>
#include <QSerialPortInfo>
#include <QRegularExpression>
#include <QNetworkDatagram>
#include <QUdpSocket>
#include "flexxpol.h"
#include "../qmap/rtlinput.h"
#include "../qmap/sdrplayinput.h"
#include "../qmap/xvtrbands.h"
#include <QMap>
#include <QTableWidgetItem>
#include <QHeaderView>

#if !defined(Q_OS_WIN)
extern "C" {
    void ptt_set_override(const char *path);
}
#endif

static QStringList enumeratePorts()
{
    QStringList result;

    QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts();

    for (auto const& p : ports)
    {
        if (!p.portName().contains("NULL"))
        {
            QString loc = p.systemLocation();
            loc.remove(QRegularExpression{R"(^\\\\\.\\)"});
            result << loc;
        }
    }

    std::sort(result.begin(), result.end(), [](QString const& a, QString const& b) {
        QRegularExpression re{"(\\d+)$"};
        auto ma = re.match(a);
        auto mb = re.match(b);

        if (ma.hasMatch() && mb.hasMatch())
            return ma.captured(1).toInt() < mb.captured(1).toInt();

        return a < b;
    });

    return result;
}

#define MAXDEVICES 1024 // was 200

//----------------------------------------------------------- DevSetup()
DevSetup::DevSetup(MainWindow *parent)
    : QDialog(parent),
      mw(parent)
{
  ui.setupUi(this);	//setup the dialog form
  // All five sample-rate buttons (256000 ... 95238 Hz, highest first) are in
  // the .ui now; only the 256 kHz one needs the code-side check:
  if (usableSampleRateCode(4) != 4) ui.rb256000->setEnabled(false);   // 32-bit build
  for (QRadioButton* rb : {ui.networkRadioButton, ui.soundCardRadioButton, ui.flexRadioButton,
                           ui.rtlRadioButton, ui.sdrplayRadioButton})
    connect(rb, &QRadioButton::toggled, this, [this](bool) { updateRateButtons(); });
  // Color Selector: remember the row whose R, G or B box had the focus last.
  connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* now) {
    for (int row = 0; row < 5; ++row)
      for (int c = 0; c < 3; ++c)
        if (now && (now == colorBox(row, c) || now->parentWidget() == colorBox(row, c))) {
          m_colorRow = row;
          return;
        }
  });
  m_restartSoundIn=false;
  m_restartSoundOut=false;

  // One-time item setup; current selection is restored per-open in initDlg().
  // Signals blocked: QComboBox::addItem() on an initially-empty combo
  // auto-selects the first item added and fires currentIndexChanged(0),
  // which -- since setupUi() already wired up the on_..._currentIndexChanged
  // auto-connect above -- would otherwise call applyColorPreset("Classic")
  // right here in the constructor, silently resetting every persisted
  // color value back to Classic before initDlg() ever runs.
  ui.colorPresetComboBox->blockSignals(true);
  ui.colorPresetComboBox->addItem("Classic");
  ui.colorPresetComboBox->addItem("Black on white");
  ui.colorPresetComboBox->addItem("White on Blue");
  ui.colorPresetComboBox->addItem("Custom");
  ui.colorPresetComboBox->blockSignals(false);

  // FlexRadio: H and V must be on different SCUs; say so while they are not.
  ui.labFlexScuWarn->hide();
  connect(ui.cbFlexAntH, &QComboBox::currentTextChanged, this, &DevSetup::updateFlexScuWarn);
  connect(ui.cbFlexAntV, &QComboBox::currentTextChanged, this, &DevSetup::updateFlexScuWarn);
  connect(ui.cbXpol, &QCheckBox::toggled, this, &DevSetup::updateFlexScuWarn);
  connect(ui.flexRadioButton, &QRadioButton::toggled, this, &DevSetup::updateFlexScuWarn);
}

void DevSetup::updateFlexScuWarn()
{
  const QString w = ui.flexRadioButton->isChecked() && ui.cbXpol->isChecked()
      ? FlexXpolInput::sameScuWarning(ui.cbFlexAntH->currentText(), ui.cbFlexAntV->currentText())
      : QString();
  ui.labFlexScuWarn->setText(w);
  ui.labFlexScuWarn->setVisible(!w.isEmpty());
}

DevSetup::~DevSetup()
{
}

void DevSetup::initDlg()
{
  int k,id;
  
  // Use heap-allocated vectors instead of stack arrays
  std::vector<int> minChan(MAXDEVICES);
  std::vector<int> maxChan(MAXDEVICES);
  std::vector<int> minSpeed(MAXDEVICES);
  std::vector<int> maxSpeed(MAXDEVICES);
  
  // Use a unique pointer or vector for the 2D char array
  struct DeviceName {
    char name[50];
  };
  std::vector<DeviceName> hostAPI_DeviceName(MAXDEVICES);

  char s[256];
  int numDevices = Pa_GetDeviceCount();
  
  if (numDevices > MAXDEVICES) {
      numDevices = MAXDEVICES;
  }

  // Pass the pointers to the data inside the vectors
getDev(&numDevices,
       reinterpret_cast<char (*)[50]>(hostAPI_DeviceName.data()),
       minChan.data(), maxChan.data(), minSpeed.data(), maxSpeed.data());
  
k = 0;
for (id = 0; id < numDevices; id++) {

    if (!(g_sampleRate >= minSpeed[id] && g_sampleRate <= maxSpeed[id]))
        continue;


#ifdef _WIN32
    // MME, plus ASIO when the libportaudio DLL has it: X-pol 4-channel cards
    // (e.g. Terratec DMX 6Fire) deliver all 4 inputs only through ASIO (OK1DIX).
    if (!QString(hostAPI_DeviceName[id].name).contains("MME") &&
        !QString(hostAPI_DeviceName[id].name).startsWith("ASIO"))
        continue;
#endif

    // Now safe to add to list
    m_inDevList[k] = id;

    snprintf(s, sizeof(s), "%2d   %d  %-49.49s",
             id, maxChan[id], hostAPI_DeviceName[id].name);

    ui.comboBoxSndIn->addItem(QString(s));
    k++;
  }

  const PaDeviceInfo *pdi;
  int nchout;
  char p2[256];

  k=0;
  for (id = 0; id < numDevices; id++) {

    pdi = Pa_GetDeviceInfo(id);
    if (!pdi) continue;

    nchout = pdi->maxOutputChannels;
    if (nchout < 1)
        continue;

    QString devName = QString(pdi->name);

#ifdef __linux__
    QString lower = devName.toLower();

    // Only allow plug/resampling devices for TX
    bool isPlug =
        lower.contains("default")  ||
        lower.contains("dmix")     ||
        lower.contains("pulse")    ||
        lower.contains("pipewire") ||
        !lower.contains("hw:");    // reject raw hw: devices

    if (!isPlug)
        continue;
#endif

    const char* api = Pa_GetHostApiInfo(pdi->hostApi)->name;

    // Skip WASAPI and WDM-KS for TX (Windows only)
    if (strstr(api, "WASAPI") || strstr(api,"WDM-KS"))
        continue;

    // Now safe to add to list
    m_outDevList[k++] = id;

    // Determine label
    const char* p1 = "";
    if (strstr(api, "MME"))     p1 = "MME";
    if (strstr(api, "Direct"))  p1 = "DirectX";
    if (strstr(api, "ASIO"))    p1 = "ASIO";
    if (strstr(api, "ALSA"))    p1 = "ALSA";

    snprintf(p2, sizeof(p2), "%2d   %-8.8s  %-39.39s",
             id, p1, pdi->name);

    ui.comboBoxSndOut->addItem(QString(p2));
  }
  ui.myCallEntry->setText(mw->m_myCall);
  ui.myGridEntry->setText(mw->m_myGrid);
  ui.idIntSpinBox->setValue(mw->m_idInt);

  ui.pttComboBox->clear();
  ui.pttComboBox->addItem("NONE");

  // unified cross-platform enumeration
  QStringList ports = enumeratePorts();
  for (auto const& p : ports)
      ui.pttComboBox->addItem(p);

  // restore saved selection
  QString saved = mw->m_pttPath;
  int idx = ui.pttComboBox->findText(saved);
  if (idx >= 0)
      ui.pttComboBox->setCurrentIndex(idx);

  // backend override (Linux/macOS only)
  #if !defined(Q_OS_WIN)
  if (ui.pttComboBox->currentText() != "NONE")
      ptt_set_override(ui.pttComboBox->currentText().toUtf8().constData());
  else
      ptt_set_override(nullptr);
  #endif
  
  oldSampleRate = sampleRateForCode(mw->m_fs96000);

  ui.astroFont->setValue(mw->m_astroFont);
  ui.cbXpol->setChecked(mw->m_xpol);
  ui.rbAntennaX->setChecked(mw->m_xpolx);
  ui.saveDirEntry->setText(mw->m_saveDir);
  ui.azelDirEntry->setText(mw->m_azelDir);
  ui.call3PathEntry->setText(mw->m_call3PathUser);
  if (ui.call3PathEntry->text().trimmed().isEmpty()) ui.call3PathEntry->setText(mw->m_dataDir + "/CALL3.TXT");
  ui.editorEntry->setText(mw->m_editorCommand);
  ui.dxccEntry->setText(mw->m_dxccPfx);
  ui.timeoutSpinBox->setValue(mw->m_timeout);
  ui.dPhiSpinBox->setValue(mw->m_dPhi);
  ui.fCalSpinBox->setValue(mw->m_fCal);
  ui.faddEntry->setText(QString::number(mw->m_fAdd,'f',3));
  const bool builtIn = mw->m_flexInput || mw->m_rtlInput || mw->m_sdrplayInput;
  ui.networkRadioButton->setChecked(mw->m_network && !builtIn);
  ui.soundCardRadioButton->setChecked(!mw->m_network && !builtIn);
  ui.flexRadioButton->setChecked(mw->m_flexInput);
  ui.rtlRadioButton->setChecked(mw->m_rtlInput);
  ui.sdrplayRadioButton->setChecked(mw->m_sdrplayInput);
  // Swap I/Q and Gain scale the sound-card input only (the toggled slot
  // runs only on a change, so set them here for the dialog as it opens).
  ui.cbIQswap->setEnabled(ui.soundCardRadioButton->isChecked());
  ui.sb_dB->setEnabled(ui.soundCardRadioButton->isChecked());
  // The radio: the list fills from the radios' broadcasts as they come in
  // (about once a second each); the IP field holds what is used.
  ui.cbFlexRadio->addItem(tr("First radio found"), QString());
  ui.cbFlexRadio->addItem(tr("At this address:"), QStringLiteral("@"));
  ui.leFlexHost->setText(mw->m_flexHost);
  ui.cbFlexRadio->setCurrentIndex(mw->m_flexHost.isEmpty() ? 0 : 1);
  connect(ui.cbFlexRadio, QOverload<int>::of(&QComboBox::activated), this, [this](int i) {
    const QString ip = ui.cbFlexRadio->itemData(i).toString();
    if (ip != QLatin1String("@")) ui.leFlexHost->setText(ip);         // "" = first found
    else ui.leFlexHost->setFocus();
  });
  connect(ui.leFlexHost, &QLineEdit::textEdited, this, [this](const QString& t) {
    const int i = ui.cbFlexRadio->findData(t.trimmed().isEmpty() ? QString() : t.trimmed());
    ui.cbFlexRadio->setCurrentIndex(i >= 0 ? i : 1);
  });
  m_discovery = new QUdpSocket(this);
  if (m_discovery->bind(QHostAddress(QHostAddress::AnyIPv4), 4992,
                        QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
    connect(m_discovery, &QUdpSocket::readyRead, this, [this] {
      while (m_discovery->hasPendingDatagrams()) {
        const QNetworkDatagram dg = m_discovery->receiveDatagram();
        FlexXpolInput::Radio r;
        if (FlexXpolInput::parseDiscovery(dg.data(), dg.senderAddress(), r))
          addFlexRadio(r.ip, r.label,
                       r.freeSlot ? (r.smartSdr ? tr("In use by another program (SmartSDR, a bridge): attach to it, "
                                                     "or own panadapters (a client slot is free)")
                                                : tr("A client slot is free: own panadapters"))
                                  : (r.smartSdr ? tr("In use and no client slot free: Attach to SmartSDR only")
                                                : tr("No free client slot")));
      }
    });
  }
  ui.cbFlexAntH->setCurrentText(mw->m_flexAntH);
  ui.cbFlexAntV->setCurrentText(mw->m_flexAntV);
  updateFlexScuWarn();
  ui.cbFlexCalTune->setChecked(mw->m_flexCalOnTune);
  ui.cbFlexVFollow->setChecked(mw->m_flexVFollowsH);
  ui.cbFlexMode->setCurrentIndex(mw->m_flexAttach ? 1 : 0);
  on_flexRadioButton_toggled(mw->m_flexInput);
  // RTL-SDR: the dongles plugged in (a dongle open in EME65 itself cannot be
  // asked for its serial number, so the saved one stands in for it), the
  // tuner's gain steps, the frequency correction.
  const QString rtlProblem = RtlInput::libraryProblem();
  if (!rtlProblem.isEmpty()) {
    ui.cbRtlDongle->addItem(rtlProblem, QString());
    ui.rtlRadioButton->setEnabled(mw->m_rtlInput);    // still selectable to leave it
    ui.rtlRadioButton->setToolTip(rtlProblem);
  } else {
    ui.cbRtlDongle->addItem(tr("First dongle found"), QString());
    for (const RtlInput::Dongle& g : RtlInput::dongles())
      if (!g.serial.isEmpty()) ui.cbRtlDongle->addItem(g.label, g.serial);
    if (!mw->m_rtlSerial.isEmpty() && ui.cbRtlDongle->findData(mw->m_rtlSerial) < 0)
      ui.cbRtlDongle->addItem(tr("SN %1 (in use or not plugged in)").arg(mw->m_rtlSerial), mw->m_rtlSerial);
    ui.cbRtlDongle->setCurrentIndex(std::max(0, ui.cbRtlDongle->findData(mw->m_rtlSerial)));
  }
  for (int g : RtlInput::gainSteps()) ui.cbRtlGain->addItem(tr("%1 dB").arg(g / 10.0, 0, 'f', 1), g);
  {
    int best = 0;
    for (int i = 1; i < ui.cbRtlGain->count(); ++i)
      if (std::abs(ui.cbRtlGain->itemData(i).toInt() - mw->m_rtlGain)
          < std::abs(ui.cbRtlGain->itemData(best).toInt() - mw->m_rtlGain)) best = i;
    ui.cbRtlGain->setCurrentIndex(best);
  }
  ui.sbRtlPpm->setValue(mw->m_rtlPpm);
  ui.cbRtlAgc->setChecked(mw->m_rtlAgc);
  ui.cbRtlBiasTee->setChecked(mw->m_rtlBiasTee);
  ui.sbRtlLevel->setValue(mw->m_rtlLevel);
  connect(ui.cbRtlAgc, &QCheckBox::toggled, this, [this] {
    ui.cbRtlGain->setEnabled(ui.rtlRadioButton->isChecked() && !ui.cbRtlAgc->isChecked());
  });
  on_rtlRadioButton_toggled(mw->m_rtlInput);
  // SDRplay: the RSPs the API lists (one EME65 itself has open is not
  // listed, so the saved serial number stands in for it).
  const QString sdrplayProblem = SdrplayInput::apiProblem();
  if (!sdrplayProblem.isEmpty()) {
    ui.cbSdrplayRsp->addItem(sdrplayProblem, QString());
    ui.sdrplayRadioButton->setEnabled(mw->m_sdrplayInput);    // still selectable to leave it
    ui.sdrplayRadioButton->setToolTip(sdrplayProblem);
  } else {
    ui.cbSdrplayRsp->addItem(tr("First RSP found"), QString());
    for (const SdrplayInput::Rsp& r : SdrplayInput::devices())
      if (!r.serial.isEmpty()) ui.cbSdrplayRsp->addItem(r.label, r.serial);
    // The one EME65 streams from now is not "in use or not plugged in"
    // (DL1SUZ 12-02 read that as EME65 not finding his RSP).
    const bool streamingHere = mw->m_sdrplayInput && mw->m_sdrplay && mw->m_sdrplay->isOpen();
    if (!mw->m_sdrplaySerial.isEmpty() && ui.cbSdrplayRsp->findData(mw->m_sdrplaySerial) < 0)
      ui.cbSdrplayRsp->addItem(streamingHere ? tr("SN %1 (streaming now)").arg(mw->m_sdrplaySerial)
                                             : tr("SN %1 (in use by another program, or not plugged in)").arg(mw->m_sdrplaySerial),
                               mw->m_sdrplaySerial);
    ui.cbSdrplayRsp->setCurrentIndex(std::max(0, ui.cbSdrplayRsp->findData(mw->m_sdrplaySerial)));
  }
  ui.cbSdrplayTuner->setCurrentIndex(mw->m_sdrplayTuner == 2 ? 1 : 0);
  ui.sbSdrplayPpm->setValue(mw->m_sdrplayPpm);
  ui.sbSdrplayLna->setValue(mw->m_sdrplayLna);
  ui.cbSdrplayAgc->setChecked(mw->m_sdrplayAgc);
  ui.sbSdrplayGr->setValue(mw->m_sdrplayGr);
  ui.cbSdrplayBiasTee->setChecked(mw->m_sdrplayBiasTee);
  ui.sbSdrplayLevel->setValue(mw->m_sdrplayLevel);
  connect(ui.cbSdrplayAgc, &QCheckBox::toggled, this, [this] {
    const bool on = ui.sdrplayRadioButton->isChecked() && !ui.cbSdrplayAgc->isChecked();
    ui.label_SdrplayGr->setEnabled(on);
    ui.sbSdrplayGr->setEnabled(on);
  });
  // Transverter: one row per band, ticked = through a transverter with its own Fadd.
  {
    const QMap<int, double> ticked = xvtrbands::parse(mw->m_xvtrFadd);
    int n = 0;
    const xvtrbands::Band* b = xvtrbands::bands(&n);
    ui.tblSdrXvtr->setRowCount(n);
    for (int row = 0; row < n; ++row) {
      auto* band = new QTableWidgetItem(QStringLiteral("%1  (%2)").arg(QLatin1String(b[row].name)).arg(b[row].base));
      band->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
      band->setCheckState(ticked.contains(b[row].base) ? Qt::Checked : Qt::Unchecked);
      band->setData(Qt::UserRole, b[row].base);
      auto* fadd = new QTableWidgetItem(ticked.contains(b[row].base)
                                          ? QString::number(ticked.value(b[row].base), 'g', 12) : QString());
      ui.tblSdrXvtr->setItem(row, 0, band);
      ui.tblSdrXvtr->setItem(row, 1, fadd);
    }
    ui.tblSdrXvtr->verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 6);
    ui.tblSdrXvtr->resizeColumnsToContents();
    ui.leSdrXvtrIf->setText(mw->m_xvtrIf > 0.0 ? QString::number(mw->m_xvtrIf, 'g', 12) : QString());
    connect(ui.pbSdrXvtrFill, &QPushButton::clicked, this, [this] { fillXvtr(false); });
    connect(ui.tblSdrXvtr, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
      if (item->column() == 0 && item->checkState() == Qt::Checked) fillXvtr(true);
    });
    auto xvtrOn = [this] {
      ui.gbSdrXvtr->setEnabled(ui.rtlRadioButton->isChecked() || ui.sdrplayRadioButton->isChecked());
    };
    connect(ui.rtlRadioButton, &QRadioButton::toggled, this, xvtrOn);
    connect(ui.sdrplayRadioButton, &QRadioButton::toggled, this, xvtrOn);
    xvtrOn();
  }
  on_sdrplayRadioButton_toggled(mw->m_sdrplayInput);
  // Level acts while it is turned, on the input that streams now: with OK
  // only, turning it seemed to do nothing (DL1SUZ, 2026-12-03). Cancel puts
  // the saved level back.
  connect(ui.sbRtlLevel, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int db) {
    if (mw->m_rtl) mw->m_rtl->setLevelDb(db);
  });
  connect(ui.sbSdrplayLevel, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int db) {
    if (mw->m_sdrplay) mw->m_sdrplay->setLevelDb(db);
  });
  connect(this, &QDialog::rejected, this, [this] {
    if (mw->m_rtl) mw->m_rtl->setLevelDb(mw->m_rtlLevel);
    if (mw->m_sdrplay) mw->m_sdrplay->setLevelDb(mw->m_sdrplayLevel);
  });
  showRateCode(mw->m_fs96000);
  updateRateButtons();
  ui.rbIQXT->setChecked(mw->m_bIQxt);
  ui.rbSi570->setChecked(!mw->m_bIQxt);
  ui.mult570TxSpinBox->setEnabled(mw->m_bIQxt);
  ui.comboBoxSndIn->setEnabled(!mw->m_network);
  ui.comboBoxSndIn->setCurrentIndex(mw->m_nDevIn);
  ui.comboBoxSndOut->setCurrentIndex(mw->m_nDevOut);
  ui.sbPort->setValue(mw->m_udpPort);
  ui.cbIQswap->setChecked(mw->m_IQswap);
  ui.cbInitIQplus->setChecked(mw->m_initIQplus);
  ui.sb_dB->setValue(mw->m_dB);
  ui.mult570SpinBox->setValue(mw->m_mult570);
  ui.mult570TxSpinBox->setValue(mw->m_mult570Tx);
  ui.cal570SpinBox->setValue(mw->m_cal570);
  ui.sbTxOffset->setValue(mw->m_TxOffset);
  ::sscanf (mw->m_colors.toLatin1(),"%2x%2x%2x%2x%2x%2x%2x%2x%2x%2x%2x%2x%2x%2x%2x",
            &r,&g,&b,&r0,&g0,&b0,&r1,&g1,&b1,&r2,&g2,&b2,&r3,&g3,&b3);
  updateColorLabels();
  // Restoring from mw->m_colors below, not applying a preset -- suppress
  // the individual valueChanged handlers' own "switch to Custom" reaction
  // while these 15 values are set, then restore the preset dropdown to
  // whatever was actually persisted (blocked so it doesn't re-fire and
  // overwrite the just-restored values with hardcoded preset numbers).
  m_applyingPreset = true;
  ui.sbBackgroundRed->setValue(r);
  ui.sbBackgroundGreen->setValue(g);
  ui.sbBackgroundBlue->setValue(b);
  ui.sbRed0->setValue(r0);
  ui.sbRed1->setValue(r1);
  ui.sbRed2->setValue(r2);
  ui.sbRed3->setValue(r3);
  ui.sbGreen0->setValue(g0);
  ui.sbGreen1->setValue(g1);
  ui.sbGreen2->setValue(g2);
  ui.sbGreen3->setValue(g3);
  ui.sbBlue0->setValue(b0);
  ui.sbBlue1->setValue(b1);
  ui.sbBlue2->setValue(b2);
  ui.sbBlue3->setValue(b3);
  m_applyingPreset = false;

  ui.colorPresetComboBox->blockSignals(true);
  int presetIdx = ui.colorPresetComboBox->findText(mw->m_colorPreset);
  if (presetIdx < 0) presetIdx = ui.colorPresetComboBox->findText("Classic");
  ui.colorPresetComboBox->setCurrentIndex(presetIdx);
  ui.colorPresetComboBox->blockSignals(false);

  mw->m_paInDevice=m_inDevList[mw->m_nDevIn];
  mw->m_paOutDevice=m_outDevList[mw->m_nDevOut];

  ui.otherUrlBox->setText(mw->m_otherUrl);
  ui.LiveCQ_groupBox->setChecked(mw->m_livecqEnabled);
  ui.cbLiveCQOfficial->setChecked(mw->m_livecqOfficial);
  ui.cbLiveCQN6NU->setChecked(mw->m_livecqN6NU);
  ui.cbLiveCQCustom->setChecked(mw->m_livecqCustom);
  ui.cbLiveCQW3SZAppId->setCurrentText(mw->m_livecqW3szAppId);
  ui.cbLiveCQW3SZAppId->setEnabled(mw->m_livecqOfficial);
  // the program name for w3sz.com only matters while that destination is on
  connect(ui.cbLiveCQOfficial, &QCheckBox::toggled, ui.cbLiveCQW3SZAppId, &QComboBox::setEnabled);
  
  ui.pskBox->setChecked(mw->m_spot_to_psk_reporter);
  ui.pskReporterTcpIpBox->setChecked(mw->m_psk_reporter_tcpip);
}

//------------------------------------------------------- accept()
// "..." next to the CALL3.TXT field: pick an existing file, or type a new
// one -- QFileDialog::getSaveFileName allows naming a not-yet-existing
// CALL3.TXT while still constraining the directory to one that exists.
void DevSetup::on_call3BrowseButton_clicked()
{
  QString start = ui.call3PathEntry->text().trimmed();
  if (start.isEmpty()) start = mw->m_dataDir + "/CALL3.TXT";
  const QString f = QFileDialog::getSaveFileName(this, "Select CALL3.TXT",
                                                 start, "CALL3 files (*.TXT *.txt);;All files (*)",
                                                 nullptr, QFileDialog::DontConfirmOverwrite);
  if (!f.isEmpty()) ui.call3PathEntry->setText(f);
}

void DevSetup::accept()
{
  // Called when OK button is clicked.
  // Check to see whether SoundInThread must be restarted,
  // and save user parameters.

  int newSampleRate = sampleRateForCode(selectedRateCode());

  emit sampleRateChanged(newSampleRate);

  bool restartNeeded = false;

  // The buffers are sized for the rate EME65 started with (95238 shares
  // 96000's): any other size needs a restart, also after a change made
  // earlier and not yet restarted.
  if ((newSampleRate == 95238 ? 96000 : newSampleRate) != g_sampleRate)
    restartNeeded = true;

  if(mw->m_network!=ui.networkRadioButton->isChecked() or
     mw->m_flexInput!=ui.flexRadioButton->isChecked() or
     mw->m_rtlInput!=ui.rtlRadioButton->isChecked() or
     mw->m_sdrplayInput!=ui.sdrplayRadioButton->isChecked() or
     (ui.sdrplayRadioButton->isChecked() and
      (mw->m_sdrplaySerial!=ui.cbSdrplayRsp->currentData().toString() or
       mw->m_sdrplayTuner!=ui.cbSdrplayTuner->currentIndex()+1 or
       mw->m_sdrplayBiasTee!=ui.cbSdrplayBiasTee->isChecked() or
       mw->m_sdrplayPpm!=ui.sbSdrplayPpm->value() or
       mw->m_fs96000!=selectedRateCode())) or
     (ui.rtlRadioButton->isChecked() and
      (mw->m_rtlSerial!=ui.cbRtlDongle->currentData().toString() or
       mw->m_rtlGain!=ui.cbRtlGain->currentData().toInt() or
       mw->m_rtlAgc!=ui.cbRtlAgc->isChecked() or
       mw->m_rtlBiasTee!=ui.cbRtlBiasTee->isChecked() or
       mw->m_rtlPpm!=ui.sbRtlPpm->value() or
       mw->m_fs96000!=selectedRateCode())) or
     (ui.flexRadioButton->isChecked() and
      (mw->m_flexHost!=ui.leFlexHost->text().trimmed() or
       mw->m_flexAntH!=ui.cbFlexAntH->currentText().trimmed().toUpper() or
       mw->m_flexAntV!=ui.cbFlexAntV->currentText().trimmed().toUpper() or
       mw->m_flexAttach!=(ui.cbFlexMode->currentIndex()==1) or
       mw->m_fs96000!=selectedRateCode())) or
     mw->m_nDevIn!=ui.comboBoxSndIn->currentIndex() or
     mw->m_paInDevice!=m_inDevList[mw->m_nDevIn] or
     mw->m_xpol!=ui.cbXpol->isChecked() or
     mw->m_udpPort!=ui.sbPort->value()) m_restartSoundIn=true;

  if(mw->m_nDevOut!=ui.comboBoxSndOut->currentIndex() or
     mw->m_paOutDevice!=m_outDevList[mw->m_nDevOut]) m_restartSoundOut=true;

  // Calls in capitals, the grid as JO42gb, whatever was typed ("SM4GGc", SM4GGC)
  mw->m_myCall=ui.myCallEntry->text().trimmed().toUpper();
  QString const grid=ui.myGridEntry->text().trimmed();
  mw->m_myGrid=grid.left(4).toUpper() + grid.mid(4).toLower();
  mw->m_idInt=ui.idIntSpinBox->value();
  
  mw->m_pttPath = ui.pttComboBox->currentText();
      if (mw->m_pttPath.startsWith("COM"))
          mw->m_pttPortNumber = mw->m_pttPath.mid(3).toInt();
      else
        mw->m_pttPortNumber = 1;

#if !defined(Q_OS_WIN)
    if (ui.pttComboBox->currentText() != "NONE")
        ptt_set_override(ui.pttComboBox->currentText().toUtf8().constData());
    else
        ptt_set_override(nullptr);
#endif
  
  mw->m_astroFont=ui.astroFont->value();
  mw->m_xpol=ui.cbXpol->isChecked();
  mw->m_xpolx=ui.rbAntennaX->isChecked();
  mw->m_saveDir=ui.saveDirEntry->text();
  mw->m_azelDir=ui.azelDirEntry->text();
  {
    // CALL3.TXT path: blank means "use the default in the data dir". A
    // non-blank path must sit in an EXISTING directory -- Fortran's
    // open(status='unknown') creates a missing file happily but fails hard
    // on a missing directory, and that failure would surface inside the
    // decoder rather than here. Reject and keep the previous setting.
    const QString c3 = ui.call3PathEntry->text().trimmed();
    if (c3.isEmpty()) {
      mw->m_call3PathUser.clear();
    } else if (QFileInfo {c3}.absoluteDir().exists()) {
      mw->m_call3PathUser = c3;
    } else {
      QMessageBox::warning(this, "EME65",
        QString("CALL3.TXT directory does not exist:") + QChar(0x0A)
        + QFileInfo {c3}.absolutePath() + QChar(0x0A) + QChar(0x0A)
        + "Keeping the previous setting.");
    }
    mw->pushCall3PathToDecoder();
  }
  mw->m_editorCommand=ui.editorEntry->text();
  mw->m_dxccPfx=ui.dxccEntry->text();
  mw->m_timeout=ui.timeoutSpinBox->value();
  mw->m_dPhi=ui.dPhiSpinBox->value();
  mw->m_fCal=ui.fCalSpinBox->value();
  mw->m_fAdd=ui.faddEntry->text().toDouble();
  {
    QMap<int, double> ticked;
    for (int row = 0; row < ui.tblSdrXvtr->rowCount(); ++row) {
      QTableWidgetItem* band = ui.tblSdrXvtr->item(row, 0);
      bool ok = false;
      const double fadd = ui.tblSdrXvtr->item(row, 1)->text().trimmed().replace(',', '.').toDouble(&ok);
      if (band->checkState() == Qt::Checked && ok) ticked.insert(band->data(Qt::UserRole).toInt(), fadd);
    }
    mw->m_xvtrFadd = xvtrbands::format(ticked);
    bool ok = false;
    const double ifMhz = ui.leSdrXvtrIf->text().trimmed().replace(',', '.').toDouble(&ok);
    mw->m_xvtrIf = ok && ifMhz > 0.0 ? ifMhz : 0.0;
  }
  mw->m_network=ui.networkRadioButton->isChecked();
  mw->m_flexInput=ui.flexRadioButton->isChecked();
  mw->m_flexHost=ui.leFlexHost->text().trimmed();   // the list only fills this in
  mw->m_flexAntH=ui.cbFlexAntH->currentText().trimmed().toUpper();
  mw->m_flexAntV=ui.cbFlexAntV->currentText().trimmed().toUpper();
  mw->m_flexCalOnTune=ui.cbFlexCalTune->isChecked();
  mw->m_flexVFollowsH=ui.cbFlexVFollow->isChecked();
  mw->m_flexAttach=ui.cbFlexMode->currentIndex()==1;
  mw->m_rtlInput=ui.rtlRadioButton->isChecked();
  mw->m_rtlSerial=ui.cbRtlDongle->currentData().toString();
  mw->m_rtlGain=ui.cbRtlGain->currentData().toInt();
  mw->m_rtlPpm=ui.sbRtlPpm->value();
  mw->m_rtlAgc=ui.cbRtlAgc->isChecked();
  mw->m_rtlBiasTee=ui.cbRtlBiasTee->isChecked();
  mw->m_rtlLevel=ui.sbRtlLevel->value();      // live: the main window applies it after OK
  mw->m_sdrplayInput=ui.sdrplayRadioButton->isChecked();
  mw->m_sdrplaySerial=ui.cbSdrplayRsp->currentData().toString();
  mw->m_sdrplayTuner=ui.cbSdrplayTuner->currentIndex()+1;
  mw->m_sdrplayPpm=ui.sbSdrplayPpm->value();
  mw->m_sdrplayBiasTee=ui.cbSdrplayBiasTee->isChecked();
  mw->m_sdrplayLna=ui.sbSdrplayLna->value();  // these three live, after OK
  mw->m_sdrplayAgc=ui.cbSdrplayAgc->isChecked();
  mw->m_sdrplayGr=ui.sbSdrplayGr->value();
  mw->m_sdrplayLevel=ui.sbSdrplayLevel->value();
  mw->m_fs96000 = selectedRateCode();
  mw->m_bIQxt=ui.rbIQXT->isChecked();
  mw->m_nDevIn=ui.comboBoxSndIn->currentIndex();
  mw->m_paInDevice=m_inDevList[mw->m_nDevIn];
  mw->m_nDevOut=ui.comboBoxSndOut->currentIndex();
  mw->m_paOutDevice=m_outDevList[mw->m_nDevOut];
  mw->m_udpPort=ui.sbPort->value();
  mw->m_IQswap=ui.cbIQswap->isChecked();
  mw->m_initIQplus=ui.cbInitIQplus->isChecked();
  mw->m_dB=ui.sb_dB->value();
  mw->m_mult570=ui.mult570SpinBox->value();
  mw->m_mult570Tx=ui.mult570TxSpinBox->value();
  mw->m_cal570=ui.cal570SpinBox->value();
  mw->m_TxOffset=ui.sbTxOffset->value();
  mw->m_otherUrl=ui.otherUrlBox->text().trimmed();
  mw->m_livecqEnabled=ui.LiveCQ_groupBox->isChecked();
  mw->m_livecqOfficial=ui.cbLiveCQOfficial->isChecked();
  mw->m_livecqN6NU=ui.cbLiveCQN6NU->isChecked();
  mw->m_livecqCustom=ui.cbLiveCQCustom->isChecked();
  mw->m_livecqW3szAppId=ui.cbLiveCQW3SZAppId->currentText();
  
  mw->m_spot_to_psk_reporter = ui.pskBox->isChecked();
  mw->m_psk_reporter_tcpip = ui.pskReporterTcpIpBox->isChecked();
  
  if (restartNeeded) {
      QMessageBox::information(this,
          "Restart Required",
          "The new sample rate takes effect when EME65 is restarted.\n"
          "Please exit EME65 and start it again.");
  }

  // Normal path
  QDialog::accept();

}

void DevSetup::on_soundCardRadioButton_toggled(bool checked)
{
  ui.comboBoxSndIn->setEnabled(ui.soundCardRadioButton->isChecked());
  if(checked) {
    if(mw->m_fs96000 == 0) mw->m_fs96000 = 1;
    ui.rb95238->setEnabled(false);
    showRateCode(mw->m_fs96000);
  }
  else {
    showRateCode(mw->m_fs96000);
    ui.rb95238->setEnabled(true);
  }
  ui.rb95238->setEnabled(!checked);
  ui.label_InputDev->setEnabled(checked);
  ui.label_Port->setEnabled(!checked);
  ui.sbPort->setEnabled(!checked);
  ui.cbIQswap->setEnabled(checked);
  ui.sb_dB->setEnabled(checked);
  if(ui.flexRadioButton->isChecked()) on_flexRadioButton_toggled(true);
}

// One radio heard on the network, by address: added once, then kept up to
// date (a radio says whether SmartSDR is on it with every broadcast). The
// saved radio is picked as soon as it is heard.
void DevSetup::addFlexRadio(const QString& ip, const QString& label, const QString& tip)
{
  if (ip.isEmpty()) return;
  int i = ui.cbFlexRadio->findData(ip);
  if (i < 0) {
    i = ui.cbFlexRadio->count() - 1;                     // above "At this address:"
    ui.cbFlexRadio->insertItem(i, label, ip);
    if (ui.leFlexHost->text().trimmed() == ip) ui.cbFlexRadio->setCurrentIndex(i);
  } else {
    ui.cbFlexRadio->setItemText(i, label);
  }
  ui.cbFlexRadio->setItemData(i, tip, Qt::ToolTipRole);
}

// The FlexRadio streams 96 or 192 kHz from the radio itself: no UDP port, no
// 95.238 kHz.
void DevSetup::on_flexRadioButton_toggled(bool checked)
{
  checked = ui.flexRadioButton->isChecked();
  for (QWidget* w : {static_cast<QWidget*>(ui.label_FlexHost), static_cast<QWidget*>(ui.leFlexHost),
                     static_cast<QWidget*>(ui.cbFlexRadio),
                     static_cast<QWidget*>(ui.label_FlexAntH), static_cast<QWidget*>(ui.cbFlexAntH),
                     static_cast<QWidget*>(ui.label_FlexAntV), static_cast<QWidget*>(ui.cbFlexAntV),
                     static_cast<QWidget*>(ui.cbFlexCalTune), static_cast<QWidget*>(ui.cbFlexVFollow),
                     static_cast<QWidget*>(ui.cbFlexMode)})
    w->setEnabled(checked);
  if(!checked) {                // Network again: its port and rates back
    if (ui.rtlRadioButton->isChecked() || ui.sdrplayRadioButton->isChecked()) return;
    const bool net = ui.networkRadioButton->isChecked();
    ui.label_Port->setEnabled(net);
    ui.sbPort->setEnabled(net);
    ui.rb95238->setEnabled(net);
    return;
  }
  ui.label_Port->setEnabled(false);
  ui.sbPort->setEnabled(false);
  if(ui.rb95238->isChecked()) ui.rb96000->setChecked(true);
  ui.rb95238->setEnabled(false);
}

// Fadd = band start - IF on the ticked bands; onlyEmpty: those without a Fadd yet.
void DevSetup::fillXvtr(bool onlyEmpty)
{
  bool ok = false;
  const double ifMhz = ui.leSdrXvtrIf->text().trimmed().replace(',', '.').toDouble(&ok);
  if (!ok || ifMhz <= 0.0) return;
  for (int row = 0; row < ui.tblSdrXvtr->rowCount(); ++row) {
    QTableWidgetItem* band = ui.tblSdrXvtr->item(row, 0);
    QTableWidgetItem* fadd = ui.tblSdrXvtr->item(row, 1);
    if (!band || !fadd || band->checkState() != Qt::Checked) continue;
    if (onlyEmpty && !fadd->text().trimmed().isEmpty()) continue;
    fadd->setText(QString::number(band->data(Qt::UserRole).toInt() - ifMhz, 'g', 12));
  }
}

// RTL-SDR: its row on; like the FlexRadio, no UDP port and 96 or 192 kHz.
void DevSetup::on_rtlRadioButton_toggled(bool)
{
  const bool on = ui.rtlRadioButton->isChecked();
  for (QWidget* w : {static_cast<QWidget*>(ui.label_RtlDongle), static_cast<QWidget*>(ui.cbRtlDongle),
                     static_cast<QWidget*>(ui.label_RtlGain), static_cast<QWidget*>(ui.cbRtlGain),
                     static_cast<QWidget*>(ui.label_RtlPpm), static_cast<QWidget*>(ui.sbRtlPpm),
                     static_cast<QWidget*>(ui.cbRtlAgc), static_cast<QWidget*>(ui.cbRtlBiasTee),
                     static_cast<QWidget*>(ui.label_RtlLevel), static_cast<QWidget*>(ui.sbRtlLevel)})
    w->setEnabled(on);
  ui.cbRtlGain->setEnabled(on && !ui.cbRtlAgc->isChecked());
  if (!on) {
    if (ui.flexRadioButton->isChecked() || ui.sdrplayRadioButton->isChecked()) return;
    const bool net = ui.networkRadioButton->isChecked();
    ui.label_Port->setEnabled(net);
    ui.sbPort->setEnabled(net);
    ui.rb95238->setEnabled(net);
    return;
  }
  ui.label_Port->setEnabled(false);
  ui.sbPort->setEnabled(false);
  if (ui.rb95238->isChecked()) ui.rb96000->setChecked(true);
  ui.rb95238->setEnabled(false);
}

// SDRplay: its rows on; like the FlexRadio, no UDP port and 96 or 192 kHz.
void DevSetup::on_sdrplayRadioButton_toggled(bool)
{
  const bool on = ui.sdrplayRadioButton->isChecked();
  for (QWidget* w : {static_cast<QWidget*>(ui.label_SdrplayRsp), static_cast<QWidget*>(ui.cbSdrplayRsp),
                     static_cast<QWidget*>(ui.label_SdrplayTuner), static_cast<QWidget*>(ui.cbSdrplayTuner),
                     static_cast<QWidget*>(ui.label_SdrplayPpm), static_cast<QWidget*>(ui.sbSdrplayPpm),
                     static_cast<QWidget*>(ui.label_SdrplayLna), static_cast<QWidget*>(ui.sbSdrplayLna),
                     static_cast<QWidget*>(ui.cbSdrplayAgc), static_cast<QWidget*>(ui.cbSdrplayBiasTee),
                     static_cast<QWidget*>(ui.label_SdrplayLevel), static_cast<QWidget*>(ui.sbSdrplayLevel)})
    w->setEnabled(on);
  ui.label_SdrplayGr->setEnabled(on && !ui.cbSdrplayAgc->isChecked());
  ui.sbSdrplayGr->setEnabled(on && !ui.cbSdrplayAgc->isChecked());
  if (!on) {
    if (ui.flexRadioButton->isChecked() || ui.rtlRadioButton->isChecked()) return;
    const bool net = ui.networkRadioButton->isChecked();
    ui.label_Port->setEnabled(net);
    ui.sbPort->setEnabled(net);
    ui.rb95238->setEnabled(net);
    return;
  }
  ui.label_Port->setEnabled(false);
  ui.sbPort->setEnabled(false);
  if (ui.rb95238->isChecked()) ui.rb96000->setChecked(true);
  ui.rb95238->setEnabled(false);
}

void DevSetup::on_cbXpol_stateChanged(int n)
{
  mw->m_xpol = (n!=0);
  ui.rbAntenna->setEnabled(mw->m_xpol);
  ui.rbAntennaX->setEnabled(mw->m_xpol);
  ui.dPhiSpinBox->setEnabled(mw->m_xpol);
  ui.labelDphi->setEnabled(mw->m_xpol);
}

void DevSetup::on_cal570SpinBox_valueChanged(double ppm)
{
  mw->m_cal570=ppm;
}

void DevSetup::on_mult570SpinBox_valueChanged(int mult)
{
  mw->m_mult570=mult;
}

void DevSetup::on_sb_dB_valueChanged(int n)
{
  mw->m_dB=n;
}

void DevSetup::updateColorLabels()
{
  QString t;
  int r=ui.sbBackgroundRed->value();
  int g=ui.sbBackgroundGreen->value();
  int b=ui.sbBackgroundBlue->value();
  int r0=ui.sbRed0->value();
  int r1=ui.sbRed1->value();
  int r2=ui.sbRed2->value();
  int r3=ui.sbRed3->value();
  int g0=ui.sbGreen0->value();
  int g1=ui.sbGreen1->value();
  int g2=ui.sbGreen2->value();
  int g3=ui.sbGreen3->value();
  int b0=ui.sbBlue0->value();
  int b1=ui.sbBlue1->value();
  int b2=ui.sbBlue2->value();
  int b3=ui.sbBlue3->value();

  ui.lab0->setStyleSheet (
                          QString {"QLabel{background-color: #%1%2%3; color: #%4%5%6}"}
                             .arg (r, 2, 16, QLatin1Char {'0'})
                             .arg (g, 2, 16, QLatin1Char {'0'})
                             .arg (b, 2, 16, QLatin1Char {'0'})
                             .arg (r0, 2, 16, QLatin1Char {'0'})
                             .arg (g0, 2, 16, QLatin1Char {'0'})
                             .arg (b0, 2, 16, QLatin1Char {'0'})
                          );
  ui.lab1->setStyleSheet(
                         QString {"QLabel{background-color: #%1%2%3; color: #%4%5%6}"}
                            .arg (r, 2, 16, QLatin1Char {'0'})
                            .arg (g, 2, 16, QLatin1Char {'0'})
                            .arg (b, 2, 16, QLatin1Char {'0'})
                            .arg (r1, 2, 16, QLatin1Char {'0'})
                            .arg (g1, 2, 16, QLatin1Char {'0'})
                            .arg (b1, 2, 16, QLatin1Char {'0'})
                         );
  ui.lab2->setStyleSheet(
                         QString {"QLabel{background-color: #%1%2%3; color: #%4%5%6}"}
                            .arg (r, 2, 16, QLatin1Char {'0'})
                            .arg (g, 2, 16, QLatin1Char {'0'})
                            .arg (b, 2, 16, QLatin1Char {'0'})
                            .arg (r2, 2, 16, QLatin1Char {'0'})
                            .arg (g2, 2, 16, QLatin1Char {'0'})
                            .arg (b2, 2, 16, QLatin1Char {'0'})
                         );
  ui.lab3->setStyleSheet(
                         QString {"QLabel{background-color: #%1%2%3; color: #%4%5%6}"}
                            .arg (r, 2, 16, QLatin1Char {'0'})
                            .arg (g, 2, 16, QLatin1Char {'0'})
                            .arg (b, 2, 16, QLatin1Char {'0'})
                            .arg (r3, 2, 16, QLatin1Char {'0'})
                            .arg (g3, 2, 16, QLatin1Char {'0'})
                            .arg (b3, 2, 16, QLatin1Char {'0'})
                         );

  mw->m_colors.clear ();
  QTextStream ots {&mw->m_colors, QIODevice::WriteOnly};
  ots.setIntegerBase (16);
  ots.setFieldWidth (2);
  ots.setPadChar ('0');
  ots << r << g << b << r0 << g0 << b0 << r1 << g1 << b1 << r2 << g2 << b2 << r3 << g3 << b3;
}

// Named color presets: bg + 4 aging levels, brightest (newest decode) to
// faintest (oldest). "Classic" matches the app's long-standing default
// (MainWindow::m_colors's default string) so selecting it reproduces
// exactly what users already had before this dropdown existed.
void DevSetup::applyColorPreset(const QString& name)
{
  int bg[3], l0[3], l1[3], l2[3], l3[3];
  if (name == "Classic") {
    bg[0]=0;   bg[1]=0;   bg[2]=102;
    l0[0]=255; l0[1]=0;   l0[2]=0;
    l1[0]=255; l1[1]=255; l1[2]=0;
    l2[0]=150; l2[1]=150; l2[2]=150;
    l3[0]=100; l3[1]=100; l3[2]=100;
  } else if (name == "Black on white") {
    bg[0]=255; bg[1]=255; bg[2]=255;
    l0[0]=0;   l0[1]=0;   l0[2]=0;
    l1[0]=64;  l1[1]=64;  l1[2]=64;
    l2[0]=128; l2[1]=128; l2[2]=128;
    l3[0]=180; l3[1]=180; l3[2]=180;
  } else if (name == "White on Blue") {
    bg[0]=0;   bg[1]=0;   bg[2]=128;
    l0[0]=255; l0[1]=255; l0[2]=255;
    l1[0]=200; l1[1]=200; l1[2]=230;
    l2[0]=140; l2[1]=140; l2[2]=180;
    l3[0]=90;  l3[1]=90;  l3[2]=130;
  } else {
    return;  // "Custom" (or unrecognized) -- no fixed values, no-op
  }

  m_applyingPreset = true;
  ui.sbBackgroundRed->setValue(bg[0]);
  ui.sbBackgroundGreen->setValue(bg[1]);
  ui.sbBackgroundBlue->setValue(bg[2]);
  ui.sbRed0->setValue(l0[0]);
  ui.sbGreen0->setValue(l0[1]);
  ui.sbBlue0->setValue(l0[2]);
  ui.sbRed1->setValue(l1[0]);
  ui.sbGreen1->setValue(l1[1]);
  ui.sbBlue1->setValue(l1[2]);
  ui.sbRed2->setValue(l2[0]);
  ui.sbGreen2->setValue(l2[1]);
  ui.sbBlue2->setValue(l2[2]);
  ui.sbRed3->setValue(l3[0]);
  ui.sbGreen3->setValue(l3[1]);
  ui.sbBlue3->setValue(l3[2]);
  m_applyingPreset = false;

  updateColorLabels();
  mw->m_colorPreset = name;
}

// Called from every color spinbox's valueChanged handler. A manual edit
// means the table no longer matches any named preset.
void DevSetup::markCustomColors()
{
  if (m_applyingPreset) return;
  mw->m_colorPreset = "Custom";
  if (ui.colorPresetComboBox->currentText() != "Custom") {
    ui.colorPresetComboBox->blockSignals(true);
    ui.colorPresetComboBox->setCurrentText("Custom");
    ui.colorPresetComboBox->blockSignals(false);
  }
}

void DevSetup::on_colorPresetComboBox_currentIndexChanged(int /*index*/)
{
  applyColorPreset(ui.colorPresetComboBox->currentText());
}

void DevSetup::on_sbBackgroundRed_valueChanged(int /*r*/)
{
  markCustomColors();
  updateColorLabels();
}

void DevSetup::on_sbBackgroundGreen_valueChanged(int /*g*/)
{
  markCustomColors();
  updateColorLabels();
}

void DevSetup::on_sbBackgroundBlue_valueChanged(int /*b*/)
{
  markCustomColors();
  updateColorLabels();
}


void DevSetup::on_sbRed0_valueChanged(int /*arg1*/)
{
  markCustomColors();
  updateColorLabels();
}

void DevSetup::on_sbGreen0_valueChanged(int /*arg1*/)
{
  markCustomColors();
  updateColorLabels();
}

void DevSetup::on_sbBlue0_valueChanged(int /*arg1*/)
{
  markCustomColors();
  updateColorLabels();
}

void DevSetup::on_sbRed1_valueChanged(int /*arg1*/)
{
  markCustomColors();
   updateColorLabels();
}

void DevSetup::on_sbGreen1_valueChanged(int /*arg1*/)
{
  markCustomColors();
  updateColorLabels();
}

void DevSetup::on_sbBlue1_valueChanged(int /*arg1*/)
{
  markCustomColors();
   updateColorLabels();
}

void DevSetup::on_sbRed2_valueChanged(int /*arg1*/)
{
  markCustomColors();
   updateColorLabels();
}

void DevSetup::on_sbGreen2_valueChanged(int /*arg1*/)
{
  markCustomColors();
   updateColorLabels();
}

void DevSetup::on_sbBlue2_valueChanged(int /*arg1*/)
{
  markCustomColors();
   updateColorLabels();
}

void DevSetup::on_sbRed3_valueChanged(int /*arg1*/)
{
  markCustomColors();
  updateColorLabels();
}

void DevSetup::on_sbGreen3_valueChanged(int /*arg1*/)
{
  markCustomColors();
  updateColorLabels();
}

void DevSetup::on_sbBlue3_valueChanged(int /*arg1*/)
{
  markCustomColors();
  updateColorLabels();
}

QSpinBox* DevSetup::colorBox(int row, int rgb) const
{
  QSpinBox* const boxes[5][3] = {
    {ui.sbBackgroundRed, ui.sbBackgroundGreen, ui.sbBackgroundBlue},
    {ui.sbRed0, ui.sbGreen0, ui.sbBlue0},
    {ui.sbRed1, ui.sbGreen1, ui.sbBlue1},
    {ui.sbRed2, ui.sbGreen2, ui.sbBlue2},
    {ui.sbRed3, ui.sbGreen3, ui.sbBlue3}};
  return boxes[row][rgb];
}

// Click into an R, G or B box of a row, then Color Selector: the color picked
// goes into that row. MAP65 opened the picker and dropped the result (Uwe,
// 2026-11-15).
void DevSetup::on_pushButton_5_clicked()
{
  if (m_colorRow < 0) {
    QMessageBox::information(this, "EME65",
        "Click into the R, G or B box of the row you want to change first.");
    return;
  }
  static const char* const rowName[5] = {"Background", "Newest", "2nd", "3rd", "Oldest"};
  const QColor now(colorBox(m_colorRow, 0)->value(), colorBox(m_colorRow, 1)->value(),
                   colorBox(m_colorRow, 2)->value());
  const QColor color = QColorDialog::getColor(now, this, QString("Color: %1").arg(rowName[m_colorRow]));
  if (color.isValid()) {           // the boxes' own handlers switch to Custom and redraw the samples
    colorBox(m_colorRow, 0)->setValue(color.red());
    colorBox(m_colorRow, 1)->setValue(color.green());
    colorBox(m_colorRow, 2)->setValue(color.blue());
  }
}

void DevSetup::on_mult570TxSpinBox_valueChanged(int n)
{
  mw->m_mult570Tx=n;
}

void DevSetup::on_rbIQXT_toggled(bool checked)
{
  mw->m_bIQxt=checked;
  ui.mult570TxSpinBox->setEnabled(mw->m_bIQxt);
  ui.label_25->setEnabled(mw->m_bIQxt);
  ui.sbTxOffset->setEnabled(mw->m_bIQxt);
  ui.label_26->setEnabled(mw->m_bIQxt);
}

void DevSetup::on_sbTxOffset_valueChanged(double f)
{
  mw->m_TxOffset=f;
}

// The sample-rate code the buttons show (sample_rates.h).
int DevSetup::selectedRateCode() const
{
  if (ui.rb256000->isChecked()) return 4;
  if (ui.rb192000->isChecked()) return 2;
  if (ui.rb128000->isChecked()) return 3;
  if (ui.rb96000->isChecked()) return 1;
  return ui.rb95238->isChecked() ? 0 : 1;
}

void DevSetup::showRateCode(int code)
{
  ui.rb256000->setChecked(code == 4);
  ui.rb192000->setChecked(code == 2);
  ui.rb128000->setChecked(code == 3);
  ui.rb96000->setChecked(code == 1);
  ui.rb95238->setChecked(code == 0);
}

// The built-in FlexRadio input delivers 96 or 192 kHz only (DAX IQ); with it
// 128 and 256 kHz are greyed out, and 192 kHz instead. The network, sound
// cards, RTL-SDR and SDRplay take all of them.
void DevSetup::updateRateButtons()
{
  const bool builtIn = ui.flexRadioButton->isChecked();
  const QString why = builtIn ? tr("<html><head/><body><p>The FlexRadio's DAX IQ runs at 96 or 192 kHz. "
                                   "128 and 256 kHz are for the network (Linrad, the SDR bridges), sound "
                                   "cards, RTL-SDR and SDRplay.</p></body></html>")
                              : QString();
  if (builtIn && (ui.rb128000->isChecked() || ui.rb256000->isChecked())) ui.rb192000->setChecked(true);
  ui.rb128000->setEnabled(!builtIn);
  ui.rb256000->setEnabled(!builtIn && usableSampleRateCode(4) == 4);
  ui.rb128000->setToolTip(why);
  ui.rb256000->setToolTip(why);
}
