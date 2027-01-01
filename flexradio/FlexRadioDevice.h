// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU

#pragma once
#include "IqDevice.h"
#include "Resampler.h"
#include <memory>

#include <QHostAddress>
#include <QObject>
#include <QString>
#include <QStringList>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <vector>

class QTcpSocket;
class QUdpSocket;
class QTimer;
class QElapsedTimer;

/// FlexRadio 6000/8000 as a network IQ source, speaking the SmartSDR API
/// directly (TCP 4992 commands/status + VITA-49 UDP). No SmartSDR and no DAX
/// on the PC: the bridge registers as its own GUI client, creates its own
/// panafall and a DAX IQ stream, and receives the IQ over the network.
///
/// The panadapter centre IS the LO. setFrequency() moves it with
/// `display pan set <id> center=`, so the Linrad/QMAP header always carries
/// the true centre (the DAX-on-a-sound-card path never knew it - N1AV).
///
/// Protocol facts verified on a FLEX-8600 fw 4.3.12 (apps/flex-bridge/DESIGN.md):
/// the dax_iq stream id comes back without 0x, daxiq_rate is in Hz and starts at
/// 48000, IQ is VITA type 1 PCC 0x02E3..0x02E6 (24..192 kHz), float32
/// little-endian I/Q in int16 units (FlexLib scales by 1/32768).
///
/// Everything runs on the thread that owns the object (the GUI thread, as with
/// SoundCardDevice); the RX callback fires from the UDP readyRead handler.
class FlexRadioDevice : public QObject, public IqDevice {
    Q_OBJECT
public:
    struct Config {
        QString  host;                     // radio IP; empty = first radio discovered
        int      sample_rate   = 192000;   // DAX IQ rate: 24000 / 48000 / 96000 / 192000
        uint64_t freq_hz       = 14074000; // panadapter centre (operating Hz)
        QString  rx_ant;                   // empty = radio default for the band
        int      rf_gain_db    = 0;        // panadapter rfgain (preamp), radio steps
        bool     rf_gain_set   = false;    // false = leave the radio's band default
        int      daxiq_channel = 1;        // 1..4
        float    iq_gain       = 1.0f;     // linear gain on the int16 conversion
        // How to share the radio with SmartSDR:
        //   Auto       - attach when another GUI client (SmartSDR) holds the
        //                radio, else standalone
        //   Standalone - own GUI client, own panadapter + TX slice (no slice
        //                with own_slice off: the panadapter alone)
        //   Attach     - bind to the SmartSDR station and stream its panadapter
        QString  station       = QStringLiteral("N6NU Flex Bridge"); // standalone: our station name
        bool     own_slice     = true;     // standalone: create a slice (TX-designated) on the pan
        // Standalone: make that slice the TX slice (tx=1). Off for programs
        // that never transmit (EME65): with no other GUI client the radio
        // hands us local PTT, and a footswitch would then key our slice.
        bool     designate_tx  = true;
        // The slice to follow: "" = the TX-designated one, "A".."H" = that
        // slice letter (a second WS on slice C -> its WS-MAP follows C).
        // Attached, it picks the panadapter; followedSliceChanged reports it.
        QString  follow_slice;
        bool     radio_audio   = true;     // DAX RX audio of the slice instead of the bridge demod
        int      dax_channel   = 1;        // DAX audio channel to use when the slice has none
        bool     roamer_slice  = true;     // second radio slice (B) for WS #2 on TCI+1
        uint64_t roamer_freq_hz = 0;       // where to open it (0 / outside the IQ = on slice A)
        int      dax_channel2  = 2;        // its DAX audio channel when it has none
        int      dax_channel3  = 3;        // second capture's slice, when it has none
        bool     tx_enabled    = true;     // open a DAX TX stream (PTT from TCI)
        int      tx_power      = 10;       // standalone: transmit rfpower (0-100), -1 = leave the radio's; attached: SmartSDR's
        int      tx_timeout_s  = 180;      // force unkey after this long (stuck PTT guard)
        enum class Mode { Auto, Standalone, Attach };
        Mode     mode          = Mode::Auto;
        QString  attach_station;           // empty = first GUI client found
        // Which of the station's panadapters to stream when attached.
        // 0 = auto: the one holding SmartSDR's TX slice, else its first. A
        // second instance (the other band, or the other polarisation) names its
        // own panadapter here so the two never land on the same one; pan_ant
        // separates two panadapters on the same frequency (H / V on two
        // transverter ports). Matched to the nearest centre within
        // kPanPickTolerHz - never silently to another band.
        uint64_t pan_hz = 0;
        QString  pan_ant;                  // rxant or xvtr of that panadapter
        // None within the tolerance: take pan_ant's nearest one on any band.
        // For a program that labels its data with the panadapter's own centre.
        bool     pan_any_band = false;
        // Keep the panadapter centre (QMAP's window) still when the bridge
        // tunes a slice. Matters with Doppler tracking / CFOM, which retunes
        // every few seconds and would otherwise walk the window all pass.
        bool     hold_pan = true;
        // Standalone: open a DAX IQ stream on the panadapter. Off for WS's own
        // FlexRadio rig, which only wants the slice's audio.
        bool     iq = true;
    };

    /// How far a live centre may sit from Config::pan_hz and still count as
    /// "that panadapter" (SmartSDR scrolled it, operator moved sub-band).
    static constexpr uint64_t kPanPickTolerHz = 2000000;

    using RxCallback = std::function<void(const int16_t* iq16, size_t n_pairs)>;

