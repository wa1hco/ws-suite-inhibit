/* pi4_decoder.cpp — Qt-free port of the MSHV 2.7.6 PI4 receive chain
 * (src/HvDecoderMs/decoderpi4.cpp, Hrisimir Hristov LZ2HV; original
 * algorithms WSJT-X group / PI4 by OZ2M and DJ5HG, GPL-3).
 *
 * Every constant, loop bound and scaling factor below was transcribed
 * from the MSHV sources listed below — do not "improve" numbers here:
 *   decoderpi4.cpp        lpf1, syncpi4, xcorpi4, pspi4, flat1b,
 *                         decodepi4, extractpi4, interleavepi4, fano232,
 *                         getmetpi4, avgpi4, mshvpi4, print_msgpi4, pi4_decode
 *   decoderpom.cpp        ps_hv, pctile_shell, peakup, db, slope,
 *                         maxloc/maxval, four2a (FFTW plans: unnormalized)
 *   decoderjtms.cpp       dot_product_da_da
 *   decoderms.cpp:107-119 member init values (off_mettab_pi4=130 etc.)
 *   decoderms.cpp:568-576 DEC_SAMPLE_RATE=12000 for the PI4 mode
 *
 * FFT: MSHV calls fftw_plan_dft_r2c_1d / fftw_plan_dft_c2r_1d (double,
 * unnormalized both directions, forward = FFTW_FORWARD e^{-i2pi}). Here:
 * fftw3f single precision (the WS build of this repo only links fftw3f;
 * see lib/fsk441 for the same precedent), same unnormalized semantics,
 * conversion double<->float at the boundary, everything else in double.
 */
#include "pi4_decoder.hpp"

#include <fftw3.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>

namespace pi4 {

// ------------------------------------------------------------------
// small Fortran-ish helpers used throughout MSHV
// ------------------------------------------------------------------
static inline double fmax_(double a, double b) { return a > b ? a : b; }
static inline double fmin_(double a, double b) { return a < b ? a : b; }
static inline int fmax_i(int a, int b) { return a > b ? a : b; }
static inline int fmin_i(int a, int b) { return a < b ? a : b; }
static inline double ps_hv(const std::complex<double> &z)
{
    return z.real() * z.real() + z.imag() * z.imag();
}
static inline double db_(double x)
{
    double db = -99.0;
    if (x > 1.259e-10) {
        if (x < 0.000001) x = 0.000001;
        db = 10.0 * log10(x);
    }
    return db;
}
static inline double peakup_(double ym, double y0, double yp)
{
    double dx = 0.0;
    double b = (yp - ym) / 2.0;
    double c = (yp + ym - (2 * y0)) / 2.0;
    if (c == 0.0) c = 0.0000001;
    dx = -b / (2.0 * c);
    return dx;
}
static int maxloc_da_beg_to_end(const double *a, int a_beg, int a_end)
{
    double max = a[a_beg];
    int loc = a_beg;
    for (int i = a_beg; i < a_end; ++i)
        if (a[i] > max) { max = a[i]; loc = i; }
    return loc;
}
static double maxval_da_beg_to_end(const double *a, int a_beg, int a_end)
{
    double max = a[a_beg];
    for (int i = a_beg; i < a_end; ++i)
        if (a[i] > max) max = a[i];
    return max;
}
static void zero_double_beg_end(double *d, int begin, int end)
{
    for (int i = begin; i < end; ++i) d[i] = 0.0;
}
// PomAll::pctile_shell with npct=50 (only user here is flat1b): copy, sort,
// take index (int)(n*0.01*50).
static double pctile_shell50(double *x, int npts)
{
    if (npts <= 0) return 1.0;
    std::vector<double> tmp(x, x + npts);
    std::sort(tmp.begin(), tmp.end());
    int j = (int)((double)npts * 0.01 * 50.0);
    if (j < 0) j = 0;
    if (j > npts - 1) j = npts - 1;
    return tmp[j];
}

// ------------------------------------------------------------------
// FFTW single wrapper with plan cache (replaces MSHV F2a::four2a_d2c)
//   r2c : unnormalized forward (FFTW_FORWARD), n real -> n/2+1 complex
//   c2r : unnormalized backward, n/2+1 complex -> n real
// ------------------------------------------------------------------
namespace {
struct FftCache {
    std::mutex mtx;
    struct Ent {
        fftwf_plan plan;
        float *rin;          // r2c real in / c2r real out
        fftwf_complex *cin;  // r2c out / c2r in
    };
    std::map<int, Ent> fwd, inv;

