/* The algorithms, source code, look-and-feel of WSJT-X and related
 * programs, and protocol specifications for the modes FSK441, FT8, JT4,
 * JT6M, JT9, JT65, JTMS, QRA64, ISCAT, MSK144, are Copyright © 2001-2017
 * by one or more of the following authors: Joseph Taylor, K1JT; Bill
 * Somerville, G4WJS; Steven Franke, K9AN; Nico Palermo, IV3NWV; Greg Beam,
 * KI7MT; Michael Black, W9MDB; Edson Pereira, PY2SDR; Philip Karn, KA9Q;
 * and other members of the WSJT Development Group.
 *
 * MSHV FSK Decoder
 * Rewritten into C++ and modified by Hrisimir Hristov, LZ2HV 2015-2017
 * May be used under the terms of the GNU General Public License (GPL)
 *
 * Portions derived from MSHV, Copyright © 2015-2025 Hrisimir Hristov,
 * LZ2HV, https://github.com/LZ2HV/MSHV, GPL-3.0.
 * Adapted for WS by the WS team 2026.
 */

#include "fsk441.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <complex>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <string>
#include <vector>

#include <fftw3.h>

namespace fsk441
{
  namespace
  {
    using cplx = std::complex<double>;

    constexpr double kFs = sample_rate;
    constexpr double kTwoPi = 6.283185307179586;

    // MSHV SetDecode scales its 24-bit integer input by 0.000390625
    // (= 1/2560), i.e. a full-scale 16-bit sample becomes 3276.8. We take
    // +-1.0 float, so multiply by 3276.8 to land in the same working units.
    constexpr double kMshvScale = 3276.8;

    // MSHV lookup_FSK441_TXRX: ASCII code (0..91) -> 6-bit symbol triple.
    constexpr int kLookupTx[92] =
      {
        13, 15, 17, 46, 47, 45, 44, 12, 11, 14,
        1,  2,  3,  4,  5,  6,  7,  8,  9, 10,
        16, 48, 18, 19, 20, 21, 22, 23, 24, 25,
        26, 27, 15, 47, 30, 14, 16, 42, 46, 35,
        36, 37, 21,  0, 11, 41, 10, 13, 43,  1,
        2,  3,  4,  5,  6,  7,  8,  9, 49, 56,
        52, 55, 54, 12, 63, 17, 18, 19, 20, 44,
        22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
        32, 33, 34, 35, 36, 37, 38, 39, 40, 41,
        45, 63
      };

    inline double ps (cplx const& z) { return z.real () * z.real () + z.imag () * z.imag (); }

    // PomAll::db
    double db (double x)
    {
      double d = -99.0;
      if (x > 1.259e-10)
        {
          if (x < 0.000001) x = 0.000001;
          d = 10.0 * std::log10 (x);
        }
      return d;
    }

    // PomAll::peakup: parabolic interpolation of a 3-point peak
    double peakup (double ym, double y0, double yp)
    {
      double b = (yp - ym) / 2.0;
      double c = (yp + ym - 2.0 * y0) / 2.0;
      if (c == 0.0) c = 0.0000001;
      return -b / (2.0 * c);
    }

    // pctile (Fortran pctile.f / MSHV pctile): npct-th percentile of x[0..n)
    // MSHV sorts with SLATEC ssort (kflag=1, ascending); std::sort gives the
    // same order of values.
    double pctile (double const* x, int n, double npct)
    {
      std::vector<double> tmp (x, x + n);
      std::sort (tmp.begin (), tmp.end ());
      int j = static_cast<int> (n * 0.01 * npct);
      if (j < 0) j = 0;
      if (j > n - 1) j = n - 1;
      return tmp[j];
    }

    // indexx: ascending index sort (MSHV uses ssort kflag=2 carrying the
    // index array along; a stable sort on the values is equivalent up to
    // the ordering of exactly equal values).
    std::vector<int> indexx (std::vector<double> const& arr)
    {
      std::vector<int> indx (arr.size ());
      std::iota (indx.begin (), indx.end (), 0);
      std::stable_sort (indx.begin (), indx.end (),
                        [&arr] (int a, int b) { return arr[a] < arr[b]; });
      return indx;
    }

    //
    // FFTW3 single-precision wrapper with a per-call plan cache. The WS
    // build only links fftw3f, so the transforms run in float while all
    // accumulation stays in double (MSHV uses fftw3 double throughout).
    //
    std::mutex& planner_mutex ()
    {
      static std::mutex m;
      return m;
    }

    class Fft
    {
    public:
      Fft () = default;
      Fft (Fft const&) = delete;
      Fft& operator = (Fft const&) = delete;

      ~Fft ()
      {
        std::lock_guard<std::mutex> lock {planner_mutex ()};
        for (auto& r : r2c_) {
          fftwf_destroy_plan (r.second.plan);
          fftwf_free (r.second.in);
          fftwf_free (r.second.out);
        }
        for (auto& c : c2c_) {
          fftwf_destroy_plan (c.second.plan);
          fftwf_free (c.second.buf);
        }
      }

      // Real-to-complex forward transform, out[0..nfft/2] (MSHV xfft()).
      void r2c (double const* x, int nfft, cplx* out)
      {
        auto& p = r2c_plan (nfft);
        for (int i = 0; i < nfft; ++i) p.in[i] = static_cast<float> (x[i]);
        fftwf_execute (p.plan);
        for (int i = 0; i <= nfft / 2; ++i) out[i] = cplx (p.out[i][0], p.out[i][1]);
      }

      // In-place complex transform, sign -1 forward / +1 backward, unnormalised
      // (MSHV four2a_c2c()).
      void c2c (cplx* a, int nfft, int sign)
      {
        auto& p = c2c_plan (nfft, sign);
        for (int i = 0; i < nfft; ++i) {
          p.buf[i][0] = static_cast<float> (a[i].real ());
          p.buf[i][1] = static_cast<float> (a[i].imag ());
        }
        fftwf_execute (p.plan);
        for (int i = 0; i < nfft; ++i) a[i] = cplx (p.buf[i][0], p.buf[i][1]);
      }

