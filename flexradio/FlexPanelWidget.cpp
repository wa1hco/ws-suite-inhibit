// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "FlexPanelWidget.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractSlider>
#include <QApplication>
#include <QColor>
#include <QComboBox>
#include <QEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QProgressBar>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QStyle>
#include <QTimer>

#include "ui_FlexPanelCompact.h"
#include "ui_FlexPanelFull.h"

namespace {

// The WS facelift's tokens (C:\dev\WS-FACELIFT tokens.json) plus the panel's own.
QMap<QString, QString> tokens(bool dark)
{
  if (dark)
    return {{"BG", "#0d1319"}, {"TEXT", "#e6edf3"}, {"CARD", "#151d27"}, {"BORDER", "#223041"},
            {"BORDER2", "#2c3b4f"}, {"BORDERH", "#4a5f7a"}, {"MUTED", "#93a1b3"}, {"ACCENT", "#4c9dff"},
            {"GOOD", "#23b26d"}, {"DANGER", "#e5534b"}, {"DANGER_SOFT", "#6b2b29"}, {"INPUT", "#0f161e"},
            {"GOOD_SOFT", "#123524"}, {"GOOD_TEXT", "#6fdca3"}, {"ACCENT_SOFT", "#16304f"},
            {"ACCENT_TEXT", "#8cc2ff"}, {"WARN", "#e0a33a"}, {"WARN_SOFT", "#3a2e12"}, {"WARN_TEXT", "#f2c46b"},
            {"DANGER_BG", "#3d1a1d"}, {"DANGER_TEXT", "#ff9b94"}, {"THEME", "dark"}};
  return {{"BG", "#f3f5f8"}, {"TEXT", "#1b2430"}, {"CARD", "#ffffff"}, {"BORDER", "#e3e8ef"},
          {"BORDER2", "#d5dce6"}, {"BORDERH", "#aab8cb"}, {"MUTED", "#5b6575"}, {"ACCENT", "#1f6fd1"},
          {"GOOD", "#16a05c"}, {"DANGER", "#d93a3a"}, {"DANGER_SOFT", "#efb3b3"}, {"INPUT", "#ffffff"},
          {"GOOD_SOFT", "#dcf3e6"}, {"GOOD_TEXT", "#11783f"}, {"ACCENT_SOFT", "#e3eefc"},
          {"ACCENT_TEXT", "#1759a8"}, {"WARN", "#e8a317"}, {"WARN_SOFT", "#fdf1d6"}, {"WARN_TEXT", "#8a5a00"},
          {"DANGER_BG", "#fde4e2"}, {"DANGER_TEXT", "#b02a2a"}, {"THEME", "light"}};
}

char const * const kSheet = R"(
FlexPanelWidget, QWidget#FlexPanelFull, QWidget#FlexPanelCompact, QWidget#FlexPanelMini, QWidget#SdrplayPanel { background: @BG@; }
QWidget { color: @TEXT@; font-family: "Segoe UI Variable Text", "Segoe UI", "Noto Sans", "Helvetica Neue", sans-serif; font-size: 10pt; }
QGroupBox { background: @CARD@; border: 1px solid @BORDER@; border-radius: 10px; margin-top: 16px; padding: 10px 8px 8px 8px; }
QGroupBox::title { subcontrol-origin: margin; subcontrol-position: top left; left: 12px; padding: 0 4px; color: @MUTED@; }
QPushButton { background: @CARD@; color: @TEXT@; border: 1px solid @BORDER2@; border-radius: 7px; padding: 3px 9px; min-height: 20px; }
QPushButton:checked { background: @DANGER@; border-color: @DANGER@; color: #ffffff; }
QComboBox, QSpinBox, QLineEdit { background: @INPUT@; color: @TEXT@; border: 1px solid @BORDER2@; border-radius: 6px; padding: 2px 6px; min-height: 20px; }
QComboBox::drop-down { border: none; width: 20px; }
QComboBox::down-arrow { image: url(:/flexpanel/chevron-down-@THEME@.png); width: 10px; height: 10px; }
QComboBox QAbstractItemView { background: @CARD@; color: @TEXT@; border: 1px solid @BORDER@; selection-background-color: @ACCENT@; }
QSpinBox { min-width: 58px; }
QSpinBox::up-button, QSpinBox::down-button { width: 16px; border: none; background: transparent; }
QSpinBox::up-arrow { image: url(:/flexpanel/chevron-up-@THEME@.png); width: 8px; height: 8px; }
QSpinBox::down-arrow { image: url(:/flexpanel/chevron-down-@THEME@.png); width: 8px; height: 8px; }
QPushButton:disabled, QComboBox:disabled, QSpinBox:disabled { color: @MUTED@; background: @BG@; border-color: @BORDER@; }
QSlider::groove:horizontal { height: 4px; background: @BORDER2@; border-radius: 2px; }
QSlider::handle:horizontal { background: @ACCENT@; width: 14px; margin: -6px 0; border-radius: 7px; }
QSlider::handle:horizontal:disabled { background: @BORDERH@; }
QProgressBar { background: @BORDER@; border: none; border-radius: 3px; max-height: 6px; min-height: 6px; min-width: 36px; color: transparent; }
QProgressBar::chunk { background: @ACCENT@; border-radius: 3px; }
QProgressBar#pbarSwr::chunk, QProgressBar#pbarPgSwr::chunk, QProgressBar#pbarTgSwr::chunk { background: @GOOD@; }
QProgressBar#pbarAlc[level="good"]::chunk { background: @GOOD@; }
QProgressBar#pbarAlc[level="warn"]::chunk { background: @WARN@; }
QProgressBar#pbarAlc[level="danger"]::chunk { background: @DANGER@; }
QFrame[frameShape="4"] { background: @BORDER@; border: none; max-height: 1px; min-height: 1px; }
QLabel[role="title"] { font-weight: 600; font-size: 11pt; }
QLabel[role="freq"] { font-family: "Segoe UI Variable Display", "Segoe UI", "Noto Sans", "Helvetica Neue", sans-serif; font-size: 14pt; font-weight: 600; }
QLabel[role="muted"] { color: @MUTED@; }
QLabel[chip] { border-radius: 9px; padding: 1px 9px; font-size: 9pt; font-weight: 600; }
QLabel[chip="good"] { background: @GOOD_SOFT@; color: @GOOD_TEXT@; }
QLabel[chip="accent"] { background: @ACCENT_SOFT@; color: @ACCENT_TEXT@; }
QLabel[chip="warn"] { background: @WARN_SOFT@; color: @WARN_TEXT@; }
QLabel[chip="danger"] { background: @DANGER_BG@; color: @DANGER_TEXT@; }
QLabel[chip="neutral"] { background: @CARD@; color: @MUTED@; border: 1px solid @BORDER@; }
QLabel#labStatus { border-radius: 8px; padding: 6px 10px; font-size: 9pt; }
QLabel#labStatus[state="info"] { background: @CARD@; color: @MUTED@; border: 1px solid @BORDER@; }
QLabel#labStatus[state="refused"] { background: @DANGER_BG@; color: @DANGER_TEXT@; border: 1px solid @DANGER_SOFT@; }
QWidget#FlexPanelCompact QPushButton { padding: 2px 8px; }
)";

// A dynamic property's new value only shows after a re-polish.
void repolish(QWidget* w)
{
  w->style()->unpolish(w);
  w->style()->polish(w);
}

// WS's dial format: 7.074 000
QString wsFrequency(quint64 hz)
{
  return QString("%1.%2 %3").arg(hz / 1000000).arg((hz / 1000) % 1000, 3, 10, QChar('0'))
                            .arg(hz % 1000, 3, 10, QChar('0'));
}

QString titleCase(QString s)
{
  s = s.toLower().replace('_', ' ');
  if (!s.isEmpty()) s[0] = s[0].toUpper();
  return s;
}

}  // namespace

