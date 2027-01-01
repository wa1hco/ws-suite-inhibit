// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "FlexRadioTransceiver.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include <QTimer>

#include "commons.h"
#include "Detector/Detector.hpp"
#include "Modulator/Modulator.hpp"
#include "FlexRadioDevice.h"
#include "FlexBands.h"
#include "FlexPanelRelay.h"

#include "moc_FlexRadioTransceiver.cpp"

namespace
{
  constexpr unsigned kAudioRate = 48000;       // RX_SAMPLE_RATE / TX_SAMPLE_RATE
  constexpr unsigned kDownSample = 4;          // 48 kHz -> the decoders' 12 kHz

  QString flex_mode (Transceiver::MODE m)
  {
    switch (m)
      {
      case Transceiver::CW: return QStringLiteral ("CW");
      case Transceiver::CW_R: return QStringLiteral ("CW");
      case Transceiver::USB: return QStringLiteral ("USB");
      case Transceiver::LSB: return QStringLiteral ("LSB");
      case Transceiver::FSK: return QStringLiteral ("RTTY");
      case Transceiver::FSK_R: return QStringLiteral ("RTTY");
      case Transceiver::DIG_U: return QStringLiteral ("DIGU");
      case Transceiver::DIG_L: return QStringLiteral ("DIGL");
      case Transceiver::AM: return QStringLiteral ("AM");
      case Transceiver::FM: return QStringLiteral ("FM");
      case Transceiver::DIG_FM: return QStringLiteral ("DFM");
      default: return QString {};
      }
  }

  Transceiver::MODE ws_mode (QString const& m)
  {
    if (m == "DIGU") return Transceiver::DIG_U;
    if (m == "DIGL") return Transceiver::DIG_L;
    if (m == "USB") return Transceiver::USB;
    if (m == "LSB") return Transceiver::LSB;
    if (m == "CW") return Transceiver::CW;
    if (m == "RTTY") return Transceiver::FSK;
    if (m == "AM" || m == "SAM") return Transceiver::AM;
    if (m == "FM" || m == "NFM") return Transceiver::FM;
    if (m == "DFM") return Transceiver::DIG_FM;
    return Transceiver::UNK;
  }

  bool is_conversational (QString const& mode)
  {
    return mode == "JTTY" || mode == "RTTY" || mode == "PSK31" || mode == "CW";
  }

  // The radio reports its ALC meter as dBFS (FlexLib scale: raw/128). The
  // tester's Flex rule (2026-12-23): above -5 dBFS the PA slowly overdrives
  // (orange), 0 dBFS is the maximum (red, "pretty bad"). The status bar's
  // yellow/red thresholds are 50 % / 90 %, so a straight line through
  // -5 dBFS -> 50 % and 0 dBFS -> 100 % lands them exactly on that rule:
  // 10 % per dB, 0 % at -10 dBFS (below that the ALC meter shows no action;
  // idle sits at -120 dBFS).
  qreal flex_alc_percent (float dbfs)
  {
    qreal const pct = (dbfs + 10.0) * 10.0;
    return std::min (qreal {100.0}, std::max (qreal {0.0}, pct));
  }
}

char const * const FlexRadioTransceiver::name = "FlexRadio (direct)";

void FlexRadioTransceiver::register_transceivers (logger_type *, TransceiverFactory::Transceivers * registry,
                                                  unsigned id)
{
  // network: the port box holds the radio (found ones, or an IP);
  // CAT PTT; asynchronous: the radio reports, no poll interval to set
  (*registry)[name] = TransceiverFactory::Capabilities {id, TransceiverFactory::Capabilities::network,
                                                        true, false, false, true};
}

FlexRadioTransceiver::FlexRadioTransceiver (logger_type * logger, QString const& radio, int poll_interval, QObject * parent)
  : PollingTransceiver {logger, 1, parent}   // 1 s: follow the slice when it is tuned at the radio
  , radio_ {radio.trimmed ()}
  , host_ {radio.trimmed ().section ('#', 0, 0).trimmed ()}
  , do_pwr_ {(poll_interval & do__pwr) == do__pwr}
{
  QString const choice = radio.section ('#', 1).trimmed ();   // Settings > Radio > Slice
  if (!choice.isEmpty ()) choice_ = choice;
}

FlexRadioTransceiver::~FlexRadioTransceiver ()
{
  close_radio ();
}

