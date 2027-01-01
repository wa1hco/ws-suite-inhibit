#include "mainwindow.h"
#include "ui_mainwindow.h"
#include "widegraph.h"
#include "commons.h"
#include "JttyMessages.hpp"
#include "JttyN1mm.hpp"
#include "JttyReplay.hpp"
#include "Logger.hpp"
#include "Network/MessageClient.hpp"
#include "models/Bands.hpp"
#include "models/DecodeHighlightingModel.hpp"
#include <QByteArray>
#include <QDateTime>
#include <QRegularExpression>
#include <QSet>
#include <QtMath>
#include "Modulator/Modulator.hpp"
#include "fastgraph.h"
#include "Audio/soundout.h"
#include "Detector/Detector.hpp"
#include <QSettings>
#include <QtConcurrent/QtConcurrentRun>
#include <functional>
#include <algorithm>
#include <array>
#include <iostream>
#include <vector>
#include "RttyDecoder.hpp"
#include "PskDecoder.hpp"
#include "CwDecoder.hpp"
#include <QAbstractItemView>
#include <QEvent>
#include <QStandardItemModel>
#include "lib/cw/cw_modem.hpp"
#ifdef WIN32
#include "MMTTYIF.hpp"
#undef MessageBox
#endif


extern dec_data_t dec_data;
extern qint32 g_iptt;
extern bool keep_frequency;   // mainwindow.cpp: suppresses the mode-switch frequency resets
extern QString txLog;   // wsjtx.log content; defined by the compiled mainwindow variant, kept fresh by read_txLog()

namespace
{
  Jtty::NativeExchangeProfile jttyExchangeProfile(Configuration const& configuration)
  {
    switch (configuration.special_op_id()) {
    case Configuration::SpecialOperatingActivity::FIELD_DAY:
      return Jtty::NativeExchangeProfile::FieldDay;
    case Configuration::SpecialOperatingActivity::RTTY:
      return Jtty::NativeExchangeProfile::RttyRoundup;
    default:
      return Jtty::NativeExchangeProfile::None;
    }
  }

  Jtty::NativeMacroContext jttyNativeMacroContext(
      Configuration const& configuration, QString const& hisCall, int serialNumber,
      int snr, QString const& nextCall = {})
  {
    Jtty::NativeMacroContext context;
    context.myCall = configuration.my_callsign();
    context.hisCall = hisCall;
    context.nextCall = nextCall;
    context.serialNumber = serialNumber;
    context.snr = snr;
    context.grid = configuration.my_grid();
    context.exchangeProfile = jttyExchangeProfile(configuration);

    switch (context.exchangeProfile) {
    case Jtty::NativeExchangeProfile::FieldDay:
      context.configuredExchange = Jtty::normalizedFieldDayExchange(
        configuration.Field_Day_Exchange());
      break;
    case Jtty::NativeExchangeProfile::RttyRoundup:
      context.configuredExchange = configuration.RTTY_Exchange();
      break;
    default:
      break;
    }
    return context;
  }

  QString jttyNativeEncodeError(int status)
  {
    if (status == static_cast<int>(Jtty::NativeEncodeStatus::UnknownSection)) {
      return QStringLiteral("Field Day section is not registered in the ARRL/RAC table");
    }
    return QStringLiteral("native atom encoding failed");
  }

  // The CW decoder combo shows the short label "GT" when collapsed, but the
  // open popup list temporarily spells out "Gridtracker" for that item.
  class CwDecoderPopupTextWatcher final
    : public QObject
  {
  public:
    explicit CwDecoderPopupTextWatcher(QComboBox* combo)
      : QObject {combo}
      , combo_ {combo}
    {
    }

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
      if (combo_ && watched == combo_->view()) {
        if (QEvent::Show == event->type() && combo_->count() > 1) {
          QString const label = QStringLiteral("Gridtracker");
          combo_->setItemText(1, label);
          if (auto* view = qobject_cast<QAbstractItemView*>(watched)) {
            int const textWidth = combo_->fontMetrics().horizontalAdvance(label);
            int const padding = 32 + 2 * view->frameWidth();
            view->setMinimumWidth(textWidth + padding);
          }
        } else if (QEvent::Hide == event->type() && combo_->count() > 1) {
          combo_->setItemText(1, QStringLiteral("GT"));
        }
      }
      return QObject::eventFilter(watched, event);
    }

  private:
    QComboBox* combo_;
  };
}

#define FCL fortran_charlen_t

namespace
{
  constexpr int jttyMaxUpdates = 30;
  constexpr int jttyMessageSize = Jtty::maxMessageLength;
  constexpr int jttyUpdateBufferSize = jttyMaxUpdates * jttyMessageSize;

  // "Freq SNR  Message": SNR plain right-justified, like the other modes' decode lines.
  QString formatJttyDecodeLine (float frequency, int snr, QString const& message)
  {
    QString const frequencyText = QStringLiteral("%1").arg(qRound(frequency), 4);
    QString const snrText = QStringLiteral("%1").arg(snr, 3);
    return message.isEmpty() ? frequencyText
      : frequencyText + QStringLiteral(" ") + snrText + QStringLiteral("  ") + message;
  }

  // Keep outgoing conversational messages aligned with received QSO lines:
  // HHMMSS FFFF  Tx  message.
  QString formatJttyTxLine (QDateTime const& timestampUtc, float frequency,
                            QString const& message)
  {
    QString const time = Jtty::jttyLineTimeLabel (timestampUtc);
    QString const frequencyText = QStringLiteral("%1").arg (qRound (frequency), 4);
    QString line = time.isEmpty () ? QString {} : time + QLatin1Char {' '};
    return line + frequencyText + QStringLiteral("  Tx  ") + message;
  }

  void removeTrailingEmptyBlock (QTextEdit * view)
  {
    QTextBlock last = view->document ()->lastBlock ();
    if (last.isValid () && last.text ().isEmpty () && last.previous ().isValid ()) {
      QTextCursor cursor {last};
      cursor.movePosition (QTextCursor::StartOfBlock);
      cursor.deletePreviousChar ();
    }
  }

  QVector<Conversational::DecodedMessage> conversationalMessages (
    QVector<Jtty::MessageUpdate> const& updates,
    std::function<QDateTime (float)> const& timeFor)
  {
    QVector<Conversational::DecodedMessage> messages;
    messages.reserve (updates.size ());
    for (auto const& update : updates) {
      Conversational::DecodedMessage message;
      message.messageId = update.messageId;
      message.frequency = update.frequency;
      message.text = update.text;
      message.time = timeFor (update.sequenceStart);
      message.snr = update.snr;
      message.complete = update.complete;
      messages.append (message);
    }
    return messages;
  }

  QColor cqHighlightBackground(Configuration const& config)
  {
    auto const& items = config.decode_highlighting().items();
    for (auto const& item : items) {
      if (item.type_ == DecodeHighlightingModel::Highlight::CQ && item.enabled_) {
        if (item.background_.style() != Qt::NoBrush) {
          return item.background_.color();
        }
      }
    }
    return QColor(0x66, 0xff, 0x66); // Standard FT8 CQ green
  }

  QColor cqHighlightForeground(Configuration const& config)
  {
    auto const& items = config.decode_highlighting().items();
    for (auto const& item : items) {
      if (item.type_ == DecodeHighlightingModel::Highlight::CQ && item.enabled_) {
        if (item.foreground_.style() != Qt::NoBrush) {
          return item.foreground_.color();
        }
      }
    }
    return QColor(Qt::black);
  }

  // Always set both colours explicitly. A block created right after a
  // CQ-highlighted line otherwise inherits the green background, and every
  // later line (whose format doesn't mention a background) stays green.
  QTextCharFormat jttyDisplayFormat (QFont const& font, bool isCQ,
                                     QColor const& cqBackground,
                                     QColor const& cqForeground,
                                     QColor const& defaultForeground)
  {
    QTextCharFormat format;
    format.setFont (font);
    format.setBackground (isCQ ? QBrush (cqBackground) : QBrush (Qt::transparent));
    format.setForeground (isCQ ? QBrush (cqForeground) : QBrush (defaultForeground));
    return format;
  }

  // Distinct pastel tints for identified CW/JTty streams. CQ keeps the bright
  // green only as a marker; the stream tint identifies the frequency.
  // Light pastels for the light style, dark pastels (same hues) for dark style.
  QColor jttyStreamColor (int index, bool dark)
  {
    static const QColor light[] = {
        QColor (0xC7, 0xDD, 0xF2), QColor (0xD4, 0xD2, 0xF2),
        QColor (0xCD, 0xEB, 0xD6), QColor (0xF8, 0xDF, 0xC4),
        QColor (0xC9, 0xEC, 0xE8), QColor (0xE7, 0xD8, 0xF5),
        QColor (0xDF, 0xE9, 0xCC), QColor (0xCF, 0xD8, 0xF7),
    };
    static const QColor darkPal[] = {
        QColor (0x2F, 0x4B, 0x66), // dark powder blue
        QColor (0x40, 0x3E, 0x66), // dark periwinkle
        QColor (0x2F, 0x5A, 0x41), // dark mint
        QColor (0x6B, 0x4F, 0x2E), // dark apricot
        QColor (0x2D, 0x5A, 0x57), // dark aqua
        QColor (0x57, 0x3F, 0x6B), // dark lilac
        QColor (0x4A, 0x5A, 0x2D), // dark sage
        QColor (0x36, 0x45, 0x6E), // dark cornflower
    };
    int const i = ((index % 8) + 8) % 8;
    return dark ? darkPal[i] : light[i];
  }

  QColor const jttyStreamTextColor (0x00, 0x00, 0x00);       // black test
  QColor const jttyStreamTextColorDark (0xFF, 0xFF, 0xFF);   // white text for dark style

  // Font only, no colours and no weight. Used as a block's char format and as
  // the cursor format after coloured text: DisplayText::insertText (FT8 etc.)
  // starts every new line from the block char format of the line before it
  // and only resets the foreground, so a tint stored there was copied onto
  // every later FT8 line (when the pane is not erased on a mode change).
  QTextCharFormat jttyPlainFormat (QFont const& font)
  {
    QTextCharFormat format;
    format.setFont (font);
    return format;
  }
}

extern "C" {
  void rjtty_sub_(short int d2[], int* k, int* nsps, int* nfa, int*nfb,
                  float* f0, float* ftol);

  // Bounds the scan to [istart0,istop] (sample indices into d2) instead of
  // the whole buffer -- see MainWindow::jtty_decode_windowed().
  void rjtty_sub_windowed_(short int d2[], int* k, int* nsps, int* nfa, int*nfb,
                  float* f0, float* ftol, int* istart0, int* istop);

  void jtty_get_updates_(char text_blocks[], qint64 message_ids[],
                         float frequencies[], float start_tsync[], bool eom[],
                         int snr[], int* count, fortran_charlen_t);

  void genjtty_profile_(char * msg, int const* exchange_profile,
                       int itone[], int* nsym, fortran_charlen_t);
  void genjtty_atoms_c(Jtty::NativeAtomDescriptor const atoms[], int natoms,
                       int itone[], int* nsym, int* status);

  void gen_jttywave_(int itone[], int* nsym, int* nsps, float* bt, float* fsample, float* f0,
                    float xjunk[], float wave[], int* icmplx, int* nwave);
}

#ifdef WIN32
static QString append_separator(QString message) {
    if (!message.isEmpty()) {
        QChar lastChar = message.at(message.length() - 1);
        if (lastChar != '\r' && lastChar != '\n' && lastChar != ' ') {
            message += "\r\n";
        }
    }
    return message;
}
#endif

void MainWindow::jtty_save_wav()
{
  // Reject callers that arrive before a real JTTY capture exists; m_k0 is
  // still the initial sentinel, or is stale from an earlier interval.
  if (!Jtty::wavCaptureValid (m_k0)) return;
  if (m_k0 == m_jttyLastSavedWavK0) return;  //Guard against re-saving same audio under a new timestamp
  m_jttyLastSavedWavK0 = m_k0;

  //Save JTTY data to a .wav file
  QDateTime now {QDateTime::currentDateTimeUtc ()};
  qint64 ms = m_k0/12;
  auto const& tstart=now.addMSecs(-ms);
  m_fnameWE=m_config.save_directory().absoluteFilePath (tstart.toString("yyMMdd_hhmmss"));
  int samples=m_k0;
  m_saveWAVWatcher.setFuture (QtConcurrent::run (std::bind (&MainWindow::save_wave_file,
        this, m_fnameWE, &dec_data.d2[0], samples, m_config.my_callsign(),
        m_config.my_grid(), m_mode, m_nSubMode, m_freqNominalPeriod, m_hisCall, m_hisGrid)));
  // "Save decoded" keeps the file only if something was decoded; give the
  // decoder a further 3 seconds to finish before killWaveFile() decides.
  if (m_saveDecoded) killFileTimer.start (3000);
}

void MainWindow::updateJttyDecodeHeadings()
{
  QString const prefix = ui->cbIncludeTime->isChecked()
    ? QStringLiteral("  UTC  Freq  dB  ") : QStringLiteral("Freq  dB  ");
  ui->lh_decodes_headings_label->setText(prefix + tr ("Message"));
  ui->rh_decodes_headings_label->setText(prefix + tr ("Message"));
}

// SNR of the most recent decode line (left pane: all frequencies, right pane:
// the QSO window) that contains the clicked word -- the report for %R.
int MainWindow::jttySnrForSelectedWord(QString const& word, bool leftPane) const
{
  if (word.isEmpty()) return -10;
  auto const hasWord = [&word] (QString const& text) {
    return text.split(QChar {' '}, SkipEmptyParts).contains(word);
  };
  if (leftPane) {
    for (auto it = m_jttyAllFreqLines.crbegin(); it != m_jttyAllFreqLines.crend(); ++it) {
      if (hasWord(it->text)) return it->snr;
    }
  } else {
    for (auto it = m_jttyQsoLines.crbegin(); it != m_jttyQsoLines.crend(); ++it) {
      if (hasWord(it->text)) return it->snr;
    }
  }
  return -10;
}

void MainWindow::on_cbIncludeTime_toggled(bool)
{
  if (conversationalMode()) {
    updateJttyDecodeHeadings();
    renderJttyAllFreqLines();
    renderJttyQsoLines();
  }
}

int MainWindow::jttyWpmForSelectedWord(QString const& word, bool leftPane) const
{
  if (word.isEmpty ()) return 0;
  if (leftPane) {
    for (auto it = m_jttyAllFreqLines.crbegin (); it != m_jttyAllFreqLines.crend (); ++it) {
      if (it->text.split (QChar {' '}, SkipEmptyParts).contains (word)) {
        return m_cwWpmByMessageId.value (it->messageId, 0);
      }
    }
  } else {
    for (auto it = m_jttyQsoLines.crbegin (); it != m_jttyQsoLines.crend (); ++it) {
      if (it->text.split (QChar {' '}, SkipEmptyParts).contains (word)) {
        return m_cwWpmByMessageId.value (it->messageId, 0);
      }
    }
  }
  return 0;
}

// The color of the station on the Rx frequency, -1 if it has none yet.
int MainWindow::jttyRxColorIndex()
{
  float const rxFreq = ui->RxFreqSpinBox_2->value();
  float const tol = qMax<float>(ui->sbFtol_2->value(), 25.0f);
  if (!(rxFreq > 0.0f)) return -1;
  int const bucket = qRound(rxFreq / 25.0f);
  int const reach = qMax(1, qCeil(tol / 25.0f));
  for (int d = 0; d <= reach; ++d) {
    for (int b : {bucket - d, bucket + d}) {
      auto it = m_jttyStreamColorByBucket.constFind(b);
      if (it != m_jttyStreamColorByBucket.constEnd()) return it.value();
    }
  }
  return -1;
}

int MainWindow::jttyStreamColorIndex(float frequency)
{
  if (!(frequency > 0.0f)) return -1;

  int const bucket = qRound(frequency / 25.0f);
  auto existing = m_jttyStreamColorByBucket.constFind(bucket);
  if (existing != m_jttyStreamColorByBucket.constEnd()) {
    m_jttyStreamLastUsed[bucket] = ++m_jttyStreamColorClock;
    return existing.value();
  }

  // Keep the colour if the reported frequency drifts across bucket edges.
  for (int distance = 1; distance <= 2; ++distance) {
    int const neighbours[2] = {bucket - distance, bucket + distance};
    for (int neighbour : neighbours) {
      auto nearby = m_jttyStreamColorByBucket.constFind(neighbour);
      if (nearby != m_jttyStreamColorByBucket.constEnd()) {
        int const index = nearby.value();
        m_jttyStreamColorByBucket.insert(bucket, index);
        m_jttyStreamLastUsed.insert(bucket, ++m_jttyStreamColorClock);
        return index;
      }
    }
  }

  QSet<int> used;
  for (auto it = m_jttyStreamColorByBucket.constBegin();
       it != m_jttyStreamColorByBucket.constEnd(); ++it) {
    used.insert(it.value());
  }
  int index = -1;
  for (int candidate = 0; candidate < 8; ++candidate) {
    if (!used.contains(candidate)) {
      index = candidate;
      break;
    }
  }
  if (index < 0) {
    // All 8 in use: take the color idle the longest. A color can hold
    // several buckets (a drifting station), so its age is that of its most
    // recent bucket, and all its buckets give it up: a station still on the
    // air never loses its color to, or shares it with, a new one.
    quint64 lastUse[8] = {};
    for (auto it = m_jttyStreamColorByBucket.constBegin();
         it != m_jttyStreamColorByBucket.constEnd(); ++it) {
      int const c = ((it.value() % 8) + 8) % 8;
      lastUse[c] = qMax(lastUse[c], m_jttyStreamLastUsed.value(it.key()));
    }
    int const pinned = jttyRxColorIndex();            // keep bg color for the Rx frequency
    if (pinned >= 0) lastUse[pinned] = ~quint64(0);   // keep bg color for the Rx frequency
    index = 0;
    for (int c = 1; c < 8; ++c) {
      if (lastUse[c] < lastUse[index]) index = c;
    }
    for (auto it = m_jttyStreamColorByBucket.begin(); it != m_jttyStreamColorByBucket.end();) {
      if (it.value() == index) {
        m_jttyStreamLastUsed.remove(it.key());
        it = m_jttyStreamColorByBucket.erase(it);
      } else {
        ++it;
      }
    }
  }
  if (index < 0) index = 0;

  m_jttyStreamColorByBucket.insert(bucket, index);
  m_jttyStreamLastUsed.insert(bucket, ++m_jttyStreamColorClock);
  return index;
}