    /// One DAX IQ capture: the stream the radio hands us, plus the receive
    /// state that belongs to it alone. A 2-SCU radio runs two at once -- one
    /// panadapter each, so one antenna and one SCU each -- and everything the
    /// VITA path touches per stream lives here rather than as a single set of
    /// members. Index 0 is the primary capture, the one that has always
    /// existed; index 1 is the second SCU.
    struct IqStream {
        uint32_t id       = 0;     ///< dax_iq stream id (0 = not open)
        int      daxiq_ch = 0;     ///< DAX IQ channel it was created on
        int      rate     = 0;     ///< daxiq_rate as the radio reports it
        uint32_t pan_id   = 0;     ///< panadapter it streams (0 = the primary's)
        int      slice      = -1;  ///< radio slice on that pan (-1 = none)
        bool     slice_ours = false; ///< we created it, so we remove it
        bool     pan_ours   = false; ///< we created the pan, so we may park it
        // Below here: touched only on the UDP receive thread.
        int                   last_count = -1;   ///< 4-bit VITA packet counter
        int                   pairs_per_packet = 0;
        std::vector<int16_t>  conv;              ///< float32 -> int16 scratch
        std::vector<int16_t>  zeros;             ///< silence for a counter gap
        std::atomic<uint64_t> lost{0};
        int64_t               ts_sample = -1;    ///< see iqDeliveryTime()
        RxCallback            cb;
    };
    static constexpr int kMaxCaptures = 2;

    struct RadioInfo {
        QString ip, model, serial, nickname, callsign, version, status, inuse_host;
        int available_clients = -1;
        /// "FLEX-8600 "Garage"  192.168.0.155  (In_Use by SHACK-PC)" for pickers.
        QString label() const;
    };

    /// Decode one UDP 4992 discovery datagram (for live pickers).
    static bool parseDiscovery(const QByteArray& datagram, const QHostAddress& sender,
                               RadioInfo& out);

    explicit FlexRadioDevice(QObject* parent = nullptr);
    ~FlexRadioDevice() override;

    FlexRadioDevice(const FlexRadioDevice&) = delete;
    FlexRadioDevice& operator=(const FlexRadioDevice&) = delete;

    /// Listen for discovery broadcasts on UDP 4992 for up to `timeout_ms`.
    static std::vector<RadioInfo> discover(int timeout_ms = 3500);

    bool configure(const Config& cfg);
    const Config& config() const { return cfg_; }

    /// Connect, register as a GUI client, create the panafall and the DAX IQ
    /// stream. Blocking (a few hundred ms on a LAN). Safe to call again after
    /// close().
    bool open();
    /// Remove our stream and panafall, then disconnect. Idempotent.
    void close();
    bool isOpen() const override { return open_; }

    bool startRx();
    void stopRx();
    bool isRxStreaming() const override { return rx_streaming_.load(); }
    void setRxCallback(RxCallback cb) { iq_[0].cb = std::move(cb); }
    /// Per-capture callback. Index 1 is the second SCU's stream.
    void setRxCallback(int idx, RxCallback cb) {
        if (idx >= 0 && idx < kMaxCaptures) iq_[idx].cb = std::move(cb);
    }

    /// Radio-demodulated RX audio of the driven slice (DAX RX, 24 kHz from the
    /// radio, resampled here): 48 kHz mono float, the rate the TCI server and
    /// the VAC ring take. Fires on the device's thread.
    using AudioCallback = std::function<void(const float* mono48k, size_t n)>;
    void setAudioCallback(AudioCallback cb) { audio_cb_ = std::move(cb); }
    /// True while the driven slice's DAX RX audio is actually arriving. The
    /// radio sometimes keeps our stream but routes the channel to another DAX
    /// client (SmartSDR's DAX app on DAX ch1, 2026-10-04): no packets for
    /// 1.5 s = false, so the bridge demodulates that slice itself until the
    /// audio returns. 3 s grace after the stream opens.
    bool hasRadioAudio() const { return audioLive(rx_audio_stream_, audio_open_ms_, audio_last_ms_, audio_nz_ms_); }
    /// The radio gave us an audio stream for the slice at all (no free DAX channel: none).
    bool hasRadioAudioStream() const { return rx_audio_stream_ != 0; }

    // ── TX (DAX TX audio + xmit) ────────────────────────────────────────
    // The audio source is pulled in real time at 48 kHz mono (the TCI server's
    // TX ring, which paces WS with TxChrono), resampled to the TX slice's rate
    // and sent as VITA DAX TX packets. PTT is `xmit 1/0`.
    using TxAvail = std::function<size_t()>;
    using TxPull  = std::function<size_t(float* dst, size_t max)>;
    void setTxAudioSource(TxAvail avail, TxPull pull) { tx_avail_ = std::move(avail); tx_pull_ = std::move(pull); }
    /// Key / unkey. Refused (false) without a DAX TX stream, a TX slice, or
    /// when the radio's interlock says tx_allowed=0.
    /// Key or unkey for a given capture. The radio has ONE transmitter and
    /// obeys whichever client last said `slice tx=1`, so it arbitrates the
    /// transmitter but not who owns it: without this, WS #2 keying mid-period
    /// would either transmit its audio on WS #1's slice (wrong band, wrong
    /// antenna, possibly the wrong transverter) or yank the TX slice out from
    /// under a transmission in progress. In FT8 both instances key in the same
    /// slot, so that is the normal case, not an edge case.
    /// First asserter wins: a second claim while another capture holds the
    /// transmitter is refused, and the caller should tell its client rather
    /// than let it believe it transmitted.
    bool setPtt(int capture_idx, bool on);
    bool setPtt(bool on) { return setPtt(0, on); }   ///< the primary capture
    /// Tune the second capture's slice (WS #2 over its TCI). Within that
    /// capture's own window -- it has its own panadapter, so this never moves
    /// the first capture or its band.
    /// Claim the radio's LOCAL PTT for this client, as SmartSDR's own button
    /// does ("client set local_ptt=1"). A hardware key at the radio -- the RCA
    /// PTT input, a footswitch, the mic -- is attributed to whichever GUI
    /// client holds this, and transmits on THAT client's TX slice with its
    /// power and band settings. Verified on air 2026-10-10: with SmartSDR
    /// holding it, a footswitch keyed SmartSDR's slice, not the bridge's.
    /// Only a GUI client can hold it, so this is a no-op when attached.
    void claimLocalPtt();
    /// Station name of the OTHER GUI client that holds the transmitter right
    /// now, or empty when nobody else does. A MultiFlex peer (SmartSDR, a
    /// second bridge) keying is invisible to our own capture arbitration,
    /// which only knows about our two captures under one client handle.
    QString txHolderStation() const;