int FlexRadioTransceiver::do_start ()
{
  close_radio ();
  // the Radio panel's controls (step 2): requests from the GUI thread, run here
  connect (FlexPanelRelay::instance (), &FlexPanelRelay::requested, this,
           &FlexRadioTransceiver::handle_panel_request, Qt::UniqueConnection);
  if (!panel_timer_)
    {
      panel_timer_ = new QTimer {this};
      panel_timer_->setInterval (500);
      connect (panel_timer_, &QTimer::timeout, this, &FlexRadioTransceiver::publish_panel);
    }
  if (!jtty_drain_timer_)
    {
      jtty_drain_timer_ = new QTimer {this};
      jtty_drain_timer_->setInterval (25);
      connect (jtty_drain_timer_, &QTimer::timeout, this, &FlexRadioTransceiver::poll_jtty_drain);
    }
  if (!retry_timer_)
    {
      // waiting for SmartSDR or its slice: try again every few seconds
      retry_timer_ = new QTimer {this};
      retry_timer_->setInterval (5000);
      connect (retry_timer_, &QTimer::timeout, this, &FlexRadioTransceiver::retry_wait);
    }
  open_radio (true);
  panel_timer_->start ();
  update_split (false);
  update_PTT (false);
  publish_panel ();
  return 0;
}

// The slice choice: "own" (WS's own client and slice), "auto" (SmartSDR's TX
// slice when a GUI client is on the radio, else own), "tx@<station>" or
// "<letter>@<station>" (that station's TX slice / slice). False and waiting
// when an attach choice cannot be had yet; throws for the rest.
bool FlexRadioTransceiver::open_radio (bool first)
{
  FlexRadioDevice::Config cfg;
  cfg.host = host_;                   // empty: the first radio discovered
  cfg.station = QStringLiteral ("WS");
  cfg.own_slice = true;               // standalone: WS's own slice ...
  cfg.designate_tx = true;            // ... and the transmitter is on it
  cfg.radio_audio = true;             // DAX RX audio of the slice
  cfg.roamer_slice = false;
  cfg.tx_enabled = true;              // DAX TX + PTT
  cfg.tx_power = -1;                  // the radio's power setting stays as it is
  cfg.iq = false;                     // no DAX IQ: WS-MAP streams its own
  cfg.hold_pan = false;               // the panadapter follows the slice
  // WS's own slice starts where WS was last (a slice WS attaches to keeps
  // its frequency: the attach takes it from the slice's panadapter)
  if (state ().frequency ()) cfg.freq_hz = state ().frequency ();
  else if (quint64 const hz = FlexPanelRelay::instance ()->startHz ()) cfg.freq_hz = hz;
  bool const attach = choice_ != "own" && choice_ != "auto";
  if (choice_ == "own") cfg.mode = FlexRadioDevice::Config::Mode::Standalone;
  else if (choice_ == "auto") cfg.mode = FlexRadioDevice::Config::Mode::Auto;
  else
    {
      cfg.mode = FlexRadioDevice::Config::Mode::Attach;
      QString const which = choice_.section ('@', 0, 0);
      cfg.attach_station = choice_.section ('@', 1);
      cfg.follow_slice = which.compare ("tx", Qt::CaseInsensitive) == 0 ? QString {} : which.toUpper ();
    }

  device_.reset (new FlexRadioDevice);
  device_->configure (cfg);
  device_->setAudioCallback ([this] (float const * mono48k, size_t n) {rx_audio (mono48k, n);});
  device_->setTxAudioSource ([this] {return tx_available ();},
                             [this] (float * dst, size_t max) {return tx_pull (dst, max);});
  // attached: SmartSDR (or the slice) left / came back
  connect (device_.get (), &FlexRadioDevice::connectionLost, this, [this] (QString const& why) {
      waiting_ = true;
      wait_why_ = why;
      wait_since_.start ();
      retry_timer_->start ();
      publish_panel ();
    });
  connect (device_.get (), &FlexRadioDevice::reattached, this, [this] {
      waiting_ = false;
      wait_why_.clear ();
      retry_timer_->stop ();
      follow_slice_now ();
    });
  if (!device_->open ())
    {
      QString const why = QString::fromStdString (device_->lastOpenError ());
      device_.reset ();
      if (attach)
        {
          // wait for the station / its slice, and say so (Create WS slice in the panel)
          waiting_ = true;
          wait_why_ = why;
          wait_since_.start ();
          retry_timer_->start ();
          publish_panel ();
          return false;
        }
      FlexPanelRelay::instance ()->publishNoRadio (why);
      (void) first;   // the same at start and on a reopen: WS shows the rig error
      throw error {tr ("FlexRadio: %1").arg (why.isEmpty () ? tr ("cannot open the radio") : why)};
    }
  waiting_ = false;
  wait_why_.clear ();
  retry_timer_->stop ();
  device_->startRx ();
  opened_.start ();

  detector_.reset (new Detector {kAudioRate, double (NTMAX), kDownSample});
  detector_->initialize (QIODevice::WriteOnly, AudioDevice::Mono);
  detector_->setTRPeriod (period_);
  if (blocksize_ > 0) detector_->setBlockSize (unsigned (blocksize_));
  connect (detector_.get (), &Detector::framesWritten, this, &Transceiver::tciframeswritten);

  modulator_.reset (new Modulator {kAudioRate, NTMAX});
  modulator_->setTRPeriod (period_);
  connect (modulator_.get (), &Modulator::stateChanged, this, [this] (Modulator::ModulatorState s) {
      if (!jtty_active_) set_mod_active (s != Modulator::Idle);
    });

  if (device_->isAttached ())
    {
      // SmartSDR's slice: WS works it in DIGU and gives it back in the mode
      // it had (CW, SSB...) when WS lets go of it
      auto const slice = device_->followedSlice ();
      attached_prev_mode_ = slice.valid ? slice.mode : QString {};
      if (slice.valid && slice.mode != "DIGU") device_->setSliceMode (QStringLiteral ("DIGU"));
    }
  follow_slice_now ();
  QTimer::singleShot (800, this, [this] {if (device_) device_->refreshTxStatus ();});
  return true;
}