// A line keeps the color it was given first, so that a color given to
// another station later does not repaint the lines already on screen.
// A live line (still growing) keeps its station's color from being reused.
int MainWindow::jttyLineColorIndex(int& stored, float frequency, bool live)
{
  if (stored < 0) {
    stored = jttyStreamColorIndex(frequency);
  } else if (live && frequency > 0.0f) {
    int const bucket = qRound(frequency / 25.0f);
    for (auto it = m_jttyStreamColorByBucket.constBegin();
         it != m_jttyStreamColorByBucket.constEnd(); ++it) {
      if (it.value() == stored && qAbs(it.key() - bucket) <= 2) {
        m_jttyStreamLastUsed[it.key()] = ++m_jttyStreamColorClock;
      }
    }
  }
  return stored;
}

// Returns jttyHitDx when the line holds the DX Call or the DX Grid, jttyHitMyCall
// when it holds My Call (All Decodes only).
int MainWindow::insertJttyDisplayLine(QTextCursor& cursor, QString const& display,
                                      int colorIndex, bool isCQ,
                                      QFont const& font, QColor const& defaultFg)
{
  bool const dark = m_useDarkStyle;
  QColor const background = colorIndex >= 0
     ? jttyStreamColor(colorIndex, dark) : QColor(Qt::transparent);

  QTextCharFormat lineFormat = jttyDisplayFormat(
      font, false, cqHighlightBackground(m_config), cqHighlightForeground(m_config), defaultFg);
  lineFormat.setBackground(QBrush(background));
  // Light pastels get dark text, dark pastels get light text.
  lineFormat.setForeground(QBrush(colorIndex >= 0
    ? (dark ? jttyStreamTextColorDark : jttyStreamTextColor) : defaultFg));
  if (isCQ) lineFormat.setFontWeight(QFont::Bold);

  QTextBlockFormat blockFormat = cursor.blockFormat();
  if (colorIndex >= 0) blockFormat.setBackground(QBrush(background));
  else blockFormat.clearBackground();
  cursor.setBlockFormat(blockFormat);
  cursor.setBlockCharFormat(jttyPlainFormat(font));   // the tint is on the text and the block only

  int const lineStart = cursor.position();
  cursor.insertText(display, lineFormat);
  cursor.setCharFormat(jttyPlainFormat(font));        // nothing typed or inserted later inherits it

  // Highlight DX Call / DX Grid and My Call, and their alerts, as in the FT modes:
  // All Decodes only, a call as a word (DL1ABC also in DL1ABC/P), the grid as its
  // first four characters, also inside a six-character locator.
  if (cursor.document() != ui->decodedTextBrowser->document()) return 0;
  int hits = 0;
  auto mark = [&] (QString const& pattern, QColor const& bg, QColor const& fg, bool show, int hit) {
    QRegularExpression const re {"(?<![A-Za-z0-9])" + pattern + "(?![A-Za-z0-9])",
                                 QRegularExpression::CaseInsensitiveOption};
    auto it = re.globalMatch(display);
    while (it.hasNext()) {
      auto const m = it.next();
      hits |= hit;
      if (!show) continue;
      QTextCursor c {cursor.document()};
      c.setPosition(lineStart + m.capturedStart());
      c.setPosition(lineStart + m.capturedEnd(), QTextCursor::KeepAnchor);
      QTextCharFormat f;
      if (bg.isValid()) f.setBackground(bg);
      if (fg.isValid()) f.setForeground(fg);
      c.mergeCharFormat(f);
    }
  };
  QColor const white {255,255,255};
  if (!m_hisCall.isEmpty() && (m_config.highlight_DXcall() or m_config.alert_Enabled())) {
    mark(QRegularExpression::escape(m_hisCall), QColor(255,0,0), white,
         m_config.highlight_DXcall(), jttyHitDx);
  }
  if (m_hisGrid.size() >= 4 && (m_config.highlight_DXgrid() or m_config.alert_Enabled())) {
    mark(QRegularExpression::escape(m_hisGrid.left(4)) + "(?:[A-Xa-x]{2})?", QColor(0,0,200), white,
         m_config.highlight_DXgrid(), jttyHitDx);
  }
  // My Call in the colors of Settings > Colors "My Call in message", when that is enabled
  QString const myCall = m_config.my_callsign().trimmed();
  if (!myCall.isEmpty()) {
    QColor myBg, myFg;
    bool myShow = false;
    for (auto const& item : m_config.decode_highlighting().items()) {
      if (item.type_ == DecodeHighlightingModel::Highlight::MyCall && item.enabled_) {
        if (item.background_.style() != Qt::NoBrush) myBg = item.background_.color();
        if (item.foreground_.style() != Qt::NoBrush) myFg = item.foreground_.color();
        myShow = myBg.isValid() || myFg.isValid();
      }
    }
    if (myShow or (m_config.alert_Enabled() && m_config.alert_MyCall())) {
      QString pattern = QRegularExpression::escape(myCall);
      QString const base = Radio::base_callsign(myCall);
      if (!base.isEmpty() && base != myCall) {               // DL/N6NU/P: also the plain call
        pattern = "(?:" + pattern + "|" + QRegularExpression::escape(base) + ")";
      }
      mark(pattern, myBg, myFg, myShow, jttyHitMyCall);
    }
  }
  return hits;
}

QString MainWindow::jttyDxAlertKey() const
{
  if (m_hisCall.isEmpty()) return QString {};          // as in the FT modes: no DX Call, no alert
  return m_hisCall.toUpper() + "/" + m_hisGrid.left(4).toUpper();
}

void MainWindow::renderJttyAllFreqLines()
{
  if (m_jttyAllFreqLines.isEmpty()) return;

  QFont const font = ui->decodedTextBrowser->contentFont();
  QColor const defaultFg = ui->decodedTextBrowser->palette().color(QPalette::Text);
  QTextCharFormat const baseFormat = jttyDisplayFormat(
      font, false, cqHighlightBackground(m_config), cqHighlightForeground(m_config), defaultFg);

  QTextCursor cursor = ui->decodedTextBrowser->textCursor ();
  if (m_jttyAllFreqsGroupStart.isValid ()) {
    cursor.setPosition (m_jttyAllFreqsGroupStart.position ());
    cursor.movePosition (QTextCursor::End, QTextCursor::KeepAnchor);
    cursor.removeSelectedText ();
  } else {
    cursor.movePosition (QTextCursor::End);
    if (cursor.position () > 0) {
      cursor.setCharFormat (baseFormat);
      cursor.insertBlock ();
    }
  }

  m_jttyAllFreqsGroupStart = cursor.block ();
  QString const dxKey = jttyDxAlertKey ();
  bool const dxChanged = dxKey != m_jttyDxAlertKey;    // lines already shown do not alert for a new DX Call
  m_jttyDxAlertKey = dxKey;
  bool dxAlert = false;
  bool myCallAlert = false;
  bool firstLine = true;
  for (auto& line : m_jttyAllFreqLines) {
    QString display = formatJttyDecodeLine (
      line.frequency, line.snr, Jtty::wrapMessage (line.text));
    if (jttyLowerCase ()) display = display.toLower ();
    if (ui->cbIncludeTime->isChecked ()) {
      QString const time = Jtty::jttyLineTimeLabel (line.messageStartUtc);
      if (!time.isEmpty ()) display = time + " " + display;
    }

    bool const isCQ = line.text.contains(" CQ ") || line.text.contains(" CQDX ")
        || line.text.contains(" QRZ ") || line.text.startsWith("CQ ")
        || line.text.endsWith(" CQ");
    if (!firstLine) {
      cursor.setCharFormat (baseFormat);
      cursor.insertBlock ();
    }
    int const colorIndex = jttyLineColorIndex (line.colorIndex, line.frequency, !line.complete);
    int const hits = insertJttyDisplayLine (cursor, display, colorIndex, isCQ, font, defaultFg);
    if ((hits & jttyHitDx) && !dxKey.isEmpty () && line.dxAlertKey != dxKey) {
      line.dxAlertKey = dxKey;
      if (!dxChanged) dxAlert = true;
    }
    if ((hits & jttyHitMyCall) && !line.myCallAlerted) {
      line.myCallAlerted = true;
      myCallAlert = true;
    }
    firstLine = false;
  }
  ui->decodedTextBrowser->setTextCursor (cursor);
  ui->decodedTextBrowser->ensureCursorVisible ();
  if (!(myCallAlert && playJttyAlert (true)) && dxAlert) playJttyAlert (false);
}

void MainWindow::renderJttyQsoLines()
{
  if (m_jttyQsoLines.isEmpty ()) {
    m_jttyQsoRenderedLowerCase = jttyLowerCase ();
    m_jttyQsoRenderedIncludeTime = ui->cbIncludeTime->isChecked ();
    return;
  }

  QFont const font = ui->decodedTextBrowser2->contentFont();
  QColor const defaultFg = ui->decodedTextBrowser2->palette().color(QPalette::Text);
  QTextCharFormat const baseFormat = jttyDisplayFormat(
      font, false, cqHighlightBackground(m_config), cqHighlightForeground(m_config), defaultFg);

  QTextCursor cursor = ui->decodedTextBrowser2->textCursor ();
  if (m_jttyQsoGroupStart.isValid () && m_jttyQsoGroupEnd.isValid ()
      && m_jttyQsoGroupEndPosition >= m_jttyQsoGroupStart.position ()) {
    cursor.setPosition (m_jttyQsoGroupStart.position ());
    cursor.setPosition (m_jttyQsoGroupEndPosition, QTextCursor::KeepAnchor);
    cursor.removeSelectedText ();
  } else {
    cursor.movePosition (QTextCursor::End);
    if (cursor.position () > 0) {
      cursor.setCharFormat (baseFormat);
      cursor.insertBlock ();
    }
  }

  QTextBlockFormat blockFormat = cursor.blockFormat ();
  blockFormat.clearBackground ();
  cursor.setBlockFormat (blockFormat);
  m_jttyQsoGroupStart = cursor.block ();
  bool firstLine = true;
  for (auto& line : m_jttyQsoLines) {
    QString display = formatJttyDecodeLine (
      line.frequency, line.snr, Jtty::wrapMessage (line.text));
    if (jttyLowerCase ()) display = display.toLower ();
    if (ui->cbIncludeTime->isChecked ()) {
      QString const time = Jtty::jttyLineTimeLabel (line.messageStartUtc);
      if (!time.isEmpty ()) display = time + " " + display;
    }
    bool const isCQ = line.text.contains(" CQ ") || line.text.contains(" CQDX ")
        || line.text.contains(" QRZ ") || line.text.startsWith("CQ ")
        || line.text.endsWith(" CQ");
    if (!firstLine) {
      cursor.setCharFormat (baseFormat);
      cursor.insertBlock ();
    }
    int const colorIndex = jttyLineColorIndex (line.colorIndex, line.frequency, false);
    insertJttyDisplayLine (cursor, display, colorIndex, isCQ, font, defaultFg);
    firstLine = false;
  }
  m_jttyQsoGroupEnd = cursor.block ();
  m_jttyQsoGroupEndPosition = cursor.position ();
  ui->decodedTextBrowser2->setTextCursor (cursor);
  m_jttyQsoRenderedLowerCase = jttyLowerCase ();
  m_jttyQsoRenderedIncludeTime = ui->cbIncludeTime->isChecked ();
}

bool MainWindow::jtty_decode(int k, int istart0, int istop)
{
  if (m_mode == "PSK31") return psk_decode(k, istart0, istop);
  if (m_mode == "CW") return cw_decode(k, istart0, istop);

  auto jttyLineDateTimeUtc = [this, k] (float tsync) -> QDateTime {
    if (m_diskData && m_UTCdiskDateTime.isValid()) {
      return m_UTCdiskDateTime.addMSecs(qRound64(1000.0 * tsync)).toUTC();
    }
    double const elapsed = qMax(0.0, double(k) / 12000.0 - double(tsync));
    return QDateTime::currentDateTimeUtc().addMSecs(-qRound64(1000.0 * elapsed));
  };
  auto jttyLineDisplayDateTimeUtc = [this, &jttyLineDateTimeUtc] (float tsync) -> QDateTime {
    if (m_diskData) {
      return Jtty::jttyLineStartTimeUtc (m_UTCdiskDateTime, m_UTCdisk, tsync);
    }
    return jttyLineDateTimeUtc (tsync);
  };
  int nsps=384;
  // A non-advancing sample position starts a distinct displayed decode session.
  bool const newAllFreqsSession = (k <= m_jttyLastAllFreqsK);
  m_jttyLastAllFreqsK = k;
  if (newAllFreqsSession) {
      flushJttyDecodeLines();
      m_jttyAllFreqsGroupStart = QTextBlock();
      m_jttyQsoGroupStart = QTextBlock();
      m_jttyQsoGroupEnd = QTextBlock();
      m_jttyQsoGroupEndPosition = -1;
      m_jttyQsoLines.clear();
      m_jttyAllFreqLines.clear();
      m_bDecoded = false;
      m_jttyLastSavedWavK0 = -1;
  }
  float f0 = ui->RxFreqSpinBox_2->value();
  float ftol = ui->sbFtol_2->value();
  int nfa = m_wideGraph->nStartFreq();
  int nfb = m_wideGraph->Fmax();

  QVector<Jtty::MessageUpdate> updates;
  if (m_mode == "RTTY") {
    // The RTTY decoder streams: each call hands it only the samples it has not seen.
    // A new WAV, Decode again or a mode switch starts it afresh; the next period
    // of the live stream only rewinds it, so the demodulators stay locked
    // across the period boundary (as CW and PSK).
    if (newAllFreqsSession) {
      if (m_diskData || m_rttyForceReset || istart0 >= 0) m_rttyDecoder->begin (1, 0, qMax (0, istart0));
      else m_rttyDecoder->rewind (0);
      m_rttyForceReset = false;
    }
    qint64 const from = qMax<qint64> (m_rttyDecoder->nextRequiredSample (), qMax (0, istart0));
    qint64 const to = istop >= 0 ? qMin (k, istop) : k;
    if (to > from) {
      // Rx is the lower tone (the convention of the waterfall's goal posts);
      // the decoder works with the centre between the tones.
      m_rttyDecoder->setSquelch (ui->sbSquelch->value ());
      m_rttyDecoder->process (dec_data.d2 + from, int (to - from), from, to, 0, nfa, nfb, f0 + 85.0f, ftol);
    }
    updates = m_rttyDecoder->takeUpdates ();
    for (auto& u : updates) u.frequency -= 85.0f;   // shown, compared with Rx: the lower tone
    if (istart0 < 0) {
      reportConversationalCalls (QStringLiteral ("RTTY"), conversationalMessages (updates, jttyLineDateTimeUtc));
      feedConversationalCallLabels (QStringLiteral ("RTTY"), conversationalMessages (updates, jttyLineDateTimeUtc));
    }
  } else {
  if (istart0 < 0) {
    rjtty_sub_(dec_data.d2,&k,&nsps,&nfa,&nfb,&f0,&ftol);
  } else {
    rjtty_sub_windowed_(dec_data.d2,&k,&nsps,&nfa,&nfb,&f0,&ftol,&istart0,&istop);
  }

  int updateCount {0};
  do {
      std::array<char, jttyUpdateBufferSize> textBlocks {};
      std::array<qint64, jttyMaxUpdates> messageIds {};
      std::array<float, jttyMaxUpdates> frequencies {};
      std::array<float, jttyMaxUpdates> sequenceStarts {};
      std::array<bool, jttyMaxUpdates> complete {};
      std::array<int, jttyMaxUpdates> snrs {};
      jtty_get_updates_(textBlocks.data(), messageIds.data(), frequencies.data(),
                        sequenceStarts.data(), complete.data(), snrs.data(), &updateCount,
                        (FCL)jttyUpdateBufferSize);
      for (int i = 0; i < updateCount; ++i) {
          QString const text = QString::fromLatin1(
              textBlocks.data() + i * jttyMessageSize, jttyMessageSize).trimmed();
          if (messageIds[i] <= 0) continue;
          updates.append({messageIds[i], frequencies[i], text,
                          sequenceStarts[i], complete[i], snrs[i]});
      }
  } while (updateCount == jttyMaxUpdates);
  if (istart0 < 0) {
    feedConversationalCallLabels (QStringLiteral ("JTTY"), conversationalMessages (updates, jttyLineDateTimeUtc));
  }
  }

  bool const allHistoryChanged = Jtty::mergeMessageUpdates(
      m_jttyAllFreqLines, updates,
      [&jttyLineDateTimeUtc, &jttyLineDisplayDateTimeUtc] (Jtty::MessageUpdate const& update) {
        JttyDecodeLine decodeLine;
        decodeLine.messageId = update.messageId;
        decodeLine.frequency = update.frequency;
        decodeLine.text = update.text;
        decodeLine.sequenceStart = update.sequenceStart;
        decodeLine.messageStartUtc = jttyLineDisplayDateTimeUtc (update.sequenceStart);
        decodeLine.complete = update.complete;
        decodeLine.snr = update.snr;
        decodeLine.allTxtTime = jttyLineDateTimeUtc(update.sequenceStart);
        return decodeLine;
      });

  if (allHistoryChanged) renderJttyAllFreqLines ();

  for (auto& known : m_jttyAllFreqLines) {
      if (known.complete && !known.written) {
          write_all("Rx", formatJttyDecodeLine(known.frequency, known.snr, known.text), known.allTxtTime);
          known.written = true;
      }
  }

  bool const qsoDisplayOptionsChanged = !m_jttyQsoLines.isEmpty()
      && (m_jttyQsoRenderedLowerCase != jttyLowerCase()
          || m_jttyQsoRenderedIncludeTime != ui->cbIncludeTime->isChecked());
  bool anyEom {false};
  bool anyLineChanged {false};
  for (auto const& update : updates) {
      auto known = std::find_if(m_jttyQsoLines.begin(), m_jttyQsoLines.end(),
                                [&update] (JttyQsoLine const& line) {
                                  return line.messageId == update.messageId;
                                });
      bool const alreadyPresent = known != m_jttyQsoLines.end();
      if (!Jtty::shouldApplyToQsoHistory(
              alreadyPresent, update.frequency, f0, ftol)) {
          continue;
      }
      if (update.complete) anyEom = true;

      QString delta;
#ifdef WIN32
      bool startNew{false};       //Set to "true" when N1MM should start display of text on a new line
#endif
      if (alreadyPresent) {
          auto const change = Jtty::compareMessages(known->text, update.text);
          bool const frequencyChanged = known->frequency != update.frequency;
          if (!change.messageChanged && !frequencyChanged) continue;
          if (change.messageChanged) {
              if (change.extendsMessage) {
                  delta = change.appendedText;
#ifdef WIN32
                  startNew = change.startsMessage;
#endif
              } else {
                  delta = update.text;
#ifdef WIN32
                  startNew = true;
#endif
              }
          }
          known->frequency = update.frequency;
          known->text = update.text;
      } else {
#ifdef WIN32
          startNew = true;
#endif
          delta = update.text;
          auto const allLine = std::find_if (
            m_jttyAllFreqLines.cbegin (), m_jttyAllFreqLines.cend (),
            [&update] (JttyDecodeLine const& line) {
              return line.messageId == update.messageId;
            });
          QDateTime const messageStartUtc = allLine != m_jttyAllFreqLines.cend ()
            ? allLine->messageStartUtc
            : jttyLineDisplayDateTimeUtc (update.sequenceStart);
          m_jttyQsoLines.append({update.messageId, update.frequency, update.text,
                                 update.sequenceStart, messageStartUtc, update.snr});
      }
      anyLineChanged = true;
      m_bDecoded = true;

#ifdef WIN32
      if (m_mmttyif && !delta.isEmpty()) {
//            m_mmttyif->echo_message_to_n1mm(append_separator(delta));
        if(jttyLowerCase()) delta = delta.toLower();
        if(startNew) delta = "\r\n" + delta;
        m_mmttyif->echo_message_to_n1mm(delta);
      }
#endif
  }

  if (anyLineChanged || qsoDisplayOptionsChanged) renderJttyQsoLines ();
  return anyEom;
}