    /// True when this bridge holds the local PTT.
    bool hasLocalPtt() const { return local_ptt_ours_; }
    /// Station name of whoever holds it, empty when nobody does.
    QString localPttHolder() const { return local_ptt_holder_; }

    void setSecondCaptureSliceFreq(uint64_t hz);
    /// Park the second capture's panadapter, the way setFrequency() parks the
    /// first's. The panadapter centre IS that capture's LO, so whoever moves it
    /// must also tell the second Linrad server its new centre, or WS-MAP #2
    /// keeps labelling decodes with the band it used to be on.
    /// No-op when the panadapter is SmartSDR's rather than ours.
    bool setSecondCapturePanCenter(uint64_t hz);
    /// Move the second capture's panadapter to `hz` even when it is
    /// SmartSDR's (attached): EME65's V must sit on H's center. On success
    /// the cached center is the commanded one, so the caller need not wait
    /// for the radio's status report.
    bool moveSecondCapturePan(uint64_t hz);
    /// The slice on capture `cap`'s panadapter (0 = the first, 1 = the
    /// second): the lowest-numbered one of the bound station (attached) or
    /// ours. False when that panadapter has none.
    bool captureSlice(int cap, int& idx, uint64_t& hz, bool& tx) const;
    /// Tune slice `idx` to `hz` without moving its panadapter (autopan=0).
    /// On success the cached frequency is the commanded one.
    bool tuneSliceOnPan(int idx, uint64_t hz);
    /// Put the second capture on another antenna (ANT1, ANT2, RX_A, XVTA,
    /// ...): its panadapter, and -- on a panadapter we created -- its slice's
    /// RX and TX antenna alike (see setSliceAntenna()). On SmartSDR's
    /// panadapter (attached) the panadapter alone: its slices stay SmartSDR's.
    bool setSecondCaptureAntenna(const QString& ant);

    /// RF gain (the panadapter's preamp, `rfgain`) of capture `idx` (0 the
    /// primary, 1 the second), as the radio last reported it; false when that
    /// capture has no panadapter or no report yet.
    bool captureRfGain(int idx, int& db) const;
    /// Set it -- on a panadapter we created only; SmartSDR's (attached) are
    /// never written. false when it is not ours.
    bool setCaptureRfGain(int idx, int db);
    /// The steps the radio offers for that panadapter (`display pan
    /// rfgain_info`: low, high, step), asked once per panadapter and kept.
    /// Driver thread (it waits for the reply).
    bool captureRfGainRange(int idx, int& lo, int& hi, int& step);

    /// Which capture holds the transmitter, or -1 when nobody does.
    int  txOwner() const { return tx_owner_; }
    bool ptt() const { return ptt_; }
    /// Attached with a chosen panadapter, TX only belongs to the instance whose
    /// panadapter holds SmartSDR's TX slice - the radio has one transmitter and
    /// that slice decides its band. The other instance is receive-only.
    bool txReady() const { return open_ && cfg_.tx_enabled && tx_on_our_pan_ && slice_ >= 0; }
    bool txOnOurPan() const { return tx_on_our_pan_; }
    bool txAllowed() const { return tx_allowed_; }
    QString interlockState() const { return interlock_state_; }

    // ── Radio panel (FlexControlPanel): what the radio reports, and the knobs ──
    struct TxInfo {
        int  rfpower = -1, tunepower = -1, max_power = 100;   // transmit rfpower / tunepower / max_power_level
        bool tune = false, inhibit = false, power_changes_allowed = true;
    };
    struct InterlockInfo { QString state, reason; bool tx_allowed = false;
                          /// GUI client that holds the transmitter (0 = nobody).
                          uint32_t tx_client = 0; };
    struct AmpInfo   { bool present = false; QString handle, model, state, ant;      // Power Genius XL
                       int reconnects = 0; };                                          // re-registrations since open
    struct TunerInfo { bool present = false; QString handle, model, ant;            // Tuner Genius XL
                       bool operate = false, bypass = false, tuning = false; };
    struct Meters {
        float fwd_w = 0.0f, ref_w = 0.0f, swr = 1.0f;                  // TX- FWDPWR / REFPWR / SWR
        float pa_temp_c = 0.0f, volts_a = 0.0f, volts_b = 0.0f, pa_amps = 0.0f;
        float mic_peak_dbfs = -120.0f, alc_dbfs = -120.0f, comp_peak_dbfs = -120.0f;
        bool  amp = false;                                             // PGXL meters seen
        float amp_fwd_w = 0.0f, amp_swr = 1.0f, amp_drv_w = 0.0f, amp_id_a = 0.0f, amp_temp_c = 0.0f;
        bool  tuner = false;                                           // TGXL meters seen
        float tuner_fwd_w = 0.0f, tuner_swr = 1.0f;
    };
    const TxInfo&        txInfo() const        { return tx_info_; }
    const InterlockInfo& interlockInfo() const { return interlock_info_; }
    const AmpInfo&       amplifier() const     { return amp_; }
    const TunerInfo&     tuner() const         { return tuner_; }
    const Meters&        meters() const        { return meters_now_; }
    QString     txAntenna() const     { return tx_ant_; }
    QString     txSliceRxAntenna() const;   // rxant of the TX slice (the pan's when attached)
    QStringList txAntennaList() const { return tx_ant_list_; }
    void setRfPower(int pct);               // transmit set rfpower=
    void setTunePower(int pct);             // transmit set tunepower=
    void refreshTxStatus();                 // sub tx all again (our own band changes are not echoed)
    /// The radio's own transmit and tune power for the band the TX slice is
    /// on (its per-band TX settings, "transmit band <id> ..."): what it keys
    /// up with. False when the radio has not listed that band.
    bool bandPower(int& rfpower, int& tunepower) const;
    void setTune(bool on);                  // transmit tune 0|1 (carrier at tunepower)
    /// The driven slice takes its client's TX flag (slice set <n> tx=1) - also
    /// a SmartSDR slice WS is attached to. No-op when it has it already.
    void claimTxSlice();
    void setTxInhibit(bool on);             // transmit set inhibit= (radio-wide)
    void setTxAntenna(const QString& ant);  // slice set <tx slice> txant=
    void forceUnkey();                      // PTT off + xmit 0, whoever keyed; ends a tune
    void setAmplifierOperate(bool on);      // amplifier set <handle> operate=
    /// The operator's wish for the Power Genius (persisted by the panel): after
    /// the amplifier re-registers with the radio and settles at IDLE, Operate
    /// is sent again once, so a reboot of the amp cannot leave it out of the
    /// keying chain unnoticed (N6NU 2026-10-09).
    void setAmplifierOperateWanted(bool on) { amp_operate_wanted_ = on; }
    /// Attached mode: move SmartSDR's panadapter to WS's band on a band change
    /// (default off: the LO is wherever SmartSDR shows it).
    void setFollowWsBand(bool on) {
        follow_ws_band_ = on;
        // Turning it on resolves the mismatch immediately; clear the warning
        // now rather than waiting for the next dial change to re-evaluate.
        if (on && stream_mismatch_) {
            stream_mismatch_ = false;
            emit streamMismatchChanged(false, 0, static_cast<quint64>(cfg_.freq_hz));
        }
    }
    bool followWsBand() const { return follow_ws_band_; }