// Where the driven slice is, into WS's dial (after opening or re-attaching)
void FlexRadioTransceiver::follow_slice_now ()
{
  if (!device_) return;
  auto const slice = device_->followedSlice ();
  if (slice.valid)
    {
      update_rx_frequency (slice.freq);
      auto const m = ws_mode (slice.mode);
      if (m != UNK) update_mode (m);
      last_polled_ = slice.freq;
    }
  filter_checked_.clear ();
  check_filter ();
}

// The slice's receive filter: the radio brings back whatever it last had in
// this mode, and WS is deaf outside it. Checked when WS gets its slice and on
// a new mode or band - in between the operator may narrow it in SmartSDR. WS's
// own slice gets the width picked in the Radio panel (3100 Hz at least), a
// SmartSDR slice only when it is narrower than that.
void FlexRadioTransceiver::check_filter ()
{
  if (!device_ || waiting_ || device_->attachWaiting ()) return;
  auto const slice = device_->followedSlice ();
  if (!slice.valid || slice.filter_hi <= slice.filter_lo) return;   // not reported yet
  auto const * band = flexbands::bandFor (slice.freq);
  QString const now = slice.letter + slice.mode + (band ? band->name : "");
  if (now == filter_checked_) return;
  filter_checked_ = now;
  if (slice.mode != "DIGU" && slice.mode != "USB") return;
  int const want = FlexPanelRelay::instance ()->filterHz ();
  if (device_->isAttached ())
    {
      if (slice.filter_lo > 0 || slice.filter_hi < want) set_filter (0, std::max (want, slice.filter_hi));
    }
  else if (slice.filter_lo != 0 || slice.filter_hi != want) set_filter (0, want);
}

void FlexRadioTransceiver::set_filter (int lo, int hi)
{
  auto const slice = device_->followedSlice ();
  if (device_->isAttached () && slice.mode == "DIGU" && !prev_filter_hi_ && slice.filter_hi > slice.filter_lo)
    {
      prev_filter_lo_ = slice.filter_lo;
      prev_filter_hi_ = slice.filter_hi;
    }
  our_filter_hi_ = hi;
  device_->setSliceFilter (lo, hi);
}

void FlexRadioTransceiver::retry_wait ()
{
  if (!waiting_)
    {
      retry_timer_->stop ();
      return;
    }
  if (device_ && !device_->attachWaiting ())   // the driver re-attached by itself
    {
      waiting_ = false;
      retry_timer_->stop ();
      follow_slice_now ();
      return;
    }
  // the driver re-attaches when the same station returns; anything else
  // (its slice gone, another station): open again once it has had a go
  if (device_ && wait_since_.isValid () && wait_since_.elapsed () < 8000) return;
  reopen ();
}

// Close and open with the current choice, keeping WS's audio state
void FlexRadioTransceiver::reopen ()
{
  // MainWindow's audio request, not audio_on_: a reopen that fails (SmartSDR
  // still gone) leaves audio_on_ false, and the one that succeeds after it
  // came back would then stay deaf - attached, no decodes (N6NU 2026-11-26)
  bool const audio = audio_wanted_;
  close_radio ();
  try
    {
      open_radio (false);
    }
  catch (std::exception const& e)
    {
      panel_notice (QString::fromLocal8Bit (e.what ()), true);
    }
  audio_on_ = audio && detector_;
  if (audio_on_) detector_->reset ();
  if (panel_timer_) panel_timer_->start ();
  publish_panel ();
}