void MainWindow::reportConversationalCalls (
  QString const& mode, QVector<Conversational::DecodedMessage> const& messages)
{
  if (m_conversationalReportingSuppressed) return;
  auto const reports = m_conversationalReporter.process (mode, messages, m_baseCall);
  for (auto const& report : reports) {
    Radio::Frequency const frequency = Radio::Frequency (
      qRound64 (double (m_freqNominalPeriod) + double (report.frequency)));
    if (!m_diskData && m_config.spot_to_psk_reporter ()) {
      if (!m_psk_Reporter.addRemoteStation (report.call, report.grid, frequency,
                                            mode, report.snr, report.time)) {
        showStatusMessage (tr ("Spotting to PSK Reporter unavailable"));
      }
    }
    if (m_messageClient) {
      quint32 const delta_frequency = quint32 (qMax (0.0, double (report.frequency)));
      m_messageClient->decode (true, report.time.time (), report.snr, 0.0f,
                               delta_frequency, mode, report.udpMessageText (),
                               false, m_diskData);
    }
  }
}

// Callsign overlay for the conversational modes (JTTY, RTTY, PSK31, CW):
// one label per COMPLETED message, at the sender's audio frequency, fed
// straight to WideGraph::addDecodeLabel — like the WSPR overlay, whose
// source (wsprd) never flows through DisplayText either. Sender, DX Call
// and CQ detection are Conversational::CallsignReporter's, the same
// component that feeds the PSK Reporter spots, so a label and a spot of
// one station agree. A message without an identifiable sender (free text,
// or my own call as the source) produces no label: better none than a
// wrong one. The Again replay suppresses labels like it suppresses spots.
void MainWindow::feedConversationalCallLabels (
  QString const& mode, QVector<Conversational::DecodedMessage> const& messages)
{
  if (!m_wideGraph || m_conversationalReportingSuppressed) return;
  for (auto const& message : messages) {
    if (!message.complete || message.text.trimmed ().isEmpty ()) continue;
    auto const observations = Conversational::CallsignReporter::extractObservations (
      message.text, message.frequency, message.snr, message.time, m_baseCall, mode);
    if (observations.isEmpty ()) continue;
    auto const& obs = observations.first ();        // the sender, or nothing
    if (obs.raw.isEmpty ()) continue;
    // Orange "calling me" label: the station addresses MY call (dxCall).
    bool const to_me = !obs.dxCall.isEmpty ()
      && Radio::base_callsign (obs.dxCall) == Radio::base_callsign (m_baseCall);
    // Seconds of day, the same unit the FT8 path passes (timeInSeconds()).
    int const t_sec = message.time.isValid ()
      ? int (message.time.toSecsSinceEpoch () % 86400) : 0;
    m_wideGraph->addDecodeLabelWithSnr (double (obs.frequency), obs.raw,
                                         obs.cqContext, t_sec, obs.grid, to_me,
                                         message.snr);
    if (to_me) fillDxCallWithCaller (obs);
  }
}

// True when txLog (the wsjtx.log content) holds a QSO with this station
// (base call) in the same mode and the same band, logged today or yesterday
// (UTC) - Uwe, 2026-12-22: a station worked before does not go into the DX
// Call box; the former 5-minute lock is gone with this check. Line format
// (widgets/logqso.cpp LogQSO::accept):
// dateOn,timeOn,dateOff,timeOff,call,grid,dialFreq_MHz,mode,...
// Empty fields must not shift the columns (a QSO without a grid): split on
// ',' keeps them.
static bool conversationalCallerWorked (QString const& txLog, QString const& baseCall,
                                        QString const& mode, Bands const& bands,
                                        Radio::Frequency freqHz, QDateTime const& nowUtc)
{
  if (txLog.isEmpty ()) return false;
  QString const today = nowUtc.date ().toString ("yyyy-MM-dd");
  QString const yesterday = nowUtc.addDays (-1).date ().toString ("yyyy-MM-dd");
  QString const band = bands.find (freqHz);
  for (QString const& line : txLog.split ("\n")) {
    if (!line.startsWith (today) && !line.startsWith (yesterday)) continue;
    auto const fields = line.split (',');
    if (fields.size () < 8) continue;
    if (fields[0] != today && fields[0] != yesterday) continue;
    if (Radio::base_callsign (fields[4]) != baseCall) continue;
    if (fields[7] != mode) continue;
    bool ok = false;
    double const mhz = fields[6].toDouble (&ok);
    if (!ok) continue;
    if (bands.find (static_cast<Radio::Frequency> (qRound64 (mhz * 1.e6))) != band) continue;
    return true;
  }
  return false;
}

// A station calls us and both boxes are free: enter its call, so that %H in
// the messages works without a double-click first (Uwe agreed, 2026-12-21;
// from the FIRST call, not the third - Uwe, 2026-12-22). Only into the empty
// boxes, only live, and nothing is ever sent from here. A call in the Call
// Next box is the operator's own intent and is never taken over. A station
// worked today or yesterday in the same mode and band stays out (txLog).
void MainWindow::fillDxCallWithCaller (Conversational::Observation const& obs)
{
  if (m_diskData) return;
  QString const call = m_conversationalCallers.caller (obs, m_baseCall);
  if (call.isEmpty () || !ui->dxCallEntry->text ().trimmed ().isEmpty ()
      || !ui->lineEdit->text ().trimmed ().isEmpty ()) return;
  QString const mode = (m_mode == "PSK31" && !m_pskSubmode.isEmpty ()) ? m_pskSubmode : m_mode;
  bool const worked = conversationalCallerWorked (txLog, obs.base, mode,
                                                  *m_config.bands (), m_freqNominal,
                                                  QDateTime::currentDateTimeUtc ());
  if (worked) return;
  ui->dxCallEntry->setText (call);
  m_jttyHisCallSnr = obs.snr;                   // the report for %R; textChanged reset it
  if (!obs.grid.isEmpty ()) ui->dxGridEntry->setText (obs.grid);
  lookup ();                                    // the grid from CALL3.TXT
}

// CW from a recording: a WAV file once read, Decode again, a waterfall pick.
// DeepCW decodes on the wall clock, so audio replayed far faster than real
// time showed it only the last seconds and CW printed nothing; the recording
// is decoded in one go instead, on its own sample clock.
void MainWindow::cwDecodeRecording(int start, int stop, bool newSession)
{
  if (stop <= start || m_cwRecordBusy) return;
  if (newSession) m_jttyLastAllFreqsK = std::numeric_limits<int>::max ();
  m_cwRecordStart = start;
  m_cwRecordStop = stop;
  jtty_decode(stop, start > 0 ? start : -1, start > 0 ? stop : -1);
  m_cwRecordStart = -1;
}

bool MainWindow::cw_decode(int k, int istart0, int istop)
{
  (void)istop;
  // Live audio arriving while cwDecodeRecording() waits for DeepCW: skipped,
  // the next live decode after it goes on from where the recording ended.
  if (m_cwRecordBusy) return false;
  auto jttyLineDateTimeUtc = [this, k] (float tsync) -> QDateTime {
    if (m_diskData && m_UTCdiskDateTime.isValid()) {
      return m_UTCdiskDateTime.addMSecs(qRound64(1000.0 * tsync)).toUTC();
    }
    double const elapsed = qMax(0.0, double(k) / 12000.0 - double(tsync));
    return QDateTime::currentDateTimeUtc().addMSecs(-qRound64(1000.0 * elapsed));
  };
  auto jttyLineDisplayDateTimeUtc = [this, &jttyLineDateTimeUtc] (float tsync) -> QDateTime {
    if (m_diskData) {
      return Jtty::jttyLineStartTimeUtc (m_UTCdiskDateTime, m_UTCdisk, tsync);
    }
    return jttyLineDateTimeUtc (tsync);
  };

  bool const newAllFreqsSession = (k <= m_jttyLastAllFreqsK);
  m_jttyLastAllFreqsK = k;
  if (newAllFreqsSession) {
    flushJttyDecodeLines();
    m_jttyAllFreqsGroupStart = QTextBlock();
    m_jttyQsoGroupStart = QTextBlock();
    m_jttyQsoGroupEnd = QTextBlock();
    m_jttyQsoGroupEndPosition = -1;
    m_jttyQsoLines.clear();
    m_jttyAllFreqLines.clear();
    m_cwWpmByMessageId.clear();
    m_bDecoded = false;
    m_jttyLastSavedWavK0 = -1;

    // Live, the sample buffer restarts every period (3 min) while the audio
    // goes on: DeepCW keeps its context, so the text across the boundary is
    // not lost (DG2YCB: "C" ... "CQ DE" at hh:00:00). A WAV file or Decode
    // again starts afresh.
    if (m_diskData || m_cwForceReset) m_cwDecoder->begin(1, 0, 0);
    else m_cwDecoder->rewind(0);
    m_cwForceReset = false;
  }
  float f0 = ui->RxFreqSpinBox_2->value();
  float ftol = ui->sbFtol_2->value();
  int nfa = m_wideGraph->nStartFreq();
  int nfb = m_wideGraph->Fmax();

  if (m_cwRecordStart >= 0) {
    int const start = m_cwRecordStart;
    m_cwRecordStart = -1;
    m_cwRecordBusy = true;
    m_cwDecoder->decodeRecording(dec_data.d2 + start, m_cwRecordStop - start, start, f0, nfa, nfb);
    m_cwRecordBusy = false;
  } else if (m_diskData && istart0 < 0) {
    // A WAV file is decoded in one go once it is read, see diskDat().
  } else if (istart0 >= 0) {
    m_cwDecoder->begin(1, 0, istart0);
    int count = (istop > istart0) ? (istop - istart0) : (k - istart0);
    if (count > 0 && istart0 + count <= k) {
      m_cwDecoder->process(dec_data.d2 + istart0, count, istart0, istop, 1000, nfa, nfb, f0, ftol);
    }
  } else {
    qint64 last_k = m_cwDecoder->nextRequiredSample();
    if (k > last_k) {
      int count = k - last_k;
      m_cwDecoder->process(dec_data.d2 + last_k, count, last_k, k, 1000, nfa, nfb, f0, ftol);
    }
  }

  // Where DeepCW cannot run (no ONNX Runtime 1.23, as on Windows 7 and
  // 32-bit builds) GT decodes, without a message: the Decoder box shows
  // DeepCW greyed out with the reason.
  QVector<Jtty::MessageUpdate> updates = m_cwDecoder->takeUpdates();
  if (istart0 < 0) {
    reportConversationalCalls (QStringLiteral ("CW"), conversationalMessages (updates, jttyLineDateTimeUtc));
    feedConversationalCallLabels (QStringLiteral ("CW"), conversationalMessages (updates, jttyLineDateTimeUtc));
  }

  bool anyEom {false};
  bool allChanged {false};
  bool qsoChanged {false};
  float const effectiveTol = qMax(ftol, 25.0f);

  for (auto const& update : updates) {
    if (update.text.trimmed().isEmpty()) continue;
    if (update.wpm > 0) m_cwWpmByMessageId.insert (update.messageId, update.wpm);

    auto allIt = std::find_if(
        m_jttyAllFreqLines.begin(), m_jttyAllFreqLines.end(),
        [&update] (JttyDecodeLine const& line) {
          return line.messageId == update.messageId;
        });
    if (allIt == m_jttyAllFreqLines.end()) {
      JttyDecodeLine line;
      line.messageId = update.messageId;
      line.frequency = update.frequency;
      line.text = update.text;
      line.sequenceStart = update.sequenceStart;
      line.messageStartUtc = jttyLineDisplayDateTimeUtc(update.sequenceStart);
      line.allTxtTime = jttyLineDateTimeUtc(update.sequenceStart);
      line.snr = update.snr;
      line.complete = update.complete;
      m_jttyAllFreqLines.append(line);
      allIt = m_jttyAllFreqLines.end() - 1;
    } else {
      allIt->text = update.text;
      allIt->frequency = update.frequency;
      allIt->snr = update.snr;
      allIt->complete = update.complete;
    }
    allChanged = true;

    if (std::abs(update.frequency - f0) <= effectiveTol) {
      auto qsoIt = std::find_if(
          m_jttyQsoLines.begin(), m_jttyQsoLines.end(),
          [&update] (JttyQsoLine const& line) {
            return line.messageId == update.messageId;
          });
      if (qsoIt == m_jttyQsoLines.end()) {
        m_jttyQsoLines.append({update.messageId, update.frequency, update.text,
                               update.sequenceStart, allIt->messageStartUtc,
                               update.snr});
      } else {
        qsoIt->text = update.text;
        qsoIt->frequency = update.frequency;
        qsoIt->snr = update.snr;
      }
      qsoChanged = true;
      if (update.complete) anyEom = true;
    }

    if (update.complete && !allIt->written) {
      QString const text = update.text.trimmed();
      if (!text.isEmpty()) {
        write_all("Rx", formatJttyDecodeLine(update.frequency, update.snr, text),
                  allIt->allTxtTime);
      }
      allIt->written = true;
    }
    m_bDecoded = true;
  }

  if (allChanged) renderJttyAllFreqLines();
  if (qsoChanged) renderJttyQsoLines();

  return anyEom;
}