    private:
      struct R2c { fftwf_plan plan; float* in; fftwf_complex* out; };
      struct C2c { fftwf_plan plan; fftwf_complex* buf; };

      R2c& r2c_plan (int nfft)
      {
        auto it = r2c_.find (nfft);
        if (it != r2c_.end ()) return it->second;
        std::lock_guard<std::mutex> lock {planner_mutex ()};
        R2c p;
        p.in = static_cast<float*> (fftwf_malloc (sizeof (float) * nfft));
        p.out = static_cast<fftwf_complex*> (fftwf_malloc (sizeof (fftwf_complex) * (nfft / 2 + 1)));
        p.plan = fftwf_plan_dft_r2c_1d (nfft, p.in, p.out, FFTW_ESTIMATE);
        return r2c_.emplace (nfft, p).first->second;
      }

      C2c& c2c_plan (int nfft, int sign)
      {
        auto key = std::make_pair (nfft, sign);
        auto it = c2c_.find (key);
        if (it != c2c_.end ()) return it->second;
        std::lock_guard<std::mutex> lock {planner_mutex ()};
        C2c p;
        p.buf = static_cast<fftwf_complex*> (fftwf_malloc (sizeof (fftwf_complex) * nfft));
        p.plan = fftwf_plan_dft_1d (nfft, p.buf, p.buf, sign < 0 ? FFTW_FORWARD : FFTW_BACKWARD, FFTW_ESTIMATE);
        return c2c_.emplace (key, p).first->second;
      }

      std::map<int, R2c> r2c_;
      std::map<std::pair<int, int>, C2c> c2c_;
    };

    //
    // Ping detection
    //

    // smooth.f: 3-point [0.25 0.5 0.25] smoothing in place
    void smooth (std::vector<double>& x)
    {
      int nz = static_cast<int> (x.size ());
      double x0 = x[0];
      for (int i = 1; i < nz - 1; ++i)
        {
          double x1 = x[i];
          x[i] = 0.5 * x[i] + 0.25 * (x0 + x[i + 1]);
          x0 = x1;
        }
    }

    // How cleanly a decoded window repeats itself, 0..1. FSK441 has no FEC:
    // the sender repeats the message for the whole period, so a clean decode
    // is the same text again one message length later, while noise, a keying
    // transient or the junction between two messages is not. The best match
    // ratio over all plausible message lengths is a cheap, honest quality.
    double repetition_quality (std::string const& s)
    {
      int const n = static_cast<int> (s.size ());
      double best = 0.0;
      for (int p = 4; p <= n / 2; ++p)
        {
          int matches = 0, tries = 0;
          for (int i = 0; i + p < n; ++i)
            {
              ++tries;
              if (s[i] == s[i + p]) ++matches;
            }
          if (tries >= 6) best = std::max (best, static_cast<double> (matches) / tries);
        }
      return best;
    }

    // Whether two windows carry the same message: word overlap (Jaccard),
    // ignoring the first and last word, which the window edges cut in half.
    double text_similarity (std::string const& x, std::string const& y)
    {
      auto words = [] (std::string const& s)
        {
          std::vector<std::string> w;
          std::string cur;
          for (char c : s)
            {
              if (c == ' ') { if (!cur.empty ()) w.push_back (cur); cur.clear (); }
              else cur += c;
            }
          if (!cur.empty ()) w.push_back (cur);
          if (w.size () > 2) w = std::vector<std::string> (w.begin () + 1, w.end () - 1);
          std::sort (w.begin (), w.end ());
          w.erase (std::unique (w.begin (), w.end ()), w.end ());
          return w;
        };
      auto const a = words (x), b = words (y);
      if (a.empty () || b.empty ()) return 0.0;
      std::vector<std::string> both;
      std::set_intersection (a.begin (), a.end (), b.begin (), b.end (), std::back_inserter (both));
      return static_cast<double> (both.size ()) / (a.size () + b.size () - both.size ());
    }

    struct Ping { double tstart; double width; double peak; };

    // ping.f: find pings in the dB time series s[]
    std::vector<Ping> ping (std::vector<double> const& s, double dtbuf, int slim, double wmin)
    {
      std::vector<Ping> pings;
      int nz = static_cast<int> (s.size ());
      double peak = 0.0;
      bool inside = false;
      double snrlim = std::pow (10.0, 0.1 * slim) - 1.0;
      double sdown = 10.0 * std::log10 (0.25 * snrlim + 1.0);
      int i0 = 0;
      double tstart = 0.0;

      for (int i = 1; i < nz; ++i)
        {
          if (s[i] >= static_cast<double> (slim) && !inside)
            {
              i0 = i;
              tstart = i0 * dtbuf;
              inside = true;
              peak = 0.0;
            }
          if (inside && s[i] > peak) peak = s[i];
          if (inside && (s[i] < sdown || i == nz - 1))
            {
              if (i > i0)
                {
                  if (dtbuf * (i - i0) >= wmin && pings.size () < 100)
                    {
                      pings.push_back ({tstart, dtbuf * (i - i0), peak});
                    }
                  inside = false;
                  peak = 0.0;
                }
            }
        }
      return pings;
    }

    //
    // Spectral helpers
    //

    // analytic.f (MSHV analytic()): analytic signal via FFT; s[] receives
    // the power spectrum of the first nfft/2 bins.
    void analytic (double const* d, int begin, int npts, int nfft, std::vector<double>& s,
                   std::vector<cplx>& c, Fft& fft)
    {
      int nh = nfft / 2;
      double fac = 2.0 / nfft;
      c.assign (nfft, cplx {});
      for (int i = 0; i < npts; ++i) c[i] = fac * d[begin + i];
      fft.c2c (c.data (), nfft, -1);
      s.resize (nh);
      for (int x = 0; x < nh; ++x) s[x] = ps (c[x]);
      c[0] = 0.5 * c[0];
      for (int y = nh + 1; y < nfft; ++y) c[y] = cplx {};
      fft.c2c (c.data (), nfft, 1);
    }