    /// Called by the park calculation: tell the device whether WS's dial is
    /// currently outside the streamed panadapter. Emits streamMismatchChanged
    /// on a transition only, so it is cheap to call on every park.
    void noteStreamMismatch(bool outside, uint64_t dial_hz);
    void setTunerOperate(bool on);          // tgxl set handle=<h> mode=
    void setTunerBypass(bool on);           // tgxl set handle=<h> bypass=
    void tunerAutotune();                   // tgxl autotune handle=<h>

    int actualSampleRate() const { return cfg_.sample_rate; }

    // The radio sends a DAX IQ channel to its NEWEST stream only: when another
    // program (SmartSDR's DAX app for CW Skimmer, an IQ recorder) opens our
    // channel, our stream stays listed but goes silent - no status says so -
    // and stays silent after that program closes (measured 2026-10-16).
    /// Did a program open our DAX IQ channel after us (and so has its data)?
    bool daxIqChannelBusy() const;
    /// Remove and recreate the main DAX IQ stream, making it the newest again.
    bool reopenIq();
    /// Our DAX IQ channel was already streamed by another program when we
    /// opened: the data comes to us now, and that one receives nothing.
    bool iqTakenOver() const { return iq_taken_over_; }
    /// Rounds up to the next rate the radio offers (24/48/96/192 kHz).
    static int validRate(int hz);

    // ── IqDevice ────────────────────────────────────────────────────────
    bool     setFrequency(uint64_t operating_hz) override;
    uint64_t operatingFreqHz() const override { return cfg_.freq_hz; }
    uint64_t sdrTuneHz() const override { return cfg_.freq_hz; }
    // The radio applies its own XVTR translation; the bridge always speaks RF.
    int64_t  transverterOffsetHz() const override { return 0; }
    bool     setTransverterOffsetHz(int64_t) override { return false; }
    std::string hwName() const override;
    std::string serialNumber() const override { return info_.serial.toStdString(); }
    std::string gainStatusLine() const override;
    std::string lastOpenError() const override { return last_error_.toStdString(); }

    // ── Live controls (FlexGainPanel) ───────────────────────────────────
    QStringList antennaList() const { return ant_list_; }
    QString     rxAntenna()   const { return rx_ant_; }
    bool        setRxAntenna(const QString& ant);
    int         rfGainDb()    const { return rf_gain_; }
    bool        setRfGainDb(int db);
    bool        setSampleRate(int hz);
    void        setIqGain(float g) { cfg_.iq_gain = g; }
    /// Keep SmartSDR's panadapter still when the bridge tunes a slice. Applies
    /// to the next tune, so Settings can change it without a restart.
    void        setHoldPan(bool on) { cfg_.hold_pan = on; }
    bool        holdPan() const { return cfg_.hold_pan; }
    const RadioInfo& radioInfo() const { return info_; }

    // ── The bridge's radio slice ────────────────────────────────────────
    // One DIGU slice in our panadapter, designated TX, kept on the WS dial.
    // It is what the radio reports as this client's band, so an Antenna
    // Genius / Power Genius in AUTO (source=FLEX) follows it. It does not key
    // the radio. Audio still comes from the bridge's own demod for now.
    /// Tune the slice (`slice tune <n> <MHz> autopan=0`); no-op if unchanged.
    void setSliceFrequency(uint64_t hz);
    /// Forget the frequency last sent, so the next setSliceFrequency() is sent
    /// even when it is the same: the slice is somewhere else (the radio kept a
    /// restored slice where it was; WS's FlexRadio rig).
    void forgetSliceFrequency() { slice_freq_ = 0; }
    uint64_t sliceFrequency() const { return slice_freq_; }
    /// Where WS should start: the driven slice if known (attached: SmartSDR's
    /// TX slice), else the configured dial.
    uint64_t initialDialHz() const { return (slice_ >= 0 && slice_freq_) ? slice_freq_ : cfg_.freq_hz; }
    int  sliceIndex() const { return slice_; }
    // ── Roamer = a real second radio slice (B) for WS #2 ────────────────
    // RX only. Standalone it is created in our panadapter; attached it is
    // SmartSDR's own second slice on that panadapter, else one the bridge adds
    // (and removes on exit). Its DAX RX audio feeds the TCI+1 server.
    bool hasRoamerSlice() const { return slice2_ >= 0; }
    bool hasRoamerAudio() const { return audioLive(rx_audio_stream2_, audio2_open_ms_, audio2_last_ms_, audio2_nz_ms_); }
    void setRoamerAudioCallback(AudioCallback cb) { audio_cb2_ = std::move(cb); }
    /// Demodulated audio for the SECOND CAPTURE's slice -- WS #2's receiver.
    /// Without it that WS follows the band but hears nothing.
    void setSecondCaptureAudioCallback(AudioCallback cb) { audio_cb3_ = std::move(cb); }
    /// Open DAX RX audio on the second capture's slice. Call after
    /// openSecondCapture(); a no-op if that capture has no slice of its own.
    bool openSecondCaptureAudio();
    bool hasSecondCaptureAudio() const {
        return audioLive(rx_audio_stream3_, audio3_open_ms_, audio3_last_ms_, audio3_nz_ms_);
    }
    void setRoamerFrequency(uint64_t hz);   // slice tune B (autopan=0)
    uint64_t roamerFrequency() const { return slice2_freq_; }
    QString roamerLetter() const {
        auto it = slices_.find(slice2_);
        return it != slices_.end() ? it->second.letter : QString();
    }
    /// Mode of the slices WS drives (for now always "DIGU": USB data).
    void setRoamerMode(const QString& flex_mode);