bool MainWindow::psk_decode(int k, int istart0, int istop)
{
  (void)istop;
  auto jttyLineDateTimeUtc = [this, k] (float tsync) -> QDateTime {
    if (m_diskData && m_UTCdiskDateTime.isValid()) {
      return m_UTCdiskDateTime.addMSecs(qRound64(1000.0 * tsync)).toUTC();
    }
    double const elapsed = qMax(0.0, double(k) / 12000.0 - double(tsync));
    return QDateTime::currentDateTimeUtc().addMSecs(-qRound64(1000.0 * elapsed));
  };
  auto jttyLineDisplayDateTimeUtc = [this, &jttyLineDateTimeUtc] (float tsync) -> QDateTime {
    if (m_diskData) {
      return Jtty::jttyLineStartTimeUtc (m_UTCdiskDateTime, m_UTCdisk, tsync);
    }
    return jttyLineDateTimeUtc (tsync);
  };

  if (m_pskForceReset) {
    m_pskDecoder->begin(1, 0, 0);
    m_lastPskK = -1;
    m_pskForceReset = false;
  }

  bool const newAllFreqsSession = (k <= m_lastPskK);
  m_lastPskK = k;
  if (newAllFreqsSession) {
    flushJttyDecodeLines();
    m_jttyAllFreqsGroupStart = QTextBlock();
    m_jttyQsoGroupStart = QTextBlock();
    m_jttyQsoGroupEnd = QTextBlock();
    m_jttyQsoGroupEndPosition = -1;
    m_jttyQsoLines.clear();
    m_jttyAllFreqLines.clear();
    m_bDecoded = false;
    m_jttyLastSavedWavK0 = -1;

    // Keep the demodulator locked across the period boundary. Only the
    // sample-buffer cursor restarts at zero.
    m_pskDecoder->rewind(0);
  }
  float f0 = ui->RxFreqSpinBox_2->value();
  float ftol = ui->sbFtol_2->value();
  int const nfa = m_wideGraph->nStartFreq();
  int const nfb = m_wideGraph->Fmax();
  float const halfBw = 0.5f * float(m_pskBaud);
  float const fc = f0 + halfBw;

  if (istart0 >= 0) {
    m_pskDecoder->begin(1, 0, istart0);
    int count = (istop > istart0) ? (istop - istart0) : (k - istart0);
    if (count > 0 && istart0 + count <= k) {
      m_pskDecoder->process(dec_data.d2 + istart0, count, istart0, istop, 1000, nfa, nfb, fc, ftol);   // fc
    }
  } else {
    qint64 last_k = m_pskDecoder->nextRequiredSample();
    if (k > last_k) {
      int count = k - last_k;
      m_pskDecoder->process(dec_data.d2 + last_k, count, last_k, k, 1000, nfa, nfb, fc, ftol);         // fc
    }
  }

  QVector<Jtty::MessageUpdate> updates = m_pskDecoder->takeUpdates();
  if (istart0 < 0) {
    reportConversationalCalls (m_pskSubmode, conversationalMessages (updates, jttyLineDateTimeUtc));   // PSK63, QPSK31, ... as logged
  } else {
    // A windowed decode is a temporary session; do not let its cursor leak
    // into subsequent live monitoring.
    m_pskDecoder->begin(1, 0, 0);
    m_lastPskK = k;
  }

  for (auto& u : updates) u.frequency -= halfBw;
  // Labels use the display frequency (lower edge, as the decode window shows
  // it); the spot above keeps the decoder centre, unchanged.
  if (istart0 < 0) {
    feedConversationalCallLabels (m_pskSubmode, conversationalMessages (updates, jttyLineDateTimeUtc));
  }
  bool anyEom {false};
  for (auto const& update : updates) {
    if (update.complete && update.text.trimmed().length() >= 3) {
      QString displayLine = formatJttyDecodeLine(
        update.frequency, update.snr, Jtty::wrapMessage(update.text.trimmed()));
      if (jttyLowerCase()) displayLine = displayLine.toLower();
      if (ui->cbIncludeTime->isChecked()) {          // as in JTTY (Uwe, 2026-11-15)
        QString const time = Jtty::jttyLineTimeLabel(jttyLineDisplayDateTimeUtc(update.sequenceStart));
        if (!time.isEmpty()) displayLine = time + " " + displayLine;
      }

      bool const isCQ = update.text.contains(" CQ ") || update.text.contains(" CQDX ")
        || update.text.contains(" QRZ ") || update.text.startsWith("CQ ")
        || update.text.endsWith(" CQ");
      QColor const defaultFg = ui->decodedTextBrowser->palette().color(QPalette::Text);
      QFont const font = ui->decodedTextBrowser->contentFont();
      QTextCharFormat const baseFormat = jttyDisplayFormat(
          font, false, cqHighlightBackground(m_config), cqHighlightForeground(m_config), defaultFg);
      QTextCursor cursor = ui->decodedTextBrowser->textCursor();
      cursor.movePosition(QTextCursor::End);
      if (cursor.position() > 0) {
        cursor.setCharFormat(baseFormat);
        cursor.insertBlock();
      }
      int const colorIndex = jttyStreamColorIndex(update.frequency);   // a new line: its station's color
      int const hits = insertJttyDisplayLine(cursor, displayLine, colorIndex, isCQ, font, defaultFg);
      if (!((hits & jttyHitMyCall) && playJttyAlert(true))
          && (hits & jttyHitDx) && !jttyDxAlertKey().isEmpty()) {
        playJttyAlert(false);
      }
      ui->decodedTextBrowser->setTextCursor(cursor);
      ui->decodedTextBrowser->ensureCursorVisible();

      write_all("Rx", formatJttyDecodeLine(update.frequency, update.snr, update.text.trimmed()),
                jttyLineDateTimeUtc(update.sequenceStart));

      if (std::abs(update.frequency - f0) <= ftol) {
        QColor const qsoDefaultFg = ui->decodedTextBrowser2->palette().color(QPalette::Text);
        QFont const qsoFont = ui->decodedTextBrowser2->contentFont();
        QTextCharFormat const qsoBaseFormat = jttyDisplayFormat(
            qsoFont, false, cqHighlightBackground(m_config), cqHighlightForeground(m_config), qsoDefaultFg);
        QTextCursor qsoCursor = ui->decodedTextBrowser2->textCursor();
        qsoCursor.movePosition(QTextCursor::End);
        if (qsoCursor.position() > 0) {
          qsoCursor.setCharFormat(qsoBaseFormat);
          qsoCursor.insertBlock();
        }
        insertJttyDisplayLine(qsoCursor, displayLine, colorIndex, isCQ, qsoFont, qsoDefaultFg);
        ui->decodedTextBrowser2->setTextCursor(qsoCursor);
        ui->decodedTextBrowser2->ensureCursorVisible();
        anyEom = true;
      }
      m_bDecoded = true;
    }
  }

  return anyEom;
}

void MainWindow::jtty_tx(QString message)
{
  // Render and enqueue immediately; the shared transmit buffer chains messages
  // gaplessly while playback is underway.
  submitJttyText(message);
}

qint64 MainWindow::submitJttyText(QString message)
{
  qint64 const requestId = ++m_jttyTxRequestId;
  execute_jtty_tx(requestId, message);
  return requestId;
}

void MainWindow::submitJttyDraft(QString message)
{
  if (m_jttyDraftAcceptanceTracker.hasPendingSubmissionForCurrentDraft ()) {
    ui->Tx_Message->selectAll ();
    return;
  }

  qint64 const requestId = ++m_jttyTxRequestId;
  m_jttyDraftAcceptanceTracker.trackSubmission (requestId);
  execute_jtty_tx (requestId, message);
  if (m_jttyDraftAcceptanceTracker.isPending (requestId)) {
    ui->Tx_Message->selectAll ();
  }
}

void MainWindow::execute_psk_tx(qint64 requestId, QString message, bool isFinal)
{
  if (m_mode != "PSK31") {
    Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::NotAvailable);
    return;
  }

  if (jttyLowerCase()) message = message.toLower();

  if (isFinal && !message.isEmpty()) {
    message += "\r\n";
  }

  if (m_pskTxFeedTimer) m_pskTxFeedTimer->stop();
  m_pskTxStreaming = false;
  m_pskTxPendingSamples.clear();

  float f0 = ui->TxFreqSpinBox_2->value() - m_XIT + 0.5f * float(m_pskBaud);

  if (!m_pskTxModem) {
    m_pskTxModem = std::make_unique<Psk::PskModem>();
  }
  m_pskTxModem->setBaud(m_pskBaud);
  m_pskTxModem->setQpsk(m_pskQpsk);
  m_pskTxModem->setReverse(m_pskReverse);

  bool const newSession = !m_jttyTxActive;
  if (newSession) {
    advanceJttyTxQueueEpoch();
    m_jttyTxUsesTciAudio = m_tci_audio;
    m_pskTxModem->txInit();
  }
  bool const useTciAudio = m_jttyTxUsesTciAudio;

  if (newSession) {
    if (useTciAudio) {
      Q_EMIT m_config.transceiver_clear_jtty_pcm(m_jttyTxQueueEpoch);
    } else {
      m_jttyTxQueue->clear(m_jttyTxQueueEpoch);
    }
  }

  std::vector<int16_t> wave = m_pskTxModem->modulateText(message.toStdString(), f0);
  if (isFinal) {
    m_pskTxModem->modulatePostamble(f0);
  }

  QVector<qint16> samples;
  samples.reserve(wave.size());
  for (int16_t val : wave) {
    samples.append(val);
  }

  if (samples.isEmpty()) {
    Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::EncodingFailed);
    return;
  }

  if (!useTciAudio && samples.size() > TxAudioQueue::defaultCapacity()) {
    // Stream long PSK messages through the shared TX FIFO as it drains.
    m_pskTxStreaming = true;
    m_pskTxStreamEpoch = m_jttyTxQueueEpoch;
    m_pskTxStreamRequestId = requestId;
    m_pskTxStreamTotal = samples.size();
    m_pskTxStreamMessage = message;
    m_pskTxStreamNewSession = newSession;
    m_pskTxPendingOffset = 0;
    m_pskTxPendingSamples = samples;

    if (!enqueuePskTxChunk(true, false)) {
      m_pskTxStreaming = false;
      m_pskTxPendingSamples.clear();
      Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::QueueFull);
      if (newSession) advanceJttyTxQueueEpoch();
      return;
    }
    if (m_pskTxStreaming) {
      if (!m_pskTxFeedTimer) {
        m_pskTxFeedTimer = new QTimer(this);
        connect(m_pskTxFeedTimer, &QTimer::timeout, this, &MainWindow::feedPskTxChunk);
      }
      m_pskTxFeedTimer->start(100);
    }
    return;
  }

  bool enqueued {false};
  TxAudioQueueProgress enqueueProgress;

  if (useTciAudio) {
    QByteArray bytes(reinterpret_cast<char const *> (samples.constData ()),
                     samples.size() * int (sizeof (qint16)));
    qint64 const enqueueId = ++m_jttyTciEnqueueId;
    m_pendingJttyTciMessages.append(PendingJttyTciMessage {
      m_jttyTxQueueEpoch,
      enqueueId,
      requestId,
      samples.size (),
      message,
      newSession
    });
    m_jttyTxActive = true;
    Q_EMIT m_config.transceiver_enqueue_jtty_pcm(bytes, m_jttyTxQueueEpoch,
                                                 enqueueId);
    enqueued = true;
  } else {
    auto const result = m_jttyTxQueue->enqueue(samples, m_jttyTxQueueEpoch);
    enqueued = result.accepted;
    enqueueProgress = result.progress;
  }

  if (!enqueued) {
    if (!useTciAudio) Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::QueueFull);
    if (newSession) advanceJttyTxQueueEpoch();
    return;
  }

  completeJttyTxEnqueue(requestId, message, enqueueProgress, newSession, useTciAudio);
}

bool MainWindow::enqueuePskTxChunk(bool first, bool useTciAudio)
{
  if (!m_pskTxStreaming || useTciAudio) return false;
  qint64 const remaining = m_pskTxStreamTotal - m_pskTxPendingOffset;
  if (remaining <= 0) {
    m_pskTxStreaming = false;
    m_pskTxPendingSamples.clear();
    if (m_pskTxFeedTimer) m_pskTxFeedTimer->stop();
    return false;
  }

  qint64 const room = m_jttyTxQueue->capacity() - m_jttyTxQueue->progress().queued_samples;
  if (room <= 0) return false;
  qint64 const count = std::min(room, remaining);
  QVector<qint16> const chunk = m_pskTxPendingSamples.mid(
    int(m_pskTxPendingOffset), int(count));
  auto const result = m_jttyTxQueue->enqueue(chunk, m_pskTxStreamEpoch);
  if (!result.accepted) return false;

  m_pskTxPendingOffset += count;
  TxAudioQueueProgress progress = result.progress;
  progress.total_samples = m_pskTxStreamTotal;
  if (first) {
    progress.queued_samples = m_pskTxStreamTotal;
    completeJttyTxEnqueue(m_pskTxStreamRequestId, m_pskTxStreamMessage,
                          progress, m_pskTxStreamNewSession, false);
  } else {
    m_jttyTxQueueProgress = progress;
  }

  if (m_pskTxPendingOffset >= m_pskTxStreamTotal) {
    m_pskTxStreaming = false;
    m_pskTxPendingSamples.clear();
    if (m_pskTxFeedTimer) m_pskTxFeedTimer->stop();
  }
  return true;
}

void MainWindow::feedPskTxChunk()
{
  if (!m_pskTxStreaming) {
    if (m_pskTxFeedTimer) m_pskTxFeedTimer->stop();
    return;
  }
  while (m_pskTxStreaming && enqueuePskTxChunk(false, false)) {
  }
  if (!m_pskTxStreaming && m_pskTxFeedTimer) m_pskTxFeedTimer->stop();
}

void MainWindow::execute_cw_tx(qint64 requestId, QString message, bool isFinal)
{
  if (m_mode != "CW") {
    Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::NotAvailable);
    return;
  }

  if (jttyLowerCase()) message = message.toLower();

  if (isFinal && !message.isEmpty()) {
    message += "\r\n";
  }

  if (!m_cwTxModem) {
    m_cwTxModem = std::make_shared<Cw::CwModem>();
  }
  // The shared TX queue and soundcard run at 48 kHz (unlike the 12 kHz RX).
  m_cwTxModem->setSampleRate(48000);
  m_cwTxModem->setWpm(m_cwWpm);
  m_cwTxModem->setReverse(m_cwReverse);
  // the Tx frequency of the panel, as for RTTY and PSK (was a fixed 600 Hz)
  m_cwTxModem->setToneFrequency(float(ui->TxFreqSpinBox_2->value() - m_XIT));
  m_cwTxModem->setRiseTimeMs(5.0f);

  bool const newSession = !m_jttyTxActive;
  if (newSession) {
    advanceJttyTxQueueEpoch();
    m_jttyTxUsesTciAudio = m_tci_audio;
    m_cwTxModem->tx_init();
  }
  bool const useTciAudio = m_jttyTxUsesTciAudio;

  if (newSession) {
    if (useTciAudio) {
      Q_EMIT m_config.transceiver_clear_jtty_pcm(m_jttyTxQueueEpoch);
    } else {
      m_jttyTxQueue->clear(m_jttyTxQueueEpoch);
    }
  }

  // A new send replaces any long-message feeder still running.
  if (m_cwTxFeedTimer) m_cwTxFeedTimer->stop();
  m_cwTxStreaming = false;

  m_cwTxModem->tx_begin(message.toStdString());
  int const total = m_cwTxModem->tx_total_samples();
  if (total <= 0) {
    Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::EncodingFailed);
    return;
  }

  if (!useTciAudio && total > TxAudioQueue::defaultCapacity()) {
    // Long free-form message: feed the FIFO in chunks as it drains.
    m_cwTxStreaming = true;
    m_cwTxStreamEpoch = m_jttyTxQueueEpoch;
    m_cwTxStreamRequestId = requestId;
    m_cwTxStreamTotal = total;
    m_cwTxStreamMessage = message;
    m_cwTxStreamNewSession = newSession;
    if (!enqueueCwTxChunk(true, useTciAudio)) {
      m_cwTxStreaming = false;
      Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::QueueFull);
      if (newSession) advanceJttyTxQueueEpoch();
      return;
    }
    while (!m_cwTxModem->tx_done() && enqueueCwTxChunk(false, useTciAudio)) {
    }
    if (!m_cwTxModem->tx_done()) {
      if (!m_cwTxFeedTimer) {
        m_cwTxFeedTimer = new QTimer(this);
        connect(m_cwTxFeedTimer, &QTimer::timeout, this, &MainWindow::feedCwTxChunk);
      }
      m_cwTxFeedTimer->start(100);
    }
    return;
  }

  // The whole message fits (or TCI takes it in one enqueue).
  std::vector<float> float_wave(static_cast<size_t>(total));
  int const generated = m_cwTxModem->tx_generate(float_wave.data(), total);
  if (generated <= 0) {
    Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::EncodingFailed);
    return;
  }
  float_wave.resize(static_cast<size_t>(generated));

  QVector<qint16> samples;
  samples.reserve(generated);
  for (float val : float_wave) {
    samples.append(static_cast<qint16>(
        std::max(-32768.0f, std::min(val * 32767.0f, 32767.0f))));
  }

  if (samples.size() > TxAudioQueue::defaultCapacity()) {
    LOG_WARN("CW transmit FIFO capacity precheck failed; rejecting PCM enqueue");
    Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::QueueFull);
    return;
  }

  bool enqueued {false};
  TxAudioQueueProgress enqueueProgress;

  if (useTciAudio) {
    QByteArray bytes(reinterpret_cast<char const *> (samples.constData ()),
                     samples.size () * int (sizeof (qint16)));
    qint64 const enqueueId = ++m_jttyTciEnqueueId;
    m_pendingJttyTciMessages.append(PendingJttyTciMessage {
      m_jttyTxQueueEpoch,
      enqueueId,
      requestId,
      samples.size (),
      message,
      newSession
    });
    m_jttyTxActive = true;
    Q_EMIT m_config.transceiver_enqueue_jtty_pcm(bytes, m_jttyTxQueueEpoch,
                                                 enqueueId);
    enqueued = true;
  } else {
    auto const result = m_jttyTxQueue->enqueue(samples, m_jttyTxQueueEpoch);
    enqueued = result.accepted;
    enqueueProgress = result.progress;
  }

  if (!enqueued) {
    if (!useTciAudio) Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::QueueFull);
    if (newSession) advanceJttyTxQueueEpoch();
    return;
  }

  completeJttyTxEnqueue(requestId, message, enqueueProgress, newSession, useTciAudio);
}

