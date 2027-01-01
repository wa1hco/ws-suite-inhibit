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

// fsk441_test: command-line harness for the fsk441 library.
//
//   fsk441_test decode <file.wav> [--315] [--tol 400] [--min 1] [--pick t0 t1]
//   fsk441_test gen <out.wav> "<message>" [--315] [--snr dB] [--pings n]
//                   [--len ms] [--period s] [--df Hz] [--seed n]
//   fsk441_test selftest [--seed n]

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "fsk441.hpp"
#include "fsk441_gen.hpp"

namespace
{
  double const kPi = 3.141592653589793;

  // Noise level used by gen: rms of the Gaussian noise in +-1.0 units
  // (about -26 dBFS). MSHV's ping detector has one level-dependent branch
  // (see README, "Level normalisation"); this puts us on its "normal" side.
  double const kNoiseRms = 0.05;

  //
  // WAV I/O (16-bit PCM; multi-channel input takes channel 0)
  //
  struct Wav { int rate = 0; std::vector<short> samples; };

  uint32_t rd32 (unsigned char const* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t> (p[3]) << 24); }
  uint16_t rd16 (unsigned char const* p) { return static_cast<uint16_t> (p[0] | (p[1] << 8)); }

  bool read_wav (std::string const& path, Wav& wav)
  {
    std::ifstream f (path, std::ios::binary);
    if (!f) return false;
    std::vector<unsigned char> buf ((std::istreambuf_iterator<char> (f)), std::istreambuf_iterator<char> ());
    if (buf.size () < 12 || std::memcmp (buf.data (), "RIFF", 4) || std::memcmp (buf.data () + 8, "WAVE", 4)) return false;
    size_t pos = 12;
    int channels = 0, bits = 0;
    while (pos + 8 <= buf.size ())
      {
        uint32_t len = rd32 (buf.data () + pos + 4);
        unsigned char const* body = buf.data () + pos + 8;
        if (!std::memcmp (buf.data () + pos, "fmt ", 4) && len >= 16)
          {
            if (rd16 (body) != 1) return false; // PCM only
            channels = rd16 (body + 2);
            wav.rate = static_cast<int> (rd32 (body + 4));
            bits = rd16 (body + 14);
          }
        else if (!std::memcmp (buf.data () + pos, "data", 4))
          {
            if (channels < 1 || bits != 16) return false;
            size_t n = std::min<size_t> (len, buf.size () - pos - 8) / 2 / channels;
            wav.samples.resize (n);
            for (size_t i = 0; i < n; ++i) wav.samples[i] = static_cast<short> (rd16 (body + i * 2 * channels));
            return true;
          }
        pos += 8 + len + (len & 1);
      }
    return false;
  }

  bool write_wav (std::string const& path, int rate, std::vector<short> const& s)
  {
    std::ofstream f (path, std::ios::binary);
    if (!f) return false;
    auto w32 = [&f] (uint32_t v) { unsigned char b[4] = {static_cast<unsigned char> (v), static_cast<unsigned char> (v >> 8), static_cast<unsigned char> (v >> 16), static_cast<unsigned char> (v >> 24)}; f.write (reinterpret_cast<char*> (b), 4); };
    auto w16 = [&f] (uint16_t v) { unsigned char b[2] = {static_cast<unsigned char> (v), static_cast<unsigned char> (v >> 8)}; f.write (reinterpret_cast<char*> (b), 2); };
    uint32_t data_len = static_cast<uint32_t> (s.size () * 2);
    f.write ("RIFF", 4); w32 (36 + data_len); f.write ("WAVE", 4);
    f.write ("fmt ", 4); w32 (16); w16 (1); w16 (1); w32 (rate); w32 (rate * 2); w16 (2); w16 (16);
    f.write ("data", 4); w32 (data_len);
    for (short v : s) w16 (static_cast<uint16_t> (v));
    return static_cast<bool> (f);
  }

  //
  // Generic windowed-sinc rational resampler (test tool only; the library
  // carries the 12000 -> 11025 case).
  //
  double bessel_i0 (double x)
  {
    double sum = 1.0, term = 1.0, y = x * x / 4.0;
    for (int k = 1; k < 100; ++k)
      {
        term *= y / (static_cast<double> (k) * k);
        sum += term;
        if (term < 1e-12 * sum) break;
      }
    return sum;
  }

  std::vector<float> resample_rational (std::vector<float> const& in, int L, int M, double fs_in)
  {
    int const K = 33;
    int len = L * K;
    double fs_up = fs_in * L;
    double fc = 0.45 * std::min (fs_in, fs_in * L / M) / fs_up;
    std::vector<double> h (len);
    double centre = (len - 1) / 2.0;
    double denom = bessel_i0 (7.0);
    for (int n = 0; n < len; ++n)
      {
        double t = n - centre;
        double sinc = t == 0.0 ? 2.0 * fc : std::sin (2.0 * kPi * fc * t) / (kPi * t);
        double r = 2.0 * t / (len - 1);
        h[n] = sinc * bessel_i0 (7.0 * std::sqrt (std::max (0.0, 1.0 - r * r))) / denom * L;
      }
    int D = (len - 1) / 2;
    int nin = static_cast<int> (in.size ());
    int nout = static_cast<int> (static_cast<long long> (nin) * L / M);
    std::vector<float> out (nout);
    for (int m = 0; m < nout; ++m)
      {
        long long p = static_cast<long long> (m) * M + D;
        int j0 = static_cast<int> (p % L);
        int n0 = static_cast<int> (p / L);
        double acc = 0.0;
        for (int k = 0; k < K; ++k)
          {
            int n = n0 - k;
            if (n < 0 || n >= nin) continue;
            acc += h[j0 + L * k] * in[n];
          }
        out[m] = static_cast<float> (acc);
      }
    return out;
  }

  // Any supported rate -> 11025 Hz float
  bool to_11025 (Wav const& wav, std::vector<float>& out)
  {
    if (wav.rate == 11025)
      {
        out.resize (wav.samples.size ());
        for (size_t i = 0; i < out.size (); ++i) out[i] = wav.samples[i] / 32768.0f;
        return true;
      }
    if (wav.rate == 12000)
      {
        out = fsk441::resample_12000_to_11025 (wav.samples.data (), static_cast<int> (wav.samples.size ()));
        return true;
      }
    if (wav.rate == 48000)
      {
        std::vector<float> in (wav.samples.size ());
        for (size_t i = 0; i < in.size (); ++i) in[i] = wav.samples[i] / 32768.0f;
        out = resample_rational (in, 147, 640, 48000.0);
        return true;
      }
    return false;
  }

  //
  // Signal generation
  //
  struct GenOpts
  {
    fsk441::Mode mode = fsk441::Mode::FSK441;
    double snr_db = 10.0;
    int pings = 3;
    double len_ms = 200.0;
    double period_s = 30.0;
    double df_hz = 1e9; // 1e9 = random within +-100 Hz
    unsigned seed = 1;
    int rate = 11025;   // output WAV rate: 11025, 12000 or 48000 (resampled up, test tool only)
  };

  struct GenResult { std::vector<float> audio; double df_hz; std::vector<double> ping_t0; };

  GenResult generate (std::string const& message, GenOpts const& o)
  {
    double const fs = fsk441::sample_rate;
    int n = static_cast<int> (o.period_s * fs);
    std::mt19937 rng (o.seed);
    std::normal_distribution<double> gauss (0.0, kNoiseRms);
    std::uniform_real_distribution<double> uni (0.0, 1.0);

    GenResult r;
    r.df_hz = o.df_hz > 1e8 ? -100.0 + 200.0 * uni (rng) : o.df_hz;
    r.audio.resize (n);
    for (int i = 0; i < n; ++i) r.audio[i] = static_cast<float> (gauss (rng));

    // Signal amplitude for the requested SNR in a 2500 Hz reference bandwidth
    double noise_2500 = kNoiseRms * kNoiseRms * 2500.0 / (fs / 2.0);
    double amp = std::sqrt (2.0 * std::pow (10.0, o.snr_db / 10.0) * noise_2500);

    // MSHV genms appends a trailing blank so the repeated text stays readable
    auto tones = fsk441::encode_tones (message + " ", o.mode);
    auto wave = fsk441::generate_wave (tones, o.mode, fs, amp, n, r.df_hz);

    // Pings: random non-overlapping positions inside [1 s, period - 1.5 s]
    int len = static_cast<int> (o.len_ms * 0.001 * fs);
    int ramp = static_cast<int> (0.002 * fs);
    double t_lo = 1.0, t_hi = o.period_s - 1.5 - o.len_ms * 0.001;
    if (t_hi <= t_lo) t_hi = t_lo + 0.001;
    double slot = (t_hi - t_lo) / std::max (1, o.pings);
    for (int p = 0; p < o.pings; ++p)
      {
        double t0 = t_lo + slot * p + uni (rng) * std::max (0.0, slot - o.len_ms * 0.001 - 0.5);
        int i0 = static_cast<int> (t0 * fs);
        r.ping_t0.push_back (t0);
        for (int i = 0; i < len && i0 + i < n; ++i)
          {
            double w = 1.0;
            if (i < ramp) w = 0.5 - 0.5 * std::cos (kPi * i / ramp);
            else if (i >= len - ramp) w = 0.5 - 0.5 * std::cos (kPi * (len - 1 - i) / ramp);
            r.audio[i0 + i] += static_cast<float> (w * wave[i0 + i]);
          }
      }
    return r;
  }

  std::vector<short> to_pcm (std::vector<float> const& a)
  {
    std::vector<short> s (a.size ());
    for (size_t i = 0; i < a.size (); ++i)
      {
        double v = std::round (a[i] * 32767.0);
        s[i] = static_cast<short> (std::max (-32768.0, std::min (32767.0, v)));
      }
    return s;
  }

  void print_decodes (std::vector<fsk441::Decode> const& decs)
  {
    for (auto const& d : decs)
      {
        std::printf ("t0=%.2f width=%dms peak=%ddB rpt=%d df=%+d f0=%d msg=%s\n",
                     d.t_start_s, d.width_ms, d.peak_db, d.report, d.df_hz, d.f0_hz, d.text.c_str ());
      }
  }

  // Longest substring of `text` that occurs in the periodic message stream
  int longest_match (std::string const& text, std::string const& stream)
  {
    int best = 0;
    for (size_t i = 0; i < text.size (); ++i)
      {
        for (size_t l = best + 1; i + l <= text.size (); ++l)
          {
            if (stream.find (text.substr (i, l)) == std::string::npos) break;
            best = static_cast<int> (l);
          }
      }
    return best;
  }

  int usage ()
  {
    std::fprintf (stderr,
                  "usage:\n"
                  "  fsk441_test decode <file.wav> [--315] [--tol 400] [--min 1] [--pick t0 t1]\n"
                  "  fsk441_test gen <out.wav> \"<message>\" [--315] [--snr dB] [--pings n] [--len ms]\n"
                  "                  [--period s] [--df Hz] [--seed n]\n"
                  "  fsk441_test selftest [--seed n]\n");
    return 2;
  }

  int cmd_decode (int argc, char** argv)
  {
    if (argc < 3) return usage ();
    fsk441::Params p;
    for (int i = 3; i < argc; ++i)
      {
        std::string a = argv[i];
        if (a == "--315") p.mode = fsk441::Mode::FSK315;
        else if (a == "--tol" && i + 1 < argc) p.df_tolerance_hz = std::atof (argv[++i]);
        else if (a == "--min" && i + 1 < argc) p.min_sig_db = std::atoi (argv[++i]);
        else if (a == "--pick" && i + 2 < argc)
          {
            p.pick = true;
            p.t0_s = std::atof (argv[++i]);
            p.t1_s = std::atof (argv[++i]);
          }
        else return usage ();
      }
    Wav wav;
    if (!read_wav (argv[2], wav))
      {
        std::fprintf (stderr, "cannot read 16-bit PCM WAV %s\n", argv[2]);
        return 1;
      }
    std::vector<float> audio;
    if (!to_11025 (wav, audio))
      {
        std::fprintf (stderr, "unsupported sample rate %d (need 11025, 12000 or 48000)\n", wav.rate);
        return 1;
      }
    auto decs = fsk441::decode (audio.data (), static_cast<int> (audio.size ()), p);
    print_decodes (decs);
    std::printf ("%zu decode(s)\n", decs.size ());
    return 0;
  }

  int cmd_gen (int argc, char** argv)
  {
    if (argc < 4) return usage ();
    GenOpts o;
    for (int i = 4; i < argc; ++i)
      {
        std::string a = argv[i];
        if (a == "--315") o.mode = fsk441::Mode::FSK315;
        else if (a == "--snr" && i + 1 < argc) o.snr_db = std::atof (argv[++i]);
        else if (a == "--pings" && i + 1 < argc) o.pings = std::atoi (argv[++i]);
        else if (a == "--len" && i + 1 < argc) o.len_ms = std::atof (argv[++i]);
        else if (a == "--period" && i + 1 < argc) o.period_s = std::atof (argv[++i]);
        else if (a == "--df" && i + 1 < argc) o.df_hz = std::atof (argv[++i]);
        else if (a == "--seed" && i + 1 < argc) o.seed = static_cast<unsigned> (std::atoi (argv[++i]));
        else if (a == "--rate" && i + 1 < argc) o.rate = std::atoi (argv[++i]);
        else return usage ();
      }
    if (o.rate != 11025 && o.rate != 12000 && o.rate != 48000) return usage ();
    auto r = generate (argv[3], o);
    std::vector<float> audio = r.audio;
    if (o.rate == 12000) audio = resample_rational (r.audio, 160, 147, 11025.0);
    if (o.rate == 48000) audio = resample_rational (r.audio, 640, 147, 11025.0);
    if (!write_wav (argv[2], o.rate, to_pcm (audio)))
      {
        std::fprintf (stderr, "cannot write %s\n", argv[2]);
        return 1;
      }
    std::printf ("wrote %s (%d Hz): %s %.0f s, %d ping(s) of %.0f ms at %+.1f dB, DF %+.1f Hz, ping starts:",
                 argv[2], o.rate, o.mode == fsk441::Mode::FSK315 ? "FSK315" : "FSK441", o.period_s, o.pings,
                 o.len_ms, o.snr_db, r.df_hz);
    for (double t : r.ping_t0) std::printf (" %.2f", t);
    std::printf ("\n");
    return 0;
  }

  int cmd_selftest (int argc, char** argv)
  {
    unsigned seed = 1;
    for (int i = 2; i < argc; ++i)
      {
        std::string a = argv[i];
        if (a == "--seed" && i + 1 < argc) seed = static_cast<unsigned> (std::atoi (argv[++i]));
        else return usage ();
      }
    std::string const message = "N6NU LZ2HV";
    struct Case { double len_ms; double snr_db; bool strong; };
    Case const cases[] = {{200.0, 10.0, true}, {100.0, 5.0, true}, {60.0, 3.0, false}};
    bool all_strong_ok = true;
    for (int im = 0; im < 2; ++im)
      {
        fsk441::Mode mode = im == 0 ? fsk441::Mode::FSK441 : fsk441::Mode::FSK315;
        char const* mname = im == 0 ? "FSK441" : "FSK315";
        for (auto const& c : cases)
          {
            GenOpts o;
            o.mode = mode;
            o.snr_db = c.snr_db;
            o.len_ms = c.len_ms;
            o.pings = 3;
            o.seed = seed + static_cast<unsigned> (im * 10 + static_cast<int> (c.len_ms));
            auto r = generate (message, o);
            fsk441::Params p;
            p.mode = mode;
            auto decs = fsk441::decode (r.audio.data (), static_cast<int> (r.audio.size ()), p);

            std::string stream;
            for (int k = 0; k < 6; ++k) stream += message + " ";
            int full = 0, best = 0;
            for (auto const& d : decs)
              {
                if (d.text.find (message) != std::string::npos) ++full;
                best = std::max (best, longest_match (d.text, stream));
              }
            bool pass = c.strong ? full > 0 : best >= 5;
            if (c.strong && !pass) all_strong_ok = false;
            std::printf ("%s %3.0f ms %+3.0f dB DF %+6.1f Hz: %zu decode(s), %d full, longest fragment %d -> %s\n",
                         mname, c.len_ms, c.snr_db, r.df_hz, decs.size (), full, best, pass ? "PASS" : "FAIL");
            print_decodes (decs);
          }
      }
    std::printf ("selftest %s\n", all_strong_ok ? "PASSED" : "FAILED");
    return all_strong_ok ? 0 : 1;
  }
}

int main (int argc, char** argv)
{
  if (argc < 2) return usage ();
  std::string cmd = argv[1];
  if (cmd == "decode") return cmd_decode (argc, argv);
  if (cmd == "gen") return cmd_gen (argc, argv);
  if (cmd == "selftest") return cmd_selftest (argc, argv);
  return usage ();
}