    /// Mode the radio reports for the driven slice ("DIGU", "USB", ...).
    QString sliceMode() const {
        auto it = slices_.find(slice_);
        return it != slices_.end() ? it->second.mode : QString();
    }

    /// The radio's letter for the driven slice (index_letter: A, B, C, D ...).
    QString sliceLetter() const {
        auto it = slices_.find(slice_);
        return it != slices_.end() ? it->second.letter : QString();
    }

    /// True when the bridge created the panadapter itself (standalone). When
    /// attached to SmartSDR the panadapter belongs to SmartSDR: setFrequency()
    /// cannot move it, the LO is whatever centre SmartSDR shows.
    bool ownsPanadapter() const { return open_ && !attached_; }
    bool isAttached() const { return attached_; }
    /// The followed slice (TX slice, or the configured letter) for the radio
    /// panel, plus the letter of the radio's TX slice when that is another one.
    struct FollowedSlice { QString letter, mode, rxant, txant, tx_letter; QStringList txants;
                           uint64_t freq = 0; bool tx = false; bool valid = false;
                           int filter_lo = 0, filter_hi = 0; };   // Hz, both 0 = not reported yet
    FollowedSlice followedSlice() const;
    QString boundStation() const { return bound_station_; }
    /// The other GUI clients' slices (SmartSDR, a Maestro), for picking one
    /// to attach to. Our own slices are not listed.
    struct GuiSlice { QString station, letter, mode, rxant; uint64_t freq = 0; bool tx = false; uint32_t pan = 0; };
    std::vector<GuiSlice> guiClientSlices() const;
    /// Connected but waiting: the bound station or its slice is gone.
    bool attachWaiting() const { return attached_ && slice_ < 0; }
    uint32_t panId() const { return pan_id_; }   ///< the panadapter of the slice we drive

    // ── Panadapter picker (FlexGainPanel, --pan) ────────────────────────
    /// One panadapter the bridge could stream: attached, the bound station's;
    /// standalone, this client's own. `current` marks the one being streamed.
    struct PanChoice {
        uint32_t id = 0;            ///< the radio's panadapter id (openSecondCapture)
        uint64_t center_hz = 0;
        QString  rxant, xvtr;
        bool     current = false;
        /// "432.100 MHz - XVTB / ANT2" for the picker.
        QString label() const;
        /// What identifies it for Config::pan_ant (xvtr first, else rxant).
        QString antKey() const { return xvtr.isEmpty() ? rxant : xvtr; }
    };
    /// What the radio currently has open, centre-sorted. Empty when closed.
    std::vector<PanChoice> availablePans() const;
    void setSliceMode(const QString& flex_mode);   // "DIGU", "USB", ...
    /// Receive filter of the driven slice, Hz from its dial (`filt`).
    void setSliceFilter(int lo, int hi);

    /// Open a SECOND DAX IQ capture on another panadapter -- the other SCU on a
    /// 2-SCU radio, so a different antenna and a different band. `pan` must be a
    /// panadapter the radio already has open (see availablePans()); the DAX IQ
    /// channel is chosen from the ones no panadapter is using. Idempotent.
    /// Returns false and fills `msg` when there is no free channel or the radio
    /// refuses. Feed its samples with setRxCallback(1, ...).
    /// `slice_freq_hz` is where to put the slice this capture needs (the AG
    /// follows slices, not panadapters, so without one no antenna is switched
    /// in). The caller passes it rather than letting this re-read the pan's
    /// centre from the status cache, which has been seen stale at this point
    /// and produced a slice on the wrong band.
    /// `pan_is_ours` says the bridge created that panadapter (standalone), so
    /// any slice the radio put on it is ours to tidy up. Attached, the pan
    /// belongs to SmartSDR and its slices are left strictly alone.
    bool openSecondCapture(uint32_t pan, uint64_t slice_freq_hz, bool pan_is_ours,
                           QString& msg);
    /// Create a panadapter of our own at `center_hz` on antenna `ant`.
    /// Standalone only: there the bridge IS the GUI client, so no one else
    /// makes the second capture's panadapter. Returns its id, or 0.
    uint32_t createPanadapter(uint64_t center_hz, const QString& ant);

    /// Tear the second capture down again, releasing its DAX IQ channel.
    void closeSecondCapture();
    /// The panadapter the second capture streams, or 0 when it is not running.
    uint32_t secondCapturePan() const { return iq_[1].pan_id; }
    /// The DAX IQ streams the radio reports, as (stream id, its panadapter),
    /// and each capture's own stream id -- for a log.
    std::vector<std::pair<uint32_t, uint32_t>> daxIqStreamPans() const {
        std::vector<std::pair<uint32_t, uint32_t>> v;
        for (const auto& [id, s] : dax_iq_streams_) v.emplace_back(id, s.pan);
        return v;
    }
    uint32_t captureStreamId(int idx) const { return (idx >= 0 && idx < kMaxCaptures) ? iq_[idx].id : 0; }
    /// The radio slices sitting on a panadapter, as (frequency, letter). Lets
    /// the second capture draw its own slice markers, the way the first does
    /// from the band-master timer.
    std::vector<std::pair<uint64_t, QString>> slicesOnPan(uint32_t pan) const {
        std::vector<std::pair<uint64_t, QString>> out;
        for (const auto& kv : slices_) {   // no structured binding: GCC 8 -Werror=unused-variable
            const SliceInfo& si = kv.second;
            if (pan && si.pan == pan && si.freq) out.emplace_back(si.freq, si.letter);
        }
        return out;
    }