bool MainWindow::enqueueCwTxChunk(bool first, bool useTciAudio)
{
  if (!m_cwTxModem || useTciAudio) return false;

  qint64 const maxElement = std::max(1, m_cwTxModem->tx_max_element_samples());
  qint64 const room = m_jttyTxQueue->capacity() - m_jttyTxQueue->progress().queued_samples;
  if (room < maxElement) return false;

  qint64 target = std::min<qint64>(room, 10 * 48000);
  if (target < maxElement) target = maxElement;
  if (target > room) target = room;
  if (target <= 0) return false;

  if (static_cast<qint64>(m_cwTxChunkBuffer.size()) < target) {
    m_cwTxChunkBuffer.resize(static_cast<size_t>(target));
  }
  int const generated = m_cwTxModem->tx_generate(m_cwTxChunkBuffer.data(),
                                                 static_cast<int>(target));
  if (generated <= 0) return false;

  QVector<qint16> samples;
  samples.reserve(generated);
  for (int i = 0; i < generated; ++i) {
    float const val = m_cwTxChunkBuffer[static_cast<size_t>(i)];
    samples.append(static_cast<qint16>(
        std::max(-32768.0f, std::min(val * 32767.0f, 32767.0f))));
  }

  auto const result = m_jttyTxQueue->enqueue(samples, m_cwTxStreamEpoch);
  if (!result.accepted) return false;

  TxAudioQueueProgress progress = result.progress;
  // Keep the committed total at the full streamed length so backend drain
  // completion and the watchdog cover the whole message.
  progress.total_samples = m_cwTxStreamTotal;
  if (first) {
    progress.queued_samples = m_cwTxStreamTotal;
    completeJttyTxEnqueue(m_cwTxStreamRequestId, m_cwTxStreamMessage,
                          progress, m_cwTxStreamNewSession, false);
  } else {
    m_jttyTxQueueProgress = progress;
  }
  return true;
}

void MainWindow::feedCwTxChunk()
{
  if (!m_cwTxStreaming || !m_cwTxModem) {
    if (m_cwTxFeedTimer) m_cwTxFeedTimer->stop();
    return;
  }
  while (!m_cwTxModem->tx_done()) {
    if (!enqueueCwTxChunk(false, false)) break;
  }
  if (m_cwTxModem->tx_done()) {
    if (m_cwTxFeedTimer) m_cwTxFeedTimer->stop();
    m_cwTxStreaming = false;
  }
}

void MainWindow::execute_jtty_tx(qint64 requestId, QString message)
{
  if (m_mode == "RTTY") {          // the same F-keys, Send box and queue, RTTY audio
    execute_rtty_tx(requestId, message);
    return;
  }
  if (m_mode == "PSK31") {
    execute_psk_tx(requestId, message, true);
    return;
  }
  if (m_mode == "CW") {
    execute_cw_tx(requestId, message, true);
    return;
  }
  int itone[944];
  // Captured before anything below can change m_jttyTxActive: true means
  // this message is being queued behind one still transmitting, not
  // starting a fresh session.
  bool const isChainedMessage = m_jttyTxActive;
  if(jttyLowerCase()) message = message.toLower();

  auto const preparedMessage = Jtty::prepareTransmitText(message);
  if (preparedMessage.changed()) {
    LOG_WARN("JTTY transmit message was normalized or shortened before encoding");
  }
  message = preparedMessage.text;
  if (message.isEmpty()) {
    Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::Empty);
    return;
  }

  // Keep message as the logical text; the chained leading space is only
  // transport spacing and must not leak into logging, display, or the contest
  // serial check in completeJttyTxEnqueue.
  auto transmitFrame = Jtty::transmitFrame(message, isChainedMessage).toLatin1();

  int nsym=0;
  int const exchangeProfile = static_cast<int>(jttyExchangeProfile(m_config));
  genjtty_profile_(transmitFrame.data(), &exchangeProfile,
                   &itone[0], &nsym, (FCL)80);
  if (nsym <= 0) {
    LOG_WARN("JTTY transmit message could not be encoded");
    Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::EncodingFailed);
    return;
  }

  message = QString::fromLatin1(transmitFrame).trimmed();
  execute_jtty_tones(requestId, message, itone, nsym);
}

void MainWindow::execute_jtty_tones(qint64 requestId, QString const& message,
                                    int const itone[], int nsym)
{
  m_nsym_jtty=nsym;

  int nsps4=4*384;
  float bt=2.0;
  float fsample=48000.0;
  float f0=ui->TxFreqSpinBox_2->value () - m_XIT;   // Fake It / Rig split: the VFO took the rest (W4DXX)
  int icmplx=0;
  int nwave=nsps4*m_nsym_jtty;

  std::vector<float> wave(nwave > 0 ? nwave : 1);
  gen_jttywave_(const_cast<int *>(itone), &m_nsym_jtty, &nsps4, &bt, &fsample, &f0,
                wave.data(), wave.data(), &icmplx, &nwave);

  QVector<qint16> samples;
  samples.reserve(nwave);
  for(int i=0; i<nwave; ++i) {
    float v = wave[i] * 32767.0f;
    if(v >  32767.0f) v =  32767.0f;
    if(v < -32768.0f) v = -32768.0f;
    samples.append(static_cast<qint16>(qRound(v)));
  }
  enqueueJttyPcm(requestId, message, samples);
}

// RTTY transmit: WA4YA's modulator (lib/rtty, from fldigi) renders 45.45 Bd /
// 170 Hz AFSK at 48 kHz on the Tx frequency (the lower tone, as the goal post
// shows; the modulator takes the centre, Tx + 85; mark is the upper tone,
// USB), with LTRS/FIGS shifts and unshift on space. A new
// transmission starts with four LTRS for the receivers to sync; every message
// starts on a new line and ends with CR LF LTRS, so a chain of F-keys reads
// line by line. Baudot has upper case only.
void MainWindow::execute_rtty_tx(qint64 requestId, QString message)
{
  message = message.trimmed().toUpper();
  // Baudot has no umlauts: spell them, as RTTY operators do (Uwe, 2026-11-15).
  // toUpper has already made ß "SS".
  message.replace(QChar(0x00C4), QStringLiteral("AE")).replace(QChar(0x00D6), QStringLiteral("OE"))
         .replace(QChar(0x00DC), QStringLiteral("UE")).replace(QChar(0x00C5), QStringLiteral("AA"));
  if (message.isEmpty()) {
    Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::Empty);
    return;
  }
  bool const newSession = !m_jttyTxActive;
  double const f0 = ui->TxFreqSpinBox_2->value () - m_XIT + 85.0;   // the centre between the tones; split: the VFO took m_XIT (W4DXX)
  if (newSession) m_rttyTxModem->txInit ();
  std::vector<int16_t> wave;
  if (newSession) wave = m_rttyTxModem->modulatePreamble (4, f0);
  for (auto const& part : {m_rttyTxModem->modulateText (std::string {"\r\n"} + message.toStdString () + " ", f0),
                           m_rttyTxModem->modulatePostamble (f0)})
    wave.insert (wave.end (), part.begin (), part.end ());
  QVector<qint16> samples;
  samples.reserve (int (wave.size ()));
  for (int16_t v : wave) samples.append (v);
  m_nsym_jtty = (samples.size () + 4 * 384 - 1) / (4 * 384);   // its length in JTTY symbols (48 kHz)
  enqueueJttyPcm (requestId, message, samples);
}

void MainWindow::enqueueJttyPcm(qint64 requestId, QString const& message, QVector<qint16> const& samples)
{
  if (samples.isEmpty()) {
    Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::EncodingFailed);
    return;
  }

  bool const newSession = !m_jttyTxActive;
  if (newSession) {
    advanceJttyTxQueueEpoch();
    m_jttyTxUsesTciAudio = m_tci_audio;
  }
  bool const useTciAudio = m_jttyTxUsesTciAudio;

  if (newSession) {
    // A fresh JTTY session starts a new FIFO accounting baseline even after a
    // natural drain, so drain totals remain session-relative.
    if (useTciAudio) {
      Q_EMIT m_config.transceiver_clear_jtty_pcm(m_jttyTxQueueEpoch);
    } else {
      m_jttyTxQueue->clear(m_jttyTxQueueEpoch);
    }
  }

  bool enqueued {false};
  TxAudioQueueProgress enqueueProgress;
  if(useTciAudio) {
    // TCI enqueue is asynchronous. MainWindow can reject a message that can
    // never fit; backend occupancy failures reject only the submitted enqueue.
    if (samples.size () <= TxAudioQueue::defaultCapacity ()) {
      QByteArray bytes(reinterpret_cast<char const *> (samples.constData ()),
                       samples.size () * int (sizeof (qint16)));
      qint64 const enqueueId = ++m_jttyTciEnqueueId;
      m_pendingJttyTciMessages.append(PendingJttyTciMessage {
        m_jttyTxQueueEpoch,
        enqueueId,
        requestId,
        samples.size (),
        message,
        newSession
      });
      m_jttyTxActive = true;
      Q_EMIT m_config.transceiver_enqueue_jtty_pcm(bytes, m_jttyTxQueueEpoch,
                                                   enqueueId);
      return;
    } else {
      LOG_WARN("JTTY TCI transmit FIFO capacity precheck failed; rejecting PCM enqueue");
      Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::QueueFull);
    }
  } else {
    auto const result = m_jttyTxQueue->enqueue(samples, m_jttyTxQueueEpoch);
    enqueued = result.accepted;
    enqueueProgress = result.progress;
    if (!enqueued) {
      LOG_WARN("JTTY transmit FIFO overflow; rejecting PCM enqueue");
    }
  }

  if (!enqueued) {
    if (!useTciAudio) {
      Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::QueueFull);
    }
    if (newSession) {
      advanceJttyTxQueueEpoch();
    }
    return;
  }

  completeJttyTxEnqueue(requestId, message, enqueueProgress, newSession, useTciAudio);
}

void MainWindow::advanceJttyTxQueueEpoch()
{
  m_jttyTxQueueEpoch = TxAudioQueueEpoch {m_jttyTxQueueEpoch.value () + 1};
  m_jttyTxQueueProgress = {};
  m_jttyTxQueueProgress.epoch = m_jttyTxQueueEpoch;
}

qint64 MainWindow::jttyTxCommittedSamples() const
{
  return m_jttyTxQueueProgress.total_samples;
}

void MainWindow::completeJttyTxEnqueue(qint64 requestId, QString const& message,
                                       TxAudioQueueProgress progress,
                                       bool newSession, bool useTciAudio)
{
  m_currentMessage = message;
  qint64 const endSample = progress.total_samples;
  recordAcceptedJttyTextRequest(requestId, endSample);
  m_jttyTxQueueProgress = progress;
  m_jttyTxActive = true;
  m_transmitting = true;
  write_all("Tx", message);
  Q_EMIT jttyTextAccepted(requestId);

  removeTrailingEmptyBlock (ui->decodedTextBrowser2);
  QTextCursor cursor = ui->decodedTextBrowser2->textCursor();
  cursor.movePosition(QTextCursor::End);
  QTextCharFormat const txBaseFormat = jttyPlainFormat(ui->decodedTextBrowser2->contentFont());
  // The Tx text gets a line (block) of its own without the stream tint: a
  // line separator kept it in the block of the received line before it, whose
  // tinted block background then filled the rest of the Tx line.
  QTextBlockFormat txBlockFormat = cursor.blockFormat();
  txBlockFormat.clearBackground();
  if (cursor.position() > 0) {
    cursor.insertBlock(txBlockFormat, txBaseFormat);
  } else {
    cursor.setBlockFormat(txBlockFormat);
    cursor.setBlockCharFormat(txBaseFormat);
  }
  QTextCharFormat format = txBaseFormat;
  format.setBackground(QBrush(QColor(Qt::yellow)));
  format.setForeground(QBrush(QColor(Qt::black)));   // readable in dark style too
  cursor.setCharFormat(format);
  cursor.insertText(formatJttyTxLine(QDateTime::currentDateTimeUtc(),
                                     ui->TxFreqSpinBox_2->value(),
                                     Jtty::wrapMessage(message)));
  cursor.setCharFormat(txBaseFormat);  // back to plain text after the yellow
  removeTrailingEmptyBlock (ui->decodedTextBrowser2);
  ui->decodedTextBrowser2->setTextCursor(cursor);
  ui->decodedTextBrowser2->ensureCursorVisible();

  handleJttyContestSerial(message);

  // Fault-detector watchdog: generous margin over all audio still to play (the
  // whole queued session, not just this message). The happy path completes via
  // the backend drain signal well before this fires.
  qint64 const pendingSamples = useTciAudio
    ? progress.total_samples : progress.queued_samples;
  int pendingMs = int(pendingSamples / 48);
  startJttyTxWatchdog(pendingMs + 1000 * m_config.txDelay() + 10000);

  monitor(false);
  if(!m_diskData && (m_saveAll || m_saveDecoded) && Jtty::wavCaptureValid (m_k0)) {
    jtty_save_wav();
  }

#ifdef WIN32
  if (m_mmttyif) {
    m_mmttyif->report_ptt_state(true);
  }
#endif

#ifdef WIN32
  if (m_mmttyif) {
    m_mmttyif->echo_message_to_n1mm(append_separator(message));
  }
#endif

  // Only a new session starts transmit; a message appended to an already-active
  // session chains gaplessly (soundcard) via the enqueue above. When PTT is not
  // yet up, guiUpdate keys it and ptt1Timer -> startTx2 -> transmit starts the
  // stream with the normal lead.
  if (newSession && g_iptt == 1 && !m_modulator->isActive()) {
    startTx2();
  }
}

void MainWindow::recordAcceptedJttyTextRequest(qint64 requestId, qint64 endSample)
{
  m_acceptedJttyTxRequests.append(AcceptedJttyTxRequest {
    m_jttyTxQueueEpoch,
    requestId,
    endSample
  });
}

QVector<qint64> MainWindow::takeCompletedJttyTextRequests(
  TxAudioQueueEpoch epoch, qint64 totalAtDrain)
{
  // Backends report only final drain, so per-text completion is observed when
  // the accepted text's containing JTTY session has drained.
  QVector<qint64> completedRequestIds;
  for (int i = 0; i < m_acceptedJttyTxRequests.size ();) {
    auto const accepted = m_acceptedJttyTxRequests.at (i);
    if (accepted.epoch == epoch && accepted.endSample <= totalAtDrain) {
      completedRequestIds.append(accepted.requestId);
      m_acceptedJttyTxRequests.remove (i);
    } else {
      ++i;
    }
  }
  return completedRequestIds;
}

void MainWindow::clearAcceptedJttyTextRequests(TxAudioQueueEpoch epoch)
{
  for (int i = 0; i < m_acceptedJttyTxRequests.size ();) {
    if (m_acceptedJttyTxRequests.at (i).epoch == epoch) {
      m_acceptedJttyTxRequests.remove (i);
    } else {
      ++i;
    }
  }
}

void MainWindow::handleJttyContestSerial(QString const& message)
{
  if(message.left(3).compare("TU ", Qt::CaseInsensitive) == 0) {
    logQSOTimer.start(0);
    int nr = ui->sbSerialNumber_2->value();
    m_xSent = QString::number(nr);
    ui->sbSerialNumber_2->setValue(nr+1);
  }
  else if (!ui->dxCallEntry->text().trimmed().isEmpty()
           && (QStringLiteral(" ") + message.simplified() + QStringLiteral(" ")).contains(QStringLiteral(" 73 "))) {
    // log the QSO when transmitting " 73 ".
    if (m_config.prompt_to_log() || m_config.autoLog()) {
      logQSOTimer.start(0);
    }
  }
}

void MainWindow::abort_jtty_tx()
{
   interruptJttyTx();

#ifdef WIN32
   if (m_mmttyif) {
       m_mmttyif->report_ptt_state(false);
   }
#endif

   stopTx();
}

void MainWindow::interruptJttyTx()
{
  if (m_cwTxFeedTimer) m_cwTxFeedTimer->stop();
  m_cwTxStreaming = false;
  if (m_pskTxFeedTimer) m_pskTxFeedTimer->stop();
  m_pskTxStreaming = false;
  m_pskTxPendingSamples.clear();
  if (!conversationalMode() || !m_jttyTxActive) {
    return;
  }

  auto const interruptedEpoch = m_jttyTxQueueEpoch;
  advanceJttyTxQueueEpoch();
  clearAcceptedJttyTextRequests(interruptedEpoch);
  rejectPendingJttyTciMessages(JttyTxRejectReason::Aborted);
  m_pendingJttyTciMessages.clear();
  if (m_jttyTxUsesTciAudio) {
    Q_EMIT m_config.transceiver_clear_jtty_pcm(m_jttyTxQueueEpoch);
  } else {
    m_jttyTxQueue->clear(m_jttyTxQueueEpoch);
  }
  resetJttyTxState();
#ifdef WIN32
  // Halt Tx, Esc or the watchdog dropped the accepted text without resolving
  // N1MM's requests: close its transaction so OUTPUTCOMPLETE still goes out,
  // else N1MM waits forever (as 3.3.0-beta1). N1MM's own ABORT cleared it already.
  if (m_mmttyJttyOutput.pending()) {
    m_mmttyJttyOutput.externalAbort();
    completeMmttyJttyOutput(true);
  }
#endif
}