void FlexRadioTransceiver::do_stop ()
{
  close_radio ();
  FlexPanelRelay::instance ()->publishNoRadio (tr ("The FlexRadio rig is closed"));
}

void FlexRadioTransceiver::close_radio ()
{
  if (panel_timer_) panel_timer_->stop ();
  if (jtty_drain_timer_) jtty_drain_timer_->stop ();
  if (device_)
    {
      if (device_->ptt ()) device_->setPtt (false);
      // ... and with its DIGU filter, unless it was changed in SmartSDR since
      // (the radio keeps one per mode: before the mode goes back)
      auto const slice = device_->followedSlice ();
      if (device_->isAttached () && prev_filter_hi_ && slice.valid && slice.mode == "DIGU"
          && slice.filter_lo == 0 && slice.filter_hi == our_filter_hi_)
        {
          device_->setSliceFilter (prev_filter_lo_, prev_filter_hi_);
        }
      prev_filter_lo_ = prev_filter_hi_ = our_filter_hi_ = 0;
      // an attached slice goes back to SmartSDR in the mode it had
      if (device_->isAttached () && !attached_prev_mode_.isEmpty () && attached_prev_mode_ != "DIGU"
          && device_->followedSlice ().valid)
        {
          device_->setSliceMode (attached_prev_mode_);
        }
      attached_prev_mode_.clear ();
      device_->stopRx ();
      device_->close ();
      device_.reset ();
    }
  if (modulator_) modulator_->stop (true);
  modulator_.reset ();
  detector_.reset ();
  audio_on_ = false;
  jtty_active_ = false;
  mod_active_ = false;
}

void FlexRadioTransceiver::do_frequency (Frequency f, MODE m, bool /*no_ignore*/)
{
  if (!device_) return;
  if (f)
    {
      // The radio can keep a restored slice where it was, whatever the
      // driver asked for: tune by where the slice IS, not by what was sent.
      auto const slice = device_->followedSlice ();
      if (slice.valid && slice.freq != f) device_->forgetSliceFrequency ();
      device_->setSliceFrequency (f);
      update_rx_frequency (f);
      last_polled_ = f;
      // a new band brings the radio's transmit settings for it, unannounced to us
      QTimer::singleShot (500, this, [this] {if (device_) device_->refreshTxStatus ();});
    }
  if (m != UNK) do_mode (m);
}

void FlexRadioTransceiver::do_tx_frequency (Frequency, MODE, bool)
{
  // No rig split: the slice transmits where it receives. Settings offers
  // None and Fake It for this rig; Fake It retunes the slice for TX.
  update_other_frequency (0);
  update_split (false);
}

void FlexRadioTransceiver::do_mode (MODE m)
{
  if (!device_) return;
  auto const mode = flex_mode (m);
  if (!mode.isEmpty ())
    {
      // With Mode = Data/Pkt every frequency change brings the mode along -
      // with Doppler tracking about once a second. Send it only when the
      // slice is in another mode (suspected in N1AV's level jumps,
      // 2026-12-29; not reproduced on a 6400 / 8600 with fw 4.4.6).
      auto const slice = device_->followedSlice ();
      if (!slice.valid || slice.mode != mode) device_->setSliceMode (mode);
      update_mode (m);
    }
}

void FlexRadioTransceiver::do_ptt (bool on)
{
  if (!device_ || waiting_ || device_->attachWaiting ())
    {
      if (!on) {update_PTT (false); return;}
      throw error {tr ("FlexRadio: waiting for SmartSDR's slice - or press Create WS slice in the Radio panel")};
    }
  if (on == device_->ptt ())
    {
      update_PTT (on);
      return;
    }
  if (!device_->setPtt (on) && on)
    {
      update_PTT (false);
      QString why = device_->txHolderStation ();
      if (!why.isEmpty ()) why = tr ("%1 holds the transmitter").arg (why);
      else if (!device_->txAllowed ()) why = tr ("the radio does not allow TX (%1)").arg (device_->interlockState ());
      else why = tr ("the radio refused PTT");
      throw error {tr ("FlexRadio: %1").arg (why)};
    }
  update_PTT (on);
}