struct FlexPanelWidget::Impl
{
  int current = 1;                              // 0 full, 1 compact, 2 mini
  QWidget* pages[3] = {nullptr, nullptr, nullptr};   // 0 full, 1 compact, 2 mini
  Ui::FlexPanelFull full;
  Ui::FlexPanelCompact compact;
  QString instance;
  bool agShown = false;
  QString agMode;
  int agPort = 0;
  QString agAntenna;
  QStringList agAntennas;
  bool agAuto = false;
  FlexPanelState last;
  bool restyling = false;
  QTimer* powerTimer = nullptr;   // step 2: power / tune power, sent when they stop changing
  QTimer* tuneTimer = nullptr;
  int powerPending = 0, tunePending = 0;

  void chip(QWidget* page, char const* name, QString const& text, char const* kind)
  {
    if (auto* l = page->findChild<QLabel*>(name)) {
      l->setText(text);
      if (l->property("chip").toString() != kind) { l->setProperty("chip", kind); repolish(l); }
    }
  }
  void text(QWidget* page, char const* name, QString const& t)
  {
    if (auto* l = page->findChild<QLabel*>(name)) l->setText(t);
  }
  void show(QWidget* page, char const* name, bool on)
  {
    if (auto* w = page->findChild<QWidget*>(name)) w->setVisible(on);
  }
  void status(QWidget* page, QString const& t, char const* state)
  {
    if (auto* l = page->findChild<QLabel*>("labStatus")) {
      l->setText(t);
      if (l->property("state").toString() != state) { l->setProperty("state", state); repolish(l); }
    }
  }
  void apply(QWidget* page, bool small, FlexPanelState const& s);
  void syncView()                               // every form's view box says which form is shown
  {
    for (int i = 0; i < 3; ++i)
      if (pages[i])
        if (auto* cb = pages[i]->findChild<QComboBox*>("cbView")) { QSignalBlocker block(cb); cb->setCurrentIndex(current == 1 ? 1 : current == 2 ? 2 : 0); }
  }
  // A label's width for its widest text (style padding included), kept as
  // its minimum - measured once per label, after the style sheet is on.
  void reserve(QWidget* page, char const* name, QString const& widest)
  {
    auto* l = page->findChild<QLabel*>(name);
    if (!l || l->property("reserved").toBool() || !l->isVisible()) return;
    QString const now = l->text();
    l->setText(widest);
    l->ensurePolished();
    int const w = l->sizeHint().width();
    l->setText(now);
    l->setMinimumWidth(w);
    l->setProperty("reserved", true);
  }
};

