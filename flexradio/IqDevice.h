// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU

#pragma once
#include <cstdint>
#include <string>

/// Radio-agnostic interface that the shared `RxMainWindow` (in
/// `bridge-core/`) consumes for status / frequency / event display.
/// Every RX-only sibling device class — `HackRfDevice`, `RtlSdrDevice`,
/// `SdrplayDevice` — derives from this so one GUI implementation drives
/// all three.
///
/// Radio-specific UI (gain widgets, bias-T toggle, notch / antenna /
/// direct-sampling pickers, PPM, etc.) stays in each radio's own
/// `<Radio>GainPanel` widget which the shared `RxSettingsDialog` injects
/// into its layout. The Settings dialog itself only owns universal rows
/// (transverter offset, manual freq override, RX audio device + gain,
/// Linrad gain, IQ balance, calibration). This keeps the `IqDevice`
/// interface narrow and avoids capability-bit sprawl for every per-radio
/// knob.
class IqDevice {
public:
    virtual ~IqDevice() = default;

    // ── Lifecycle / state ────────────────────────────────────────────────

    virtual bool isOpen() const = 0;
    virtual bool isRxStreaming() const = 0;
    virtual bool isTxStreaming() const { return false; }

    // ── Frequency control (operating units; transverter offset is
    //    applied inside setFrequency, so callers always pass operating
    //    Hz and the GUI displays operating Hz everywhere) ──────────────

    /// Tune the SDR to `(operating_hz + transverter_offset_hz)`.
    /// The device stores `freq_hz = operating_hz` so the GUI and
    /// LinradServer header display the operating frequency.
    virtual bool setFrequency(uint64_t operating_hz) = 0;

    /// Operating frequency last passed to setFrequency().
    virtual uint64_t operatingFreqHz() const = 0;

    /// Effective SDR tune frequency, clamped to ≥ 0. Used for the IF
    /// readout under the dial display when transverterOffsetHz != 0.
    virtual uint64_t sdrTuneHz() const = 0;

    virtual int64_t transverterOffsetHz() const = 0;
    virtual bool    setTransverterOffsetHz(int64_t offset_hz) = 0;

    // ── Identification (for the status panel) ─────────────────────────

    /// Short hardware name ("HackRF One", "RTL-SDR R820T", "RSPdx", …).
    virtual std::string hwName() const = 0;
    /// Empty if the device doesn't expose a serial number.
    virtual std::string serialNumber() const { return {}; }

    /// One-line summary of current gain / mode state for the status
    /// panel (each radio chooses its own format — e.g.
    /// "LNA 24 VGA 24 AMP off", "Tuner 30 dB AGC off",
    /// "gRdB 40 LNA 4   BIAS off"). Lets the shared status panel
    /// render a meaningful "Gains:" row without knowing the gain model.
    virtual std::string gainStatusLine() const = 0;

    // ── Diagnostic events ─────────────────────────────────────────────

    /// Steady-clock ms timestamp of the last front-end-overload event,
    /// or 0 if none has fired since open(). Returns 0 on radios that
    /// don't expose overload events; the GUI's overload indicator
    /// auto-clears 3 s after the timestamp.
    virtual int64_t lastOverloadMs() const { return 0; }

    /// Why the last open() failed, in human-readable form. Empty if
    /// open() succeeded.
    virtual std::string lastOpenError() const { return {}; }
};