void FlexRadioTransceiver::do_poll ()
{
  if (!device_ || waiting_ || device_->attachWaiting ()) return;   // waiting: the panel says what for
  if (!device_->isOpen ())
    {
      throw error {tr ("FlexRadio: the connection to the radio was lost")};
    }
  // The slice tuned at the radio (SmartSDR, a Maestro, the knob): follow it.
  auto const slice = device_->followedSlice ();
  if (slice.valid && slice.freq && slice.freq != last_polled_)
    {
      last_polled_ = slice.freq;
      update_rx_frequency (slice.freq);
      auto const m = ws_mode (slice.mode);
      if (m != UNK) update_mode (m);
    }
  check_filter ();
  update_PTT (device_->ptt ());
  // Rig Data ("Display PWR, SWR and ALC"): the radio's TX meters -- the
  // same VITA-49 packets the Radio panel's Fwd/SWR/ALC bars show -- into the
  // status bar labels. Only while the rig is keyed, like HamlibTransceiver.
  if (do_pwr_)
    {
      if (device_->ptt ())
        {
          auto const& m = device_->meters ();
          update_power (unsigned (std::lround (m.fwd_w * 1000.0f)));   // mW, like Hamlib
          update_swr (unsigned (std::lround (m.swr * 100.0f)));        // SWR x 100, like Hamlib
          update_alc (flex_alc_percent (m.alc_dbfs));
        }
      else
        {
          update_power (0);
          update_swr (0);
          update_alc (0);
        }
    }
}

// Driver audio callback (this thread): the slice's audio, 48 kHz mono float.
void FlexRadioTransceiver::rx_audio (float const * mono48k, size_t n)
{
  if (!audio_on_ || !detector_ || !n) return;
  rx_pcm_.resize (int (n * sizeof (qint16)));
  auto * pcm = reinterpret_cast<qint16 *> (rx_pcm_.data ());
  float const k = float (rx_gain_) * 32767.0f;
  for (size_t i = 0; i < n; ++i)
    {
      pcm[i] = qint16 (std::clamp (mono48k[i] * k, -32768.0f, 32767.0f));
    }
  detector_->write (rx_pcm_);   // fills dec_data, emits framesWritten -> tciframeswritten
}

void FlexRadioTransceiver::do_audio (bool on)
{
  if (on && detector_) detector_->reset ();
  audio_on_ = on;
  audio_wanted_ = on;
}

void FlexRadioTransceiver::do_period (double period)
{
  period_ = period;
  if (detector_) detector_->setTRPeriod (period);
  if (modulator_) modulator_->setTRPeriod (period);
}

void FlexRadioTransceiver::do_blocksize (qint32 blocksize)
{
  blocksize_ = blocksize;
  if (detector_) detector_->setBlockSize (unsigned (blocksize));
}

void FlexRadioTransceiver::do_spread (double spread)
{
  if (modulator_) modulator_->setSpread (spread);
}

void FlexRadioTransceiver::do_nsym (int nsym)
{
  if (modulator_) modulator_->set_nsym (nsym);
}

void FlexRadioTransceiver::do_trfrequency (double frequency)
{
  if (modulator_) modulator_->setFrequency (frequency);
}

void FlexRadioTransceiver::do_volume (qreal volume)
{
  rx_gain_ = std::pow (10.0, 0.05 * volume);   // as the TCI rig: dB
}

void FlexRadioTransceiver::do_txvolume (qreal txvolume)
{
  tx_atten_ = txvolume;
}

void FlexRadioTransceiver::do_tune (bool on)
{
  tuning_ = on;
  if (modulator_) modulator_->tune (on);
  if (!on) do_modulator_stop (true);
}

void FlexRadioTransceiver::do_modulator_start (QString mode, unsigned symbolsLength, double framesPerSymbol,
                                               double frequency, double toneSpacing, bool synchronize,
                                               bool fastMode, double dBSNR, double TRperiod)
{
  if (!modulator_) return;
  tx_mode_ = mode;
  if (is_conversational (mode) && !tuning_)
    {
      // JTTY / RTTY / PSK31 / CW: MainWindow renders the PCM and queues it
      // (enqueue_jtty_pcm); it goes out as it comes.
      jtty_active_ = true;
      if (!jtty_drain_timer_->isActive ()) jtty_drain_timer_->start ();
      set_mod_active (true);
      return;
    }
  jtty_active_ = false;
  modulator_->start (mode, symbolsLength, framesPerSymbol, frequency, toneSpacing,
                     nullptr, AudioDevice::Mono, synchronize, fastMode, dBSNR, TRperiod);
}

void FlexRadioTransceiver::do_modulator_stop (bool quick)
{
  if (jtty_drain_timer_ && jtty_drain_timer_->isActive ()) jtty_drain_timer_->stop ();
  if (jtty_active_)
    {
      jtty_active_ = false;
      set_mod_active (false);
    }
  if (modulator_ && modulator_->isActive ()) modulator_->stop (quick);
  set_mod_active (false);
}