FlexPanelWidget::FlexPanelWidget(QWidget* parent)
  : QWidget {parent}
  , d {new Impl}
{
  Q_INIT_RESOURCE(panel);
  setObjectName("FlexPanelWidget");
  // Both forms in one layout, one of them hidden: a hidden widget takes no
  // room, so the panel is always the size of the form shown.
  auto* layout = new QVBoxLayout {this};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  for (int i = 0; i < 2; ++i) {
    d->pages[i] = new QWidget {this};
    if (i == 0) d->full.setupUi(d->pages[i]);
    else        d->compact.setupUi(d->pages[i]);
    layout->addWidget(d->pages[i]);
    // Step 1: read-only. The Antenna Genius has its own connection (step 2),
    // the owner of the radio-wide controls matters once they can be used.
    for (auto* w : d->pages[i]->findChildren<QAbstractButton*>()) w->setEnabled(false);
    for (auto* w : d->pages[i]->findChildren<QAbstractSlider*>()) w->setEnabled(false);
    for (auto* w : d->pages[i]->findChildren<QComboBox*>()) w->setEnabled(false);
    for (auto* w : d->pages[i]->findChildren<QAbstractSpinBox*>()) w->setEnabled(false);
    for (char const* n : {"label_ag", "cbAgAntenna", "chipAgMode", "chipAg", "chipOwner"}) d->show(d->pages[i], n, false);
    // The meter bars take the room the rows leave them: Qt's own size hint
    // (112 px each) would make the panel wide, the more so with three bars
    // in one Compact line (Fwd, SWR, ALC). The style sheet's min-width holds.
    for (auto* b : d->pages[i]->findChildren<QProgressBar*>())
      b->setSizePolicy(QSizePolicy::Ignored, b->sizePolicy().verticalPolicy());
    // Step 2: what the input lets the panel change. Shown only where it does
    // (apply()); live, not switched off with the rest.
    if (auto* le = d->pages[i]->findChild<QLineEdit*>("leFreq"))
      connect(le, &QLineEdit::returnPressed, this, [this, le] {
        // MHz as WS writes it ("144.125 000") or plain ("144.125").
        bool ok = false;
        const double mhz = le->text().remove(QLatin1Char(' ')).toDouble(&ok);
        if (ok && mhz > 0.01 && mhz < 100000.0) {
          emit frequencyRequested(quint64(mhz * 1e6 + 0.5));
          le->clearFocus();                        // the dial shows what the radio does again
        } else {
          d->status(d->pages[d->current], tr("Not a frequency: type MHz, e.g. 144.125"), "refused");
        }
      });
    if (auto* pb = d->pages[i]->findChild<QAbstractButton*>("pbCalibrate")) {
      pb->setEnabled(true);
      connect(pb, &QAbstractButton::clicked, this, &FlexPanelWidget::calibrateRequested);
    }
    // The receivers' gains: a change from the operator (state updates come
    // in with signals blocked) goes to the input; apply() enables them.
    for (int rx = 0; rx < 2; ++rx)
      if (auto* sb = d->pages[i]->findChild<QSpinBox*>(rx ? "sbGainV" : "sbGainH"))
        connect(sb, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, rx](int db) {
          emit gainRequested(rx, db);
        });
    // Step 2 controls. apply() sets them from the radio with signals blocked,
    // so these fire only for the operator's own changes.
    QWidget* const page = d->pages[i];
    if (auto* cb = page->findChild<QComboBox*>("cbAntenna"))
      connect(cb, QOverload<int>::of(&QComboBox::activated), this, [this, cb](int) {
        emit antennaRequested(cb->currentText());
      });
    // The form's two widths; apply() adds the slice's own when it is another
    if (auto* cb = page->findChild<QComboBox*>("cbFilter")) {
      cb->setItemData(0, 3100);
      cb->setItemData(1, 6000);
      connect(cb, QOverload<int>::of(&QComboBox::activated), this, [this, cb](int i) {
        if (i < 2) emit filterRequested(cb->itemData(i).toInt());
      });
    }
    // Power and tune power: sent 400 ms after the last change (arrows, typing,
    // the slider), so a few clicks or keystrokes make one command.
    for (int kind = 0; kind < 2; ++kind)
      for (char const* n : {kind ? "sbTune" : "sbPower", kind ? "slTune" : "slPower"})
        if (auto* w = page->findChild<QWidget*>(n)) {
          auto const send = [this, kind](int v) {
            QTimer*& t = kind ? d->tuneTimer : d->powerTimer;
            if (!t) {
              t = new QTimer {this};
              t->setSingleShot(true);
              t->setInterval(400);
              connect(t, &QTimer::timeout, this, [this, kind] {
                if (kind) emit tunePowerRequested(d->tunePending); else emit rfPowerRequested(d->powerPending);
              });
            }
            (kind ? d->tunePending : d->powerPending) = v;
            t->start();
          };
          if (auto* sb = qobject_cast<QSpinBox*>(w))
            connect(sb, QOverload<int>::of(&QSpinBox::valueChanged), this, send);
          if (auto* sl = qobject_cast<QAbstractSlider*>(w))
            connect(sl, &QAbstractSlider::valueChanged, this, send);
        }
    if (auto* b = page->findChild<QAbstractButton*>("pbTune"))
      connect(b, &QAbstractButton::clicked, this, [this] { emit tuneRequested(!d->last.tuning); });
    if (auto* b = page->findChild<QAbstractButton*>("pbPgOperate"))
      connect(b, &QAbstractButton::clicked, this, [this] {
        // compact: the one button toggles; full: Operate here, Standby beside it
        QString const st = d->last.ampState.toUpper();
        bool const on = st.contains("OPERATE") || st.contains("IDLE") || st.contains("TRANSMIT");
        emit ampOperateRequested(d->pages[0]->isVisible() ? true : !on);
      });
    if (auto* b = page->findChild<QAbstractButton*>("pbPgStandby"))
      connect(b, &QAbstractButton::clicked, this, [this] { emit ampOperateRequested(false); });
    if (auto* b = page->findChild<QAbstractButton*>("pbTgBypass"))
      connect(b, &QAbstractButton::clicked, this, [this] { emit tunerBypassRequested(!d->last.tunerBypass); });
    if (auto* b = page->findChild<QAbstractButton*>("pbTgAutotune"))
      connect(b, &QAbstractButton::clicked, this, &FlexPanelWidget::tunerAutotuneRequested);
    if (auto* cb = page->findChild<QComboBox*>("cbAgAntenna"))
      connect(cb, QOverload<int>::of(&QComboBox::activated), this, [this, cb](int) {
        emit agAntennaRequested(cb->currentText());
      });
    // A slice change reopens the radio (a few seconds, no state updates
    // meanwhile): say so at once, the next update replaces it
    if (auto* cb = page->findChild<QComboBox*>("cbSlicePick")) {
      cb->setSizeAdjustPolicy(QComboBox::AdjustToContents);   // "RYZEN: slice A  14.074 DIGU  (TX)" in full
      connect(cb, QOverload<int>::of(&QComboBox::activated), this, [this, cb](int i) {
        d->status(d->pages[d->current], tr("Switching to %1 ...").arg(cb->itemText(i)), "info");
        emit sliceChoiceRequested(cb->itemData(i).toString());
      });
    }
    if (auto* b = page->findChild<QAbstractButton*>("pbMakeTx"))
      connect(b, &QAbstractButton::clicked, this, &FlexPanelWidget::makeTxRequested);
    if (auto* b = page->findChild<QAbstractButton*>("pbCreateSlice"))
      connect(b, &QAbstractButton::clicked, this, [this, b] {
        b->setEnabled(false);
        d->status(d->pages[d->current], tr("Creating WS's own slice ..."), "info");
        emit createOwnSliceRequested();
      });
  }
  // Mini: the full form's header (the same names, so apply() fills it) and
  // the TX state beside the TX slice.
  {
    auto* page = new QWidget {this};
    page->setObjectName("FlexPanelMini");
    auto* v = new QVBoxLayout {page};
    v->setContentsMargins(12, 8, 12, 8);
    v->setSpacing(6);
    auto const label = [page](char const* name, char const* role, char const* chip) {
      auto* l = new QLabel {page};
      l->setObjectName(name);
      if (role) l->setProperty("role", role);
      if (chip) l->setProperty("chip", chip);
      return l;
    };
    auto* top = new QHBoxLayout;
    top->addWidget(label("labRadio", "title", nullptr));
    top->addWidget(label("labInstance", "muted", nullptr));
    top->addStretch(1);
    top->addWidget(label("chipConnection", nullptr, "neutral"));
    v->addLayout(top);
    auto* slice = new QHBoxLayout;
    slice->addWidget(label("chipSlice", nullptr, "accent"));
    slice->addWidget(label("labSliceFreq", "freq", nullptr));
    slice->addWidget(label("labSliceMode", "muted", nullptr));
    slice->addStretch(1);
    // power and SWR of the last box in the line: Tuner Genius, else Power
    // Genius, else the radio
    auto* meter = label("labMiniMeter", nullptr, nullptr);
    meter->setAlignment(Qt::AlignRight | Qt::AlignVCenter);   // next to the TX state, room toward the mode
    slice->addWidget(meter);
    auto* tx = label("chipTxState", nullptr, "neutral");
    tx->setAlignment(Qt::AlignCenter);
    tx->setToolTip(tr("<html><head/><body><p>Transmit state of the radio: Ready, Transmitting, Tuning, "
                      "or why it may not transmit.</p></body></html>"));
    slice->addWidget(tx);
    slice->addWidget(label("chipTxSlice", nullptr, "neutral"));
    v->addLayout(slice);
    layout->addWidget(page);
    d->pages[2] = page;
  }
  // The view, picked at the end of each form's top row (Uwe: one View menu
  // item, the forms chosen in the panel itself)
  for (int i = 0; i < 3; ++i) {
    auto* row = d->pages[i]->findChild<QHBoxLayout*>(i == 0 ? "horizontalLayout_header" : "h_header");
    if (i == 2) row = qobject_cast<QHBoxLayout*>(d->pages[i]->layout()->itemAt(0)->layout());
    if (!row) continue;
    auto* cb = new QComboBox {d->pages[i]};
    cb->setObjectName("cbView");
    cb->addItems({tr("Full"), tr("Compact"), tr("Mini")});
    cb->setToolTip(tr("<html><head/><body><p>The panel's view. <b>Full</b>: everything, with the antennas, "
                      "the Antenna Genius, the amplifier and tuner. <b>Compact</b>: the same in less room. "
                      "<b>Mini</b>: radio, slice, transmit state and one power / SWR meter.</p></body></html>"));
    row->addWidget(cb);
    connect(cb, QOverload<int>::of(&QComboBox::activated), this, &FlexPanelWidget::viewRequested);
  }
  setCompact(true);                              // compact by default
  QEvent e {QEvent::PaletteChange};
  changeEvent(&e);
  setNoRadio(tr("Waiting for the radio"));
}