    // tweak1.f: mix a complex signal by f0 Hz, in place
    void tweak1 (cplx* ca, int jz, double f0)
    {
      cplx w {1.0, 0.0};
      double dphi = kTwoPi * f0 / kFs;
      cplx wstep {std::cos (dphi), std::sin (dphi)};
      for (int i = 0; i < jz; ++i)
        {
          w = w * wstep;
          ca[i] = w * ca[i];
        }
    }

    // smo.f as transcribed by MSHV: boxcar over x[i-nh..i+nh-1] (MSHV's loop
    // stops one short of the Fortran's +nh; kept because MSHV's thresholds
    // were tuned with it), scaled by 1/nadd; nh samples zeroed at each end.
    void smo (double* x, int npts, int nadd)
    {
      int nh = nadd / 2;
      std::vector<double> y (npts, 0.0);
      for (int i = 1 + nh; i < npts - nh; ++i)
        {
          double sum = 0.0;
          for (int j = -nh; j < nh; ++j) sum += x[i + j];
          y[i] = sum;
        }
      for (int i = 0; i < nh && i < npts; ++i) y[i] = 0.0;
      for (int i = std::max (0, npts - nh); i < npts; ++i) y[i] = 0.0;
      double fac = 1.0 / nadd;
      for (int i = 0; i < npts; ++i) x[i] = fac * y[i];
    }

    // spec441.f: average 256-point spectrum over a ping, returns peak frequency
    double spec441 (double const* dat, int begin, int jz, double* s /* [128] */, Fft& fft)
    {
      constexpr int NFFT = 256;
      constexpr int NH = NFFT / 2;
      cplx c[NH + 1];
      double f0 = 0.0;
      std::fill (s, s + NH, 0.0);

      int nz = jz / NFFT;
      for (int n = 0; n < nz; ++n)
        {
          fft.r2c (dat + begin + n * NFFT, NFFT, c);
          for (int i = 0; i < NH; ++i) s[i] += ps (c[i]);
        }

      double smax = 0.0;
      double df = kFs / NFFT;
      double fac = 1.0 / (100.0 * NFFT * nz);
      for (int i = 0; i < NH; ++i)
        {
          s[i] = fac * s[i];
          if (s[i] > smax)
            {
              smax = s[i];
              f0 = i * df;
            }
        }
      return f0;
    }

    // spec2d.f (MSHV spec2d()): 2-D spectrogram of the whole buffer; we keep
    // only what the decoder consumes: the four bandpass-flattening factors
    // a[0..3] (MSHV a1_..a4_) and the "any signal at all" test on sigma.
    //
    // MSHV hard-codes the flattening bins to multiples of 441 Hz for both
    // modes; here they follow the mode's tone set (FSK315: 945/1260/1575/1890).
    // For FSK441 the bins are identical to MSHV's.
    bool spec2d (double const* data, int jz, Mode mode, double a[4], Fft& fft)
    {
      constexpr int NFFT = 256;
      constexpr int NH = NFFT / 2;
      constexpr int NQ = NFFT / 4;
      constexpr int nstep = 221;
      constexpr int bins = 5;
      double df = kFs / NFFT;

      a[0] = a[1] = a[2] = a[3] = 1.0;
      if (jz < NFFT) return false;
      // MSHV uses nz = jz/nstep and reads past the end of the last frame;
      // clamp so every 256-sample frame lies inside the buffer.
      int nz = (jz - NFFT) / nstep + 1;

      std::vector<double> s2 (static_cast<size_t> (nz) * NQ);
      std::vector<double> s (nz);
      cplx c[NH + 1];
      for (int n = 0; n < nz; ++n)
        {
          fft.r2c (data + n * nstep, NFFT, c);
          double sum = 0.0;
          for (int i = 0; i < NQ; ++i)
            {
              double p = ps (c[bins + i]);
              s2[static_cast<size_t> (n) * NQ + i] = p;
              sum += p;
            }
          s[n] = sum / NQ;
        }

      // Average spectrum from the weakest 25% of time slices
      auto indx = indexx (s);
      double ps2[NQ + bins + 4] = {0.0};
      for (int j = 0; j < nz / 4; ++j)
        {
          int k = indx[j];
          for (int i = 0; i < NQ; ++i) ps2[i + bins] += s2[static_cast<size_t> (k) * NQ + i];
        }
      ps2[0] = ps2[4];
      ps2[1] = ps2[4];
      ps2[2] = ps2[4];
      ps2[3] = ps2[4];

      double sum = 0.0;
      for (int i = bins; i < 59; ++i) sum += ps2[i];
      if (sum == 0.0) return false; // MSHV: sigma = -999

      // Smoothed spectrum without local peaks
      double psavg[NQ] = {0.0};
      for (int i = 3; i < NQ; ++i)
        {
          double w1[7];
          sum = 0.0;
          for (int k = 0; k < 7; ++k)
            {
              w1[k] = ps2[i + k - 3];
              sum += w1[k];
            }
          double ave = sum / 7.0;
          if (i >= 13 && i <= 58)
            {
              double w2[7];
              std::copy (w1, w1 + 7, w2);
              std::sort (w2, w2 + 7);
              ave = 0.25 * (w2[0] + w2[1] + w2[2] + w2[3]);
            }
          psavg[i] = ave;
        }

      // Scale factors for flattening the spectra of pings
      int b0 = static_cast<int> (tone_hz (mode, 0) / df);
      double p0 = psavg[b0];
      a[0] = 1.0;
      for (int k = 1; k < 4; ++k)
        {
          int bk = static_cast<int> (tone_hz (mode, k) / df);
          a[k] = psavg[bk] > 0.0 ? p0 / psavg[bk] : 1.0;
        }
      double afac = 4.0 / (a[0] + a[1] + a[2] + a[3]);
      for (int k = 0; k < 4; ++k) a[k] *= afac;
      return true;
    }