void FlexRadioTransceiver::set_mod_active (bool on)
{
  if (on == mod_active_) return;
  mod_active_ = on;
  Q_EMIT tci_mod_active (on);
}

// Driver TX timer (this thread): how much transmit audio there is to take.
size_t FlexRadioTransceiver::tx_available () const
{
  if (jtty_active_) return 2048;    // the queue gives silence when dry, as on TCI
  return modulator_ && modulator_->isActive () ? 2048 : 0;
}

size_t FlexRadioTransceiver::tx_pull (float * dst, size_t max)
{
  if (!max) return 0;
  // The level as the TCI rig sets it from the Pwr slider (attenuation in dB).
  double const level = std::pow (2.22222 * (45.0 - tx_atten_) * 0.01, 2.0) / 32768.0;
  if (jtty_active_)
    {
      for (size_t i = 0; i < max; ++i)
        {
          dst[i] = float (level * jtty_queue_.pullSample (jtty_drain_guard_));
        }
      return max;
    }
  if (!modulator_ || !modulator_->isActive () || !modulator_->isOpen ()) return 0;
  tx_pcm_.resize (int (max * sizeof (qint16)));
  qint64 const got = modulator_->read (tx_pcm_.data (), qint64 (max * sizeof (qint16)));
  if (got <= 0) return 0;
  size_t const n = size_t (got) / sizeof (qint16);
  auto const * pcm = reinterpret_cast<qint16 const *> (tx_pcm_.constData ());
  for (size_t i = 0; i < n; ++i) dst[i] = float (level * pcm[i]);
  return n;
}

void FlexRadioTransceiver::enqueue_jtty_pcm (QByteArray const& samples, TxAudioQueueEpoch epoch,
                                             qint64 enqueueId) noexcept
{
  qint64 const count = samples.size () / int (sizeof (qint16));
  if (count <= 0) return;
  auto const result = jtty_queue_.enqueue (reinterpret_cast<qint16 const *> (samples.constData ()),
                                          count, epoch);
  if (!result.accepted)
    {
      Q_EMIT jtty_enqueue_failed (epoch, enqueueId);
      return;
    }
  Q_EMIT jtty_enqueue_accepted (enqueueId, count, result.progress);
}

void FlexRadioTransceiver::clear_jtty_pcm (TxAudioQueueEpoch epoch) noexcept
{
  jtty_queue_.clear (epoch);
}

void FlexRadioTransceiver::poll_jtty_drain ()
{
  auto const drain = jtty_queue_.takeDrainReady ();
  if (drain.ready) Q_EMIT jtty_drained (drain);
}

void FlexRadioTransceiver::panel_notice (QString const& text, bool refused)
{
  notice_ = text;
  notice_refused_ = refused;
  notice_age_.start ();
  publish_panel ();
}