    /// Spectral Capture Units the radio reports (`num_scu`): 2 on a 6600 /
    /// 6700 / 8600, 1 elsewhere, 0 before the radio has answered. Two means a
    /// second capture on another antenna is possible.
    int scuCount() const { return scu_count_; }

    /// Inside capture `idx`'s RX callback: the radio's time of the first
    /// sample being delivered, as a sample index (UTC seconds x rate + the
    /// packet's fractional time), or -1 for the zeros that stand in for lost
    /// packets and for a radio that sends no timestamp. Two captures' indexes
    /// share one clock, which is what lines H and V up sample for sample.
    int64_t iqDeliveryTime(int idx) const {
        return (idx >= 0 && idx < kMaxCaptures) ? iq_[idx].ts_sample : -1;
    }

    /// Packets the VITA counter says were lost since open() (filled with zeros).
    uint64_t lostPackets(int idx = 0) const {
        return (idx >= 0 && idx < kMaxCaptures) ? iq_[idx].lost.load() : 0;
    }

signals:
    /// The radio moved our panadapter (band change from the front panel etc.).
    void panCenterChanged(uint64_t hz);
    /// Attached mode: the SmartSDR station went away and came back; the bridge
    /// re-bound and re-created its streams (what used to need a restart).
    void reattached();
    /// Radio interlock state changed (RECEIVE / TRANSMITTING / ...).
    void txStateChanged(bool transmitting);
    /// Radio TX meters (VITA meter packets): forward power in watts, SWR.
    void txMeters(float fwd_watts, float swr);
    // Radio panel feeds (same thread as the device)
    void txInfoChanged(const FlexRadioDevice::TxInfo& info);
    void interlockChanged(const FlexRadioDevice::InterlockInfo& info);
    /// The local PTT moved. `ours` is true when this bridge now holds it;
    /// `holder` names the station that does (empty when nobody does).
    void localPttChanged(bool ours, const QString& holder);
    void amplifierChanged(const FlexRadioDevice::AmpInfo& amp);
    void tunerChanged(const FlexRadioDevice::TunerInfo& tuner);
    void txAntennaChanged(const QString& ant, const QStringList& list);
    void metersChanged(const FlexRadioDevice::Meters& m);   // at most 4/s, RX and TX
    /// Attached mode, "Follow WS band" OFF: WS's dial has moved outside the
    /// panadapter the bridge streams, so WS-MAP is decoding a different band
    /// than WS is on. Emitted only when the condition changes.
    void streamMismatchChanged(bool outside, quint64 dial_hz, quint64 stream_hz);

    /// The driven slice was tuned on the radio side (SmartSDR, front panel).
    void sliceFrequencyChanged(uint64_t hz);
    /// Its mode as the radio reports it (DIGU, USB, CW ...). Drives the status
    /// panel when WSJT-X talks to SmartSDR instead of to the bridge.
    void sliceModeChanged(const QString& mode);
    /// The roamer slice (B) was tuned on the radio side.
    void roamerFrequencyChanged(uint64_t hz);
    /// The followed slice (Config::follow_slice: the TX-designated one, or a
    /// letter), whoever owns it (SmartSDR, a Maestro, Hamlib's SmartSDR
    /// backend): its frequency and RX antenna, on every change. 0 / empty
    /// while there is no such slice.
    void followedSliceChanged(quint64 hz, const QString& rxant);
    void connectionLost(const QString& why);

private slots:
    void onTcpReadyRead();
    void onUdpReadyRead();
    void onTcpDisconnected();

private:
    // Synchronous command used during open(): waits for R<seq>. Returns the
    // error code (0 = OK, -1 = timeout) and fills `msg` with the reply text.
    int  commandSync(const QString& cmd, QString* msg = nullptr, int timeout_ms = 3000);
    // Fire-and-forget at runtime; a non-zero reply is logged.
    void command(const QString& cmd);
    void handleLine(const QString& line);
    void handleStatus(const QString& body);
    void handleIqPacket(const char* d, int len);
    void deliver(IqStream& st, const int16_t* iq, size_t n_pairs);
    void pumpFor(int ms);   // process status lines for a while (open() only)
    static QString hexId(uint32_t id) {
        return QStringLiteral("0x") + QString::number(id, 16).toUpper().rightJustified(8, QLatin1Char('0'));
    }

    Config     cfg_{};
    RadioInfo  info_{};
    QString    last_error_;

    QTcpSocket* tcp_  = nullptr;
    QUdpSocket* udp_  = nullptr;
    QTimer*     ping_ = nullptr;
    QByteArray  tcp_buf_;
    QHostAddress radio_addr_;

    bool     open_ = false;
    uint32_t handle_   = 0;
    uint32_t pan_id_   = 0;
    uint32_t wf_id_    = 0;
    int      seq_      = 0;
    int      sync_seq_ = 0;    // commandSync() waiting for this reply
    std::map<int, std::pair<int, QString>> replies_;   // seq -> (err, msg)

    QStringList ant_list_;
    QString     rx_ant_;
    int         rf_gain_ = 0;