    //
    // Symbol detection and message extraction
    //

    // detect.f: power at tone frequency f, integrated over NSPD samples,
    // 1-sample steps
    void detect (double const* data, int begin, int npts, double f, std::vector<double>& y, int NSPD)
    {
      std::vector<cplx> c (npts);
      double dpha = kTwoPi * f / kFs;
      for (int i = 0; i < npts; ++i)
        {
          c[i] = data[begin + i] * cplx (std::cos (dpha * i), -std::sin (dpha * i));
        }
      y.assign (npts, 0.0);
      cplx csum {};
      for (int i = 0; i < NSPD && i < npts; ++i) csum += c[i];
      y[0] = ps (csum);
      for (int i = 1; i < npts - (NSPD - 1); ++i)
        {
          csum = csum - c[i - 1] + c[i + NSPD - 1];
          y[i] = ps (csum);
        }
    }

    // sync441.f: find the symbol phase (0..NSPD-1) from the four detected
    // tone channels
    int sync (std::vector<double> const& y1, std::vector<double> const& y2,
              std::vector<double> const& y3, std::vector<double> const& y4, int npts, int NSPD)
    {
      std::vector<double> zf (NSPD, 0.0);
      for (int i = 0; i < npts; ++i)
        {
          double a1 = std::max ({y1[i], y2[i], y3[i], y4[i]}); // largest
          double a2;                                          // second largest
          if (a1 == y1[i]) a2 = std::max ({y2[i], y3[i], y4[i]});
          else if (a1 == y2[i]) a2 = std::max ({y1[i], y3[i], y4[i]});
          else if (a1 == y3[i]) a2 = std::max ({y1[i], y2[i], y4[i]});
          else a2 = std::max ({y1[i], y2[i], y3[i]});
          zf[i % NSPD] += 1.e-6 * (a1 - a2);
        }

      // Phase of the modulation at the baud rate
      cplx csum {};
      for (int j = 0; j < NSPD; ++j)
        {
          double pha = j * kTwoPi / NSPD;
          csum += zf[j] * cplx (std::cos (pha), -std::sin (pha));
        }
      double pha = -std::atan2 (csum.imag (), csum.real ());
      int jpk = static_cast<int> (NSPD * pha / kTwoPi);
      if (jpk < 0) jpk = jpk + NSPD - 1;
      return jpk;
    }

    // longx.f: find DF from the ping spectrum, detect the four tones,
    // synchronise and decode the message. At most 1 s of data is used.
    std::string longx (double const* dat, int begin, int npts0, double const* ps128, int DFTol,
                       int& msglen, Mode mode, double const a[4], double& noffset)
    {
      constexpr int NMAX = 11025;
      constexpr int NPS = 128;
      static constexpr double wgt[5] = {1.0, 4.0, 6.0, 4.0, 1.0};
      int NSPD = nspd (mode);
      int LTone = ltone (mode);
      int NBaud = baud (mode);
      int npts = std::min (NMAX, npts0);
      double df = kFs / 256.0;
      double smax = 0.0;
      int kpk = 0;
      msglen = 0;
      noffset = 0.0;

      // Frequency offset of this ping from the smoothed 4-tone sum
      int ia = static_cast<int> ((LTone * NBaud - DFTol) / df);
      int ib = static_cast<int> ((LTone * NBaud + DFTol) / df);
      if (ia < 0) ia = 0;
      int npsmo = ib - ia + 1;
      if (npsmo < 1) return std::string {};
      std::vector<double> psmo (npsmo, 0.0);
      for (int i = ia; i <= ib; ++i)
        {
          double sum = 0.0;
          for (int j = 0; j < 4; ++j)
            {
              int m = static_cast<int> ((i * df + j * NBaud) / df);
              if (m - 2 < 0 || m + 2 >= NPS) continue;
              for (int k = -2; k <= 2; ++k) sum += wgt[k + 2] * ps128[m + k];
            }
          int k = i - ia;
          psmo[k] = sum;
          if (sum > smax)
            {
              smax = sum;
              noffset = i * df - LTone * NBaud;
              kpk = k;
            }
        }
      // MSHV: kpk>0 && kpk<19 (its psmo[] is a fixed 20-element array);
      // generalised to "interior point", identical for the 400 Hz tolerance
      if (kpk > 0 && kpk < npsmo - 1)
        {
          double dx = peakup (psmo[kpk - 1], psmo[kpk], psmo[kpk + 1]);
          noffset = static_cast<int> (noffset + dx * df);
        }

      // Square-law detection in each of four filters
      std::vector<double> y1, y2, y3, y4;
      detect (dat, begin, npts, LTone * NBaud + noffset, y1, NSPD);
      detect (dat, begin, npts, (LTone + 1) * NBaud + noffset, y2, NSPD);
      detect (dat, begin, npts, (LTone + 2) * NBaud + noffset, y3, NSPD);
      detect (dat, begin, npts, (LTone + 3) * NBaud + noffset, y4, NSPD);

      // Bandpass correction
      npts = npts - NSPD;
      if (npts < NSPD) return std::string {};
      for (int i = 0; i < npts; ++i)
        {
          y1[i] *= a[0];
          y2[i] *= a[1];
          y3[i] *= a[2];
          y4[i] *= a[3];
        }
      int jpk = sync (y1, y2, y3, y4, npts, NSPD);

      // Decimate by NSPD
      int ndits = npts / NSPD;
      for (int i = 0; i < ndits; ++i)
        {
          y1[i] = y1[jpk + i * NSPD];
          y2[i] = y2[jpk + i * NSPD];
          y3[i] = y3[jpk + i * NSPD];
          y4[i] = y4[jpk + i * NSPD];
        }

      // Find the mod-3 phase that has no tone 3's
      std::vector<int> dit (ndits + 3, 0);
      int n4[3] = {0, 0, 0};
      for (int i = 0; i < ndits; ++i)
        {
          double ymax = std::max ({y1[i], y2[i], y3[i], y4[i]});
          if (y1[i] == ymax) dit[i] = 0;
          if (y2[i] == ymax) dit[i] = 1;
          if (y3[i] == ymax) dit[i] = 2;
          if (y4[i] == ymax)
            {
              dit[i] = 3;
              n4[i % 3] += 1;
            }
        }
      int n4min = std::min ({n4[0], n4[1], n4[2]});
      int jsync = 0;
      if (n4min == n4[0]) jsync = 3;
      if (n4min == n4[1]) jsync = 1;
      if (n4min == n4[2]) jsync = 2;

      // Decode the message
      msglen = std::min (ndits / 3, max_decoded_length);
      std::string msg (msglen, ' ');
      char const* cset = character_set ();
      for (int i = 0; i < msglen; ++i)
        {
          int j = i * 3 + jsync;
          int nc = 16 * dit[j] + 4 * dit[j + 1] + dit[j + 2];
          if (nc >= 0 && nc <= 47) msg[i] = cset[nc];
        }

      // MSHV RemWSpacesInside + RemBegEndWSpaces
      std::string out;
      for (char ch : msg)
        {
          if (ch == ' ' && (out.empty () || out.back () == ' ')) continue;
          out.push_back (ch);
        }
      while (!out.empty () && out.back () == ' ') out.pop_back ();
      return out;
    }