// The Radio panel's controls, from the GUI thread (FlexPanelRelay::request).
void FlexRadioTransceiver::handle_panel_request (QString const& what, QVariant const& value)
{
  if (what == "slice")
    {
      // another slice (SmartSDR's, or WS's own: also "Create WS slice")
      QString const key = value.toString ();
      if (key.isEmpty () || (key == choice_ && !waiting_)) return;
      if (device_ && device_->ptt ())
        {
          panel_notice (tr ("Slice not changed: transmitting"), true);
          return;
        }
      choice_ = key;
      reopen ();
      if (!waiting_) panel_notice (key == "own" ? tr ("WS's own slice") : tr ("Working %1").arg (key), false);
      return;
    }
  if (!device_ || !device_->isOpen ())
    {
      panel_notice (tr ("Not connected to the radio"), true);
      return;
    }
  bool const keyed = device_->ptt () || device_->txInfo ().tune;
  if (what == "antenna")
    {
      // never while the transmitter is keyed: the PG XL / AG would hot-switch
      QString const ant = value.toString ();
      if (keyed)
        {
          panel_notice (tr ("Antenna not changed: transmitting"), true);
          return;
        }
      if (ant.isEmpty ()) return;
      // the slice's RX + TX antenna (own slice: and its panadapter; attached:
      // SmartSDR's slice - it can be changed from either side)
      if (device_->setRxAntenna (ant))
        panel_notice (tr ("Antenna %1 (RX + TX)").arg (ant), false);
      else
        panel_notice (tr ("Antenna not changed"), true);
    }
  else if (what == "filter")
    {
      auto const slice = device_->followedSlice ();
      if (!slice.valid || (slice.mode != "DIGU" && slice.mode != "USB"))
        {
          panel_notice (tr ("Filter not changed: the slice is not in DIGU"), true);
          return;
        }
      set_filter (0, value.toInt ());
      panel_notice (tr ("Receive filter 0 to %1 Hz").arg (value.toInt ()), false);
    }
  else if (what == "rfpower")
    {
      device_->setRfPower (qBound (0, value.toInt (), 100));
      panel_notice (tr ("Transmit power %1 %").arg (qBound (0, value.toInt (), 100)), false);
    }
  else if (what == "tunepower")
    {
      device_->setTunePower (qBound (0, value.toInt (), 100));
      panel_notice (tr ("Tune power %1 %").arg (qBound (0, value.toInt (), 100)), false);
    }
  else if (what == "tune")
    {
      bool const on = value.toBool ();
      if (on && device_->ptt ())
        {
          panel_notice (tr ("Not tuning: WS is transmitting"), true);
          return;
        }
      if (on) device_->claimTxSlice ();   // the carrier goes out on WS's slice, not another TX slice
      device_->setTune (on);
      panel_notice (on ? tr ("Tuning (carrier at tune power)") : tr ("Tune off"), false);
    }
  else if (what == "tx_slice")
    {
      if (keyed)
        {
          panel_notice (tr ("TX slice not changed: transmitting"), true);
          return;
        }
      device_->claimTxSlice ();
      panel_notice (tr ("Slice %1 is the TX slice").arg (device_->followedSlice ().letter), false);
    }
  else if (what == "amp_operate")
    {
      device_->setAmplifierOperate (value.toBool ());
      panel_notice (value.toBool () ? tr ("Amplifier: operate") : tr ("Amplifier: standby"), false);
    }
  else if (what == "tuner_bypass")
    {
      device_->setTunerBypass (value.toBool ());
      panel_notice (value.toBool () ? tr ("Tuner: bypass") : tr ("Tuner: operate"), false);
    }
  else if (what == "tuner_autotune")
    {
      if (keyed)
        {
          panel_notice (tr ("Autotune not started: transmitting"), true);
          return;
        }
      device_->tunerAutotune ();
      panel_notice (tr ("Tuner: autotune"), false);
    }
}