FlexPanelWidget::~FlexPanelWidget()
{
  delete d;
}

void FlexPanelWidget::setCompact(bool compact)
{
  d->current = compact ? 1 : 0;
  for (int i = 0; i < 3; ++i) d->pages[i]->setVisible(i == d->current);
  d->syncView();
  adjustSize();
}

bool FlexPanelWidget::isCompact() const { return d->current == 1; }

void FlexPanelWidget::setMini()
{
  d->current = 2;
  for (int i = 0; i < 3; ++i) d->pages[i]->setVisible(i == d->current);
  d->syncView();
  adjustSize();
}

bool FlexPanelWidget::isMini() const { return d->current == 2; }

void FlexPanelWidget::setInstanceLabel(const QString& text)
{
  d->instance = text;
  d->text(d->pages[0], "labInstance", text);
  d->text(d->pages[2], "labInstance", text);
}

void FlexPanelWidget::changeEvent(QEvent* e)
{
  QWidget::changeEvent(e);
  // Turning the application's dark style off sends this widget a StyleChange
  // but no PaletteChange, so react to both - applicationIsDark() is cheap and
  // answers from the application, so a spurious call restyles to the same look.
  if ((e->type() != QEvent::PaletteChange && e->type() != QEvent::StyleChange)
      || d->restyling) return;
  // Light or dark after the application (WS's style sheet, WS-MAP's palette).
  bool const dark = applicationIsDark();
  d->restyling = true;                           // setStyleSheet sends PaletteChange itself
  setStyleSheet(styleSheetFor(dark));
  d->restyling = false;
}

void FlexPanelWidget::showEvent(QShowEvent* e)
{
  QWidget::showEvent(e);
  // Turning the dark style on through the application palette sends no event
  // to an already built widget, so check again when the panel is opened.
  if (!d->restyling)
    {
      QEvent se {QEvent::StyleChange};
      changeEvent(&se);
    }
}

