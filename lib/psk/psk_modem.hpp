#ifndef PSK_MODEM_HPP
#define PSK_MODEM_HPP

#include "psk_viterbi.hpp"
#include <vector>
#include <complex>
#include <string>
#include <memory>
#include <cstdint>

namespace Psk {

using cmplx = std::complex<double>;

class PskModem {
public:
    static constexpr int SAMPLE_RATE_TX = 48000;
    static constexpr int SAMPLE_RATE_RX = 12000;
    static constexpr int FIR_LENGTH = 64;
    static constexpr int SYNC_BUF_SIZE = 16;

    PskModem(double rxSampleRate = SAMPLE_RATE_RX, double txSampleRate = SAMPLE_RATE_TX);
    ~PskModem();

    void setFrequency(double freq);
    void setReverse(bool rev) { reverse_ = rev; }
    bool isReverse() const { return reverse_; }

    void setSquelch(double s) { squelch_ = s; }
    double squelch() const { return squelch_; }

    void setAfc(bool afc) { afc_ = afc; }
    bool isAfc() const { return afc_; }

    void setBaud(double baud);
    double baud() const { return baud_; }

    void setQpsk(bool qpsk);
    bool isQpsk() const { return qpsk_; }

    int samplesPerSymbolRx() const { return samplesPerSymbolRx_; }
    int samplesPerSymbolTx() const { return samplesPerSymbolTx_; }

    void rxInit();
    void txInit();

    int rxProcess(const int16_t* samples, int count);
    std::vector<int16_t> modulateText(const std::string& text, double f0);
    void modulatePostamble(double f0);

    bool hasOutput() const { return !rxChars_.empty(); }
    std::string takeOutput();

    double getFrequency() const { return frequency_; }
    double getAFC() const { return freqError_; }
    double getSNR() const { return snr_; }
    double metric() const { return metric_; }
    bool isDCD() const { return dcd_; }
    // Locked on the carrier: DCD, and the phase steps sit on the ideal points.
    // The metric alone (|average|) is just as high when every symbol is
    // rotated by the same wrong angle, i.e. the modem is mistuned.
    bool isLocked() const { return dcd_ && qualityCos_ > 0.2; }

private:
    struct FirFilter {
        std::vector<double> coeffs;
        std::vector<double> buf_real;
        std::vector<double> buf_imag;
        int decimation = 1;
        int phase = 0;
        int buf_idx = 0;

        FirFilter() = default;
        FirFilter(const std::vector<double>& c, int dec);
        void reset();
        bool process(const cmplx& in, cmplx& out);
    };

    void buildFilters();
    void buildTxShape();
    void rxSymbol(const cmplx& symbol);
    void rxBit(int bit);

    double frequency_ = 1500.0;
    double baseFrequency_ = 1500.0;
    double rxSampleRate_;
    double txSampleRate_;
    double baud_ = 31.25;
    bool qpsk_ = false;
    bool reverse_ = false;
    bool afc_ = true;
    double squelch_ = 5.0;

    int samplesPerSymbolRx_ = 384;
    int samplesPerSymbolTx_ = 1536;

    double phaseAcc_ = 0.0;
    double phaseInc_ = 0.0;
    cmplx prevSymbol_ = cmplx(1.0, 0.0);

    FirFilter fir1_;
    FirFilter fir2_;

    std::vector<double> txShape_;
    std::vector<double> syncBuf_;
    double bitClk_ = 0.0;

    uint32_t shreg_ = 0;
    uint32_t dcdShreg_ = 0;
    int dcdBits_ = 32;
    bool dcd_ = false;
    int acquire_ = 0;
    int hang_ = 0;
    int runLength_ = 0;
    int lastBit_ = -1;
    bool haveText_ = false;
    bool muted_ = false;
    int utf8Lead_ = 0;      // first byte of a two-byte UTF-8 letter, waiting for its second

    double inPwr_ = 0.0;
    double sigPwr_ = 0.0;
    double qualityCos_ = 0.0;
    double qualitySin_ = 0.0;
    double snrCos_ = 0.0;      // as qualityCos_/Sin_, but never forced by the preamble
    double snrSin_ = 0.0;
    int snrCount_ = 0;         // symbols in that average, while fewer than SQLDECAY
    double snrWeight2_ = 0.0;  // sum of its squared weights: the noise floor of |avg|^2
    cmplx stepTurn_[16] = {};  // exp(j 2 step) of the last 16 symbols (BPSK preamble check)
    int stepIndex_ = 0;
    double carrierCos_ = 0.0;  // average of exp(j step), not squared: see rxSymbol
    double carrierSin_ = 0.0;
    double quality_ = 0.0;
    double metric_ = 0.0;
    double avgAmp_ = 0.0;
    double freqError_ = 0.0;
    cmplx powerPrev_ = cmplx(0.0, 0.0);   // coarse AFC on the M-th power, see rxProcess
    cmplx powerTurn_ = cmplx(0.0, 0.0);
    double powerNorm_ = 0.0;
    int powerSymbols_ = 0;
    double snr_ = 0.0;

    Viterbi viterbi_;
    Encoder encoder_;

    std::string rxChars_;
    std::vector<int16_t> txBuffer_;
};

} // namespace Psk

#endif // PSK_MODEM_HPP