// The Radio window's snapshot, as WS-MAP's input builds it.
void FlexRadioTransceiver::publish_panel ()
{
  FlexPanelState s;
  s.connection = QStringLiteral ("WS's own slice");
  // the slices WS can work: the GUI clients' (SmartSDR) + its own
  if (device_ && device_->isOpen ())
    {
      gui_slices_.clear ();
      other_rx_.clear ();
      QString const driven = device_->isAttached () ? device_->followedSlice ().letter + '@' + device_->boundStation () : QString {};
      for (auto const& g : device_->guiClientSlices ())
        {
          if (g.letter + '@' + g.station != driven)
            // "slice B 14.0745 DIGU · ANT1 (RYZEN)"; "other receiver" when on
            // another panadapter than WS's slice (the 8600's second SCU)
            other_rx_ << QStringLiteral ("slice %1 %2 %3%4 (%5%6)").arg (g.letter)
              .arg (QString::number (g.freq / 1e6, 'f', 4)).arg (g.mode)
              .arg (g.rxant.isEmpty () ? QString {} : QStringLiteral (" · ") + g.rxant)
              .arg (g.station, g.pan && g.pan != device_->panId () ? tr (", other panadapter") : QString {});
          gui_slices_ << QStringList {g.letter + '@' + g.station,
                QStringLiteral ("%1: slice %2  %3 %4%5").arg (g.station, g.letter)
                .arg (g.freq / 1e6, 0, 'f', 4).arg (g.mode, g.tx ? QStringLiteral ("  (TX)") : QString {})};
        }
    }
  QStringList stations;
  for (auto const& g : gui_slices_)
    {
      QString const st = g.value (0).section ('@', 1);
      if (!stations.contains (st)) stations << st;
    }
  for (auto const& st : stations)
    {
      s.sliceChoiceKeys << "tx@" + st;
      s.sliceChoices << tr ("%1: its TX slice").arg (st);
      for (auto const& g : gui_slices_)
        if (g.value (0).section ('@', 1) == st) {s.sliceChoiceKeys << g.value (0); s.sliceChoices << g.value (1);}
    }
  if (!s.sliceChoiceKeys.isEmpty () || choice_ != "own")
    {
      s.sliceChoiceKeys << QStringLiteral ("own");
      s.sliceChoices << tr ("WS's own slice");
    }
  bool const attached = device_ && device_->isAttached ();
  s.sliceChoiceKey = choice_ == "auto" ? (attached ? "tx@" + device_->boundStation () : QStringLiteral ("own")) : choice_;
  // waiting for one not listed now (WS's own alone: no box at all)
  if (!s.sliceChoiceKeys.contains (s.sliceChoiceKey) && s.sliceChoiceKey != "own")
    {
      QString const which = s.sliceChoiceKey.section ('@', 0, 0), st = s.sliceChoiceKey.section ('@', 1);
      s.sliceChoiceKeys.prepend (s.sliceChoiceKey);
      s.sliceChoices.prepend (which == "tx" ? tr ("%1: its TX slice (gone)").arg (st)
                                            : tr ("%1: slice %2 (gone)").arg (st, which));
    }
  s.waiting = waiting_ || (device_ && device_->attachWaiting ());
  s.otherReceivers = other_rx_;
  if (s.waiting)
    {
      s.connection = tr ("Waiting");
      s.notice = tr ("Waiting for %1: %2 - or Create WS slice").arg (s.sliceChoiceKey, wait_why_.isEmpty () ? tr ("SmartSDR is gone") : wait_why_);
      s.noticeRefused = true;
    }
  else if (attached)
    {
      s.connection = tr ("Attached to %1").arg (device_->boundStation ());
    }
  if (device_ && device_->isOpen () && !s.waiting)
    {
      s.connected = true;
      s.controlsEditable = true;          // the panel's controls work on WS's own rig
      if (!notice_.isEmpty () && notice_age_.isValid () && notice_age_.elapsed () < 6000)
        {
          s.notice = notice_;
          s.noticeRefused = notice_refused_;
        }
      s.model = device_->radioInfo ().model;
      s.nickname = device_->radioInfo ().nickname;
      auto const f = device_->followedSlice ();
      if (f.valid)
        {
          s.sliceLetter = f.letter; s.sliceMode = f.mode; s.sliceHz = f.freq; s.sliceTx = f.tx;
          s.rxAnt = f.rxant; s.txAnt = f.txant; s.txAnts = f.txants;
          if (f.mode == "DIGU" || f.mode == "USB") {s.filterLo = f.filter_lo; s.filterHi = f.filter_hi;}
          s.wsSlice = f.letter + '@' + (attached ? device_->boundStation () : device_->config ().station);
        }
      s.txSliceLetter = f.tx_letter;
      if (audio_on_ && opened_.isValid () && opened_.elapsed () > 8000 && !device_->hasRadioAudio ())
        {
          // The radio streams its audio to us over UDP; nothing at all comes
          // in when a firewall blocks WS (the TCP control still works).
          s.notice = device_->hasRadioAudioStream ()
            ? tr ("No audio from the radio - is a firewall blocking WS (UDP)?")
            : tr ("No audio from the radio: no free DAX channel for slice %1").arg (f.letter);
          s.noticeRefused = true;
        }
      if (s.notice.isEmpty () && s.filterHi > s.filterLo && s.filterHi - s.filterLo < 3000)
        {
          s.notice = tr ("The slice's receive filter is only %1 kHz wide").arg ((s.filterHi - s.filterLo) / 1000.0, 0, 'f', 1);
          s.noticeRefused = true;
        }
      auto const& il = device_->interlockInfo ();
      s.txAllowed = il.tx_allowed; s.interlockState = il.state; s.interlockReason = il.reason;
      auto const& tx = device_->txInfo ();
      s.tuning = tx.tune; s.rfPower = tx.rfpower; s.tunePower = tx.tunepower;
      int band_rf = -1, band_tune = -1;   // what the radio keys up with on this band
      if (device_->bandPower (band_rf, band_tune)) {s.rfPower = band_rf; s.tunePower = band_tune;}
      auto const& m = device_->meters ();
      s.fwdW = m.fwd_w; s.swr = m.swr; s.paTempC = m.pa_temp_c; s.volts = m.volts_a; s.paAmps = m.pa_amps;
      s.alcDbfs = m.alc_dbfs;
      auto const& a = device_->amplifier ();
      s.ampPresent = a.present; s.ampModel = a.model; s.ampState = a.state;
      s.ampMetered = m.amp;
      s.ampFwdW = m.amp_fwd_w; s.ampSwr = m.amp_swr; s.ampDriveW = m.amp_drv_w; s.ampTempC = m.amp_temp_c;
      s.tunerMetered = m.tuner;
      s.tunerFwdW = m.tuner_fwd_w; s.tunerSwr = m.tuner_swr;
      auto const& t = device_->tuner ();
      s.tunerPresent = t.present; s.tunerOperate = t.operate; s.tunerBypass = t.bypass; s.tunerTuning = t.tuning;
    }
  FlexPanelRelay::instance ()->publish (s);
}