    // Everything the radio reports (`sub pan/slice/client all`), any client.
    // Standalone: on `client gui` the radio restores this client's last
    // panadapter + slices A/B; open() removes all of ours but our own.
    // Attached: the bound SmartSDR station's panadapter is found here.
    struct PanInfo   { uint32_t client = 0; uint64_t center = 0; int daxiq = 0;
                       QString rxant; int rfgain = 0; QStringList ants; QString xvtr; };
    struct SliceInfo { uint32_t client = 0; uint32_t pan = 0; bool tx = false; uint64_t freq = 0; int dax = 0;
                       int sample_rate = 24000; int filter_lo = 0, filter_hi = 0; QString letter; QString mode;
                       QString txant; QStringList txants; QString rxant; };
    struct GuiClient { QString client_id, station, program; bool local_ptt = false; };
    std::map<uint32_t, PanInfo>   pans_;
    std::map<uint32_t, std::array<int, 3>> rfgain_range_;   // captureRfGainRange(): lo, hi, step
    std::map<int, SliceInfo>      slices_;
    std::map<uint32_t, GuiClient> gui_clients_;   // handle -> GUI client
    int      slice_      = -1;     // the slice WS drives (ours, or SmartSDR's when attached)
    bool     owns_slice_ = false;  // created by us -> removed on close
    uint64_t slice_freq_ = 0;
    uint64_t followed_hz_ = 0;     // last followedSliceChanged() sent
    QString  followed_ant_;
    void     noteFollowedSlice();
    void     noteOwnSliceChange(int idx, uint64_t hz, const QString& mode);
    int      txBandId() const;   // the radio's band id for the TX slice's band, -1 = unknown
    struct TxBand { QString name; int rfpower = -1, tunepower = -1; };
    std::map<int, TxBand> tx_bands_;   // per-band TX settings (FlexLib TxBandSettings)
    bool     isFollowed(const SliceInfo& si) const;

    bool     attached_     = false;   // bound to another GUI client (SmartSDR)
    uint32_t bound_handle_ = 0;
    QString  bound_station_;
    bool     follow_ws_band_ = false; // attached: our setFrequency() may move their panadapter
    int      center_cmd_seq_ = 0;     // our last `center=` until the radio answers it (0 = none)
    bool     stream_mismatch_ = false;   // last reported state (see noteStreamMismatch)
    bool     rebind_pending_ = false; // the bound station left; re-attach when it is back
    /// Point a slice we own at `ant` for BOTH receive and transmit.
    /// The Antenna Genius maps its ports by the slice's TX antenna, not its RX
    /// antenna, so a slice left on the default txant is what strands it.
    void     setSliceAntenna(int idx, const QString& ant);
    /// Index of a slice THIS client already holds on `pan`, or -1.
    /// The radio restores one onto every panadapter we create (band
    /// persistence), so there is normally one sitting there before we ask.
    int      ourSliceOnPan(uint32_t pan) const;
    /// Retune an existing slice onto `hz` in our mode, on `ant` for both
    /// receive and transmit, without dragging the panadapter with it.
    void     retuneSlice(int idx, uint64_t hz, const QString& ant);
    /// Make `idx` the slice the bridge drives: retuned to the dial and
    /// designated TX. Adopting the restored slice is cheaper than removing it
    /// and asking the radio for another of its four shared ones -- and it
    /// cannot be refused, so the AG always has a slice to follow.
    void     adoptPrimarySlice(int idx);
    /// Try to give the second capture a slice of its own, using the frequency
    /// and antenna openSecondCapture() was asked for. The radio has four
    /// slices for ALL clients, so this can fail purely because a MultiFlex
    /// peer holds them; when it does we keep wanting one and retry as soon as
    /// the radio frees one up. Without a slice that SCU gets no antenna.
    void     tryCreateSecondSlice();
    /// Same, for the FIRST capture's slice: it can be refused for exactly the
    /// same reason, and without it the AG routes no antenna to that SCU either.
    void     tryCreatePrimarySlice();
    bool     slice_pending_ = false;
    bool     iq2_slice_pending_ = false;   // a slice was wanted and refused
    uint64_t iq2_want_hz_ = 0;
    QString  iq2_want_ant_;
    /// Recompute who holds the local PTT from the GUI client list and announce
    /// a change. Called on every "client 0x.. " status.
    void     updateLocalPtt();
    uint32_t tx_client_ = 0;           // interlock tx_client_handle (0 = nobody)
    bool     local_ptt_ours_ = false;  // this client holds the radio's local PTT
    QString  local_ptt_holder_;        // station that holds it ("" = nobody)
    void     reattach(uint32_t handle);
    bool     amp_operate_wanted_  = false;
    bool     amp_reassert_pending_ = false;
    bool     set_daxiq_    = false;   // we assigned the DAX IQ channel on their pan
    bool     tx_on_our_pan_ = true;   // the TX slice is on the panadapter we stream
    /// The bound station's panadapter to stream: Config::pan_hz / pan_ant when
    /// set, else the TX-slice one. 0 = no match; `why` gets the reason + what
    /// the station does have open, for last_error_.
    uint32_t pickPan(QString* why) const;
    bool panStreamedByOther(uint32_t pan) const;   // another program's DAX IQ stream on it
    /// Re-evaluate tx_on_our_pan_ (attached: is SmartSDR's TX slice on our
    /// panadapter?) and unkey if TX just moved to another panadapter.
    void     updateTxOwnership();
    uint32_t rx_audio_stream_ = 0;    // DAX RX stream of the driven slice
    bool     set_slice_dax_   = false;// we assigned the slice's DAX channel
    void     openRxAudio();
    void     openRoamer();
    // DAX RX streams of other clients (SmartSDR's DAX app): channel -> stream.
    // DAX channels count per GUI client, so each stream keeps the GUI client
    // it belongs to (client_gui_handle; its own handle for a GUI client).
    struct DaxRx { int ch = 0; uint32_t client = 0; uint32_t gui = 0; };
    std::map<uint32_t, DaxRx> dax_rx_streams_;   // id -> channel, client, GUI client
    // Every DAX IQ stream the radio reports, ours included, in order of
    // appearance (seq): which one is newest decides who gets the data.
    struct DaxIq { int ch = 0; uint32_t pan = 0; uint64_t seq = 0; };
    std::map<uint32_t, DaxIq> dax_iq_streams_;
    uint64_t iq_seq_ = 0;           // DaxIq::seq counter
    uint64_t our_iq_seq_ = 0;       // seq when our main stream was created
    bool     iq_taken_over_ = false;
    /// Is DAX channel `ch` taken - streamed by another DAX client, or assigned
    /// to a slice other than `except_slice`?
    bool     daxChannelBusy(int ch, int except_slice = -1) const;
    uint32_t openDaxRx(int slice, int fallback_ch, bool& set_dax, int avoid_ch);
    int      slice2_ = -1;
    bool     owns_slice2_ = false;
    uint64_t slice2_freq_ = 0;
    uint32_t rx_audio_stream2_ = 0;
    bool     set_slice2_dax_ = false;
    AudioCallback              audio_cb2_;
    AudioCallback              audio_cb3_;          // second capture -> WS #2
    uint32_t                   rx_audio_stream3_ = 0;
    bool                       set_slice3_dax_ = false;
    std::unique_ptr<Resampler> audio_rs3_;
    qint64                     audio3_open_ms_ = 0, audio3_last_ms_ = -1;
    QElapsedTimer* audio_clock_ = nullptr;     // started at construction
    qint64 audio_open_ms_ = 0, audio_last_ms_ = -1, audio2_open_ms_ = 0, audio2_last_ms_ = -1;
    /// Last time each DAX RX stream carried a NON-ZERO sample. The radio keeps
    /// sending perfectly timed, digitally silent audio packets when no DAX
    /// client has the channel running, so "packets are arriving" is not the
    /// same as "there is audio" -- without this the bridge relayed that
    /// silence to WS forever instead of falling back to its own demodulator.
    qint64 audio_nz_ms_ = -1, audio2_nz_ms_ = -1, audio3_nz_ms_ = -1;
    bool audioLive(uint32_t stream, qint64 opened, qint64 last, qint64 nz) const;
    std::unique_ptr<Resampler> audio_rs2_;
    void     openTx();
    bool     claimTx();   // create the DAX TX stream / take DAX TX ownership (first key-up)
    void     onTxTick();
    void     sendTxPacket(const float* s24, int n);
    TxAvail  tx_avail_;
    TxPull   tx_pull_;
    uint32_t tx_stream_     = 0;
    int      tx_dax_prev_   = -1;     // transmit dax= before we set it (-1 unknown)
    int      tx_dax_cur_    = -1;
    bool     set_tx_dax_    = false;
    bool     tx_allowed_    = false;
    QString  interlock_state_;
    bool     ptt_           = false;
    QTimer*  tx_timer_      = nullptr;
    QElapsedTimer* tx_clock_ = nullptr;
    uint64_t tx_sent_       = 0;      // samples sent at the slice rate since key-up
    int      tx_rate_       = 24000;
    int      tx_count_      = 0;      // 4-bit VITA packet counter
    std::unique_ptr<Resampler> tx_rs_;
    std::vector<float> tx_in48_, tx_out_, tx_fifo_;
    uint64_t tx_underflows_ = 0;
    // Packets of silence sent before WSJT-X's first audio of a transmission.
    // Expected, not a fault: it keys ahead of the slot and starts the waveform
    // on time (see onTxTick).
    uint64_t tx_lead_packets_ = 0;
    bool     tx_audio_started_ = false;