    // gen441.f: complex waveform of a tone sequence (tones 0..3)
    std::vector<cplx> gen441 (std::vector<int> const& tones, Mode mode)
    {
      int NSPD = nspd (mode);
      int LTone = ltone (mode);
      double dt = 1.0 / kFs;
      double df = kFs / NSPD;
      double pha = 0.0;
      std::vector<cplx> cfrag;
      cfrag.reserve (tones.size () * NSPD);
      for (int t : tones)
        {
          double freq = (LTone + t) * df;
          double dpha = kTwoPi * freq * dt;
          for (int i = 0; i < NSPD; ++i)
            {
              pha += dpha;
              cfrag.emplace_back (std::sin (pha), -std::cos (pha));
            }
        }
      return cfrag;
    }

    // chk441.f: confirm an FSK441 ping by its 4-tone spectrum (CCF against
    // the tone comb) and by matching a message fragment (MSHV: the blank
    // character, tones 0,3,3). Returns true if the ping is decodable.
    bool chk441 (double const* dat, int jz, double tstart, double width, int dftolerance, bool pick,
                 Mode mode, std::vector<cplx> const& cfrag, double& dfx, Fft& fft)
    {
      double ccf0 = 3.0;
      double sb0 = 0.75;
      if (pick)
        {
          ccf0 = 2.1;
          sb0 = 0.60;
        }
      int nsam = static_cast<int> (cfrag.size ());
      double dt = 1.0 / kFs;
      int i0 = static_cast<int> ((tstart - 0.02) / dt);
      if (i0 < 0) i0 = 0;
      int npts = static_cast<int> ((width + 0.06) / dt + 1.0);
      npts = std::min (npts, jz - i0);
      npts = std::min (npts, 22050); // max ping length 2 s
      dfx = 0.0;
      if (npts <= nsam) return false;

      double xn = std::log (static_cast<double> (npts)) / std::log (2.0);
      int n = static_cast<int> (xn);
      if (xn - n > 0.001) n++;
      int nfft1 = std::max (1 << n, 4096);
      double df1 = kFs / nfft1;

      std::vector<double> s;
      std::vector<cplx> cdat;
      analytic (dat, i0, npts, nfft1, s, cdat, fft);

      // CCF of the spectrum against the 4-tone comb, +-dftolerance
      int ia = static_cast<int> (dftolerance / df1);
      int ic = std::min (static_cast<int> (220.0 / df1), ia);
      int off = ia + ic + 1;            // ccf index i lives at ccf[i + off]
      std::vector<double> ccf (2 * off + 1, 0.0);
      int nh = nfft1 / 2;
      int tb[4];
      for (int k = 0; k < 4; ++k) tb[k] = static_cast<int> (tone_hz (mode, k) / df1);
      for (int i = -ia; i < ia; ++i)
        {
          double sum = 0.0;
          for (int k = 0; k < 4; ++k)
            {
              int b = i + tb[k];
              if (b >= 0 && b < nh) sum += s[b];
            }
          ccf[i + off] = sum;
        }
      int nadd = 2 * static_cast<int> (5.0 / df1) + 1;
      smo (ccf.data () + (off - ia), 2 * ia + 1, nadd);

      double ccfmax = 0.0;
      int ipk = 0;
      for (int i = -ia; i < ia; ++i)
        {
          if (ccf[i + off] > ccfmax)
            {
              ccfmax = ccf[i + off];
              ipk = i;
              dfx = ipk * df1;
            }
        }
      double base = pctile (ccf.data () + (ipk - ic + off), 2 * ic + 1, 50.0);
      if (base == 0.0) base = 1.0;
      ccfmax = ccfmax / base;
      if (ccfmax < ccf0) return false; // reject non-FSK441 signals

      // Mix to the standard frequency and look for the best match to the fragment
      tweak1 (cdat.data (), npts, -dfx);
      double sbest = 0.0;
      for (int i = 0; i < npts - nsam; ++i)
        {
          cplx z {};
          double a = 0.0;
          for (int j = 0; j < nsam; ++j)
            {
              a += std::abs (cdat[j + i]);
              z += cdat[j + i] * std::conj (cfrag[j]);
            }
          if (a == 0.0) a = 1.0;
          double ss = std::abs (z) / a;
          if (ss > sbest) sbest = ss;
        }
      return sbest >= sb0;
    }

    // A Tx->Rx switching transient (relay, AGC recovery) lasts well under
    // 0.2 s and is broadband. The start-of-period guards below blank at most
    // this much, and nothing at all when the start is an FSK signal.
    constexpr double kTransientMax_s = 0.2;

