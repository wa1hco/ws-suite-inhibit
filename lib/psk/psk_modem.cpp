#include "psk_modem.hpp"
#include "psk_varicode.hpp"
#include <cmath>
#include <algorithm>
#include <numeric>

namespace Psk {

static constexpr double M_PI_ = 3.14159265358979323846;
static constexpr double TWOPI = 2.0 * M_PI_;
static constexpr double HALF_PI = M_PI_ / 2.0;
static constexpr int FIRLEN = 64;
static constexpr int SQLDECAY = 50;

static inline double decayavg(double avg, double val, int decay) {
    return avg + (val - avg) / decay;
}

static inline double clamp(double v, double lo, double hi) {
    return std::max(lo, std::min(hi, v));
}

// 65-tap raised-cosine FIR (same as fldigi gmfir1c)
static std::vector<double> raisedcosfilt(int len) {
    std::vector<double> c(len + 1);
    for (int i = 0; i <= len; i++) {
        c[i] = (1.0 - std::cos(TWOPI * i / len)) / (2.0 * len);
    }
    return c;
}

// G3PLX 4-bit matched filter coefficients from fldigi (gmfir2c, unity gain)
static const double gmfir2c[FIRLEN + 1] = {
    0.000625000, 0.000820912, 0.001374651, 0.002188141, 0.003110600,
    0.003956273, 0.004526787, 0.004635947, 0.004134515, 0.002932456,
    0.001016352, -0.001539947, -0.004572751, -0.007834665, -0.011009254,
    -0.013733305, -0.015625000, -0.016315775, -0.015483216, -0.012882186,
    -0.008371423, -0.001933193, 0.006315933, 0.016124399, 0.027115485,
    0.038807198, 0.050640928, 0.062016866, 0.072333574, 0.081028710,
    0.087617820, 0.091728168, 0.093125000, 0.091728168, 0.087617820,
    0.081028710, 0.072333574, 0.062016866, 0.050640928, 0.038807198,
    0.027115485, 0.016124399, 0.006315933, -0.001933193, -0.008371423,
    -0.012882186, -0.015483216, -0.016315775, -0.015625000, -0.013733305,
    -0.011009254, -0.007834665, -0.004572751, -0.001539947, 0.001016352,
    0.002932456, 0.004134515, 0.004635947, 0.004526787, 0.003956273,
    0.003110600, 0.002188141, 0.001374651, 0.000820912, 0.000625000
};

PskModem::FirFilter::FirFilter(const std::vector<double>& c, int dec)
    : coeffs(c), decimation(dec), phase(0), buf_idx(0) {
    buf_real.resize(coeffs.size(), 0.0);
    buf_imag.resize(coeffs.size(), 0.0);
}

void PskModem::FirFilter::reset() {
    std::fill(buf_real.begin(), buf_real.end(), 0.0);
    std::fill(buf_imag.begin(), buf_imag.end(), 0.0);
    phase = 0;
    buf_idx = 0;
}

bool PskModem::FirFilter::process(const cmplx& in, cmplx& out) {
    buf_real[buf_idx] = in.real();
    buf_imag[buf_idx] = in.imag();
    buf_idx = (buf_idx + 1) % coeffs.size();

    phase = (phase + 1) % decimation;
    if (phase == 0) {
        double rsum = 0.0, isum = 0.0;
        int k = buf_idx;
        int const n = static_cast<int>(coeffs.size());
        for (int i = 0; i < n; ++i) {
            --k;
            if (k < 0) k += n;
            rsum += coeffs[i] * buf_real[k];
            isum += coeffs[i] * buf_imag[k];
        }
        out = cmplx(rsum, isum);
        return true;
    }
    return false;
}

PskModem::PskModem(double rxSampleRate, double txSampleRate)
    : rxSampleRate_(rxSampleRate), txSampleRate_(txSampleRate) {
    buildFilters();
    buildTxShape();
    syncBuf_.resize(SYNC_BUF_SIZE, 0.0);
}

PskModem::~PskModem() = default;

void PskModem::buildFilters() {
    samplesPerSymbolRx_ = std::max(1, static_cast<int>(std::round(rxSampleRate_ / baud_)));
    samplesPerSymbolTx_ = std::max(1, static_cast<int>(std::round(txSampleRate_ / baud_)));

    int dec = std::max(1, samplesPerSymbolRx_ / SYNC_BUF_SIZE);
    auto fir1c = raisedcosfilt(FIRLEN);
    std::vector<double> fir2c(gmfir2c, gmfir2c + FIRLEN + 1);

    fir1_ = FirFilter(fir1c, dec);
    fir2_ = FirFilter(fir2c, 1);
}

void PskModem::buildTxShape() {
    samplesPerSymbolTx_ = std::max(1, static_cast<int>(std::round(txSampleRate_ / baud_)));
    txShape_.resize(samplesPerSymbolTx_);
    for (int i = 0; i < samplesPerSymbolTx_; i++) {
        double phi = M_PI_ * i / samplesPerSymbolTx_;
        txShape_[i] = 0.5 * (1.0 + std::cos(phi));
    }
}

void PskModem::setBaud(double baud) {
    if (baud > 0.0 && std::abs(baud_ - baud) > 0.01) {
        baud_ = baud;
        buildFilters();
        buildTxShape();
        rxInit();
        txInit();
    }
}

void PskModem::setQpsk(bool qpsk) {
    if (qpsk_ != qpsk) {
        qpsk_ = qpsk;
        rxInit();
        txInit();
    }
}

void PskModem::setFrequency(double freq) {
    if (std::abs(frequency_ - freq) > 0.01) {
        frequency_ = freq;
        baseFrequency_ = freq;
        phaseInc_ = TWOPI * frequency_ / rxSampleRate_;
        freqError_ = 0.0;
    }
}

void PskModem::rxInit() {
    frequency_ = baseFrequency_;
    phaseAcc_ = 0.0;
    phaseInc_ = TWOPI * frequency_ / rxSampleRate_;
    prevSymbol_ = cmplx(1.0, 0.0);
    fir1_.reset();
    fir2_.reset();
    viterbi_.reset();
    std::fill(syncBuf_.begin(), syncBuf_.end(), 0.0);
    bitClk_ = 0.0;
    shreg_ = 0;
    dcdShreg_ = 0;
    dcd_ = false;
    acquire_ = dcdBits_ * 2;
    hang_ = 0;
    runLength_ = 0;
    lastBit_ = -1;
    haveText_ = false;
    muted_ = false;
    utf8Lead_ = 0;
    inPwr_ = 0.0;
    sigPwr_ = 0.0;
    qualityCos_ = 0.0;
    qualitySin_ = 0.0;
    snrCos_ = 0.0;
    snrSin_ = 0.0;
    snrCount_ = 0;
    snrWeight2_ = 0.0;
    std::fill(std::begin(stepTurn_), std::end(stepTurn_), cmplx(0.0, 0.0));
    stepIndex_ = 0;
    carrierCos_ = 0.0;
    carrierSin_ = 0.0;
    quality_ = 0.0;
    metric_ = 0.0;
    avgAmp_ = 0.0;
    freqError_ = 0.0;
    powerPrev_ = cmplx(0.0, 0.0);
    powerTurn_ = cmplx(0.0, 0.0);
    powerNorm_ = 0.0;
    powerSymbols_ = 0;
    snr_ = 0.0;
    rxChars_.clear();
}

void PskModem::txInit() {
    encoder_.reset();
    txBuffer_.clear();
}

int PskModem::rxProcess(const int16_t* samples, int count) {
    if (!samples || count <= 0) return 0;

    int symbolsDecoded = 0;

    for (int i = 0; i < count; i++) {
        double sample = samples[i] / 32768.0;
        inPwr_ = decayavg(inPwr_, sample * sample, samplesPerSymbolRx_);

        cmplx z(sample * std::cos(phaseAcc_), -sample * std::sin(phaseAcc_));
        phaseAcc_ += phaseInc_;
        if (phaseAcc_ >= TWOPI) phaseAcc_ -= TWOPI;

        cmplx z1;
        if (fir1_.process(z, z1)) {
            cmplx z2;
            fir2_.process(z1, z2);

            // Coarse carrier offset from the M-th power of the signal (M = 2
            // BPSK, 4 QPSK): the modulation drops out, and from one sample to
            // the next it turns by M * 2 pi * offset / rate whatever the data.
            // Unlike the phase AFC below it cannot lock a half (BPSK) or a
            // quarter (QPSK) baud off, where the metric is perfect and the
            // text is garbage.
            {
                cmplx const squared = z2 * z2;
                cmplx const power = qpsk_ ? squared * squared : squared;
                cmplx const turn = power * std::conj(powerPrev_);
                powerTurn_ += (turn - powerTurn_) / (32.0 * SYNC_BUF_SIZE);
                powerNorm_ += (std::abs(turn) - powerNorm_) / (32.0 * SYNC_BUF_SIZE);
                powerPrev_ = power;
            }

            int idx = static_cast<int>(bitClk_);
            if (idx < 0 || idx >= SYNC_BUF_SIZE) continue;
            double mag = std::abs(z2);
            if (std::isnan(mag) || std::isinf(mag)) continue;
            sigPwr_ = decayavg(sigPwr_, mag * mag, SYNC_BUF_SIZE * 2);
            syncBuf_[idx] = 0.8 * syncBuf_[idx] + 0.2 * mag;

            int symSteps = SYNC_BUF_SIZE / 2;
            double asym = 0.0, asum = 0.0;
            for (int k = 0; k < symSteps; k++) {
                asym += syncBuf_[k] - syncBuf_[k + symSteps];
                asum += syncBuf_[k] + syncBuf_[k + symSteps];
            }
            double err = (asum == 0) ? 0 : asym / asum;
            if (std::isnan(err) || std::isinf(err)) err = 0;
            bitClk_ -= err / (5.0 * SYNC_BUF_SIZE / 16.0);
            bitClk_ += 1.0;

            if (bitClk_ < 0) bitClk_ += SYNC_BUF_SIZE;
            if (bitClk_ >= SYNC_BUF_SIZE) {
                bitClk_ -= SYNC_BUF_SIZE;
                rxSymbol(z2);
                symbolsDecoded++;
            }
        }
    }
    return symbolsDecoded;
}

void PskModem::rxSymbol(const cmplx& symbol) {
    double phase = std::arg(std::conj(prevSymbol_) * symbol);
    // Digital silence has no phase: WS hands the decoder zeros on an audio
    // underrun, and an audio loop between two instances is silent between
    // the overs. arg(0) is 0, so every step looked perfect, the metric rose
    // to 100 on every channel and the noise after the gap printed as text
    // until it decayed (at any squelch). Such a step now counts as random.
    // 1e-14 is far below the symbol power of 1 LSB of noise (about 1e-12).
    bool const silent = std::norm(symbol) < 1e-14 || std::norm(prevSymbol_) < 1e-14;
    prevSymbol_ = symbol;

    // Coarse AFC (see rxProcess): every 32 symbols, if the M-th power shows a
    // signal (turns coherently) further off than half the phase AFC's
    // pull-in range (baud/4 BPSK, baud/8 QPSK), retune by that much.
    if (afc_ && ++powerSymbols_ >= 32) {
        powerSymbols_ = 0;
        double const m = qpsk_ ? 4.0 : 2.0;
        double const rate = rxSampleRate_ / fir1_.decimation;
        double const offset = std::arg(powerTurn_) * rate / (m * TWOPI);
        double const coherence = powerNorm_ > 0.0 ? std::abs(powerTurn_) / powerNorm_ : 0.0;
        double const pullIn = qpsk_ ? baud_ / 8.0 : baud_ / 4.0;
        double const range = std::max(20.0, baud_ / 2.0);
        if (coherence > 0.5 && std::abs(offset) > pullIn / 2.0
            && std::abs(frequency_ + offset - baseFrequency_) <= range) {
            frequency_ += offset;
            phaseInc_ = TWOPI * frequency_ / rxSampleRate_;
            freqError_ = 0.0;
            powerTurn_ = cmplx(0.0, 0.0);
            powerNorm_ = 0.0;
        }
    }

    if (phase < 0) phase += TWOPI;

    double cval, sval;
    if (qpsk_) {
        // In QPSK, 4th harmonic collapses 4 constellation points (0, 90, 180, 270) to 0
        cval = std::cos(4.0 * phase);
        sval = std::sin(4.0 * phase);
    } else {
        // In BPSK, 2nd harmonic collapses 2 points (0, 180) to 0
        cval = std::cos(2.0 * phase);
        sval = std::sin(2.0 * phase);
    }
    if (silent) cval = sval = 0.0;
    // The average of the steps themselves tells a carrier from PSK. Text is
    // a balanced mix of reversals and none (the average is near 0), the
    // preamble and the idle are all reversals (-1). A carrier, a tone of a
    // gong, the tail of a postamble are all "no reversal" (+1, or turned if
    // mistuned): the squared steps are just as coherent, the metric and the
    // SNR are fine, and the noise on them printed e, t, I, 3. See rxBit.
    carrierCos_ = decayavg(carrierCos_, silent ? 0.0 : std::cos(phase), SQLDECAY);
    carrierSin_ = decayavg(carrierSin_, silent ? 0.0 : std::sin(phase), SQLDECAY);
    stepTurn_[stepIndex_] = cmplx(cval, sval);
    stepIndex_ = (stepIndex_ + 1) % 16;
    // Averaged over SQLDECAY (50) symbols as in fldigi. Over 32 the metric of
    // plain noise reached the squelch often enough to print garbage.
    qualityCos_ = decayavg(qualityCos_, cval, SQLDECAY);
    qualitySin_ = decayavg(qualitySin_, sval, SQLDECAY);
    {
        // a plain mean until SQLDECAY symbols, then the same decaying average;
        // it starts over while the DCD is closed, so that it holds the signal
        // only: the noise before it took many seconds to decay out of a
        // strong signal's q (PSK31 at +15 dB read -7 dB at the first word)
        if (!dcd_) snrCount_ = 0;
        if (snrCount_ < SQLDECAY) ++snrCount_;
        double const w = 1.0 / snrCount_;
        snrCos_ += w * (cval - snrCos_);
        snrSin_ += w * (sval - snrSin_);
        snrWeight2_ = (1.0 - w) * (1.0 - w) * snrWeight2_ + w * w;
    }
    double const coherence = std::max(0.0, qualityCos_ * qualityCos_ + qualitySin_ * qualitySin_);

    // The metric is the phase coherence alone. It was scaled by the signal's
    // share of the whole audio power, which is at most 1/8 even for a clean
    // signal (the filter gain) and 0 below about a quarter: PSK31 went deaf
    // under -6 dB SNR, and in a busy band only the strongest signal decoded.
    metric_ = clamp(100.0 * coherence, 0.0, 100.0);
    // SNR in 2500 Hz, as WSJT-X reports it (the metric, 0-100, was shown
    // and spotted as dB), from the coherence q of the phase steps in its own
    // average, which the BPSK preamble does not force to 1. Noise alone
    // leaves |average|^2 = sum of the squared weights, taken off first.
    // Then Es/N0 = 2.33 / -ln q + 0.5, fitted on the bench from Es/N0 4 to
    // 40 dB to 0.2 dB (2 / -ln q is the high-SNR limit). The 4th power of
    // QPSK makes the same curve 6 dB (x4) higher, and the filters' own
    // intersymbol interference leaves q < 1 on a clean QPSK signal (PSK250:
    // fir1 spans more than a symbol): that part is taken off first, by at
    // most 6 dB, so a very strong signal levels off instead of jumping.
    {
        double const coh = snrCos_ * snrCos_ + snrSin_ * snrSin_;
        // 3 times the floor, not once: over the first symbols after the DCD
        // opens the average is short and noise alone often read as a signal
        // at the decode threshold. Costs a steady signal 0.2 dB at most.
        // Under 8 symbols there is no estimate (1 or 2 are always coherent).
        double const floor2 = std::min(3.0 * snrWeight2_, 0.9);
        double const q = snrCount_ < 8 ? 0.0
            : std::sqrt(std::max(0.0, (coh - floor2) / (1.0 - floor2)));
        double x = -std::log(clamp(q, 1e-3, 1.0));
        if (qpsk_) {
            double const clean = baud_ > 200.0 ? 0.8830 : baud_ > 100.0 ? 0.9851 : baud_ > 50.0 ? 0.9913 : 0.9923;
            x = std::max(x + std::log(clean), 0.25 * x);
        }
        double const esn0 = (qpsk_ ? 4.0 : 1.0) * (2.33 / std::max(x, 1e-5) + 0.5);
        snr_ = 10.0 * std::log10(esn0 * baud_ / 2500.0);
    }

    if (qpsk_) {
        int qbits = ((int)(phase / HALF_PI + 0.5)) & 3;
        if (!reverse_) {
            qbits = (4 - qbits) & 3;
        }

        if (metric_ >= squelch_ || squelch_ <= 0.0) {
            dcd_ = true;
            hang_ = 16;
        } else if (hang_ > 0) {
            hang_--;
            dcd_ = true;
        } else {
            dcd_ = false;
        }

        // Phase AFC: track carrier within +/- 20 Hz
        if (afc_ && dcd_) {
            double idealPhase = std::round(phase / HALF_PI) * HALF_PI;
            double phaseErr = phase - idealPhase;
            if (phaseErr > M_PI_) phaseErr -= TWOPI;
            if (phaseErr < -M_PI_) phaseErr += TWOPI;

            if (std::abs(phaseErr) < (M_PI_ / 6.0)) {
                double ferr = (phaseErr / TWOPI) * baud_;
                freqError_ = decayavg(freqError_, ferr, 24);
                double newFreq = frequency_ + freqError_ * 0.03;
                if (std::abs(newFreq - baseFrequency_) <= 20.0) {
                    frequency_ = newFreq;
                    phaseInc_ = TWOPI * frequency_ / rxSampleRate_;
                }
            }
        }

        uint8_t sym[2];
        sym[0] = (qbits & 1) ? 255 : 0;
        sym[1] = (qbits & 2) ? 0 : 255;

        int c = viterbi_.decode(sym);
        if (c != -1) {
            for (int b = 7; b >= 0; --b) {
                int decodedBit = (c >> b) & 1;
                rxBit(decodedBit);
            }
        }
    } else {
        int bits = (((int)(phase / M_PI_ + 0.5)) & 1) << 1;

        dcdShreg_ = (dcdShreg_ << 2) | bits;
        // 16 reversals in a row (the whole register, as in fldigi) are the
        // preamble. 8 (0xAAAA) came by chance in noise every few seconds and
        // then forced the metric to 100. 16 still come by chance, once in
        // 65536 symbols, i.e. every few minutes per modem at PSK250, and the
        // browser runs many: the 16 steps must also have been coherent,
        // |mean exp(j 2 step)| > 0.45 (noise gets there 4 % of the time, a
        // preamble at the decode threshold is about 0.5, a slightly mistuned
        // one about 1), or the metric is not forced.
        double const reversalQuality =
            std::abs(std::accumulate(std::begin(stepTurn_), std::end(stepTurn_), cmplx(0.0, 0.0))) / 16.0;
        if (dcdShreg_ == 0xAAAAAAAA && reversalQuality > 0.45) {
            dcd_ = true;
            hang_ = 32;
            qualityCos_ = 1.0;
            qualitySin_ = 0.0;
            metric_ = 100.0;
        } else if (dcdShreg_ == 0x00000000) {
            if (hang_ > 0) hang_--;
            if (hang_ <= 0) dcd_ = false;
        } else if (metric_ >= squelch_) {
            dcd_ = true;
            hang_ = 16;
        } else {
            if (hang_ > 0) {
                hang_--;
                dcd_ = true;
            } else {
                dcd_ = false;
            }
        }

        // Phase AFC: track carrier within +/- 20 Hz
        if (afc_ && dcd_) {
            double idealPhase = (bits == 0) ? 0.0 : M_PI_;
            double phaseErr = phase - idealPhase;
            if (phaseErr > M_PI_) phaseErr -= TWOPI;
            if (phaseErr < -M_PI_) phaseErr += TWOPI;

            if (std::abs(phaseErr) < HALF_PI) {
                double ferr = (phaseErr / TWOPI) * baud_;
                freqError_ = decayavg(freqError_, ferr, 24);
                double newFreq = frequency_ + freqError_ * 0.05;
                if (std::abs(newFreq - baseFrequency_) <= 20.0) {
                    frequency_ = newFreq;
                    phaseInc_ = TWOPI * frequency_ / rxSampleRate_;
                }
            }
        }

        int bit = (bits == 0) ? 1 : 0;
        if (reverse_) bit = 1 - bit;
        rxBit(bit);
    }
}

void PskModem::rxBit(int bit) {
    if (bit == lastBit_) {
        ++runLength_;
    } else {
        lastBit_ = bit;
        runLength_ = 1;
    }

    // Once a message has produced text, a long run without phase reversals
    // is the BPSK postamble (carrier on, no data). Do not let the noise at its
    // end become trailing garbage; the browser re-initialises the modem for
    // the next message. Runs of reversals are the preamble and the idle while
    // the operator types (and all of the QPSK postamble): muting on them lost
    // the rest of the over after a pause, or after one noise character before
    // the preamble.
    int const noReversal = reverse_ ? 0 : 1;
    if (!qpsk_ && haveText_ && bit == noReversal && runLength_ >= 12) muted_ = true;

    shreg_ = (shreg_ << 1) | bit;
    if ((shreg_ & 3) == 0) {
        int c = Psk::varicode_decode(shreg_ >> 2);
        // Only accept printable ASCII (or \r, \n) while squelch is open
        // Not on a carrier (see rxSymbol): the steps average more than 0.6
        // and not within 30 degrees of a reversal. Text with nothing but
        // "IIII" would get there (0.56); with the squelch off all passes.
        double const steady = std::hypot(carrierCos_, carrierSin_);
        bool const carrier = squelch_ > 0.0 && steady > 0.6 && carrierCos_ > -0.866 * steady;
        if (!muted_ && !carrier && dcd_ && (metric_ >= squelch_ || squelch_ <= 0.0)) {
            if ((c >= 32 && c <= 126) || c == '\r' || c == '\n') {
                rxChars_.push_back(static_cast<char>(c));
                haveText_ = true;
                utf8Lead_ = 0;
            } else if (c >= 0xC2 && c <= 0xDF) {
                utf8Lead_ = c;      // UTF-8 as fldigi and WS send it: a two-byte letter (ä ö ü ß é ...)
            } else if (c >= 0x80 && c <= 0xBF && utf8Lead_) {
                rxChars_.push_back(static_cast<char>(utf8Lead_));   // only whole letters, so noise
                rxChars_.push_back(static_cast<char>(c));           // adds no stray bytes (Uwe, 2026-11-15)
                haveText_ = true;
                utf8Lead_ = 0;
            } else {
                utf8Lead_ = 0;
            }
        }
        shreg_ = 0;
    }
}

std::string PskModem::takeOutput() {
    std::string result = rxChars_;
    rxChars_.clear();
    return result;
}

std::vector<int16_t> PskModem::modulateText(const std::string& text, double f0) {
    txInit();
    encoder_.reset();
    double txPhaseInc = TWOPI * f0 / txSampleRate_;
    double txPhase = 0.0;
    cmplx prevSym(1.0, 0.0);

    auto sendSymbol = [&](const cmplx& currSym) {
        for (int i = 0; i < samplesPerSymbolTx_; i++) {
            double shapeA = txShape_[i];
            double shapeB = 1.0 - shapeA;
            double ival = shapeA * prevSym.real() + shapeB * currSym.real();
            double qval = shapeA * prevSym.imag() + shapeB * currSym.imag();

            double out = ival * std::cos(txPhase) - qval * std::sin(txPhase);
            txBuffer_.push_back(static_cast<int16_t>(clamp(out * 32767.0, -32767.0, 32767.0)));
            txPhase += txPhaseInc;
            if (txPhase >= TWOPI) txPhase -= TWOPI;
        }
        prevSym = currSym;
    };

    // The carrier rises before the preamble and falls after the postamble
    // over one whole symbol, raised cosine, on a steady phase: as clean as
    // the symbols themselves. Before, the start was a half-symbol taper
    // multiplied into the first phase reversal (a short bump, a null, then
    // the signal) and the end a half-symbol ramp, 2 ms at PSK250: clicks.
    auto ramp = [&](bool up) {
        for (int i = 0; i < samplesPerSymbolTx_; i++) {
            double const rise = 0.5 * (1.0 - std::cos(M_PI_ * (i + 0.5) / samplesPerSymbolTx_));
            double const envelope = up ? rise : 1.0 - rise;
            double out = envelope * (prevSym.real() * std::cos(txPhase) - prevSym.imag() * std::sin(txPhase));
            txBuffer_.push_back(static_cast<int16_t>(clamp(out * 32767.0, -32767.0, 32767.0)));
            txPhase += txPhaseInc;
            if (txPhase >= TWOPI) txPhase -= TWOPI;
        }
    };

    auto sendBit = [&](int bit) {
        cmplx currSym;
        if (qpsk_) {
            int sym = encoder_.encode(bit) & 3;
            if (!reverse_) sym = (4 - sym) & 3;
            double deltaPhase = (sym * 0.5 + 1.0) * M_PI_;
            currSym = prevSym * cmplx(std::cos(deltaPhase), std::sin(deltaPhase));
        } else {
            int sym = reverse_ ? (1 - bit) : bit;
            currSym = (sym == 0) ? -prevSym : prevSym;
        }
        sendSymbol(currSym);
    };

    // Preamble: 32 bit-0 symbols for BPSK, 64 for QPSK
    ramp(true);
    int preambleCount = qpsk_ ? 64 : 32;
    for (int i = 0; i < preambleCount; i++) {
        sendBit(0);
    }

    // Text data with Varicode and "00" inter-character delimiters
    for (unsigned char uc : text) {
        const char* code = Psk::varicode_encode(uc);
        for (int i = 0; code[i]; i++) {
            sendBit(code[i] - '0');
        }
        // Inter-character delimiter "00"
        sendBit(0);
        sendBit(0);
    }

    // Postamble: 32 bit-1 symbols for BPSK; 80 bit-0 symbols for QPSK (to flush 60-bit Viterbi traceback)
    int postambleCount = qpsk_ ? 80 : 32;
    for (int i = 0; i < postambleCount; i++) {
        sendBit(qpsk_ ? 0 : 1);
    }
    ramp(false);

    // Silence pad: 250ms silence pad to ensure DAC flushes before PTT releases
    txBuffer_.insert(txBuffer_.end(), 12000, 0);

    return txBuffer_;
}

void PskModem::modulatePostamble(double f0) {
    (void)f0;
}

} // namespace Psk