    Ent &get(std::map<int, Ent> &m, int n, bool forward)
    {
        std::lock_guard<std::mutex> lk(mtx);
        auto it = m.find(n);
        if (it != m.end()) return it->second;
        Ent e;
        e.rin = (float *)fftwf_alloc_real(n);
        e.cin = (fftwf_complex *)fftwf_alloc_complex(n / 2 + 1);
        e.plan = forward ? fftwf_plan_dft_r2c_1d(n, e.rin, e.cin, FFTW_ESTIMATE)
                         : fftwf_plan_dft_c2r_1d(n, e.cin, e.rin, FFTW_ESTIMATE);
        auto r = m.emplace(n, e);
        return r.first->second;
    }
};
FftCache g_fft;
} // namespace

// forward r2c: n real samples -> n/2+1 complex bins (unnormalized)
static void f2a_r2c(const double *d, int nfft, std::complex<double> *out)
{
    FftCache::Ent &e = g_fft.get(g_fft.fwd, nfft, true);
    for (int i = 0; i < nfft; ++i) e.rin[i] = (float)d[i];
    fftwf_execute(e.plan);
    for (int i = 0; i <= nfft / 2; ++i)
        out[i] = std::complex<double>((double)e.cin[i][0], (double)e.cin[i][1]);
}
// inverse c2r: n/2+1 complex bins -> n real samples (unnormalized)
static void f2a_c2r(const std::complex<double> *in, int nfft, double *out)
{
    FftCache::Ent &e = g_fft.get(g_fft.inv, nfft, false);
    for (int i = 0; i <= nfft / 2; ++i) {
        e.cin[i][0] = (float)in[i].real();
        e.cin[i][1] = (float)in[i].imag();
    }
    fftwf_execute(e.plan);
    for (int i = 0; i < nfft; ++i) out[i] = (double)e.rin[i];
}

// ------------------------------------------------------------------
// tables (decoderpi4.cpp lines 18..90)
// ------------------------------------------------------------------
static const double tx_nfqsopi4 = 682.8125; // 1270.46;//682.8125
static const int N_SYMMAX = 2000;           // 2520; 2000
static const int G_NSYM = 146;              // 207 -> 146

static const int npr2_pi4[146] = {
    0,0,1,0,0,1,1,1,1,0,1,0,1,0,1,0,0,1,0,0,0,1,0,0,0,1,1,0,0,1,
    1,1,1,0,0,1,1,1,1,1,0,0,1,1,0,1,1,1,1,0,1,0,1,1,0,1,1,0,1,0,
    0,0,0,0,1,1,1,1,1,0,1,0,1,0,0,0,0,0,1,1,1,1,1,0,1,0,0,1,0,0,
    1,0,1,0,0,0,0,1,0,0,1,1,0,0,0,0,0,1,1,0,0,0,0,1,1,0,0,1,1,1,
    0,1,1,1,0,1,1,0,1,0,1,0,1,0,0,0,0,1,1,1,0,0,0,0,1,1
};

static const char PI4_valid_chars[38] = {
    '0','1','2','3','4','5','6','7',
    '8','9','A','B','C','D','E','F',
    'G','H','I','J','K','L','M','N',
    'O','P','Q','R','S','T','U','V',
    'W','X','Y','Z',' ','/'
};

#define npoly1 0xf2d05351
#define npoly2 0xe4613c47
static const int partab_pi4[256] = {
    0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0,
    1, 0, 0, 1, 0, 1, 1, 0,
    0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0,
    0, 1, 1, 0, 1, 0, 0, 1,
    0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0,
    1, 0, 0, 1, 0, 1, 1, 0,
    0, 1, 1, 0, 1, 0, 0, 1,
    0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0,
    0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0,
    1, 0, 0, 1, 0, 1, 1, 0,
    0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0,
    0, 1, 1, 0, 1, 0, 0, 1,
    0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0,
    0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0,
    1, 0, 0, 1, 0, 1, 1, 0,
    0, 1, 1, 0, 1, 0, 0, 1,
    0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0,
    1, 0, 0, 1, 0, 1, 1, 0,
    0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0,
    0, 1, 1, 0, 1, 0, 0, 1,
    0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0
};
static const int MAXAVE_PI4 = 20; // 64 max

// ------------------------------------------------------------------
// ctor / reset  (decoderms.cpp lines 107..119 + statics)
// ------------------------------------------------------------------
Pi4Decoder::Pi4Decoder() : twopi(8.0 * atan(1.0))
{
    reset();
}

void Pi4Decoder::reset()
{
    first_pi4 = true;
    first_xcorpi4 = true;
    first_extractpi4 = true;
    off_mettab_pi4 = 130;
    first_interleavepi4 = true;
    nutc0_pi4 = -1;
    first_avgpi4 = true;
    nfreq0_pi4 = -999999.0;
    clearave_pi4 = false;
    count_use_ = 0;
    count_saved_ = 0;
}

// ------------------------------------------------------------------
// fano232  (decoderpi4.cpp:329) — K=32 rate-1/2 Fano decoder.
// nstate held as uint32 to make the <<1 wrap deterministic (MSHV relied
// on int wrap; same two's-complement bit pattern).
// ------------------------------------------------------------------
void Pi4Decoder::fano232(signed char *symbol, int beg, int nbits, int maxcycles,
                         unsigned char *dat, int &ncycles, int &ierr)
{
    const int MAXBITS = 104;
    int metrics[4][MAXBITS];
    unsigned int nstate[MAXBITS];
    int tm[2][MAXBITS];
    int ii[MAXBITS];
    int gamma[MAXBITS];
    bool noback = false;
    int i = 0;
    int ntail = nbits - 31;
    int i4a = 0, i4b = 0, np;

    for (int k = 0; k < MAXBITS; ++k) { nstate[k] = 0; ii[k] = 0; }

    for (np = 0; np <= (nbits - 1); np++) {
        int j = 2 * np;
        i4a = symbol[j + beg] + off_mettab_pi4;
        i4b = symbol[j + 1 + beg] + off_mettab_pi4;
        metrics[0][np] = mettab_pi4_[0][i4a] + mettab_pi4_[0][i4b];
        metrics[1][np] = mettab_pi4_[0][i4a] + mettab_pi4_[1][i4b];
        metrics[2][np] = mettab_pi4_[1][i4a] + mettab_pi4_[0][i4b];
        metrics[3][np] = mettab_pi4_[1][i4a] + mettab_pi4_[1][i4b];
    }

    np = 0;
    nstate[np] = 0;

    uint32_t n = (nstate[np] & npoly1);
    n = (n ^ (n >> 16));
    uint32_t lsym = partab_pi4[((n ^ (n >> 8)) & 255)];
    n = (nstate[np] & npoly2);
    n = (n ^ (n >> 16));
    lsym = lsym + lsym + partab_pi4[((n ^ (n >> 8)) & 255)];

    int m0 = metrics[lsym][np];
    int m1 = metrics[(3 ^ lsym)][np];
    if (m0 > m1) {
        tm[0][np] = m0;
        tm[1][np] = m1;
    } else {
        tm[0][np] = m1;
        tm[1][np] = m0;
        nstate[np] = nstate[np] + 1;
    }

    ii[np] = 0;
    gamma[np] = 0;
    int nt = 0;

    for (i = 1; i < (nbits * maxcycles); i++) {
        int ngamma = gamma[np] + tm[ii[np]][np];
        if (ngamma >= nt) {
            if (gamma[np] < (nt + ndelta_pi4))
                nt = nt + ndelta_pi4 * ((ngamma - nt) / ndelta_pi4);
            gamma[np + 1] = ngamma;
            nstate[np + 1] = (nstate[np] << 1);
            np = np + 1;
            if (np == nbits) goto c100;

            n = (nstate[np] & npoly1);
            n = (n ^ (n >> 16));
            lsym = partab_pi4[((n ^ (n >> 8)) & 255)];
            n = (nstate[np] & npoly2);
            n = (n ^ (n >> 16));
            lsym = lsym + lsym + partab_pi4[((n ^ (n >> 8)) & 255)];

            if (np >= ntail) {
                tm[0][np] = metrics[lsym][np];
            } else {
                m0 = metrics[lsym][np];
                m1 = metrics[(3 ^ lsym)][np];
                if (m0 > m1) {
                    tm[0][np] = m0;
                    tm[1][np] = m1;
                } else {
                    tm[0][np] = m1;
                    tm[1][np] = m0;
                    nstate[np] = nstate[np] + 1;
                }
            }
            ii[np] = 0;
        } else {
            while (true) {
                noback = false;
                if (np == 0) noback = true;
                if (np > 0) {
                    if (gamma[np - 1] < nt) noback = true;
                }
                if (noback) {
                    nt = nt - ndelta_pi4;
                    if (ii[np] != 0) {
                        ii[np] = 0;
                        nstate[np] = (nstate[np] ^ 1);
                    }
                    break;
                }
                np = np - 1;
                if (np < ntail && ii[np] != 1) {
                    ii[np] = ii[np] + 1;
                    nstate[np] = (nstate[np] ^ 1);
                    break;
                }
            }
        }
    }
    i = nbits * maxcycles;

c100:
    int nbytes = (nbits + 7) / 8;
    np = 7;
    for (int j = 0; j <= nbytes - 1; j++) {
        i4a = (int)(nstate[np] & 0xff);
        dat[j] = (unsigned char)i4a;
        np = np + 8;
    }
    dat[nbytes] = 0;
    ncycles = i + 1;
    ierr = 0;
    if (i >= maxcycles * nbits) ierr = -1;
}

// ------------------------------------------------------------------
// interleavepi4 (decoderpi4.cpp:527)
// ------------------------------------------------------------------
void Pi4Decoder::interleavepi4(signed char *id, int beg, int ndir)
{
    int itmp[207];
    if (first_interleavepi4) {
        int k = -1;
        for (int i = 0; i < 256; i++) {
            int m = i;
            int n = (m & 1);
            n = 2 * n + (m / 2 & 1);
            n = 2 * n + (m / 4 & 1);
            n = 2 * n + (m / 8 & 1);
            n = 2 * n + (m / 16 & 1);
            n = 2 * n + (m / 32 & 1);
            n = 2 * n + (m / 64 & 1);
            n = 2 * n + (m / 128 & 1);
            if (n <= G_NSYM - 1) {
                k = k + 1;
                j0_pi4[k] = n;
            }
        }
        first_interleavepi4 = false;
    }
    if (ndir == 1) {
        for (int i = 0; i < G_NSYM - 0; i++)
            itmp[j0_pi4[i]] = id[i + beg];
    } else {
        for (int i = 0; i < G_NSYM - 0; i++)
            itmp[i] = id[j0_pi4[i] + beg];
    }
    for (int i = 0; i < G_NSYM - 0; i++)
        id[i + beg] = itmp[i];
}

// ------------------------------------------------------------------
// getmetpi4 (decoderpi4.cpp:577) — soft-metric table, scale=50, delta=170
// ------------------------------------------------------------------
void Pi4Decoder::getmetpi4()
{
    double xx0[256] = {
        1.000, 1.000, 1.000, 1.000, 1.000, 1.000, 1.000, 1.000,
        1.000, 1.000, 1.000, 1.000, 1.000, 1.000, 1.000, 1.000,
        1.000, 1.000, 1.000, 1.000, 1.000, 1.000, 1.000, 1.000,
        1.000, 1.000, 1.000, 1.000, 1.000, 1.000, 1.000, 1.000,
        1.000, 1.000, 1.000, 1.000, 1.000, 1.000, 1.000, 1.000,
        1.000, 1.000, 1.000, 1.000, 1.000, 1.000, 1.000, 1.000,
        0.988, 1.000, 0.991, 0.993, 1.000, 0.995, 1.000, 0.991,
        1.000, 0.991, 0.992, 0.991, 0.990, 0.990, 0.992, 0.996,
        0.990, 0.994, 0.993, 0.991, 0.992, 0.989, 0.991, 0.987,
        0.985, 0.989, 0.984, 0.983, 0.979, 0.977, 0.971, 0.975,
        0.974, 0.970, 0.970, 0.970, 0.967, 0.962, 0.960, 0.957,
        0.956, 0.953, 0.942, 0.946, 0.937, 0.933, 0.929, 0.920,
        0.917, 0.911, 0.903, 0.895, 0.884, 0.877, 0.869, 0.858,
        0.846, 0.834, 0.821, 0.806, 0.790, 0.775, 0.755, 0.737,
        0.713, 0.691, 0.667, 0.640, 0.612, 0.581, 0.548, 0.510,
        0.472, 0.425, 0.378, 0.328, 0.274, 0.212, 0.146, 0.075,
        0.000,-0.079,-0.163,-0.249,-0.338,-0.425,-0.514,-0.606,
        -0.706,-0.796,-0.895,-0.987,-1.084,-1.181,-1.280,-1.376,
        -1.473,-1.587,-1.678,-1.790,-1.882,-1.992,-2.096,-2.201,
        -2.301,-2.411,-2.531,-2.608,-2.690,-2.829,-2.939,-3.058,
        -3.164,-3.212,-3.377,-3.463,-3.550,-3.768,-3.677,-3.975,
        -4.062,-4.098,-4.186,-4.261,-4.472,-4.621,-4.623,-4.608,
        -4.822,-4.870,-4.652,-4.954,-5.108,-5.377,-5.544,-5.995,
        -5.632,-5.826,-6.304,-6.002,-6.559,-6.369,-6.658,-7.016,
        -6.184,-7.332,-6.534,-6.152,-6.113,-6.288,-6.426,-6.313,
        -9.966,-6.371,-9.966,-7.055,-9.966,-6.629,-6.313,-9.966,
        -5.858,-9.966,-9.966,-9.966,-9.966,-9.966,-9.966,-9.966,
        -9.966,-9.966,-9.966,-9.966,-9.966,-9.966,-9.966,-9.966,
        -9.966,-9.966,-9.966,-9.966,-9.966,-9.966,-9.966,-9.966,
        -9.966,-9.966,-9.966,-9.966,-9.966,-9.966,-9.966,-9.966,
        -9.966,-9.966,-9.966,-9.966,-9.966,-9.966,-9.966,-9.966,
        -9.966,-9.966,-9.966,-9.966,-9.966,-9.966,-9.966,-9.966
    };
    double bias = 0.45; // 0.5
    double scale = 50.0;
    ndelta_pi4 = int(3.4 * scale); // 170
    for (int i = 0; i < 256; i++) {
        double xx = xx0[i];
        if (i >= 160) xx = xx0[160] - ((double)i - 160.0) * 6.822 / 65.3;
        mettab_pi4_[0][(i - 128) + off_mettab_pi4] = int(scale * (xx - bias));
        if (i >= 1) mettab_pi4_[1][(128 - i) + off_mettab_pi4] = mettab_pi4_[0][(i - 128) + off_mettab_pi4];
    }
    mettab_pi4_[1][-128 + off_mettab_pi4] = mettab_pi4_[1][-127 + off_mettab_pi4];
}

// ------------------------------------------------------------------
// extractpi4 (decoderpi4.cpp:639) — soft symbols -> message
// ------------------------------------------------------------------
void Pi4Decoder::extractpi4(const double *sym0, int &ncount, std::string &decoded)
{
    double sym[207];
    signed char symbol[207];   // soft symbols -128..127: plain char is unsigned on ARM Linux (Raspberry Pi)
    unsigned char data1[13] = {0};
    for (int i = 0; i < 207; ++i) sym[i] = 0.0;
    for (int i = 0; i < G_NSYM; i++) symbol[i] = 0;

    if (first_extractpi4) {
        getmetpi4();
        first_extractpi4 = false;
    }

    double amp = 30.0;
    double ave0 = 0.0;
    for (int i = 0; i < G_NSYM; i++) ave0 += sym0[i];
    ave0 = ave0 / (double)G_NSYM;
    for (int i = 0; i < G_NSYM; i++) sym[i] = sym0[i] - ave0;
    double sq = 0.0;
    for (int i = 0; i < G_NSYM; i++) sq += sym[i] * sym[i];
    double rms0 = sqrt(sq / (double)G_NSYM);
    if (rms0 == 0.0) rms0 = 1.0;
    for (int i = 0; i < G_NSYM; i++) sym[i] = sym[i] / rms0;

    for (int j = 0; j < G_NSYM; j++) {
        int n = int(amp * sym[j]);
        if (n < -128) n = -128;
        if (n > 127) n = 127;
        symbol[j] = (signed char)n;
    }

    int nbits = 42;
    int ncycles = 0;
    ncount = -1;
    decoded = "";

    interleavepi4(symbol, 0, -1);
    fano232(symbol, 0, nbits + 31, 20000, data1, ncycles, ncount);  // MSHV: limit=20000

    if (ncount >= 0) {
        long long int data_val = (long long int)data1[0] << 34;
        data_val |= (long long int)data1[1] << 26;
        data_val |= (long long int)data1[2] << 18;
        data_val |= (long long int)data1[3] << 10;
        data_val |= (long long int)data1[4] << 2;
        data_val |= (long long int)data1[5] >> 6;

        for (int i = 7; i >= 0; i--) {
            decoded.insert(0, 1, PI4_valid_chars[data_val % 38]);
            data_val /= 38;
        }
        if (decoded.substr(0, 8) == "00000000" || decoded.substr(0, 8) == "AWDA5SEY") {
            decoded = "";
            ncount = -2;
        }
    }
}

// ------------------------------------------------------------------
// decodepi4 (decoderpi4.cpp:752) — per-candidate soft symbol extraction
// ------------------------------------------------------------------
void Pi4Decoder::decodepi4(const double *dat, int npts, double dtx, double nfreq,
                           int mode4, std::string &decoded, int &nfano)
{
    double dt = 2.0 / DEC_SAMPLE_RATE;
    double df = DEC_SAMPLE_RATE / 2048.0;
    int nsym = G_NSYM - 1;
    double amp = 15.0;
    int istart = int((dtx + 0.0) / dt);
    int nchips = 0;

    std::complex<double> c0, cz0, c1, cz1;
    int k = istart;
    double phi0 = 0.0, phi1 = 0.0;
    double sym[207];

    nchips = mode4;
    int nspchip = ((double)(N_SYMMAX / 2) / (double)nchips);

    k = istart;
    phi0 = 0.0;
    phi1 = 0.0;
    double fac2 = 0.0001 * sqrt((double)mode4);

    for (int j = 0; j < nsym + 1; j++) {
        double f0 = (nfreq) + (double)(npr2_pi4[j] * mode4) * df;
        double f1 = (nfreq) + (double)((2 + npr2_pi4[j]) * mode4) * df;

        double dphi0 = twopi * dt * f0;
        double dphi1 = twopi * dt * f1;
        double sq0 = 0.0, sq1 = 0.0;

        for (int nc = 0; nc < nchips; nc++) {
            c0 = std::complex<double>(0.0, 0.0);
            c1 = std::complex<double>(0.0, 0.0);
            for (int i = 0; i < nspchip; i++) {
                phi0 = phi0 + dphi0;
                phi1 = phi1 + dphi1;
                cz0 = std::complex<double>(cos(phi0), -sin(phi0));
                cz1 = std::complex<double>(cos(phi1), -sin(phi1));
                if (k < npts) {
                    if (k >= 0) {
                        c0 += cz0 * dat[k];
                        c1 += cz1 * dat[k];
                    }
                }
                k++;
            }
            sq0 += ps_hv(c0);
            sq1 += ps_hv(c1);
        }
        sq0 = sqrt(fac2 * sq0);
        sq1 = sqrt(fac2 * sq1);

        double rsym = amp * (sq1 - sq0);
        if (j >= 0) {
            rsymbol_pi4_[j] = rsym;
            sym[j] = rsym;
        }
    }
    int ncount = -1;
    extractpi4(sym, ncount, decoded);

    nfano = 0;
    if (ncount >= 0) {
        nfano = 1;
    } else if (ncount == -2) {
        nfano = -1;
    }
}

// ------------------------------------------------------------------
// xcorpi4 (decoderpi4.cpp:927) — pattern xcorr over lag window
// ------------------------------------------------------------------
void Pi4Decoder::xcorpi4(double (*s2_)[1260], int ipk, int nsteps, int nsym,
                         int lag1, int lag2, int mode4, double *ccf,
                         double &ccf0, int &lagpk, double &flip)
{
    const int NSMAX = 770;
    double a[NSMAX];
    int lagmin = 0;

    if (first_xcorpi4) {
        for (int i = 0; i < nsym; i++)
            pr2_pi4[i] = 2.0 * npr2_pi4[i] - 1;
        first_xcorpi4 = false;
    }
    double ccfmax = 0.0, ccfmin = 0.0;
    double nw = mode4;

    for (int j = 0; j < nsteps; j++) {
        int n = 2 * mode4;
        if (mode4 == 1) {
            a[j] = fmax_(s2_[j][ipk + n], s2_[j][ipk + 3 * n]) -
                   fmax_(s2_[j][ipk], s2_[j][ipk + 2 * n]);
        } else {
            int kz = fmax_i(1, (int)nw / 2);
            double ss0 = 0.0, ss1 = 0.0, ss2 = 0.0, ss3 = 0.0;
            double wsum = 0.0001;
            int beg = -kz + 1;
            if (beg < 0) beg = 0;
            for (int k = beg; k < kz - 0; k++) {
                double w = double(kz - abs(k)) / (double)nw;
                wsum = wsum + w;
                ss0 = ss0 + w * s2_[j][ipk + k];
                ss1 = ss1 + w * s2_[j][ipk + n + k];
                ss2 = ss2 + w * s2_[j][ipk + 2 * n + k];
                ss3 = ss3 + w * s2_[j][ipk + 3 * n + k];
            }
            double div = sqrt(wsum);
            if (div == 0.0) div = 1.0;
            a[j] = (fmax_(ss1, ss3) - fmax_(ss0, ss2)) / div;
        }
    }
    for (int lag = lag1; lag < lag2; lag++) {
        double x = 0.0;
        for (int i = 0; i < nsym; i++) {
            int j = 2 * i - 0 + lag;
            if (j >= 0 && j < nsteps) x = x + a[j] * pr2_pi4[i];
        }
        ccf[lag] = 2.0 * x;
        if (ccf[lag] > ccfmax) { ccfmax = ccf[lag]; lagpk = lag; }
        if (ccf[lag] < ccfmin) { ccfmin = ccf[lag]; lagmin = lag; }
    }
    ccf0 = ccfmax;
    flip = 1.0;
    if (-ccfmin > ccfmax) {
        for (int lag = lag1; lag < lag2; lag++)
            ccf[lag] = -ccf[lag];
        lagpk = lagmin;
        ccf0 = -ccfmin;
        flip = -1.0;
    }
}

// ------------------------------------------------------------------
// smo_pi4 (decoderpi4.cpp:1019)
// ------------------------------------------------------------------
void Pi4Decoder::smo_pi4(double *x, int x_begin, int npts, double *y, double nadd)
{
    int nh = nadd / 2;
    for (int i = 1 + nh; i < npts - nh; i++) {
        double sum = 0.0;
        for (int j = -nh; j < nh; j++)
            sum = sum + x[i + (j + x_begin)];
        y[i] = sum;
    }
    for (int i = 0; i < npts; i++) x[i + x_begin] = y[i];
    zero_double_beg_end(x, 0, nh);
    zero_double_beg_end(x, npts - nh + 0, npts);
}

// ------------------------------------------------------------------
// flat1b (decoderpi4.cpp:1037)
// ------------------------------------------------------------------
void Pi4Decoder::flat1b(double *psavg, int nsmo, double (*s2_)[1260], int nh, int nsteps)
{
    double x[8192];
    double *temp = new double[nsmo];
    int ia = nsmo / 2 + 1;
    int ib = nh - nsmo / 2 - 1;
    for (int i = ia; i < ib; i++) {
        for (int z = 0; z < nsmo; z++)
            temp[z] = psavg[(i - nsmo / 2) + z];
        x[i] = pctile_shell50(temp, nsmo);
    }
    delete[] temp;
    for (int i = 0; i < ia; i++) x[i] = x[ia];
    for (int i = ib; i < nh; i++) x[i] = x[ib - 1];
    for (int i = 0; i < nh; i++) {
        double div = x[i];
        if (div == 0.0) div = 1.0;
        psavg[i] = psavg[i] / div;
        for (int j = 0; j < nsteps; j++)
            s2_[j][i] = s2_[j][i] / div;
    }
}

// ------------------------------------------------------------------
// pspi4 (decoderpi4.cpp:1072) — 2000-pt r2c spectrum, fac=1/nfft
// ------------------------------------------------------------------
void Pi4Decoder::pspi4(const double *dat, int beg, int nfft, double *s)
{
    const int NMAX = N_SYMMAX + 50;
    double dat2[NMAX + 10];
    std::vector<std::complex<double>> c(nfft / 2 + 1);

    int nh = nfft / 2;
    for (int i = 0; i < nh; i++) dat2[i] = dat[i + beg] / 128.0;
    for (int i = nh; i < nfft; i++) dat2[i] = 0.0;

    f2a_r2c(dat2, nfft, c.data());
    double fac = 1.0 / (double)nfft;
    for (int i = 0; i < nh; i++)
        s[i] = fac * ps_hv(c[i]);
}

// ------------------------------------------------------------------
// slope (decoderjt65.cpp:3112) — detrend + rms-normalize a trace
// ------------------------------------------------------------------
void Pi4Decoder::slope(double *y, int beg, int npts, double xpk)
{
    double sumw = 0.0, sumx = 0.0, sumy = 0.0, sumx2 = 0.0, sumxy = 0.0, sumy2 = 0.0;
    for (int i = 0; i < npts; i++) {
        if (fabs(i - xpk) > 4.0) {
            sumw = sumw + 1.0;
            double x = i;
            sumx = sumx + x;
            sumy = sumy + y[i + beg];
            sumx2 = sumx2 + x * x;
            sumxy = sumxy + x * y[i + beg];
            sumy2 = sumy2 + y[i + beg] * y[i + beg];
        }
    }
    double delta = sumw * sumx2 - sumx * sumx;
    if (delta == 0.0) delta = 1.0;
    double a = (sumx2 * sumy - sumx * sumxy) / delta;
    double b = (sumw * sumxy - sumx * sumy) / delta;
    double sq = 0.0;
    for (int i = 0; i < npts; i++) {
        y[i + beg] = y[i + beg] - (a + b * (double)i);
        if (fabs(i - xpk) > 2.0) sq = sq + y[i + beg] * y[i + beg];
    }
    double divid = (sumw - 2.0);
    if (divid == 0.0) divid = 1.0;
    double rms = sqrt(sq / divid);
    if (rms == 0.0) rms = 1.0;
    for (int i = 0; i < npts; i++)
        y[i + beg] = (y[i + beg] / rms);
}

// ------------------------------------------------------------------
// syncpi4 (decoderpi4.cpp:1096)
// ------------------------------------------------------------------
void Pi4Decoder::syncpi4(const double *dat, int jz, int ntol, int NFreeze, int MouseDF,
                         int mode, int mode4, double &dtx, double &dfx, double &snrx,
                         double &snrsync, double *ccfblue, double *ccfred1,
                         double &flip, double &width)
{
    const int NFFTMAX = N_SYMMAX; // 2000
    int nsym = G_NSYM;            // 146
    const int NHMAX = NFFTMAX / 2; // 1000
    int NSMAX = 770;

    double ccred_p[900 + 40];
    double *ccred = &ccred_p[450 + 20];

    double psavg[NHMAX];
    double(*s2_)[1260] = new double[NSMAX][1260];

    int nfft = NFFTMAX;
    int nh = nfft / 2;
    int nq = nfft / 4; // 500
    int nsteps = jz / nq - 0;
    double df = 0.5 * DEC_SAMPLE_RATE / 2048.0;
    int lagpk0 = 0;
    int lagpk = 0;
    double ccf0 = 0.0;

    zero_double_beg_end(psavg, 0, nh);
    if (mode == -999) width = 0.0;
    for (int j = 0; j < nsteps; j++) {
        int k = (j - 0) * nq + 0;
        pspi4(dat, k, nfft, s2_[j]);
        for (int i = 0; i < nh; i++)
            psavg[i] = psavg[i] + s2_[j][i];
    }

    int nsmo = fmin_i(10 * mode4, 150);
    flat1b(psavg, nsmo, s2_, nh, nsteps);

    if (mode4 >= 9) {
        double tmp[NHMAX];
        smo_pi4(psavg, 0, nh, tmp, (mode4 / 4));
    }

    int i0 = 132;

    double famin = 200.0 + 3.0 * (double)mode4 * df;
    double fbmax = 2700.0 - 3.0 * (double)mode4 * df;

    double fa = famin;
    double fb = fbmax;
    if (NFreeze == 1) {
        fa = fmax_(famin, tx_nfqsopi4 + MouseDF - ntol);
        fb = fmin_(fbmax, tx_nfqsopi4 + MouseDF + ntol);
    } else {
        fa = fmax_(famin, tx_nfqsopi4 + MouseDF - 600);
        fb = fmin_(fbmax, tx_nfqsopi4 + MouseDF + 600);
    }

    int ia = fa / df - 3.0 * (double)mode4;
    int ib = fb / df - 3.0 * (double)mode4;

    i0 = int(tx_nfqsopi4 / df);
    int irange = 450;
    if (ia - i0 < -irange) ia = i0 - irange;
    if (ib - i0 > irange) ib = i0 + irange;

    int lag1 = -5;
    int lag2 = 79;
    double syncbest = -1.e30;
    zero_double_beg_end(ccred, -460, 460);
    int jmax = -1000;
    int jmin = 1000;
    int ipk = 0;

    int kz = mode4 / 2;

    for (int i = ia + kz; i < ib - kz; i++) {
        xcorpi4(s2_, i, nsteps, nsym, lag1, lag2, mode4, ccfblue, ccf0, lagpk0, flip);
        int j = i - i0 + 3 * mode4;
        if (j >= -372 && j <= 372) {
            ccred[j] = ccf0;
            jmax = fmax_i(j, jmax);
            jmin = fmin_i(j, jmin);
        }
        slope(ccfblue, lag1, lag2 - lag1 + 0, lagpk0 - lag1 + 0.0);
        double sync = fabs(ccfblue[lagpk0]);
        if (flip < 0) continue;
        if (sync > syncbest) {
            ipk = i;
            lagpk = lagpk0;
            syncbest = sync;
        }
    }

    dfx = ((double)(ipk - i0) + 3.0 * (double)mode4) * df;

    double ccfmax = 0.0;
    xcorpi4(s2_, ipk, nsteps, nsym, lag1, lag2, mode4, ccfblue, ccfmax, lagpk, flip);
    double xlag = lagpk;

    if (lagpk > lag1 && lagpk < lag2) {
        double dx2 = peakup_(ccfblue[lagpk - 1], ccfmax, ccfblue[lagpk + 1]);
        xlag = lagpk + dx2;
    }
    slope(ccfblue, lag1, lag2 - lag1 + 0, xlag - lag1 + 0.0);
    double sq = 0.0, nsq = 0.0;
    for (int lag = lag1; lag < lag2; lag++) {
        if (fabs(lag - xlag) > 2.0) {
            sq += ccfblue[lag] * ccfblue[lag];
            nsq = nsq + 1.0;
        }
    }
    if (nsq == 0.0) nsq = 1.0;
    double rms = sqrt(sq / nsq);
    if (rms == 0.0) rms = 1.0;
    snrsync = fmax_(0.0, db_(fabs(ccfblue[lagpk] / rms - 1.0)) - 4.5);

    double snrx1 = fabs(ccfblue[lagpk] / rms - 1.0) - 30.0;
    double snrx2 = db_(snrsync) - 26.0;
    if (snrx1 < snrx2)
        snrx = snrx2;
    else
        snrx = snrx1;

    double dt = 2.0 / DEC_SAMPLE_RATE;
    double istart = xlag * (double)nq;
    dtx = istart * dt;

    zero_double_beg_end(ccfred1, -230, 230);
    jmin = fmax_i(jmin, -224);
    jmax = fmin_i(jmax, 224);
    for (int i = jmin; i < jmax; i++)
        ccfred1[i] = ccred[i];

    int ipk1 = maxloc_da_beg_to_end(ccfred1, -224, 224);
    double ns = 0.0, s = 0.0;
    double iw = fmin_((double)mode4, (double)(ib - ia) / 4);
    for (int i = jmin; i < jmax; i++) {
        if (fabs(i - ipk1) > iw) {
            s = s + ccfred1[i];
            ns = ns + 1.0;
        }
    }
    double base = s / ns;
    for (int i = -230; i < 230; i++)
        ccfred1[i] = ccfred1[i] - base;

    double ccf10 = 0.5 * maxval_da_beg_to_end(ccfred1, -224, 224);
    int i2 = 0;
    for (i2 = ipk1; i2 >= jmin; i2--) {
        if (ccfred1[i2] <= ccf10) break;
    }
    int i1 = i2;
    for (i2 = ipk1; i2 < jmax; i2++) {
        if (ccfred1[i2] <= ccf10) break;
    }
    width = ((i2 - i1) / 4.0) * df - 2.197265;

    delete[] s2_;
}

// ------------------------------------------------------------------
// avgpi4 (decoderpi4.cpp:1369) — multi-period soft averaging (no Qt emit)
// ------------------------------------------------------------------
void Pi4Decoder::avgpi4(int nutc, double snrsync, double dtxx, double flip,
                        double nfreq, int ntol, std::string &avemsg, int &nfanoave)
{
    double sym_[207];
    int ncount = 0;

    if (first_avgpi4) {
        for (int i = 0; i < MAXAVE_PI4; i++) {
            iutc_pi4[i] = -1;
            nfsave_pi4[i] = 0.0;
        }
        dtdiff_pi4 = 0.2;
        first_avgpi4 = false;
        nsave_pi4 = 0;
    }

    for (int i = 0; i < MAXAVE_PI4; i++) {
        if (iutc_pi4[i] < 0) break;
        if (nutc == iutc_pi4[i] && fabs(nfreq - nfsave_pi4[i]) <= ntol) goto c10;
    }

    if (iutc_pi4[nsave_pi4] < 0)
        count_saved_++;

    iutc_pi4[nsave_pi4] = nutc;
    syncsave_pi4[nsave_pi4] = snrsync;
    dtsave_pi4[nsave_pi4] = dtxx;
    nfsave_pi4[nsave_pi4] = nfreq;
    flipsave_pi4[nsave_pi4] = flip;

    for (int j = 0; j < G_NSYM; j++)
        ppsave_pi4_[nsave_pi4][j] = rsymbol_pi4_[j];

    nsave_pi4++;

c10:
    for (int j = 0; j < G_NSYM; j++)
        sym_[j] = 0.0;

    double syncsum = 0.0, dtsum = 0.0, nfsum = 0.0;
    int nsum = 0;

    for (int i = 0; i < MAXAVE_PI4; i++) {
        if (iutc_pi4[i] < 0) continue;
        if (fabs(dtxx - dtsave_pi4[i]) > dtdiff_pi4) continue;
        if (fabs(nfreq - nfsave_pi4[i]) > ntol) continue;
        if (flip != flipsave_pi4[i]) continue;

        for (int x = 0; x < G_NSYM; x++)
            sym_[x] = sym_[x] + ppsave_pi4_[i][x];

        syncsum = syncsum + syncsave_pi4[i];
        dtsum = dtsum + dtsave_pi4[i];
        nfsum = nfsum + nfsave_pi4[i];
        nsum++;
    }

    if (nsum < 2)
        goto c900;

    count_use_ = nsum;

    if (nsum > 0) {
        for (int x = 0; x < G_NSYM; x++)
            sym_[x] = sym_[x] / (double)nsum;
    }

    extractpi4(sym_, ncount, avemsg);
    nfanoave = 0;
    if (ncount >= 0) {
        nfanoave = nsum;
        goto c900;
    }

c900:
    nsave_pi4 = fmod(nsave_pi4, (double)MAXAVE_PI4);
    return;
}

// ------------------------------------------------------------------
// print_msgpi4 -> result struct (Qt signal dropped)
// ------------------------------------------------------------------
void Pi4Decoder::print_msgpi4(int nsync, int nsnr, double dtx, int df, double width,
                              const std::string &decoded, const std::string &csync,
                              const std::string &cflags, int nfreq)
{
    DecodeResult r;
    r.nsync = nsync;
    r.snr = nsnr;
    r.dt = dtx;
    r.df = df;
    r.width = width;
    // RemBegEndWSpaces = trim
    size_t b = decoded.find_first_not_of(" \t");
    size_t e = decoded.find_last_not_of(" \t");
    r.message = (b == std::string::npos) ? std::string() : decoded.substr(b, e - b + 1);
    r.sync = csync;
    r.flag = cflags;
    r.freq = nfreq;
    if (results_) results_->push_back(r);
}

// ------------------------------------------------------------------
// mshvpi4 (decoderpi4.cpp:1531)
// ------------------------------------------------------------------
void Pi4Decoder::mshvpi4(const double *dat, int npts, int nutc, int minsync, int ntol,
                         int mode4, double nfqso, int ndepth)
{
    double ccfblue_p[545 + 40];
    double *ccfblue = &ccfblue_p[5 + 10];
    double ccred_p[448 + 40];
    double *ccred = &ccred_p[224 + 10];
    double dtx, dfx, snrx, snrsync, flip, width = 0.0;
    std::string decoded;
    std::string csync;
    bool prtavg;
    int nfanoave = 0;

    zero_double_beg_end(ccfblue, -10, 550);

    if (first_pi4) {
        nsave_pi4 = 0;
        first_pi4 = false;
        clearave_pi4 = true;
    }
    double syncmin = 1.0 + minsync;
    if (clearave_pi4) {
        clearave_pi4 = false;
        nsave_pi4 = 0;
        for (int i = 0; i < MAXAVE_PI4; i++) {
            iutc_pi4[i] = -1;
            nfsave_pi4[i] = 0.0;
            dtsave_pi4[i] = 0.0;
            syncsave_pi4[i] = 0.0;
            for (int z = 0; z < G_NSYM; z++) {
                if (i == 0) rsymbol_pi4_[z] = 0.0;
                ppsave_pi4_[i][z] = 0.0;
            }
        }
        count_use_ = 0;
        count_saved_ = 0;
    }

    int MouseDF = int(nfqso + 8.142857 * mode4 - tx_nfqsopi4);

    syncpi4(dat, npts, ntol, 1, MouseDF, 4, mode4, dtx, dfx, snrx, snrsync,
            ccfblue, ccred, flip, width);

    double sync = snrsync;
    double dtxz = dtx - 0.0;
    double nfreqz = dfx + tx_nfqsopi4 - 8.142857 * mode4;
    double nfreq = 0.0;

    int nfano = 0;
    std::string cflags = "";
    csync = "*";

    if (flip < 0.0) csync = "#";
    decoded = "";

    int nsnr = int(snrx);
    if (nsnr < -30) nsnr = -30;

    if (sync < syncmin) {
        csync = "$";
        print_msgpi4((int)sync, nsnr, dtxz - 3.0, (nfreqz - tx_nfqsopi4), width,
                     decoded, csync, cflags, (int)nfreqz);
        goto c990;
    }

    prtavg = false;

    for (int idt = -10; idt <= 10; idt++) {
        dtx = dtxz + 0.001666666666 * (double)idt;
        nfreq = nfreqz;

        decodepi4(dat, npts, dtx, nfreq, mode4, decoded, nfano);

        if (nfano > 0) {
            cflags = "Nor";
            print_msgpi4((int)sync, nsnr, dtx - 3.0, (nfreq - tx_nfqsopi4), width,
                         decoded, csync, cflags, (int)nfreq);
            nsave_pi4 = 0;
            goto c990;
        }
        if (idt != 0) continue;

        if ((ndepth & 16) == 16 && !prtavg && nfano != -1) {
            std::string avemsg;
            if (nutc != nutc0_pi4 || fabs(nfreq - nfreq0_pi4) > ntol) {
                nutc0_pi4 = nutc;
                nfreq0_pi4 = nfreq;
                avgpi4(nutc, sync, dtx, flip, nfreq, ntol, avemsg, nfanoave);
            }
            if (nfanoave > 0) {
                cflags = "Avg";
                csync = "**";
                print_msgpi4((int)sync, nsnr, dtx - 3.0, (nfreq - tx_nfqsopi4), width,
                             avemsg, csync, cflags, (int)nfreq);
                prtavg = true;
                continue;
            }
        }
    }
    if (nfano != -1 && decoded.empty() && !prtavg) {
        cflags = "Nor";
        csync = "#";
        decoded = "?";
        print_msgpi4((int)sync, nsnr, dtxz - 3.0, (int)(nfreq - tx_nfqsopi4), width,
                     decoded, csync, cflags, (int)nfreq);
    }

c990:
    return;
}

// ------------------------------------------------------------------
// lpf1 (decoderpi4.cpp:1733) — FFT brick-wall 12k->6k decimation.
// NFFT1=64*FS (forward, manual 1/N), zero bins >= NFFT2/2,
// NFFT2=32*FS inverse c2r (unnormalized), output * 0.01.
// ------------------------------------------------------------------
void Pi4Decoder::lpf1(const double *dd, int jz, double *dat, int &jz2)
{
    int NFFT1 = 64 * DEC_SAMPLE_RATE;  // 768000
    int NFFT2 = 32 * DEC_SAMPLE_RATE;  // 384000

    std::vector<double> x(NFFT1 + 1024);
    std::vector<std::complex<double>> cx(NFFT1 / 2 + 1 + 8);

    double fac = 1.0 / double(NFFT1);
    for (int i = 0; i < jz; i++) x[i] = fac * dd[i];
    for (int i = jz; i < NFFT1; i++) x[i] = 0.0;

    f2a_r2c(x.data(), NFFT1, cx.data());
    for (int i = NFFT2 / 2; i < NFFT1 / 2; i++)
        cx[i] = std::complex<double>(0.0, 0.0);

    f2a_c2r(cx.data(), NFFT2, x.data());
    jz2 = jz / 2;

    for (int i = 0; i < jz2; i++)
        dat[i] = x[i] * 0.01;
}

// ------------------------------------------------------------------
// test hook: extractpi4 on caller-provided soft symbols
// ------------------------------------------------------------------
std::string Pi4Decoder::extractSymbolsForTest(const double *sym146, int *ncount)
{
    int nc = -1;
    std::string msg;
    extractpi4(sym146, nc, msg);
    if (ncount) *ncount = nc;
    return msg;
}

int Pi4Decoder::fanoHardSymbolsForTest(const signed char *sym146, unsigned char *dat10)
{
    getmetpi4();
    int ncycles = 0, ierr = -99;
    fano232(const_cast<signed char *>(sym146), 0, 73, 20000, dat10, ncycles, ierr);
    return ierr;
}

// ------------------------------------------------------------------
// decodePi4 entry (pi4_decode, decoderpi4.cpp:1779)
// ------------------------------------------------------------------
std::vector<DecodeResult> Pi4Decoder::decodePi4(const double *dd, int jz, int nutc,
                                                int minsync, int ntol, int mode4,
                                                double nfqso, int ndepth)
{
    std::vector<DecodeResult> out;
    results_ = &out;

    int jz2 = 0;
    std::vector<double> dat(366000);

    // max_samp = 33.0*DEC_SAMPLE_RATE (2.16 +3s)
    int max_samp = 33.0 * DEC_SAMPLE_RATE;
    jz = fmin_i(max_samp, jz);

    lpf1(dd, jz, dat.data(), jz2);

    mshvpi4(dat.data(), jz2, nutc, minsync, ntol, mode4, nfqso, ndepth);

    results_ = nullptr;
    return out;
}

} // namespace pi4