bool FlexPanelWidget::applicationIsDark()
{
  // The application's own colours, never this widget's: WS styles itself dark
  // with qApp->setStyleSheet (qdarkstyle: "QWidget { background-color:
  // #19232D; ... }" as its first rule), WS-MAP with qApp->setPalette. The
  // panel's own style sheet wins over both in the panel's own palette, so
  // asking itself once would freeze the theme it saw first.
  static QRegularExpression const bg_re("(?<![\\w-])background(?:-color)?\\s*:\\s*#([0-9a-fA-F]{6})");
  auto const m = bg_re.match(qApp->styleSheet());
  if (m.hasMatch())
    return QColor(m.captured(1)).lightnessF() < 0.5;
  return qApp->palette().color(QPalette::Window).lightness() < 128;
}

QString FlexPanelWidget::styleSheetFor(bool dark)
{
  Q_INIT_RESOURCE(panel);                        // the chevrons, for a panel built without this one
  QString sheet = QString::fromLatin1(kSheet);
  auto const t = tokens(dark);
  for (auto it = t.begin(); it != t.end(); ++it) sheet.replace("@" + it.key() + "@", it.value());
  return sheet;
}

void FlexPanelWidget::setNoRadio(const QString& why)
{
  FlexPanelState none;
  none.connection = why;
  setState(none);
}

void FlexPanelWidget::setAntennaGenius(bool shown, int port, const QString& mode, const QString& antenna,
                                       const QStringList& antennas, bool autoMode)
{
  d->agAuto = autoMode;
  d->agShown = shown; d->agPort = port; d->agMode = mode;
  d->agAntenna = antenna; d->agAntennas = antennas;
  setState(d->last);
}

void FlexPanelWidget::setState(const FlexPanelState& s)
{
  d->last = s;
  d->apply(d->pages[0], false, s);
  d->apply(d->pages[1], true, s);
  d->apply(d->pages[2], false, s);
}