    // Meters (`sub meter all`): definitions from status, values from VITA
    // PCC 0x8002 packets (u16 id, i16 value, big-endian; dBm and SWR / 128).
    struct MeterDef { QString src, nam, unit, num; };   // num = the device handle for AMP meters
    std::map<int, MeterDef> meters_;
    int   m_fwd_ = -1, m_swr_ = -1;
    float fwd_w_ = 0.0f, swr_ = 1.0f, tx_peak_w_ = 0.0f, tx_peak_swr_ = 1.0f;
    // Radio panel state (see txInfo() and friends)
    TxInfo        tx_info_;
    InterlockInfo interlock_info_;
    AmpInfo       amp_;
    TunerInfo     tuner_;
    Meters        meters_now_;
    QString       tx_ant_;
    QStringList   tx_ant_list_;
    // Meter id -> panel quantity, resolved from the "meter N.src=..#N.nam=.."
    // announcements like m_fwd_ / m_swr_. The Geniuses both report as src=AMP;
    // num= carries the device handle, which tells the PG-XL's FWD/RL/DRV/ID/TEMP
    // from the TG-XL's FWD/RL.
    enum class MeterKind { None, RefPwr, PaTemp, VoltsA, VoltsB, PaAmps, MicPeak, Alc, CompPeak,
                           AmpFwd, AmpRl, AmpDrv, AmpId, AmpTemp };
    std::map<int, MeterKind> meter_kind_;
    MeterKind meterKind(const MeterDef& md) const;
    void   applyMeter(int id, MeterKind k, int raw);
    qint64 meters_emit_ms_ = -1000;
    int    txSliceIndex() const;   // our slice while it is the TX slice, else the radio's TX slice; -1 none
    void   updateTxAntenna();
    double tx_sum_w_ = 0.0;   // forward power average over the TX cycle,
    int    tx_n_w_   = 0;     // skipping the first 0.5 s (key-up / ALC settling)
    void  handleMeterPacket(const char* p, int len);
    void     handleAudioPacket(const char* d, int len, int payload_off, int payload_len, quint16 pcc,
                               std::unique_ptr<Resampler>* rs = nullptr, const AudioCallback* cb = nullptr,
                               qint64* nz_ms = nullptr);
    AudioCallback              audio_cb_;
    std::unique_ptr<Resampler> audio_rs_;      // DAX RX rate (24/48/96 kHz) -> 48 kHz
    std::vector<float>         audio_in_, audio_out_;
    bool     openStandalone(QString& msg);
    bool     openAttached(QString& msg);
    bool     setPttInternal(bool on, int slice_idx);  ///< key/unkey on a given slice
    int      tx_slice_cur_ = -1;        ///< slice the radio currently has as TX
    bool     createIqStream(int idx, int daxiq_channel, QString& msg);
    /// Lowest DAX IQ channel (1..4) no panadapter currently holds, else 0.
    int      freeDaxIqChannel() const;
    void     readInfo();

    std::atomic<bool>     rx_streaming_{false};
    IqStream              iq_[kMaxCaptures];
    int                   scu_count_ = 0;   // num_scu from the info reply
    int                   tx_owner_  = -1;  // capture holding the transmitter
};
