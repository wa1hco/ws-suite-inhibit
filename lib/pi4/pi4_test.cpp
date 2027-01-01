// pi4_test.cpp — console self-test for the ported MSHV PI4 decoder.
// Synthesizes PI4 WAVs with the included TX, decodes them back through
// the faithful port, prints one table line per decode.
//
// Exit code 0 iff all required decode tests reproduced their text.
#include "pi4_decoder.hpp"
#include "pi4_tx.hpp"

#include <cstdio>
#include <string>
#include <vector>

using namespace pi4;

static void printResults(const std::vector<DecodeResult> &res)
{
    if (res.empty()) {
        std::printf("  (no decode)\n");
        return;
    }
    std::printf("  %5s %5s %7s %6s %7s  %-10s %-3s %-4s %6s\n",
                "NSync", "SNR", "DT", "DF", "Width", "Message", "Syn", "Flag", "Freq");
    for (const auto &r : res) {
        std::printf("  %5d %5d %7.3f %6d %7.2f  '%-10s' %-3s %-4s %6d\n",
                    r.nsync, r.snr, r.dt, r.df, r.width,
                    r.message.c_str(), r.sync.c_str(), r.flag.c_str(), r.freq);
    }
}

static bool decodeFile(const std::string &wav, const char *expect,
                       Pi4Decoder &dec)
{
    std::vector<double> x;
    double fs = 0;
    if (!readWav(wav, x, fs)) {
        std::printf("  ERROR: cannot read %s\n", wav.c_str());
        return false;
    }
    dec.reset();
    auto res = dec.decodePi4(x.data(), (int)x.size());
    std::printf("  samples=%zu fs=%.0f\n", x.size(), fs);
    printResults(res);
    for (const auto &r : res)
        if (r.message == expect) {
            std::printf("  [OK]   %s decoded \"%s\"\n", wav.c_str(), expect);
            return true;
        }
    std::printf("  [FAIL] %s : expected \"%s\"\n", wav.c_str(), expect);
    return false;
}

int main(int argc, char **argv)
{
    std::string dir = argc > 1 ? argv[1] : ".";
    bool allOk = true;

    std::printf("PI4 self-test (decoder ported from MSHV 2.7.6)\n\n");

    // ---------------------------------------------------------------
    // Convention sweep: resolve interleave direction & polarity of the
    // TX against the decoder once, on a clean signal.
    // ---------------------------------------------------------------
    std::printf("[sweep] TX interleave/polarity sweep (clean signal)\n");
    Idir bestIdir = Idir::InverseOfDecoderNdirMinus1;
    Pol  bestPol = Pol::Normal;
    {
        bool found = false;
        Pi4Decoder dec;
        for (int id = 0; id < 2 && !found; id++) {
            for (int pl = 0; pl < 2 && !found; pl++) {
                TxOptions o;
                o.idir = id ? Idir::Raw : Idir::InverseOfDecoderNdirMinus1;
                o.pol  = pl ? Pol::Flip : Pol::Normal;
                auto s = synthesize("DG2YCB  ", o);
                std::string wf = dir + "/pi4_sweep.wav";
                writeWav(wf, s, o.fs);
                dec.reset();
                auto r = dec.decodePi4(s.data(), (int)s.size());
                bool ok = false;
                for (auto &t : r) if (t.message == "DG2YCB") ok = true;
                std::printf("  idir=%s pol=%s -> %s\n",
                            id ? "raw" : "inv(ndir=-1)", pl ? "flip" : "normal",
                            ok ? "MATCH" : "no");
                if (ok) {
                    bestIdir = o.idir; bestPol = o.pol; found = true;
                }
            }
        }
        if (!found) std::printf("  WARNING: no combination matched on clean signal\n");
    }
    std::printf("  chosen: idir=%s pol=%s\n\n",
                bestIdir == Idir::Raw ? "raw" : "inv(ndir=-1)",
                bestPol == Pol::Flip ? "flip" : "normal");

    // ---------------------------------------------------------------
    // Test 1: clean signal, "DG2YCB  "
    // ---------------------------------------------------------------
    std::printf("[test 1] clean \"DG2YCB  \"\n");
    {
        TxOptions o;
        o.idir = bestIdir; o.pol = bestPol;
        auto s = synthesize("DG2YCB  ", o);
        std::string wf = dir + "/pi4_test1_clean.wav";
        writeWav(wf, s, o.fs);
        Pi4Decoder dec;
        allOk &= decodeFile(wf, "DG2YCB", dec);
    }
    std::printf("\n");

    // ---------------------------------------------------------------
    // Test 2: AWGN 20 dB below the signal, +150 Hz offset, signal starts at 6.5 s in a
    // 40 s WAV. (MSHV's sync lag window is lags -5..+78 hops =
    // -0.42..+6.5 s relative to buffer start, so 6.5 s is the largest
    // faithful start offset; see notes.)
    // ---------------------------------------------------------------
    std::printf("[test 2] noise 20 dB below signal, df +150 Hz, start 6.5 s in 40 s WAV\n");
    {
        TxOptions o;
        o.idir = bestIdir; o.pol = bestPol;
        o.noiseDb = -20.0;
        o.freqOffsetHz = 150.0;
        o.startSec = 6.5;
        o.totalSec = 40.0;
        o.seed = 20261118u;
        auto s = synthesize("DG2YCB  ", o);
        std::string wf = dir + "/pi4_test2_noise.wav";
        writeWav(wf, s, o.fs);
        Pi4Decoder dec;
        allOk &= decodeFile(wf, "DG2YCB", dec);
    }
    std::printf("\n");

    // ---------------------------------------------------------------
    // Test 3: '/' and spaces, "JN48/DG2  "
    // ---------------------------------------------------------------
    std::printf("[test 3] clean \"JN48/DG2  \" (slash + trailing spaces)\n");
    {
        TxOptions o;
        o.idir = bestIdir; o.pol = bestPol;
        auto s = synthesize("JN48/DG2  ", o);
        std::string wf = dir + "/pi4_test3_slash.wav";
        writeWav(wf, s, o.fs);
        Pi4Decoder dec;
        allOk &= decodeFile(wf, "JN48/DG2", dec);
    }
    std::printf("\n");

    std::printf("%s\n", allOk ? "ALL TESTS PASSED" : "AT LEAST ONE TEST FAILED");
    return allOk ? 0 : 1;
}