void FlexPanelWidget::Impl::apply(QWidget* page, bool small, FlexPanelState const& s)
{
  // Header: radio, connection, followed slice
  QString const radio = s.model.isEmpty() ? QStringLiteral("FlexRadio")
                      : small && !s.nickname.isEmpty() ? s.nickname
                      : s.nickname.isEmpty() ? s.model : QString("%1 \"%2\"").arg(s.model, s.nickname);
  text(page, "labRadio", radio);
  if (s.iqMissing)
    chip(page, "chipConnection", s.iqTaken ? tr("IQ taken over") : tr("No IQ"), "warn");
  else
    chip(page, "chipConnection", s.connection.isEmpty() ? tr("Not connected") : s.connection, "neutral");

  bool const slice = s.connected && !s.sliceLetter.isEmpty();
  if (small)
    chip(page, "chipSlice", slice ? QString("%1 · %2 %3").arg(s.sliceLetter).arg(s.sliceHz / 1e6, 0, 'f', 3).arg(s.sliceMode)
                                  : tr("no slice"), slice ? "accent" : "neutral");
  else
    chip(page, "chipSlice", slice ? tr("Slice %1").arg(s.sliceLetter) : tr("No slice"), slice ? "accent" : "neutral");
  text(page, "labSliceFreq", slice ? wsFrequency(s.sliceHz) : QString());
  text(page, "labSliceMode", slice ? s.sliceMode : QString());
  if (slice && s.sliceTx)
    chip(page, "chipTxSlice", tr("TX slice"), "good");
  else
    chip(page, "chipTxSlice", s.txSliceLetter.isEmpty() ? QStringLiteral("TX: -") : tr("TX: %1").arg(s.txSliceLetter), "neutral");
  show(page, "chipTxSlice", s.connected);
  bool const makeTx = s.connected && s.controlsEditable && slice && !s.sliceTx;   // WS's rig only
  show(page, "pbMakeTx", makeTx);
  if (auto* w = page->findChild<QWidget*>("pbMakeTx")) w->setEnabled(makeTx);
  text(page, "labReceivers", s.receivers);       // EME65's H and V; WS-MAP leaves it empty
  show(page, "labReceivers", s.connected && !s.receivers.isEmpty());
  // Step 2: the dial and the H/V calibration, where the input allows them.
  bool const dial = s.connected && s.dialEditable;
  show(page, "label_freq", dial);   // the "Frequency" label (label_tune is the TX tune row's)
  show(page, "leFreq", dial);
  show(page, "pbCalibrate", s.connected && s.canCalibrate);
  if (auto* le = page->findChild<QLineEdit*>("leFreq"))
    if (!le->hasFocus() && s.dialHz) le->setText(wsFrequency(s.dialHz));   // never under the operator's typing
  // The receivers: gain and IQ level, a row each. Both rows always, so the
  // panel looks the same on every radio: without a receiver 2 (one SCU,
  // Xpol off) the V row is greyed and says why.
  for (int rx = 0; rx < 2; ++rx) {
    bool const row = s.connected && s.receiverRows;
    bool const live = rx == 0 || s.hasV;
    char const* const names[4] = {rx ? "label_rxV" : "label_rxH", rx ? "sbGainV" : "sbGainH",
                                  rx ? "pbarLevelV" : "pbarLevelH", rx ? "labLevelV" : "labLevelH"};
    for (char const* n : names) {
      show(page, n, row);
      if (auto* w = page->findChild<QWidget*>(n)) w->setEnabled(live && (w->inherits("QSpinBox") ? s.gainEditable : true));
    }
    if (!row) continue;
    bool const known = live && (rx ? s.gainKnownV : s.gainKnownH);
    if (auto* sb = page->findChild<QSpinBox*>(names[1])) {
      QSignalBlocker block(sb);
      if (s.gainStep > 0) { sb->setRange(s.gainLo, s.gainHi); sb->setSingleStep(s.gainStep); }
      sb->setSpecialValueText(known ? QString() : QStringLiteral("-"));   // shown at the minimum
      if (!known) sb->setValue(sb->minimum());
      else if (!sb->hasFocus()) sb->setValue(rx ? s.gainV : s.gainH);
    }
    float const lev = rx ? s.levelV : s.levelH;
    if (auto* bar = page->findChild<QProgressBar*>(names[2]))
      bar->setValue(live && lev > -90.0f ? int(lev) : -90);
    text(page, names[3], !live ? (s.vNote.isEmpty() ? QString("-") : s.vNote)
                               : lev > -150.0f ? QString("%1 dBFS").arg(lev, 0, 'f', 0) : QString("-"));
  }

  // Antenna: the slice's TX antenna, RX + TX set together (step 2)
  if (auto* cb = page->findChild<QComboBox*>("cbAntenna")) {
    QStringList ants = s.txAnts;
    if (!s.txAnt.isEmpty() && !ants.contains(s.txAnt)) ants << s.txAnt;
    QSignalBlocker block(cb);
    if (ants != [cb] { QStringList l; for (int i = 0; i < cb->count(); ++i) l << cb->itemText(i); return l; }()) {
      cb->clear();
      cb->addItems(ants);
    }
    if (!cb->view()->isVisible()) cb->setCurrentText(s.txAnt);
  }
  // Receive filter: "3.1 kHz", "6 kHz", or a third entry with the width the
  // slice has when somebody set another one (SmartSDR)
  bool const filter = s.connected && s.filterHi > s.filterLo;
  for (char const* n : {"label_filter", "cbFilter"}) show(page, n, filter);
  if (auto* cb = page->findChild<QComboBox*>("cbFilter")) {
    QSignalBlocker block(cb);
    if (!cb->view()->isVisible()) {
      int const i = s.filterLo == 0 ? cb->findData(s.filterHi) : -1;
      while (cb->count() > 2) cb->removeItem(2);
      if (filter && (i < 0 || i > 1)) cb->addItem(tr("%1 kHz").arg((s.filterHi - s.filterLo) / 1000.0, 0, 'f', 1));
      cb->setCurrentIndex(i == 0 || i == 1 ? i : cb->count() - 1);
    }
  }
  text(page, "labAntennaHint", s.rxAnt.isEmpty() || s.rxAnt == s.txAnt ? tr("RX + TX together") : tr("RX on %1").arg(s.rxAnt));
  chip(page, "chipAntennaLock", small ? tr("locked") : tr("Read-only"), "neutral");
  // Antenna Genius: its own connection; AUTO = the port follows the TX antenna
  bool const ag = agShown && s.connected;
  for (char const* n : {"label_ag", "cbAgAntenna", "chipAgMode", "chipAg"}) show(page, n, ag);
  if (ag) {
    if (auto* cb = page->findChild<QComboBox*>("cbAgAntenna")) {
      QSignalBlocker block(cb);
      if (cb->count() != agAntennas.size()) { cb->clear(); cb->addItems(agAntennas); }
      if (!cb->view()->isVisible()) cb->setCurrentText(agAntenna);
      // step 2: pick the AG antenna here - not while the port is in AUTO (the
      // AG picks it; its API refuses to switch AUTO, err 20: do that on the AG)
      cb->setEnabled(s.connected && s.controlsEditable && !agAuto);
      cb->setToolTip(agAuto ? tr("<html><head/><body><p>The Antenna Genius picks this port's antenna itself (AUTO). "
                                 "Set the port to manual on the AG (its own program or front panel) to choose here.</p></body></html>")
                            : tr("<html><head/><body><p>The antenna on this Antenna Genius port (RX and TX).</p></body></html>"));
    }
    chip(page, "chipAgMode", tr("%1 · port %2").arg(agMode).arg(agPort), "neutral");
    chip(page, "chipAg", agAntenna.isEmpty() ? tr("AG %1").arg(agPort) : tr("AG %1 · %2").arg(agPort).arg(agAntenna),
         agAntenna.isEmpty() ? "neutral" : "good");
  }

  // Transmit: state, power, tune, meters
  if (!s.connected)
    chip(page, "chipTxState", QStringLiteral("-"), "neutral");
  else if (s.tuning)
    chip(page, "chipTxState", tr("Tuning"), "danger");
  else if (s.interlockState.contains("TRANSMIT", Qt::CaseInsensitive))
    chip(page, "chipTxState", tr("Transmitting"), "danger");
  else if (!s.txAllowed)
    chip(page, "chipTxState", s.interlockState.isEmpty() ? tr("Not ready") : titleCase(s.interlockState), "warn");
  else
    chip(page, "chipTxState", tr("Ready"), "good");
  text(page, "labTxReason", !s.connected ? QString()
                            : s.interlockReason.isEmpty() ? tr("interlock clear") : titleCase(s.interlockReason));
  for (char const* n : {"slPower", "sbPower"})
    if (auto* w = page->findChild<QWidget*>(n))
      if (!w->hasFocus() && !(powerTimer && powerTimer->isActive())
          && !(qobject_cast<QAbstractSlider*>(w) && qobject_cast<QAbstractSlider*>(w)->isSliderDown())) {
        QSignalBlocker block(w);
        w->setProperty("value", qMax(0, s.rfPower));
      }
  for (char const* n : {"slTune", "sbTune"})
    if (auto* w = page->findChild<QWidget*>(n))
      if (!w->hasFocus() && !(tuneTimer && tuneTimer->isActive())
          && !(qobject_cast<QAbstractSlider*>(w) && qobject_cast<QAbstractSlider*>(w)->isSliderDown())) {
        QSignalBlocker block(w);
        w->setProperty("value", qMax(0, s.tunePower));
      }
  if (auto* b = page->findChild<QAbstractButton*>("pbTune")) { QSignalBlocker block(b); b->setChecked(s.tuning); }
  if (auto* b = page->findChild<QAbstractButton*>("pbTgBypass")) { QSignalBlocker block(b); b->setChecked(s.tunerBypass); }
  // Step 2: the controls work where the input lets them (WS's own rig)
  bool const live = s.connected && s.controlsEditable;
  for (char const* n : {"cbAntenna", "cbFilter", "slPower", "sbPower", "slTune", "sbTune", "pbTune",
                        "pbPgOperate", "pbPgStandby", "pbTgBypass", "pbTgAutotune"})
    if (auto* w = page->findChild<QWidget*>(n)) w->setEnabled(live);
  if (auto* b = page->findChild<QProgressBar*>("pbarForward")) b->setValue(qBound(0, int(s.fwdW + 0.5f), 100));
  text(page, "labForward", small ? QString("%1 W").arg(s.fwdW, 0, 'f', 0) : QString("%1 W").arg(s.fwdW, 0, 'f', 1));
  if (auto* b = page->findChild<QProgressBar*>("pbarSwr")) b->setValue(qBound(0, int((s.swr - 1.0f) * 50.0f + 0.5f), 100));
  text(page, "labSwr", QString::number(s.swr, 'f', small ? 1 : 2));
  // ALC on the scale of WS's status bar (FlexRadioTransceiver, "Display PWR, SWR
  // and ALC"): 0 % at -10 dBFS and below (no ALC action), 50 % at -5 dBFS (the
  // PA starts to overdrive: yellow), 100 % at 0 dBFS (the maximum: red from 90 %)
  int const alc = qBound(0, qRound((s.alcDbfs + 10.0f) * 10.0f), 100);
  if (auto* b = page->findChild<QProgressBar*>("pbarAlc")) {
    b->setValue(alc);
    QString const level = alc >= 90 ? QStringLiteral("danger") : alc >= 50 ? QStringLiteral("warn") : QStringLiteral("good");
    if (b->property("level").toString() != level) { b->setProperty("level", level); repolish(b); }
  }
  text(page, "labAlc", QString("%1 %").arg(alc));
  text(page, "labPa", s.connected ? QString("%1 °C · %2 V · %3 A").arg(s.paTempC, 0, 'f', 0)
                                     .arg(s.volts, 0, 'f', 1).arg(s.paAmps, 0, 'f', 1) : QString());

  // Power Genius XL / Tuner Genius XL, only when the radio lists them
  QString const amp = s.ampState.toUpper();
  if (amp.contains("TRANSMIT"))     chip(page, "chipPg", tr("Transmitting"), "danger");
  else if (amp.contains("FAULT"))   chip(page, "chipPg", tr("Fault"), "danger");
  else if (amp.contains("STANDBY")) chip(page, "chipPg", tr("Standby"), "warn");
  else if (amp.contains("IDLE"))    chip(page, "chipPg", tr("Idle"), "good");
  else if (amp.contains("OPERATE")) chip(page, "chipPg", tr("Operate"), "good");
  else chip(page, "chipPg", amp.isEmpty() ? QStringLiteral("-") : titleCase(amp), "neutral");
  for (char const* n : {"label_pg", "chipPg", "pbPgOperate", "pbPgStandby"}) show(page, n, s.ampPresent);
  // the amplifier's and the tuner's own meters: forward power (0 to 1500 W)
  // and SWR as bars below their rows, like the radio's
  auto const boxMeters = [&](char const* const (&names)[6], bool on, float fwdW, float swr) {
      for (char const* n : names) show(page, n, on);
      if (!on) return;
      if (auto* b = page->findChild<QProgressBar*>(names[1])) b->setValue(qBound(0, int(fwdW + 0.5f), 1500));
      text(page, names[2], QString("%1 W").arg(fwdW, 0, 'f', 0));
      if (auto* b = page->findChild<QProgressBar*>(names[4])) b->setValue(qBound(0, int((swr - 1.0f) * 50.0f + 0.5f), 100));
      text(page, names[5], QString::number(swr, 'f', small ? 1 : 2));
    };
  static char const* const pgMeters[6] {"label_pgFwd", "pbarPgForward", "labPgForward", "label_pgSwr", "pbarPgSwr", "labPgSwr"};
  static char const* const tgMeters[6] {"label_tgFwd", "pbarTgForward", "labTgForward", "label_tgSwr", "pbarTgSwr", "labTgSwr"};
  boxMeters(pgMeters, s.ampPresent && s.ampMetered, s.ampFwdW, s.ampSwr);
  if (s.ampPresent && s.ampMetered)
    if (auto* l = page->findChild<QLabel*>("labPgForward"))   // the rest on hover: keeps the window narrow
      l->setToolTip(tr("Power Genius XL: %1 W forward, SWR %2, drive %3 W, %4 °C")
                      .arg(s.ampFwdW, 0, 'f', 0).arg(s.ampSwr, 0, 'f', 2).arg(s.ampDriveW, 0, 'f', 0).arg(s.ampTempC, 0, 'f', 0));
  if (s.tunerTuning)       chip(page, "chipTg", tr("Tuning"), "danger");
  else if (s.tunerBypass)  chip(page, "chipTg", tr("Bypass"), "warn");
  else if (s.tunerOperate) chip(page, "chipTg", tr("Operate"), "good");
  else                     chip(page, "chipTg", tr("Standby"), "neutral");
  for (char const* n : {"label_tg", "chipTg", "pbTgBypass", "pbTgAutotune"}) show(page, n, s.tunerPresent);
  boxMeters(tgMeters, s.tunerPresent && s.tunerMetered, s.tunerFwdW, s.tunerSwr);
  show(page, "gbAmplifier", s.ampPresent || s.tunerPresent);
  // Mini: one meter, from the last box before the antenna that has one
  if (auto* l = page->findChild<QLabel*>("labMiniMeter")) {
    bool const tg = s.tunerPresent && s.tunerMetered;
    bool const pg = !tg && s.ampPresent && s.ampMetered;
    float const w = tg ? s.tunerFwdW : pg ? s.ampFwdW : s.fwdW;
    float const swr = tg ? s.tunerSwr : pg ? s.ampSwr : s.swr;
    l->setText(QString("%1 %2 W · SWR %3").arg(tg ? QStringLiteral("TG") : pg ? QStringLiteral("PG") : QStringLiteral("Flex"))
                 .arg(w, 0, 'f', 0).arg(swr, 0, 'f', 2));
    l->setToolTip(tg ? tr("Tuner Genius XL: forward power and SWR, from its own meters")
                  : pg ? tr("Power Genius XL: forward power and SWR, from its own meters")
                       : tr("The radio: forward power and SWR"));
    l->setVisible(s.connected);
  }

  // No radio (or not yet): the header and the status line only, not an
  // empty form full of dashes.
  show(page, "chipAntennaLock", s.connected && !s.controlsEditable);   // "locked" only when it is
  for (char const* n : {"chipSlice", "labSliceFreq", "labSliceMode", "line_1", "gbAntenna", "gbTransmit",
                        "label_antenna", "cbAntenna", "label_tx", "chipTxState", "sbPower",
                        "label_tune", "sbTune", "pbTune", "label_fwd", "pbarForward", "labForward", "label_swr",
                        "pbarSwr", "labSwr", "label_alc", "pbarAlc", "labAlc"})
    show(page, n, s.connected);

  // The radio's other receiver(s): shown, never switched from here
  show(page, "labOtherRx", s.connected && !s.otherReceivers.isEmpty());
  text(page, "labOtherRx", s.otherReceivers.isEmpty() ? QString()
                                                      : tr("Also on the radio: %1").arg(s.otherReceivers.join(QStringLiteral(";  "))));

  // The slice the input drives (WS's rig): SmartSDR's slices + WS's own;
  // shown also while waiting, with "Create WS slice"
  bool const picks = !s.sliceChoiceKeys.isEmpty();
  for (char const* n : {"label_slicepick", "cbSlicePick"}) show(page, n, picks);
  show(page, "pbCreateSlice", s.waiting);
  // enabled here: all buttons and boxes start disabled (constructor), and these
  // work also while waiting (not connected) - the rig refuses while keyed
  if (auto* w = page->findChild<QWidget*>("cbSlicePick")) w->setEnabled(picks);
  if (auto* w = page->findChild<QWidget*>("pbCreateSlice")) w->setEnabled(s.waiting);
  if (auto* cb = page->findChild<QComboBox*>("cbSlicePick")) {
    QSignalBlocker block(cb);
    QStringList have;
    for (int i = 0; i < cb->count(); ++i) have << cb->itemData(i).toString() + '\t' + cb->itemText(i);
    QStringList want;
    for (int i = 0; i < s.sliceChoiceKeys.size(); ++i) want << s.sliceChoiceKeys[i] + '\t' + s.sliceChoices.value(i);
    if (have != want && !cb->view()->isVisible()) {
      cb->clear();
      for (int i = 0; i < s.sliceChoiceKeys.size(); ++i) cb->addItem(s.sliceChoices.value(i), s.sliceChoiceKeys[i]);
    }
    if (!cb->view()->isVisible()) cb->setCurrentIndex(qMax(0, cb->findData(s.sliceChoiceKey)));
  }

  // Room for the widest values from the start, so the window does not grow
  // when the radio transmits (chips "Transmitting", 2000 W meters).
  for (char const* n : {"labPgForward", "labTgForward"}) reserve(page, n, QStringLiteral("2000 W"));
  for (char const* n : {"chipPg", "chipTg", "chipTxState"}) reserve(page, n, tr("Transmitting"));
  reserve(page, "labForward", QStringLiteral("100.0 W"));
  reserve(page, "labAlc", QStringLiteral("100 %"));
  reserve(page, "labMiniMeter", QStringLiteral("Flex 1500 W · SWR 1.00"));

  // One status line: the problem if there is one, else what this step does
  if (!s.connected)
    status(page, !s.notice.isEmpty() ? s.notice   // the reason, when the input knows it
                 : s.connection.isEmpty() ? tr("Not connected to a FlexRadio") : s.connection,
           !s.notice.isEmpty() && s.noticeRefused ? "refused" : "info");
  else if (s.iqMissing)
    status(page, s.iqTaken
                 ? (small ? tr("No IQ: DAX IQ %1 taken by another program").arg(s.daxIq)
                          : tr("No IQ: DAX IQ %1 was opened by another program (SmartSDR DAX, CW Skimmer?). "
                               "WS-MAP resumes when it closes.").arg(s.daxIq))
                 : tr("No IQ from the radio on DAX IQ %1 - reopening it").arg(s.daxIq),
           "refused");
  else if (!s.notice.isEmpty())
    status(page, s.notice, s.noticeRefused ? "refused" : "info");
  else if (s.controlsEditable)
    status(page, small ? tr("Antenna, power, Tune, amplifier: set them here")
                       : tr("Antenna (RX + TX), transmit and tune power, Tune and the amplifier / tuner are set "
                            "here. The antenna does not change while transmitting."), "info");
  else if (s.dialEditable)
    status(page, small ? tr("Frequency and gains: set them here. The rest is read-only.")
                       : tr("Frequency (type MHz, Enter) and the receivers' gains are set here. Antenna and "
                            "transmit controls come in a later version."), "info");
  else
    status(page, small ? tr("Read-only: controls come in a later version")
                       : tr("Read-only. Antenna and transmit controls come in a later version."), "info");
}