    // Share of the power in x[0..n) that sits on the four FSK tones, at the
    // best common offset within dftol: about 0.22 for noise or a switching
    // transient, 0.45 for a 20 dB signal. Above kTonalMin the start of the
    // period is a signal -- a ping, or the other station's transmission
    // starting at the period boundary -- and must not be blanked.
    constexpr double kTonalMin = 0.33;
    double tonal_fraction (double const* x, int n, Mode mode, double dftol, Fft& fft)
    {
      constexpr int nfft = 256;
      constexpr int nh = nfft / 2;
      std::vector<double> s (nh + 1, 0.0);
      std::vector<cplx> c (nh + 1);
      for (int i0 = 0; i0 + nfft <= n; i0 += nfft)
        {
          fft.r2c (x + i0, nfft, c.data ());
          for (int k = 0; k <= nh; ++k) s[k] += ps (c[k]);
        }
      double const df = kFs / nfft;
      int const kmin = static_cast<int> (300.0 / df);
      int const kmax = std::min (nh, static_cast<int> (3000.0 / df));
      double total = 0.0;
      for (int k = kmin; k <= kmax; ++k) total += s[k];
      if (total <= 0.0) return 0.0;
      int const nd = static_cast<int> (dftol / df) + 1;
      double best = 0.0;
      for (int d = -nd; d <= nd; ++d)
        {
          double e = 0.0;
          for (int t = 0; t < 4; ++t)
            {
              int const k0 = static_cast<int> (tone_hz (mode, t) / df + 0.5) + d;
              for (int k = k0 - 1; k <= k0 + 1; ++k)
                if (k >= kmin && k <= kmax) e += s[k];
            }
          best = std::max (best, e);
        }
      return best / total;
    }

    bool start_is_tonal (double const* x, int count, Mode mode, double dftol, Fft& fft)
    {
      int const n = std::min (count, static_cast<int> (kTransientMax_s * kFs));
      return tonal_fraction (x, n, mode, dftol, fft) > kTonalMin;
    }

    // dtrim.f: zero any transient at the start of a long record -- at most
    // kTransientMax_s, and not when the start is an FSK signal
    void dtrim (std::vector<double>& dat, Mode mode, double dftol, Fft& fft)
    {
      int count = static_cast<int> (dat.size ());
      int nz = count / 1000;
      if (nz < 1) return;
      double ssq[1000];
      double sumsq = 0.0;
      int k = 0;
      for (int i = 0; i < 1000; ++i)
        {
          double sq = 0.0;
          for (int n = 0; n < nz; ++n)
            {
              double x = dat[k++];
              sq += x * x;
            }
          ssq[i] = sq;
          sumsq += sq;
        }
      double avesq = sumsq / 1000.0;
      int ichk = std::min (999, static_cast<int> (kFs / nz));
      int ix;
      for (ix = ichk; ix >= 0; --ix)
        {
          if (ssq[ix] < avesq / 3.0 || ssq[ix] > 3.0 * avesq) break;
        }
      if (ix < 0) ix = 0;
      int ia = (ix + 1) * nz;
      if (ix == 0) ia = 0;
      ia = std::min (ia, static_cast<int> (kTransientMax_s * kFs));
      if (ia > 0 && start_is_tonal (dat.data (), count, mode, dftol, fft)) ia = 0;
      for (int j = 0; j < ia && j < count; ++j) dat[j] = 0.0;
    }

