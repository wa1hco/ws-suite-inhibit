// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// WS's own FlexRadio rig: Settings > Radio > Rig "FlexRadio (direct)", the radio
// picked from the ones found on the LAN (or an IP), nothing else to set up.
//
// WS is a GUI client of the radio with a slice of its own (the TX slice).
// Receive audio is the slice's DAX audio and transmit audio goes out as DAX
// TX, both over the network, and PTT is the radio's: no sound card, no DAX
// application, no SmartSDR needed. To WS this rig looks like a TCI rig with
// TCI audio -- the transceiver writes the receive audio into the decoder's
// buffer and generates the transmit audio itself -- so every TCI-audio path
// in MainWindow works unchanged. The audio is done by WS's own Detector and
// Modulator (and the JTTY PCM queue), not by a copy of them.
//
// The driver is the one WS-MAP and EME65 use (flexradio/FlexRadioDevice). It
// lives on the transceiver thread like this object, so its audio callback,
// its TX timer and everything here run on one thread. The Radio window
// (View > Radio panel) gets its snapshots through FlexPanelRelay.
//
// This header stays C++11: the rig factory includes it. The .cpp is C++17
// like the driver.
#ifndef FLEX_RADIO_TRANSCEIVER_HPP__
#define FLEX_RADIO_TRANSCEIVER_HPP__

#include <memory>

#include <QByteArray>
#include <QList>
#include <QStringList>
#include <QVariant>
#include <QElapsedTimer>
#include <QString>

#include "TransceiverFactory.hpp"
#include "PollingTransceiver.hpp"
#include "Audio/TxAudioQueue.hpp"

class FlexRadioDevice;
class Detector;
class Modulator;
class QTimer;

class FlexRadioTransceiver final
  : public PollingTransceiver
{
  Q_OBJECT;                     // for translation context

public:
  static char const * const name;   // "FlexRadio (direct)" (next to Hamlib's "FlexRadio 6xxx")
  static void register_transceivers (logger_type *, TransceiverFactory::Transceivers *, unsigned id);

  // radio: "" = the first radio found on the LAN, else its IP address
  explicit FlexRadioTransceiver (logger_type *, QString const& radio, int poll_interval = 0,
                                 QObject * parent = nullptr);
  ~FlexRadioTransceiver ();

  void enqueue_jtty_pcm (QByteArray const& samples, TxAudioQueueEpoch epoch,
                         qint64 enqueueId) noexcept override;
  void clear_jtty_pcm (TxAudioQueueEpoch epoch) noexcept override;

protected:
  int do_start () override;
  void do_stop () override;
  void do_frequency (Frequency, MODE, bool no_ignore) override;
  void do_tx_frequency (Frequency, MODE, bool no_ignore) override;
  void do_mode (MODE) override;
  void do_ptt (bool on) override;
  void do_poll () override;

  void do_audio (bool on) override;
  void do_tune (bool on) override;
  void do_period (double period) override;
  void do_blocksize (qint32 blocksize) override;
  void do_spread (double spread) override;
  void do_nsym (int nsym) override;
  void do_trfrequency (double frequency) override;
  void do_volume (qreal volume) override;
  void do_txvolume (qreal txvolume) override;
  void do_modulator_start (QString mode, unsigned symbolsLength, double framesPerSymbol,
                           double frequency, double toneSpacing, bool synchronize,
                           bool fastMode, double dBSNR, double TRperiod) override;
  void do_modulator_stop (bool quick) override;

private:
  void rx_audio (float const * mono48k, size_t n);
  size_t tx_available () const;
  size_t tx_pull (float * dst, size_t max);
  void set_mod_active (bool on);
  void publish_panel ();
  bool open_radio (bool first);
  void reopen ();
  void retry_wait ();
  void follow_slice_now ();
  void check_filter ();
  void set_filter (int lo, int hi);
  void handle_panel_request (QString const& what, QVariant const& value);
  void panel_notice (QString const& text, bool refused);
  void poll_jtty_drain ();
  void close_radio ();

  QString radio_;
  QString host_;                      // the radio: an IP, or empty = the first one found
  QString choice_ {"auto"};           // the slice: auto / own / tx@<station> / <letter>@<station>
  bool waiting_ {false};              // the chosen station or slice is not there (yet)
  QString wait_why_;
  QElapsedTimer wait_since_;
  QTimer * retry_timer_ {nullptr};
  QList<QStringList> gui_slices_;     // {key, label} of the GUI clients' slices, last seen
  QStringList other_rx_;              // the slices WS does not drive (the Radio panel shows them)
  qint32 blocksize_ {0};
  QString attached_prev_mode_;        // an attached slice's mode before WS made it DIGU
  QString filter_checked_;            // mode and band the slice's receive filter was last checked for
  int prev_filter_lo_ {0};            // an attached slice's filter before WS changed it (hi 0: it did not)
  int prev_filter_hi_ {0};
  int our_filter_hi_ {0};             // ... and what WS made it: 0 to this
  std::unique_ptr<FlexRadioDevice> device_;
  std::unique_ptr<Detector> detector_;
  std::unique_ptr<Modulator> modulator_;
  QTimer * panel_timer_ {nullptr};
  QTimer * jtty_drain_timer_ {nullptr};
  TxAudioQueue jtty_queue_;
  qint64 jtty_drain_guard_ {24000};   // samples of silence after the last JTTY sample
  QByteArray rx_pcm_;                 // int16 scratch for the Detector
  QByteArray tx_pcm_;                 // int16 scratch from the Modulator
  bool audio_on_ {false};
  bool audio_wanted_ {false};         // what MainWindow asked for (do_audio): survives a failed reopen
  bool mod_active_ {false};
  bool jtty_active_ {false};          // JTTY / RTTY / PSK31 / CW: the PCM queue transmits
  bool tuning_ {false};
  QString tx_mode_;
  double period_ {15.0};
  qreal rx_gain_ {1.0};               // linear, from do_volume (dB)
  qreal tx_atten_ {0.0};              // dB, from do_txvolume
  Frequency last_polled_ {0};
  QElapsedTimer opened_;              // since the radio opened
  QString notice_;                    // the answer to the panel's last request
  bool notice_refused_ {false};
  QElapsedTimer notice_age_;
  bool do_pwr_ {false};                  // the Rig Data checkbox: feed the radio's TX meters into the status bar
};

#endif