void MainWindow::onJttyBackendDrained(TxAudioQueueDrainState drain)
{
  if (!conversationalMode() || !m_jttyTxActive) {
    return;
  }

  if (drain.epoch != m_jttyTxQueueEpoch
      || drain.total_at_drain != jttyTxCommittedSamples ()) {
    return;
  }

  auto const completedRequestIds = takeCompletedJttyTextRequests(
    drain.epoch, drain.total_at_drain);
  resetJttyTxState();
  stopTx();
  for (auto const requestId : completedRequestIds) {
    Q_EMIT jttyTextCompleted(requestId);
  }
  Q_EMIT jttySessionDrained(drain.epoch.value ());
}

void MainWindow::onJttyBackendEnqueueAccepted(qint64 enqueueId, qint64 sampleCount,
                                              TxAudioQueueProgress progress)
{
  if (!conversationalMode() || !m_jttyTxActive
      || progress.epoch != m_jttyTxQueueEpoch) {
    return;
  }

  for (int i = 0; i < m_pendingJttyTciMessages.size (); ++i) {
    auto const pending = m_pendingJttyTciMessages.at (i);
    if (pending.epoch != progress.epoch || pending.enqueueId != enqueueId) {
      continue;
    }

    m_pendingJttyTciMessages.remove (i);
    if (sampleCount != pending.sampleCount) {
      LOG_WARN("JTTY transmit backend accepted unexpected PCM sample count");
    }
    bool const startsSession = pending.newSession
      || m_jttyTxQueueProgress.total_samples <= 0;
    completeJttyTxEnqueue(pending.requestId, pending.message, progress,
                          startsSession, true);
    return;
  }
}

void MainWindow::onJttyBackendEnqueueFailed(TxAudioQueueEpoch epoch,
                                            qint64 enqueueId)
{
  if (!conversationalMode() || !m_jttyTxActive
      || epoch != m_jttyTxQueueEpoch) {
    return;
  }

  LOG_WARN("JTTY transmit backend rejected PCM enqueue");
  for (int i = 0; i < m_pendingJttyTciMessages.size (); ++i) {
    auto const pending = m_pendingJttyTciMessages.at (i);
    if (pending.epoch != epoch || pending.enqueueId != enqueueId) {
      continue;
    }
    m_pendingJttyTciMessages.remove (i);
    Q_EMIT jttyTextRejected(pending.requestId, JttyTxRejectReason::QueueFull);
    if (pending.newSession && m_jttyTxQueueProgress.total_samples <= 0) {
      for (int j = 0; j < m_pendingJttyTciMessages.size (); ++j) {
        if (m_pendingJttyTciMessages[j].epoch == epoch) {
          m_pendingJttyTciMessages[j].newSession = true;
          return;
        }
      }
      resetJttyTxState();
    }
    return;
  }
}

void MainWindow::rejectPendingJttyTciMessages(JttyTxRejectReason reason)
{
  for (auto const& pending : m_pendingJttyTciMessages) {
    Q_EMIT jttyTextRejected(pending.requestId, reason);
  }
}

void MainWindow::handleJttyTxWatchdog()
{
  if (!conversationalMode() || !m_jttyTxActive) {
    return;
  }

  LOG_WARN("JTTY transmit completion watchdog expired");
  interruptJttyTx();
#ifdef WIN32
  if (m_mmttyif) {
    m_mmttyif->report_ptt_state(false);
  }
#endif
  stopTx();
}

void MainWindow::resetJttyTxState()
{
  if (m_cwTxFeedTimer) m_cwTxFeedTimer->stop();
  m_cwTxStreaming = false;
  if (m_pskTxFeedTimer) m_pskTxFeedTimer->stop();
  m_pskTxStreaming = false;
  m_pskTxPendingSamples.clear();
  m_jttyTxWatchdog.stop();
  m_jttyTxActive = false;
  m_jttyTxQueueProgress = {};
  m_jttyTxQueueProgress.epoch = m_jttyTxQueueEpoch;
  m_pendingJttyTciMessages.clear();
  m_acceptedJttyTxRequests.clear();
}

void MainWindow::startJttyTxWatchdog(int durationMs)
{
  if (durationMs > 0) {
    m_jttyTxWatchdog.start(durationMs);
  }
}

void MainWindow::jtty_again()
{
  ui->DecodeButton->setChecked (true);
  qApp->processEvents();                                //Update the DecodeButton highlight
  bool const previous_suppression = m_conversationalReportingSuppressed;
  m_conversationalReportingSuppressed = true;
  if (m_mode == "PSK31") m_pskForceReset = true;
  if (m_mode == "CW") {
    m_cwForceReset = true;
    cwDecodeRecording (0, snapshotJttyFrames (dec_data.params.kin), true);
  } else {
    if (m_mode == "RTTY") m_rttyForceReset = true;
    replayJttyFrames (dec_data.params.kin, [this] (int k) {
      jtty_decode(k);
      return false;
    });
  }
  m_conversationalReportingSuppressed = previous_suppression;
  flushJttyDecodeLines();
  finishJttyDecodeUi();
}

// Triggered by double-clicking WideGraph's waterfall in JTTY mode: starts
// the rescan jttyPickLookbackSecs before the clicked time (a message can
// start just before the click) and stops as soon as jtty_decode reports a
// completed (EOM) message, rather than scanning a fixed window. A safety
// cap (jttyPickSafetyCapSecs forward of istart0) bounds how long it keeps
// looking if nothing ever completes -- e.g. the click landed on noise, or
// sync was lost partway through. secondsAgo is relative to m_k0 (the
// buffer position at the last processed block, i.e. "now"). Calls where k
// hasn't yet reached istart0 are cheap no-ops on the Fortran side, so the
// outer loop doesn't need to special-case its own starting point.
void MainWindow::jttyDecodeAgainAt(float secondsAgo)
{
  constexpr int jttyPickLookbackSecs = 5;
  constexpr int jttyPickSafetyCapSecs = 40;
  qint64 const center = qint64(m_k0) - qint64(qMax(0.0f, secondsAgo) * 12000.0f);
  int const istart0 = int(qMax(qint64(1), center - qint64(jttyPickLookbackSecs) * 12000));
  int const frames = snapshotJttyFrames (dec_data.params.kin);
  int const istop = int(qMin(qint64(frames),
                             qint64(istart0) + qint64(jttyPickSafetyCapSecs) * 12000));
  if (istop < istart0) return;   // clicked time is no longer in the buffer at all

  ui->DecodeButton->setChecked (true);
  qApp->processEvents();                                //Update the DecodeButton highlight
  if (m_mode == "CW") {
    cwDecodeRecording (istart0, istop, true);
  } else {
    replayJttyFrames (frames, [this, istart0, istop] (int k) {
      bool const eom = jtty_decode(k, istart0, istop);
      return eom || k >= istop;
    });
  }
  flushJttyDecodeLines();
  finishJttyDecodeUi();
}

void MainWindow::flushJttyDecodeLines()
{
  // Called at a definite session end (new session starting, or true end of file); unconditional.
  for (auto& line : m_jttyAllFreqLines) {
    if (line.written) continue;
    QString const text = line.text.trimmed();
    if (text.isEmpty()) continue;
    write_all("Rx", formatJttyDecodeLine(line.frequency, line.snr, text), line.allTxtTime);
    line.written = true;
  }
}

bool MainWindow::jtty_key_struck(QKeyEvent * e)
{
  if(e->key() == Qt::Key_Escape) {
    abort_jtty_tx();
    return true;
  }
  int const functionKey=e->key()-Qt::Key_F1+1;
  if(functionKey < 1 || functionKey > 8) return false;
  return sendJttyFunctionKey(functionKey);
}

bool MainWindow::sendJttyFunctionKey(int index)
{
  QString macro;
  switch(index) {
  case 1: macro=ui->msg1->text(); break;
  case 2: macro=ui->msg2->text(); break;
  case 3: macro=ui->msg3->text(); break;
  case 4: macro=ui->msg4->text(); break;
  case 5: macro=ui->msg5->text(); break;
  case 6: macro=ui->msg6->text(); break;
  case 7: macro=ui->msg7->text(); break;
  case 8: macro=ui->msg8->text(); break;
  default: return false;
  }
  if(macro.simplified().isEmpty()) return false;
  // A key that sent %Q from the "Call Next" box moves to that station: it
  // becomes the DX Call and the box is free for the next one (Uwe, 2026-11-15).
  QString const nextCall = ui->lineEdit->text().trimmed().toUpper();
  auto const moveToNextCall = [this, &macro, &nextCall] {
    if (nextCall.isEmpty() || !macro.toUpper().contains(QStringLiteral("%Q"))) return;
    // Hand the call to the DX Call box and trigger the grid lookup too —
    // the same one a double-click on a callsign in the decode window runs
    // (on_lookupButton_clicked -> lookup in CALL3.TXT) — so the Grid box
    // gets filled for the new DX Call instead of staying empty. The lookup
    // runs after setText(): the textChanged side effects clear the Grid box
    // first, then the lookup fills it. setText() only emits textChanged
    // when the text actually changed — when the box already shows this
    // call, trigger the slot explicitly so its side effects are not
    // skipped. The slot runs exactly once either way.
    QString const prevDxCall = ui->dxCallEntry->text();
    ui->dxCallEntry->setText(nextCall);
    if (prevDxCall == nextCall) on_dxCallEntry_textChanged(nextCall);
    ui->lineEdit->clear();
    on_lookupButton_clicked();
  };
  if(m_mode == "RTTY" || m_mode == "PSK31" || m_mode == "CW") {
    // RTTY, PSK31 and CW send plain text: the macros (%M %H %E %N %G %R %Q)
    // expand to text, not to JTTY's packed contest atoms.
    submitJttyText(jtty_msg_expand(jttyCaseForMode(macro)));
    moveToNextCall();
    return true;
  }

  auto context = jttyNativeMacroContext(
    m_config, m_hisCall, ui->sbSerialNumber_2->value(), m_jttyHisCallSnr, ui->lineEdit->text());
  context.gridLength = jttyGridLength();
  auto const compiled=Jtty::compileNativeMacro(macro,context);
  if(compiled.status == Jtty::NativeMacroStatus::LiteralFallback) {
    jtty_tx(compiled.text);
    moveToNextCall();
    return true;
  }

  qint64 const requestId=++m_jttyTxRequestId;
  if(compiled.status == Jtty::NativeMacroStatus::InvalidRuntime) {
    LOG_WARN(QStringLiteral("JTTY native macro rejected: %1").arg(compiled.error));
    Q_EMIT jttyTextRejected(requestId,JttyTxRejectReason::EncodingFailed);
    return true;
  }

  int itone[944];
  int nsym=0;
  int encodeStatus=static_cast<int>(Jtty::NativeEncodeStatus::InvalidDescriptor);
  genjtty_atoms_c(compiled.atoms.constData(),compiled.atoms.size(),itone,&nsym,
                  &encodeStatus);
  if(nsym <= 0) {
    LOG_WARN(QStringLiteral("JTTY native macro rejected: %1")
             .arg(jttyNativeEncodeError(encodeStatus)));
    Q_EMIT jttyTextRejected(requestId,JttyTxRejectReason::EncodingFailed);
    return true;
  }
  execute_jtty_tones(requestId,compiled.text,itone,nsym);
  moveToNextCall();
  return true;
}

// %G: the six-character locator, except in the Contest set (Uwe: JO42 says
// little, JO42gb much more). Packed JTTY contest atoms stay four.
int MainWindow::jttyGridLength() const
{
  return m_jttyMessageStyle == static_cast<int>(Jtty::MessageStyle::Contest) ? 4 : 6;
}

QString MainWindow::jtty_msg_expand(QString t)
{
  auto context = jttyNativeMacroContext(
    m_config, m_hisCall, ui->sbSerialNumber_2->value(), m_jttyHisCallSnr, ui->lineEdit->text());
  context.gridLength = jttyGridLength();
  return Jtty::expandLiteralMacro(t, context);
}

void MainWindow::on_comboBoxJttyStyle_currentIndexChanged(int index)
{
  auto const previousStyle = static_cast<Jtty::MessageStyle>(m_jttyMessageStyle);
  auto const newStyle = Jtty::messageStyleFromComboIndex(index);
  QLineEdit* const msgFields[8] = {ui->msg1, ui->msg2, ui->msg3, ui->msg4,
                                    ui->msg5, ui->msg6, ui->msg7, ui->msg8};

  m_settings->beginGroup("MainWindow");
  for (int i = 0; i < 8; ++i) {
    // Keep the outgoing style's in-session edits before switching away.
    m_settings->setValue(Jtty::messageStyleSettingsKey(previousStyle, i + 1),
                         msgFields[i]->text());
  }
  for (int i = 0; i < 8; ++i) {
    int const functionKey = i + 1;
    msgFields[i]->setText(m_settings->value(
      Jtty::messageStyleSettingsKey(newStyle, functionKey),
      Jtty::messageStyleDefaultTemplate(newStyle, functionKey)).toString());
    msgFields[i]->setCursorPosition(0);          // a long text shows its beginning
  }
  m_settings->endGroup();
  m_jttyMessageStyle = static_cast<int>(newStyle);
}

void MainWindow::on_RxFreqSpinBox_2_valueChanged(int n)
{
    ui->RxFreqSpinBox->setValue(n);
}

void MainWindow::on_TxFreqSpinBox_2_valueChanged(int n)
{
    ui->TxFreqSpinBox->setValue(n);
}

void MainWindow::on_sbFtol_2_valueChanged (int n)
{
  conversationalFtol() = n;
  m_wideGraph->setTol(n);
}

// JTTY, RTTY and PSK each keep their own F Tol (JTTY_FTol, RTTY_FTol, PSK_FTol).
int& MainWindow::conversationalFtol ()
{
  if (m_mode == "RTTY") return m_rttyFtol;
  if (m_mode == "PSK31") return m_pskFtol;
  return m_jttyFtol;
}

#ifdef WIN32
void MainWindow::logText(const QString &text) {
  LOG_INFO(text);
}

QString MainWindow::jttyRejectReasonText(JttyTxRejectReason reason) const
{
  switch (reason) {
  case JttyTxRejectReason::Empty: return QStringLiteral("empty");
  case JttyTxRejectReason::EncodingFailed: return QStringLiteral("encoding failed");
  case JttyTxRejectReason::QueueFull: return QStringLiteral("queue full");
  case JttyTxRejectReason::BackendRejected: return QStringLiteral("backend rejected");
  case JttyTxRejectReason::Aborted: return QStringLiteral("aborted");
  case JttyTxRejectReason::NotAvailable: return QStringLiteral("not available");
  }
  return QStringLiteral("unknown");
}

void MainWindow::handleMmttyTxString(QString message)
{
  auto const context = jttyNativeMacroContext(
    m_config, m_hisCall, ui->sbSerialNumber_2->value(), m_jttyHisCallSnr, ui->lineEdit->text());
  auto const compiled = Jtty::compileN1mmMessage(message, context);
  if (!conversationalMode()) {
    if (compiled.status == Jtty::N1mmCompileStatus::Literal) {
      jtty_tx(compiled.literalText);
      return;
    }

    qint64 const requestId = ++m_jttyTxRequestId;
    m_mmttyJttyOutput.submit(requestId);
    QString const reason = compiled.status == Jtty::N1mmCompileStatus::Error
      ? compiled.error : QStringLiteral("tagged JTTY actions require JTTY mode");
    logText(QStringLiteral("MMTTY/N1MM tagged JTTY request %1 rejected: %2")
            .arg(requestId).arg(reason));
    Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::NotAvailable);
    return;
  }

  if (m_mmttyJttyOutput.finishRequested()) {
    logText(QStringLiteral("MMTTY/N1MM JTTY text ignored after graceful OFF"));
    return;
  }

  qint64 const requestId = ++m_jttyTxRequestId;
  m_mmttyJttyOutput.submit(requestId);
  if (compiled.status == Jtty::N1mmCompileStatus::Literal) {
    execute_jtty_tx(requestId, compiled.literalText);
    return;
  }
  if (compiled.status == Jtty::N1mmCompileStatus::Error) {
    logText(QStringLiteral("MMTTY/N1MM tagged JTTY request %1 rejected: %2")
            .arg(requestId).arg(compiled.error));
    Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::EncodingFailed);
    return;
  }
  if (m_mode != "JTTY") {
    // RTTY, PSK and CW send a tagged N1MM message as its text, like a macro:
    // the packed atoms below are JTTY tones (Uwe, 2026-11-15).
    execute_jtty_tx(requestId, compiled.canonicalText);
    return;
  }

  int itone[944];
  int nsym = 0;
  int encodeStatus = static_cast<int>(Jtty::NativeEncodeStatus::InvalidDescriptor);
  genjtty_atoms_c(compiled.atoms.constData(), compiled.atoms.size(), itone, &nsym,
                  &encodeStatus);
  if (nsym <= 0) {
    logText(QStringLiteral("MMTTY/N1MM tagged JTTY request %1 rejected: %2")
            .arg(requestId).arg(jttyNativeEncodeError(encodeStatus)));
    Q_EMIT jttyTextRejected(requestId, JttyTxRejectReason::EncodingFailed);
    return;
  }
  execute_jtty_tones(requestId, compiled.canonicalText, itone, nsym);
}

void MainWindow::handleMmttyStartTx()
{
  if (!conversationalMode() && !m_mmttyJttyOutput.pending()) {
    startTx2();
    return;
  }

  m_mmttyJttyOutput.start();
  startPendingMmttyJttyTx();
}