    // wsjt1_mtdecode (MSHV; K1JT wsjt1.f + ping.f): find pings, decode each
    void mtdecode (double const* raw, int count, Params const& p, double const a[4],
                   std::vector<cplx> const& cfrag, double t_offset, Fft& fft, std::vector<Decode>& out)
    {
      constexpr int nstep = 221; // 20 ms
      constexpr int istep = 221;
      bool pick = p.pick;
      Mode mode = p.mode;
      int nz = count / nstep;
      if (nz < 2) return;
      constexpr int MinWidth = 40; // minimum width of pings, ms
      int slim = std::max (p.min_sig_db, -2);
      int DFTol = static_cast<int> (p.df_tolerance_hz);
      int nf1 = -DFTol;
      int nf2 = DFTol;
      double wmin = 0.001 * MinWidth * (19.95 / 20.0);
      double dt = 1.0 / kFs;
      double dtbuf = istep / kFs;

      // Signal power at 20 ms intervals
      std::vector<double> sigdb (nz);
      for (int n = 0; n < nz; ++n)
        {
          double s = 0.0;
          int ib = (n + 1) * istep;
          for (int i = ib - istep; i < ib; ++i) s += raw[i] * raw[i];
          sigdb[n] = s / istep;
        }

      std::vector<double> rawdb = sigdb; // block powers before any editing
      double base1;
      if (!pick && nz >= 50)
        {
          // Remove initial transient from sigdb
          auto indx = indexx (sigdb);
          int imax = 0;
          for (int i = 0; i < 50; ++i)
            {
              if (indx[i] > 50) break;
              imax = std::max (imax, indx[i]);
            }
          for (int i = 0; i < 50; ++i)
            {
              if (indx[nz - 1 - i] > 50) break;
              imax = std::max (imax, indx[nz - 1 - i]);
            }
          imax += 6; // safety margin
          // at most kTransientMax_s, and nothing when the start is an FSK
          // signal (MSHV blanks up to ~1.1 s, losing pings and the start of
          // the other station's transmission)
          imax = std::min (imax, static_cast<int> (kTransientMax_s / dtbuf));
          if (start_is_tonal (raw, count, mode, p.df_tolerance_hz, fft)) imax = 0;
          base1 = sigdb[indx[nz / 2]];
          for (int i = 0; i < imax && i < nz; ++i) sigdb[i] = base1;
        }
      smooth (sigdb);
      base1 = pctile (sigdb.data (), nz, 50.0);
      if (!pick && base1 < 10000.0) base1 *= 1.6; // MSHV 1.77, level dependent
      if (base1 == 0.0) base1 = 1.0;
      for (int i = 0; i < nz; ++i) sigdb[i] = db (sigdb[i] / base1) - 1.0;

      auto pings = ping (sigdb, dtbuf, slim, wmin);

      // A period dominated by one strong signal (a local test transmission,
      // a station heard direct) has its median at signal level, so nothing
      // ever rises above it and ping() finds nothing. When the quiet floor
      // sits far below the median, take the floor as baseline instead and
      // decode the signal as one long ping. Noise alone never trips this:
      // its 2nd percentile is within ~1 dB of its median.
      if (pings.empty () && !pick)
        {
          std::vector<double> alt = rawdb;
          smooth (alt);
          double floor2 = pctile (alt.data (), nz, 2.0);
          double med = pctile (alt.data (), nz, 50.0);
          // A digitally silent floor (virtual audio cable, muted input) is 0.
          floor2 = std::max (floor2, 1.0e-4 * med);
          // The 2nd percentile needs 2 % of the period quiet: 0.6 s at
          // T/R 30, 0.3 s at T/R 15. A second instance on an audio loop
          // leaves less (Tx delay, latency) and nothing was decoded at
          // T/R 30 (KO3F). When the middle of the period is an FSK441
          // signal, the period is that signal: floor 6 dB below it.
          int const nmid = static_cast<int> (kTransientMax_s * kFs);
          if (med > 0.0 && med <= 4.0 * floor2 && count >= 2 * nmid
              && tonal_fraction (raw + (count - nmid) / 2, nmid, mode, p.df_tolerance_hz, fft) > kTonalMin)
            floor2 = 0.24 * med;
          if (floor2 > 0.0 && med > 4.0 * floor2)
            {
              double base2 = 1.6 * floor2;
              for (int i = 0; i < nz; ++i) alt[i] = db (alt[i] / base2) - 1.0;
              pings = ping (alt, dtbuf, slim, wmin);
            }
        }

      // Mouse pick with no ping found: force a pseudo-ping at the centre
      if (pick && pings.empty ())
        {
          Ping pp;
          pp.tstart = 0.5 * count * dt - 0.08;
          pp.width = mode == Mode::FSK315 ? 0.34 : 0.22;
          pp.peak = 1.0;
          pings.push_back (pp);
        }

      for (auto const& pg : pings)
        {
          double tstart = pg.tstart;
          double width = pg.width;
          double peak = pg.peak;
          int mswidth = 10 * static_cast<int> (100.0 * width);

          int jj = static_cast<int> ((tstart - 0.02) / dt);
          if (jj < 0) jj = 0;
          int jjz = static_cast<int> ((width + (mode == Mode::FSK315 ? 0.18 : 0.05)) / dt + 1.0);
          jjz = std::min (jjz, count - jj); // MSHV: count+1-jj (reads one past the end)
          if (jjz < 256) continue;

          // Signal report (MSHV / LZ2HV handbook variant)
          int nwidth = 2;
          if (width >= 0.5) nwidth = 3;
          if (width >= 1.0) nwidth = 4;
          if (width >= 5.0) nwidth = 5;
          int nstrength = 6;
          if (peak >= 5.0) nstrength = 7;
          if (peak >= 11.0) nstrength = 8;
          if (peak >= 15.0) nstrength = 9;
          int nrpt = 10 * nwidth + nstrength;

          // Decode one stretch of the ping; false if it is not FSK441.
          auto decode_segment = [&] (double seg_start, double seg_width, Decode& d) -> bool
            {
              int sj = static_cast<int> ((seg_start - 0.02) / dt);
              if (sj < 0) sj = 0;
              int sjz = static_cast<int> ((seg_width + (mode == Mode::FSK315 ? 0.18 : 0.05)) / dt + 1.0);
              sjz = std::min (sjz, count - sj);
              if (sjz < 256) return false;
              double ps128[128];
              double f0 = spec441 (raw, sj, sjz, ps128, fft);
              int msglen = 0;
              double noffset = 0.0;
              std::string msg = longx (raw, sj, sjz, ps128, DFTol, msglen, mode, a, noffset);
              int dfx_all = static_cast<int> (noffset);
              double dfx_real = 0.0;
              bool nok = chk441 (raw, count, seg_start, seg_width, DFTol, pick, mode, cfrag, dfx_real, fft);
              if (msglen == 0 || !nok) return false; // reject non-FSK441 signals
              if (!pick && (dfx_all < nf1 || dfx_all > nf2)) return false;
              d.t_start_s = t_offset + seg_start;
              d.width_ms = mswidth;
              d.peak_db = static_cast<int> (peak);
              d.report = nrpt;
              d.df_hz = static_cast<int> (dfx_real);
              d.text = msg;
              d.f0_hz = static_cast<int> (f0);
              return true;
            };

          // longx() reads at most the first second of a ping. That is right
          // for a meteor ping (0.1-2 s) and wrong for a continuous signal - a
          // local station, or a loop-back test, which the long-signal fallback
          // above turns into one ping lasting the whole period. Then only its
          // first second was ever decoded, and that is precisely the second
          // that goes wrong: an operator who clicks a reply while Enable Tx is
          // already running switches message about 1 s after keying, so the
          // partner decoded the OLD message and never saw the new one
          // (DG2YCB, 2026-09-24); a keying transient did the same. So a long
          // ping is decoded in 1 s windows across its whole length, and each
          // distinct message it carries is reported once, from its cleanest
          // window.
          if (pick || width <= 2.0)
            {
              Decode d;
              if (decode_segment (tstart, width, d)) out.push_back (d);
              continue;
            }

          struct Window { Decode d; double quality; };
          std::vector<std::vector<Window>> groups; // consecutive windows, same message
          for (double ws = tstart + 0.25; ws + 1.0 <= tstart + width + 0.01; ws += 1.0)
            {
              Decode d;
              if (!decode_segment (ws, 1.0, d)) continue;
              Window w {d, repetition_quality (d.text)};
              if (groups.empty () || text_similarity (groups.back ().front ().d.text, d.text) < 0.5)
                groups.push_back ({w});
              else
                groups.back ().push_back (w);
            }

          // One report per distinct message, from its best window. Groups that
          // are garbage (a keying transient, the junction between two messages)
          // are dropped when a clean group exists; if nothing is clean, the best
          // window overall is reported rather than nothing.
          std::vector<Window> best;
          for (auto const& g : groups)
            best.push_back (*std::max_element (g.begin (), g.end (),
                [] (Window const& x, Window const& y) { return x.quality < y.quality; }));
          bool any_clean = std::any_of (best.begin (), best.end (),
                                        [] (Window const& w) { return w.quality >= 0.6; });
          if (any_clean)
            {
              for (auto const& w : best)
                if (w.quality >= 0.6) out.push_back (w.d);
            }
          else if (!best.empty ())
            {
              out.push_back (std::max_element (best.begin (), best.end (),
                  [] (Window const& x, Window const& y) { return x.quality < y.quality; })->d);
            }
          else
            {
              Decode d; // no window decoded: fall back to the ping as a whole
              if (decode_segment (tstart, width, d)) out.push_back (d);
            }
        }
    }

