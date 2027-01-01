// pi4_decoder.hpp — Qt-free PI4 beacon decoder, ported from MSHV 2.7.6
// (src/HvDecoderMs/decoderpi4.cpp by Hrisimir Hristov, LZ2HV).
//
// Faithful port: all numeric constants, algorithm order and the FFT
// normalization semantics (unnormalized forward/inverse FFTW, manual
// 1/N scaling in lpf1/pspi4) are kept identical to MSHV. The only
// deliberate deviations are:
//   * Qt (QString, signals) replaced by std::string / result structs
//   * C99 `double complex` replaced by std::complex<double>
//   * MSHV's FFTW *double* wrapper (f2a.four2a_d2c) replaced by an
//     FFTW *single* (fftw3f) wrapper — the WSJT-X WS build only links
//     fftw3f, and lib/fsk441 in this repo set the same precedent.
//     Transforms run in float, all accumulation stays in double.
//   * avgpi4() averaging-buffer management kept (no Qt emits).
//
// Entry point: Pi4Decoder::decodePi4(), mirrors DecoderMs::pi4_decode():
// input = 12000 Hz samples (normalized double), internally low-pass
// decimated to 6000 Hz exactly like MSHV (full-buffer FFT convolution).
//
// GPL-3, same license as the MSHV / WSJT-X sources it is derived from.
#pragma once

#include <complex>
#include <cstdint>
#include <string>
#include <vector>

namespace pi4 {

// One decoded line, replaces MSHV's print_msgpi4() Qt signal payload.
struct DecodeResult {
    int      nsync = 0;    // sync strength (int) — table column 2
    int      snr   = 0;    // SNR estimate, dB (int)
    double   dt    = 0.0;  // time offset, s (already shifted by -3 s like MSHV print)
    int      df    = 0;    // freq offset rel. to 682.8125 Hz
    double   width = 0.0;  // measured width, Hz-ish
    std::string message;   // decoded 8-char base-38 text ("" if none)
    std::string sync;      // "*" / "#" / "$" / "**"
    std::string flag;      // "Nor" / "Avg" / ""
    int      freq  = 0;    // absolute probe frequency as MSHV prints it
};

class Pi4Decoder {
public:
    Pi4Decoder();

    // Mirrors DecoderMs::pi4_decode(). dd points to jz samples at
    // DEC_SAMPLE_RATE = 12000 Hz (double, e.g. WAV/32768).
    std::vector<DecodeResult> decodePi4(const double *dd, int jz,
                                        int nutc = 0, int minsync = 1,
                                        int ntol = 400, int mode4 = 40,
                                        double nfqso = 682.8125,
                                        int ndepth = 16);

    // Re-init the averaging/history state (first_* flags), like a fresh
    // DecoderMs instance.
    void reset();

    // Diagnostic: feed a 146-element soft-symbol vector (same polarity /
    // normalization as rsymbol_pi4_: positive = coded bit 1) straight into
    // the deinterleave + Fano + base-38 stage of extractpi4(). Returns the
    // decoded text ("" on failure). *ncount receives the Fano status
    // (>=0 ok, -1 fano fail, -2 reserved-word reject).
    std::string extractSymbolsForTest(const double *sym146, int *ncount = nullptr);

    // Diagnostic: run fano232 directly on a deinterleaved hard/soft symbol
    // stream (values as in extractpi4's internal scale, ±30 typical).
    // dat10 receives the 10 decoded bytes. Returns ierr (0 = reached end).
    int fanoHardSymbolsForTest(const signed char *sym146, unsigned char *dat10);

private:
    // ---- ported DecoderMs members (decoderms.h 893..945, decoderms.cpp ctor 107..119)
    static constexpr int   G_NSYM_C       = 146;
    static constexpr int   N_SYMMAX_C     = 2000;
    static constexpr int   MAXAVE_PI4_C   = 20;
    static constexpr double DEC_SAMPLE_RATE = 12000.0;

    bool   first_pi4;
    bool   first_xcorpi4;
    bool   first_extractpi4;
    bool   first_interleavepi4;
    bool   first_avgpi4;
    bool   clearave_pi4;
    int    nsave_pi4;
    int    nutc0_pi4;
    double nfreq0_pi4;
    int    off_mettab_pi4;          // 130
    int    ndelta_pi4;
    int    mettab_pi4_[2][270];
    int    j0_pi4[207];
    double pr2_pi4[207];
    double rsymbol_pi4_[207];
    double ppsave_pi4_[64][207];
    int    iutc_pi4[64];
    double nfsave_pi4[64];
    double dtsave_pi4[64];
    double syncsave_pi4[64];
    double flipsave_pi4[64];
    double dtdiff_pi4;
    int    count_use_;
    int    count_saved_;

    // results collected during one mshvpi4() pass
    std::vector<DecodeResult> *results_;
    double twopi;

    // ---- ported methods (names kept identical for diff against MSHV)
    void lpf1(const double *dd, int jz, double *dat, int &jz2);
    void pspi4(const double *dat, int beg, int nfft, double *s);
    void flat1b(double *psavg, int nsmo, double (*s2_)[1260], int nh, int nsteps);
    void smo_pi4(double *x, int x_begin, int npts, double *y, double nadd);
    void xcorpi4(double (*s2_)[1260], int ipk, int nsteps, int nsym, int lag1,
                 int lag2, int mode4, double *ccf, double &ccf0, int &lagpk, double &flip);
    void syncpi4(const double *dat, int jz, int ntol, int NFreeze, int MouseDF, int mode,
                 int mode4, double &dtx, double &dfx, double &snrx, double &snrsync,
                 double *ccfblue, double *ccfred1, double &flip, double &width);
    void slope(double *y, int beg, int npts, double xpk);
    void interleavepi4(signed char *id, int beg, int ndir);
    void getmetpi4();
    void fano232(signed char *symbol, int beg, int nbits, int maxcycles, unsigned char *dat,
                 int &ncycles, int &ierr);
    void extractpi4(const double *sym0, int &ncount, std::string &decoded);
    void decodepi4(const double *dat, int npts, double dtx, double nfreq, int mode4,
                   std::string &decoded, int &nfano);
    void avgpi4(int nutc, double snrsync, double dtxx, double flip, double nfreq, int ntol,
                std::string &avemsg, int &nfanoave);
    void mshvpi4(const double *dat, int npts, int nutc, int minsync, int ntol,
                 int mode4, double nfqso, int ndepth);
    void print_msgpi4(int nsync, int nsnr, double dtx, int df, double width,
                      const std::string &decoded, const std::string &csync,
                      const std::string &cflags, int nfreq);
};

} // namespace pi4