void MainWindow::handleMmttyStopTx()
{
  if (!conversationalMode()) {
    stopTx();
    if (!m_mmttyJttyOutput.pending()) return;
  }

  m_mmttyJttyOutput.finish();
  logText(QStringLiteral("MMTTY/N1MM JTTY OFF requested; waiting for backend drain"));
  completeMmttyJttyOutput();
}

void MainWindow::handleMmttyAbortTx()
{
  m_mmttyJttyOutput.abort();
  abort_jtty_tx();
}

void MainWindow::handleMmttyJttyAccepted(qint64 requestId)
{
  if (!m_mmttyJttyOutput.accept(requestId)) return;

  logText(QStringLiteral("MMTTY/N1MM JTTY request %1 accepted").arg(requestId));
  startPendingMmttyJttyTx();
}

void MainWindow::handleMmttyJttyRejected(qint64 requestId, JttyTxRejectReason reason)
{
  if (!m_mmttyJttyOutput.resolve(requestId)) return;

  logText(QStringLiteral("MMTTY/N1MM JTTY request %1 rejected: %2")
          .arg(requestId)
          .arg(jttyRejectReasonText(reason)));
  // Backend rejection may reset the audio session after emitting this signal.
  QTimer::singleShot(0, this, [this] { completeMmttyJttyOutput(); });
}

void MainWindow::handleMmttyJttyCompleted(qint64 requestId)
{
  if (!m_mmttyJttyOutput.resolve(requestId)) return;

  logText(QStringLiteral("MMTTY/N1MM JTTY request %1 completed").arg(requestId));
}

void MainWindow::handleMmttyJttySessionDrained(qint64 sessionId)
{
  Q_UNUSED(sessionId)
  completeMmttyJttyOutput(true);
}

void MainWindow::completeMmttyJttyOutput(bool drained)
{
  if (m_mmttyJttyOutput.takeCompletion(m_jttyTxActive, drained) && m_mmttyif) {
    m_mmttyif->report_output_complete();
  }
}

void MainWindow::startPendingMmttyJttyTx()
{
  if (!conversationalMode() || !m_mmttyJttyOutput.startRequested()) return;

  if (!m_jttyTxActive || jttyTxCommittedSamples () <= 0) {
    logText(QStringLiteral("MMTTY/N1MM JTTY start deferred until text is accepted"));
    return;
  }

  if (g_iptt == 1) {
    logText(QStringLiteral("MMTTY/N1MM JTTY start ignored; transmitter is already keyed"));
    m_mmttyJttyOutput.started();
    return;
  }

  m_mmttyJttyOutput.started();
  startTx2();
}

void MainWindow::initMMTTY(quint16 port) {
    if (!m_mmttyif) {
        m_mmttyif = new MMTTYIF(this);
    }

    m_mmttyif->initialize(port);

    connect(m_mmttyif, &MMTTYIF::log_message, this, &MainWindow::logText);
    connect(m_mmttyif, &MMTTYIF::app_tx_string, this, &MainWindow::handleMmttyTxString);
    connect(m_mmttyif, &MMTTYIF::app_start_tx, this, &MainWindow::handleMmttyStartTx);
    connect(m_mmttyif, &MMTTYIF::app_stop_tx, this, &MainWindow::handleMmttyStopTx);
    connect(m_mmttyif, &MMTTYIF::app_abort_tx, this, &MainWindow::handleMmttyAbortTx);
    connect(this, &MainWindow::jttyTextAccepted, this, &MainWindow::handleMmttyJttyAccepted);
    connect(this, &MainWindow::jttyTextRejected, this, &MainWindow::handleMmttyJttyRejected);
    connect(this, &MainWindow::jttyTextCompleted, this, &MainWindow::handleMmttyJttyCompleted);
    connect(this, &MainWindow::jttySessionDrained, this, &MainWindow::handleMmttyJttySessionDrained);

    connect(m_mmttyif, &MMTTYIF::inactivity_timeout, qApp, &QCoreApplication::quit);
    connect(m_mmttyif, &MMTTYIF::app_is_quitting, this, [this]() {
        abort_jtty_tx();
        close();
    });

    // Auto-switch to JTTY mode after MMTTY connects
    QTimer::singleShot(3000, this, [this]() {
         set_mode("JTTY");
    });
}

MMTTYIF *MainWindow::getMmttyIf() const {
    return m_mmttyif;
}
#endif

// ---------------------------------------------------------------------------
// Integration. Not part of WSJT-X 3.2's mainwindow_jtty.cpp: 3.2 keeps these
// pieces in mainwindow.cpp, mainwindow_settings.cpp and mainwindow_slots.cpp.
// The JTTY controls are page_4 of controls_stack_widget in mainwindow.ui,
// with 3.2's widget names.

void MainWindow::setupJtty()
{
  m_rttyDecoder = std::make_shared<Rtty::Decoder> ();
  m_rttyTxModem = std::make_shared<Rtty::RttyModem> ();
  m_pskDecoder = std::make_shared<Psk::Decoder> ();
  m_cwDecoder = std::make_shared<Cw::Decoder> ();
  m_cwTxModem = std::make_shared<Cw::CwModem> ();
  qRegisterMetaType<TxAudioQueueEpoch> ("TxAudioQueueEpoch");
  qRegisterMetaType<TxAudioQueueProgress> ("TxAudioQueueProgress");
  qRegisterMetaType<TxAudioQueueDrainState> ("TxAudioQueueDrainState");
  qRegisterMetaType<TxEvidence::TxStartSnapshot> ("TxEvidence::TxStartSnapshot");
  TxEvidence::register_tx_request_type ();

  connect (ui->Tx_Message, &QLineEdit::textChanged, this,
           [this] { m_jttyDraftAcceptanceTracker.noteDraftChanged (); });
  connect (this, &MainWindow::jttyTextAccepted, this, [this] (qint64 requestId) {
    if (m_jttyDraftAcceptanceTracker.accept (requestId)) {
      ui->Tx_Message->clear ();
    }
  });
  connect (this, &MainWindow::jttyTextRejected, this,
            [this] (qint64 requestId, JttyTxRejectReason) {
              m_jttyDraftAcceptanceTracker.reject (requestId);
            });

  // The JTTY transmit stream lives in the audio thread next to the Modulator
  m_jttyTxStream->moveToThread (&m_audioThread);
  connect (this, &MainWindow::startJttyStream, m_jttyTxStream, &JttyTxStream::start,
           Qt::QueuedConnection);
  connect (this, &MainWindow::endJttyStream, m_jttyTxStream, &JttyTxStream::stop);
  connect (m_jttyTxStream, &JttyTxStream::drained, this, &MainWindow::onJttyBackendDrained);
  connect (&m_audioThread, &QThread::finished, m_jttyTxStream, &QObject::deleteLater);

  // ... and, for TCI radios, in the transceiver
  connect (&m_config, &Configuration::transceiver_jtty_drained, this, &MainWindow::onJttyBackendDrained);
  connect (&m_config, &Configuration::transceiver_jtty_enqueue_accepted, this, &MainWindow::onJttyBackendEnqueueAccepted);
  connect (&m_config, &Configuration::transceiver_jtty_enqueue_failed, this, &MainWindow::onJttyBackendEnqueueFailed);

  m_jttyTxWatchdog.setSingleShot(true);
  connect(&m_jttyTxWatchdog, &QTimer::timeout, this, &MainWindow::handleJttyTxWatchdog);

  connect (m_wideGraph.data (), &WideGraph::jttyDecodeAgainAt2, this, &MainWindow::jttyDecodeAgainAt);
  updateConversationalSubmodeControls();
}

// In the "MainWindow" settings group
void MainWindow::writeJttySettings()
{
  m_settings->setValue("SerialNumberJTTY",ui->sbSerialNumber_2->value ());
  // Persist the style's enum value (stable across combo reordering), not the
  // combo index -- the display order is independent of the enum values.
  auto const style = Jtty::messageStyleFromComboIndex(ui->comboBoxJttyStyle->currentIndex());
  m_settings->setValue("JTTY_MessageStyle", static_cast<int>(style));
  {
    // Only the active style's texts need saving here; the other styles were
    // saved when switched away from (on_comboBoxJttyStyle_currentIndexChanged).
    QLineEdit* const msgFields[8] = {ui->msg1, ui->msg2, ui->msg3, ui->msg4,
                                      ui->msg5, ui->msg6, ui->msg7, ui->msg8};
    for (int i = 0; i < 8; ++i) {
      m_settings->setValue(Jtty::messageStyleSettingsKey(style, i + 1), msgFields[i]->text());
    }
  }
  m_settings->setValue("JTTY_LowerCase",ui->cbLowerCase->isChecked());
  m_settings->setValue("JTTY_IncludeTime",ui->cbIncludeTime->isChecked());
  m_settings->setValue("RTTY_Squelch", m_rttySquelch);
  m_settings->setValue("PSK_Submode", m_pskSubmode);
  m_settings->setValue("PSK_Squelch", m_pskSquelch);
  m_settings->setValue("CW_WPM", m_cwWpm);
  m_settings->setValue("CW_Submode", m_cwSubmode);
  m_settings->setValue("CW_Squelch", m_cwSquelch);
  m_settings->setValue("CW_RxDecoder", m_cwRxDecoder);
  m_settings->setValue("CW_NoiseFilter", ui->cbNF->isChecked());
}

// In the "MainWindow" settings group
void MainWindow::readJttySettings()
{
  ui->cbLowerCase->setChecked(m_settings->value("JTTY_LowerCase",false).toBool());
  ui->cbIncludeTime->setChecked(m_settings->value("JTTY_IncludeTime",false).toBool());
  m_rttySquelch = m_settings->value("RTTY_Squelch", 0).toInt();   // default off (Uwe 2026-11-17)
  m_pskSubmode = m_settings->value("PSK_Submode", "PSK31").toString();
  m_pskSquelch = m_settings->value("PSK_Squelch", 10).toInt();   // 10 costs no sensitivity over 5 (bench)
  // CW: dB in 2500 Hz; Off (the default) shows everything, as before the squelch
  m_cwWpm = m_settings->value("CW_WPM", 20).toInt();
  m_cwSubmode = m_settings->value("CW_Submode", QStringLiteral("CW-%1").arg(m_cwWpm)).toString();
  m_cwSquelch = m_settings->value("CW_Squelch", Cw::Decoder::squelchOff).toInt();
  m_cwRxDecoder = m_settings->value("CW_RxDecoder", QStringLiteral("DeepCW")).toString();
  ui->cbNF->setChecked(m_settings->value("CW_NoiseFilter", false).toBool());
  ui->sbSerialNumber_2->setValue (m_settings->value ("SerialNumberJTTY", 1).toInt ());
  // JTTY_MessageStyle holds the style's enum value (not the combo index); map
  // it to the combo's display position.
  int const jttyStyleValue = qBound(0, m_settings->value("JTTY_MessageStyle", 0).toInt(),
                                    static_cast<int>(Jtty::MessageStyle::Rtty));
  auto const jttyStyle = static_cast<Jtty::MessageStyle>(jttyStyleValue);
  {
    // Setting the index would fire on_comboBoxJttyStyle_currentIndexChanged, which
    // saves/reloads msg1-8 itself and opens its own settings group.
    QSignalBlocker const blocker {ui->comboBoxJttyStyle};
    ui->comboBoxJttyStyle->setCurrentIndex(Jtty::messageStyleToComboIndex(jttyStyle));
  }
  m_jttyMessageStyle = jttyStyleValue;
  auto const jttyTemplate = [this, jttyStyle] (int functionKey) {
    QString const key = Jtty::messageStyleSettingsKey(jttyStyle, functionKey);
    QString const saved = m_settings->value(
      key, Jtty::messageStyleDefaultTemplate(jttyStyle, functionKey)).toString();
    if (jttyStyle != Jtty::MessageStyle::Contest) return saved;
    QString const migrated = Jtty::migratedNativeMacroTemplate(functionKey, saved);
    if (m_settings->contains(key) && migrated != saved) {
      m_settings->setValue(key, migrated);
    }
    return migrated;
  };
  ui->msg1->setText(jttyTemplate(1));
  ui->msg2->setText(jttyTemplate(2));
  ui->msg3->setText(jttyTemplate(3));
  ui->msg4->setText(jttyTemplate(4));
  ui->msg5->setText(jttyTemplate(5));
  ui->msg6->setText(jttyTemplate(6));
  ui->msg7->setText(jttyTemplate(7));
  ui->msg8->setText(jttyTemplate(8));
  for (auto* field : {ui->msg1, ui->msg2, ui->msg3, ui->msg4, ui->msg5, ui->msg6, ui->msg7, ui->msg8}) {
    field->setCursorPosition(0);
  }
}

// The message part of a JTTY receive line in ALL.TXT
QString MainWindow::jttyAllTxtMessage(QString const& message) const
{
  auto const decoded = Jtty::parseDecodeLine(message);
  int const frequency = decoded.valid
    ? decoded.frequency : ui->RxFreqSpinBox_2->value();
  return QString {"   0  0.0"} + QString::asprintf("%5d", frequency) + " " + decoded.message;
}

// The part of 3.2's finishDecodeUi() that a JTTY rescan needs
void MainWindow::finishJttyDecodeUi()
{
  dec_data.params.nagain=0;
  dec_data.params.ndiskdat=0;
  ui->DecodeButton->setChecked (false);
  m_startAnother=m_loopall;
}

void MainWindow::on_actionJTTY_triggered()
{
  // JTTY keys the transmitter whenever Tx is enabled, so never arrive with
  // Enable Tx still on from another mode (the button is hidden in JTTY).
  if (m_auto) auto_tx_mode (false);
  on_stopButton_clicked();
  m_mode = "JTTY";
  ui->actionJTTY->setChecked(true);
  switch_mode (Modes::JTTY);
  WSPR_config(false);
  VHF_features_enabled(false);
  m_wideGraph->setMode(m_mode);
  m_fastGraph->hide();
  m_wideGraph->show();
  ui->cbAutoSeq->setChecked(false);
  m_bFastMode=false;
  m_bFast9=false;
  m_nsps=6912;
  m_FFTSize = m_nsps / 2;
  if (m_tci_audio) Q_EMIT m_config.transceiver_blocksize (m_FFTSize);
  else Q_EMIT FFTSize (m_FFTSize);
  m_TRperiod=180;                   //We need a nonzero setting for WideGraph plotter to work.
  m_hsymStop=620;
  m_wideGraph->setPeriod(m_TRperiod,m_nsps);
  if (!m_tci_audio) {
    m_modulator->setTRPeriod(m_TRperiod); // TODO - not thread safe
    m_detector->setTRPeriod(m_TRperiod); // TODO - not thread safe
  }
  ui->TxFreqSpinBox_2->setValue(1500);
  ui->RxFreqSpinBox_2->setValue(1500);
  ui->sbFtol_2->values ({2, 5, 10, 20, 50, 100, 150, 200, 250, 300, 350, 400, 450, 500});
  // setValue() above is a no-op (no valueChanged signal) if the spinbox
  // already held this value from a prior JTTY session, so set the plotter
  // state directly rather than relying on that signal to reach it.
  m_wideGraph->setRxFreq(ui->RxFreqSpinBox_2->value());
  m_wideGraph->setTol(ui->sbFtol_2->value());
  updateJttyDecodeHeadings();
  ui->lh_decodes_title_label->setText(tr ("All Decodes"));
  ui->rh_decodes_title_label->setText(tr ("QSO Frequency"));
//                         01234567890123456789012345678901234567
  displayWidgets(nWidgets("11111100010011100001000000010000000000"));
  // The JTTY/RTTY/PSK/CW decoders never read the decode-depth setting, so there
  // is nothing to force here. The former setChecked("Normal") only changed the
  // menu -- and, through the exclusive-group toggle handlers, overwrote m_ndepth,
  // silently resetting the operator's saved depth on exit. Leave the menu on the
  // real NDepth; displayWidgets (bit 19) already keeps Fast/Deep enabled.
  setup_status_bar (false);
  monitor(true);
  updateConversationalSubmodeControls();
  statusChanged();
}

// RTTY (45.45 Bd, 170 Hz shift) in the JTTY window: the same F1-F8 sets, Send
// box, serial number and N1MM link, RTTY audio (execute_rtty_tx). Rx and Tx
// are the lower tone (space), as the left goal post in every mode.
void MainWindow::on_actionRTTY_triggered()
{
  on_actionJTTY_triggered ();
  m_mode = "RTTY";
  ui->actionRTTY->setChecked (true);
  switch_mode (Modes::RTTY);
  m_wideGraph->setMode (m_mode);
  m_jttyLastAllFreqsK = std::numeric_limits<int>::max ();   // the next decode starts a new RTTY session
  m_rttyForceReset = true;
  setup_status_bar (false);
  updateConversationalSubmodeControls();
  statusChanged ();
}