    //
    // Resampler
    //

    // Zeroth-order modified Bessel function for the Kaiser window
    double bessel_i0 (double x)
    {
      double sum = 1.0;
      double term = 1.0;
      double y = x * x / 4.0;
      for (int k = 1; k < 100; ++k)
        {
          term *= y / (static_cast<double> (k) * k);
          sum += term;
          if (term < 1e-12 * sum) break;
        }
      return sum;
    }

    // Prototype low-pass for a polyphase L:M resampler: length L*K (K odd so
    // the centre tap is an integer), Kaiser window, gain L.
    std::vector<double> design_lowpass (int L, int K, double fc_norm /* cutoff / upsampled rate */,
                                        double beta)
    {
      int len = L * K;
      std::vector<double> h (len);
      double centre = (len - 1) / 2.0;
      double denom = bessel_i0 (beta);
      for (int n = 0; n < len; ++n)
        {
          double t = n - centre;
          double sinc = t == 0.0 ? 2.0 * fc_norm : std::sin (kTwoPi * fc_norm * t) / (M_PI * t);
          double r = 2.0 * t / (len - 1);
          double w = bessel_i0 (beta * std::sqrt (std::max (0.0, 1.0 - r * r))) / denom;
          h[n] = sinc * w * L;
        }
      return h;
    }
  } // namespace

  std::vector<int> encode_tones (std::string const& text, Mode)
  {
    // abc441.f (MSHV abc441()): three tones per character from the TX lookup
    std::vector<int> tones;
    tones.reserve (text.size () * 3);
    for (unsigned char uc : text)
      {
        int j = std::toupper (uc);
        if (j < 0 || j > 91) j = 32; // replace illegal char with blank
        int n = kLookupTx[j];
        tones.push_back (n / 16);
        tones.push_back ((n / 4) % 4);
        tones.push_back (n % 4);
      }
    return tones;
  }

  std::vector<Decode> decode (float const* audio_11025, int nsamples, Params const& params)
  {
    std::vector<Decode> out;
    if (!audio_11025 || nsamples <= 0) return out;

    // Pick decodes run the whole chain on the selected window, as MSHV does
    // with the buffer the GUI hands it for a mouse click.
    int begin = 0;
    int count = nsamples;
    if (params.pick)
      {
        begin = std::max (0, static_cast<int> (params.t0_s * kFs));
        int end = std::min (nsamples, static_cast<int> (params.t1_s * kFs));
        count = end - begin;
      }
    if (count < 2 * 256) return out;

    // MSHV SetDecode: remove DC, zero a start transient on long records,
    // scale into MSHV working units.
    std::vector<double> dat (count);
    double sum = 0.0;
    for (int i = 0; i < count; ++i) sum += audio_11025[begin + i];
    double ave = sum / count;
    for (int i = 0; i < count; ++i) dat[i] = (audio_11025[begin + i] - ave) * kMshvScale;
    Fft fft;
    if (count > 14 * static_cast<int> (kFs)) dtrim (dat, params.mode, params.df_tolerance_hz, fft);

    double a[4];
    if (!spec2d (dat.data (), count, params.mode, a, fft)) return out;

    // chk441's reference fragment: the blank character (MSHV constructor)
    auto cfrag = gen441 (encode_tones (" ", params.mode), params.mode);

    mtdecode (dat.data (), count, params, a, cfrag, begin / kFs, fft, out);
    return out;
  }

  std::vector<float> resample_12000_to_11025 (short const* in, int nsamples)
  {
    // Rational 147:160 polyphase windowed-sinc, cutoff 5000 Hz, Kaiser beta 7
    // (~ -70 dB stopband from 5.5 kHz), K = 33 taps per output sample.
    constexpr int L = 147;
    constexpr int M = 160;
    constexpr int K = 33;
    constexpr double fs_up = 12000.0 * L;
    static std::vector<double> const h = design_lowpass (L, K, 5000.0 / fs_up, 7.0);
    constexpr int D = (L * K - 1) / 2; // group delay in upsampled samples (integer, K odd)

    std::vector<float> out;
    if (!in || nsamples <= 0) return out;
    int nout = static_cast<int> (static_cast<long long> (nsamples) * L / M);
    out.resize (nout);
    for (int m = 0; m < nout; ++m)
      {
        long long p = static_cast<long long> (m) * M + D; // delay-compensated upsampled index
        int j0 = static_cast<int> (p % L);
        int n0 = static_cast<int> (p / L);
        double acc = 0.0;
        for (int k = 0; k < K; ++k)
          {
            int n = n0 - k;
            if (n < 0 || n >= nsamples) continue;
            acc += h[j0 + L * k] * in[n];
          }
        out[m] = static_cast<float> (acc / 32768.0);
      }
    return out;
  }
}