void MainWindow::on_actionPSK31_triggered()
{
  if (m_auto) auto_tx_mode (false);
  on_stopButton_clicked();
  m_mode = "PSK31";
  ui->actionPSK31->setChecked(true);
  switch_mode (Modes::PSK31);
  WSPR_config(false);
  VHF_features_enabled(false);
  m_wideGraph->setMode(m_mode);
  m_fastGraph->hide();
  m_wideGraph->show();
  ui->cbAutoSeq->setChecked(false);
  m_bFastMode=false;
  m_bFast9=false;
  m_nsps=6912;
  m_FFTSize = m_nsps / 2;
  if (m_tci_audio) Q_EMIT m_config.transceiver_blocksize (m_FFTSize);
  else Q_EMIT FFTSize (m_FFTSize);
  m_TRperiod=180;
  m_hsymStop=620;
  m_wideGraph->setPeriod(m_TRperiod,m_nsps);
  if (!m_tci_audio) {
    m_modulator->setTRPeriod(m_TRperiod);
    m_detector->setTRPeriod(m_TRperiod);
  }
  ui->TxFreqSpinBox_2->setValue(1500);
  ui->RxFreqSpinBox_2->setValue(1500);
  ui->sbFtol_2->values ({2, 5, 10, 20, 50, 100, 150, 200, 250, 300, 350, 400, 450, 500});
  m_wideGraph->setRxFreq(ui->RxFreqSpinBox_2->value());
  m_wideGraph->setTol(ui->sbFtol_2->value());
  updateJttyDecodeHeadings();
  ui->lh_decodes_title_label->setText(tr ("All Decodes"));
  ui->rh_decodes_title_label->setText(tr ("QSO Frequency"));
  displayWidgets(nWidgets("11111100010011100001000000010000000000"));
  setup_status_bar (false);
  monitor(true);
  updateConversationalSubmodeControls();
  updatePskBrowserDecoder();
  m_jttyLastAllFreqsK = -1;
  statusChanged();
}

void MainWindow::on_actionCW_triggered()
{
  if (m_auto) auto_tx_mode (false);
  on_stopButton_clicked();
  m_mode = "CW";
  ui->actionCW->setChecked(true);
  switch_mode (Modes::CW);
  WSPR_config(false);
  VHF_features_enabled(false);
  m_wideGraph->setMode(m_mode);
  m_fastGraph->hide();
  m_wideGraph->show();
  ui->cbAutoSeq->setChecked(false);
  m_bFastMode=false;
  m_bFast9=false;
  m_nsps=6912;
  m_FFTSize = m_nsps / 2;
  if (m_tci_audio) Q_EMIT m_config.transceiver_blocksize (m_FFTSize);
  else Q_EMIT FFTSize (m_FFTSize);
  m_TRperiod=180;
  m_hsymStop=620;
  m_wideGraph->setPeriod(m_TRperiod,m_nsps);
  if (!m_tci_audio) {
    m_modulator->setTRPeriod(m_TRperiod);
    m_detector->setTRPeriod(m_TRperiod);
  }
  if (!keep_frequency) {
    ui->TxFreqSpinBox_2->setValue(1500);
    ui->RxFreqSpinBox_2->setValue(1500);
  }
  ui->sbFtol_2->values ({2, 5, 10, 20, 50, 100, 150, 200, 250, 300, 350, 400, 450, 500});
  m_wideGraph->setRxFreq(ui->RxFreqSpinBox_2->value());
  m_wideGraph->setTol(ui->sbFtol_2->value());
  updateJttyDecodeHeadings();
  ui->lh_decodes_title_label->setText(tr ("All Decodes"));
  ui->rh_decodes_title_label->setText(tr ("QSO Frequency"));
  displayWidgets(nWidgets("11111100010011100001000000010000000000"));
  setup_status_bar (false);
  monitor(true);
  m_cwDecoder->begin(1, 0, 0);
  m_jttyLastAllFreqsK = -1;
  updateConversationalSubmodeControls();
  statusChanged();
}

void MainWindow::updatePskBrowserDecoder()
{
  m_pskDecoder->begin(1, 0, 0);
  m_lastPskK = -1;
  m_pskForceReset = false;
}

void MainWindow::set_mode_from_command_line(const QString& mode, bool lock_mode)
{
    QString m = mode.toLower();
    if (m == "ft8") {
        on_actionFT8_triggered();
    } else if (m == "ft4") {
        on_actionFT4_triggered();
    } else if (m == "jtty") {
        on_actionJTTY_triggered();
    } else if (m == "rtty") {
        on_actionRTTY_triggered();
    } else if (m == "psk31") {
        on_actionPSK31_triggered();
    } else if (m == "cw") {
        on_actionCW_triggered();
    } else {
        LOG_INFO("Invalid or unsupported mode specified via command line: " << mode);
    }

    if (lock_mode) {
        m_modeLocked = true;
        ui->menuMode->setEnabled(false);
        ui->ft8Button->setEnabled(false);
        ui->ft4Button->setEnabled(false);
        ui->msk144Button->setEnabled(false);
        ui->q65Button->setEnabled(false);
        ui->jt65Button->setEnabled(false);
        ui->houndButton->setEnabled(false);
    }
}

void MainWindow::on_pbSendMessage_clicked()
{
  submitJttyDraft (jtty_msg_expand (jttyCaseForMode (ui->Tx_Message->text ())));  // %H/%M/... work here too
}

void MainWindow::on_Tx_Message_returnPressed()
{
  on_pbSendMessage_clicked();
}

void MainWindow::on_pbR2T_2_clicked()
{
    ui->TxFreqSpinBox_2->setValue(ui->RxFreqSpinBox_2->value ());
}

void MainWindow::on_pbT2R_2_clicked()
{
    ui->RxFreqSpinBox_2->setValue (ui->TxFreqSpinBox_2->value ());
}

void MainWindow::on_pbF1_clicked() {sendJttyFunctionKey(1);}
void MainWindow::on_pbF2_clicked() {sendJttyFunctionKey(2);}
void MainWindow::on_pbF3_clicked() {sendJttyFunctionKey(3);}
void MainWindow::on_pbF4_clicked() {sendJttyFunctionKey(4);}
void MainWindow::on_pbF5_clicked() {sendJttyFunctionKey(5);}
void MainWindow::on_pbF6_clicked() {sendJttyFunctionKey(6);}
void MainWindow::on_pbF7_clicked() {sendJttyFunctionKey(7);}
void MainWindow::on_pbF8_clicked() {sendJttyFunctionKey(8);}

// The case a typed message or a macro goes out in. PSK31 has lower case, so in
// PSK the text goes out as typed and only the macro tokens are made upper case
// (%h -> %H); JTTY, RTTY and CW have upper case only (Uwe, 2026-11-15).
QString MainWindow::jttyCaseForMode (QString t) const
{
  if (m_mode == "CW") {               // letter by letter: QString::toUpper makes ß "SS"
    for (auto& c : t) c = c.toUpper ();
    return t;
  }
  if (m_mode != "PSK31") return t.toUpper ();
  static QRegularExpression const token {QStringLiteral ("%[A-Za-z]")};
  auto it = token.globalMatch (t);
  while (it.hasNext ()) {
    auto const m = it.next ();
    t.replace (m.capturedStart (), 2, m.captured ().toUpper ());
  }
  return t;
}

// Lower case applies where its box is shown: JTTY, RTTY and PSK. JTTY and RTTY
// (Baudot) carry capitals only, so there it is a display switch, all upper or
// all lower; PSK sends lower case too. Not in CW: it turned the prosigns
// <SK> ... into <sk>, which the encoder no longer knew (Uwe, 2026-11-15).
bool MainWindow::jttyLowerCase () const
{
  return ui->cbLowerCase->isChecked () && (m_mode == "JTTY" || m_mode == "RTTY" || m_mode == "PSK31");
}

void MainWindow::updateConversationalSubmodeControls()
{
  bool const isRtty = (m_mode == "RTTY");
  bool const isPsk = (m_mode == "PSK31");
  bool const isCw = (m_mode == "CW");
  bool const isJtty = (m_mode == "JTTY");
  bool const showStrip = isRtty || isPsk || isCw;
  bool const showSubmode = isPsk || isCw;
  bool const showSquelch = isRtty || isPsk || isCw;

  if (ui->cbLowerCase) ui->cbLowerCase->setVisible(isJtty || isRtty || isPsk);
  if (ui->label_submode) {
    ui->label_submode->setText(isCw ? tr("TX WPM") : tr("Submode:"));
    ui->label_submode->setVisible(showSubmode);
  }
  if (ui->comboBoxSubmode) {
    ui->comboBoxSubmode->setToolTip(isCw ? tr("Select CW transmit speed in WPM")
                                         : tr("Select PSK submode"));
    ui->comboBoxSubmode->setVisible(showSubmode);
  }
  if (ui->label_decoder) ui->label_decoder->setVisible(isCw);
  if (ui->comboBoxDecoder) ui->comboBoxDecoder->setVisible(isCw);
  if (ui->cbNF) ui->cbNF->setVisible(isCw);
  if (ui->label_squelch) ui->label_squelch->setVisible(showSquelch);
  if (ui->sbSquelch) ui->sbSquelch->setVisible(showSquelch);

  // F Tol decides which RTTY/PSK lines also go to the QSO pane, as in JTTY.
  if (ui->sbFtol_2) {
    ui->sbFtol_2->setVisible(true);
    ui->sbFtol_2->setValue(conversationalFtol());
    m_wideGraph->setTol(ui->sbFtol_2->value());
  }
  if (ui->pbT2R_2) ui->pbT2R_2->setVisible(true);

  if (!showStrip) return;

  if (ui->comboBoxSubmode) ui->comboBoxSubmode->blockSignals(true);
  if (ui->sbSquelch) ui->sbSquelch->blockSignals(true);
  if (ui->comboBoxSubmode) ui->comboBoxSubmode->clear();
  if (ui->sbSquelch) {
    // RTTY/PSK: dB over the noise, 0 = off. CW: dB in 2500 Hz like the dB
    // column, so it goes below 0; its lowest value is Off.
    if (isCw) {
      ui->sbSquelch->setRange(Cw::Decoder::squelchOff, 20);
      ui->sbSquelch->setSpecialValueText(tr("Off"));
      ui->sbSquelch->setToolTip(tr("<html><head/><body><p>CW squelch: decodes at the Rx frequency show only above this SNR (dB in 2500 Hz, as the dB column); "
                                   "the other channels need it too. Off shows everything.</p></body></html>"));
    } else {
      ui->sbSquelch->setRange(0, 30);
      ui->sbSquelch->setSpecialValueText(tr("Off"));   // 0 = off in RTTY and PSK (Uwe, 2026-11-15)
      ui->sbSquelch->setToolTip(tr("Decode squelch threshold in dB"));
    }
  }

  if (isRtty) {
    // RTTY is fixed to the standard 45.45 Bd / 170 Hz.
    m_rttyBaud = 45.4545;
    m_rttyShift = 170.0;
    // m_rttySquelch, m_pskSubmode and m_pskSquelch come from readJttySettings
    // (group "MainWindow"); m_settings has no group open here.
    if (ui->sbSquelch) ui->sbSquelch->setValue(m_rttySquelch);
    on_sbSquelch_valueChanged(m_rttySquelch);
  } else if (isPsk) {
    if (ui->comboBoxSubmode) {
      ui->comboBoxSubmode->addItem("PSK31");
      ui->comboBoxSubmode->addItem("PSK63");
      ui->comboBoxSubmode->addItem("PSK125");
      ui->comboBoxSubmode->addItem("PSK250");
      ui->comboBoxSubmode->addItem("QPSK31");
      ui->comboBoxSubmode->addItem("QPSK63");
      ui->comboBoxSubmode->addItem("QPSK125");
      ui->comboBoxSubmode->addItem("QPSK250");

      int idx = ui->comboBoxSubmode->findText(m_pskSubmode);
      if (idx < 0) idx = 0;
      ui->comboBoxSubmode->setCurrentIndex(idx);
      on_comboBoxSubmode_currentIndexChanged(idx);
    }

    if (ui->sbSquelch) ui->sbSquelch->setValue(m_pskSquelch);
    on_sbSquelch_valueChanged(m_pskSquelch);
  } else if (isCw) {
    if (ui->comboBoxSubmode) {
      for (int wpm = 5; wpm <= 40; wpm += 5) {
        ui->comboBoxSubmode->addItem(QString::number(wpm));
      }
      int idx = m_cwWpm / 5 - 1;          // m_cwWpm comes from readJttySettings
      if (idx < 0) idx = 0;
      if (idx > 7) idx = 7;
      ui->comboBoxSubmode->setCurrentIndex(idx);
      on_comboBoxSubmode_currentIndexChanged(idx);
    }
    if (ui->sbSquelch) ui->sbSquelch->setValue(m_cwSquelch);
    on_sbSquelch_valueChanged(m_cwSquelch);
    updateCwDecoderBox();
  }

  if (ui->comboBoxSubmode) ui->comboBoxSubmode->blockSignals(false);
  if (ui->sbSquelch) ui->sbSquelch->blockSignals(false);
}

// The CW receive decoder: DeepCW, or GT (GridTracker). DeepCW that cannot
// run here is greyed out, its tooltip says why, and GT decodes. The collapsed
// box stays "GT"; the open popup list temporarily spells out "Gridtracker".
void MainWindow::updateCwDecoderBox()
{
  if (!ui->comboBoxDecoder) return;
  if (!ui->comboBoxDecoder->property("cwDecoderPopupTextWatcher").toBool()) {
    if (auto* view = ui->comboBoxDecoder->view()) {
      view->installEventFilter(new CwDecoderPopupTextWatcher(ui->comboBoxDecoder));
      ui->comboBoxDecoder->setProperty("cwDecoderPopupTextWatcher", true);
    }
  }
  bool const deepCwOk = m_cwDecoder->deepCwAvailable();
  ui->comboBoxDecoder->blockSignals(true);
  ui->comboBoxDecoder->clear();
  ui->comboBoxDecoder->addItem(QStringLiteral("DeepCW"), static_cast<int>(Cw::DecoderType::DeepCw));
  ui->comboBoxDecoder->addItem(QStringLiteral("GT"), static_cast<int>(Cw::DecoderType::Gt));
  if (!deepCwOk) {
    if (auto* model = qobject_cast<QStandardItemModel*>(ui->comboBoxDecoder->model())) {
      if (auto* item = model->item(0)) {
        item->setEnabled(false);
        item->setToolTip(tr("DeepCW does not run here: %1").arg(m_cwDecoder->deepCwError()));
      }
    }
  }
  int const index = (m_cwRxDecoder == QLatin1String("GT") || !deepCwOk) ? 1 : 0;
  ui->comboBoxDecoder->setCurrentIndex(index);
  ui->comboBoxDecoder->blockSignals(false);
  m_cwDecoder->setDecoderType(index == 1 ? Cw::DecoderType::Gt : Cw::DecoderType::DeepCw);
  m_cwDecoder->setNoiseFilter(ui->cbNF->isChecked());
}

void MainWindow::on_comboBoxDecoder_currentIndexChanged(int index)
{
  if (m_mode != "CW" || index < 0 || !ui->comboBoxDecoder) return;
  auto const type = static_cast<Cw::DecoderType>(ui->comboBoxDecoder->itemData(index).toInt());
  m_cwRxDecoder = (type == Cw::DecoderType::Gt) ? QStringLiteral("GT") : QStringLiteral("DeepCW");
  m_cwDecoder->setDecoderType(type);
}

void MainWindow::on_cbNF_toggled(bool on)
{
  if (m_cwDecoder) m_cwDecoder->setNoiseFilter(on);
}

void MainWindow::on_comboBoxSubmode_currentIndexChanged(int index)
{
  if (index < 0 || !ui->comboBoxSubmode) return;
  if (m_mode == "CW") {
    m_cwWpm = (index + 1) * 5;
    m_cwSubmode = QStringLiteral("CW-%1").arg(m_cwWpm);
    m_cwDecoder->setSubmode(m_cwSubmode);
    if (m_cwTxModem) m_cwTxModem->setWpm(m_cwWpm);
    if (m_wideGraph) m_wideGraph->setCwWpm(m_cwWpm);
//    mode_label.setText (ui->comboBoxSubmode->currentText());
    mode_label.setText ("CW");
    return;
  }
  if (m_mode != "PSK31") return;
  QString const submode = ui->comboBoxSubmode->currentText();
  m_pskSubmode = submode;
  if (submode == "PSK63") { m_pskBaud = 62.5; m_pskQpsk = false; }
  else if (submode == "PSK125") { m_pskBaud = 125.0; m_pskQpsk = false; }
  else if (submode == "PSK250") { m_pskBaud = 250.0; m_pskQpsk = false; }
  else if (submode == "QPSK31") { m_pskBaud = 31.25; m_pskQpsk = true; }
  else if (submode == "QPSK63") { m_pskBaud = 62.5; m_pskQpsk = true; }
  else if (submode == "QPSK125") { m_pskBaud = 125.0; m_pskQpsk = true; }
  else if (submode == "QPSK250") { m_pskBaud = 250.0; m_pskQpsk = true; }
  else { m_pskBaud = 31.25; m_pskQpsk = false; }

  m_pskDecoder->setSubmode(submode);
  if (m_pskTxModem) {
    m_pskTxModem->setBaud(m_pskBaud);
    m_pskTxModem->setQpsk(m_pskQpsk);
  }
  if (m_wideGraph) {
    m_wideGraph->setPskBaud(m_pskBaud);
  }
  mode_label.setText (ui->comboBoxSubmode->currentText());
}

void MainWindow::on_sbSquelch_valueChanged(int val)
{
  if (m_mode == "RTTY") {
    m_rttySquelch = val;
    m_rttyDecoder->setSquelch(static_cast<double>(val));
  } else if (m_mode == "PSK31") {
    m_pskSquelch = val;
    m_pskDecoder->setSquelch(static_cast<double>(val));
  } else if (m_mode == "CW") {
    m_cwSquelch = val;
    m_cwDecoder->setSquelch(static_cast<double>(val));
  }
}
