// pi4_tx.cpp — PI4 TX synthesizer (see pi4_tx.hpp). GPL-3.
#include "pi4_tx.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace pi4 {

static const int TX_G_NSYM = 146;
static const int TX_NPR2[146] = {
    0,0,1,0,0,1,1,1,1,0,1,0,1,0,1,0,0,1,0,0,0,1,0,0,0,1,1,0,0,1,
    1,1,1,0,0,1,1,1,1,1,0,0,1,1,0,1,1,1,1,0,1,0,1,1,0,1,1,0,1,0,
    0,0,0,0,1,1,1,1,1,0,1,0,1,0,0,0,0,0,1,1,1,1,1,0,1,0,0,1,0,0,
    1,0,1,0,0,0,0,1,0,0,1,1,0,0,0,0,0,1,1,0,0,0,0,1,1,0,0,1,1,1,
    0,1,1,1,0,1,1,0,1,0,1,0,1,0,0,0,0,1,1,1,0,0,0,0,1,1
};
static const char TX_CHARS[38] = {
    '0','1','2','3','4','5','6','7',
    '8','9','A','B','C','D','E','F',
    'G','H','I','J','K','L','M','N',
    'O','P','Q','R','S','T','U','V',
    'W','X','Y','Z',' ','/'
};

static int tx_char_index(char c)
{
    for (int i = 0; i < 38; ++i)
        if (TX_CHARS[i] == c) return i;
    return -1;
}

uint64_t encodePayload(const std::string &text)
{
    std::string s = text;
    s.resize(8, ' ');
    if (s.size() > 8) s = s.substr(0, 8);
    for (auto &c : s) c = toupper((unsigned char)c);
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        int c = tx_char_index(s[i]);
        if (c < 0) c = 36; // space fallback
        v = v * 38 + (uint64_t)c;
    }
    return v & 0x3FFFFFFFFFFF; // 42 bits
}

// j0 interleave table, identical construction to DecoderMs::interleavepi4()
static void tx_j0(int j0[146])
{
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
        if (n <= TX_G_NSYM - 1) {
            k = k + 1;
            if (k < 146) j0[k] = n;
        }
    }
}

std::vector<unsigned char> encodeFrame(const std::string &text, const TxOptions &opt)
{
    uint64_t v = encodePayload(text);

    // 1) convolutional encoder — state model read off fano232():
    //    decoded bit b_i (i=1..73), b_i = bit(42-i) of v for i<=42, 0 after.
    //    state_t = (state_{t-1}<<1 | b_t) (32 bit); pair = parity masks.
    unsigned char code[146];
    uint32_t state = 0;
    const uint32_t P1 = 0xf2d05351u, P2 = 0xe4613c47u;
    for (int t = 1; t <= 73; t++) {
        uint32_t b = (t <= 42) ? (uint32_t)((v >> (42 - t)) & 1) : 0u;
        state = (state << 1) | b;
        code[2 * (t - 1)]     = (unsigned char)(__builtin_parity(state & P1));
        code[2 * (t - 1) + 1] = (unsigned char)(__builtin_parity(state & P2));
    }

    // 2) interleaver: decoder does deint[i] = raw[j0[i]] (ndir=-1),
    //    so TX writes raw[j0[i]] = code[i].
    int j0[146];
    tx_j0(j0);
    std::vector<unsigned char> raw(TX_G_NSYM, 0);
    if (opt.idir == Idir::InverseOfDecoderNdirMinus1) {
        for (int i = 0; i < TX_G_NSYM; i++)
            raw[j0[i]] = code[i];
    } else {
        for (int i = 0; i < TX_G_NSYM; i++) raw[i] = code[i];
    }
    return raw;
}

std::vector<double> synthesize(const std::string &text, const TxOptions &opt)
{
    // 40 chips x 25 samples @ 6 kHz per symbol -> 2000 samples @ TX fs
    const double symSec = 40.0 * 25.0 / 6000.0;
    double total = opt.totalSec > 0.0 ? opt.totalSec
                                      : opt.startSec + symSec * TX_G_NSYM + 5.0;
    int n = (int)(total * opt.fs);
    std::vector<double> out(n, 0.0);

    std::vector<unsigned char> raw = encodeFrame(text, opt);

    // two-tone-free: exactly one active tone per symbol; continuous phase
    int s0 = (int)(opt.startSec * opt.fs);
    int symN = (int)(symSec * opt.fs);
    for (int j = 0; j < TX_G_NSYM; j++) {
        int bit = raw[j] ^ (opt.pol == Pol::Flip ? 1 : 0); // tone-mapping polarity
        int m = 2 * bit + TX_NPR2[j];
        double f = opt.anchor + m * opt.toneSpacing + opt.freqOffsetHz;
        int a = s0 + j * symN;
        int bnd = a + symN;
        if (bnd > n) bnd = n;
        double w = 2.0 * 3.14159265358979323846 * f / opt.fs;
        for (int i = a; i < bnd; i++)
            out[i] += opt.amplitude * sin(w * (double)i);
    }

    // AWGN: noise level relative to signal rms, "dB" interpreted as SNR in
    // the full-band noise bandwidth (like the decoder's own SNR convention).
    if (opt.noiseDb > -1e8) {
        double sigRms = opt.amplitude / sqrt(2.0);
        double noiseRms = sigRms * pow(10.0, opt.noiseDb / 20.0);
        // xorshift PRNG + Box-Muller so results are reproducible
        uint64_t st = opt.seed ? opt.seed : 1u;
        for (int i = 0; i < n; i += 2) {
            auto rnd = [&]() {
                st ^= st << 13; st ^= st >> 7; st ^= st << 17;
                return ((double)(st >> 11)) / 9007199254740992.0;
            };
            double u1 = rnd(); if (u1 < 1e-12) u1 = 1e-12;
            double u2 = rnd();
            double r = sqrt(-2.0 * log(u1));
            out[i] += noiseRms * r * cos(2 * 3.14159265358979323846 * u2);
            if (i + 1 < n) out[i + 1] += noiseRms * r * sin(2 * 3.14159265358979323846 * u2);
        }
    }
    return out;
}

// ---------------------------------------------------------------- WAV I/O
static void put32(FILE *f, uint32_t v) { fputc(v & 255, f); fputc((v >> 8) & 255, f); fputc((v >> 16) & 255, f); fputc((v >> 24) & 255, f); }
static void put16(FILE *f, uint16_t v) { fputc(v & 255, f); fputc((v >> 8) & 255, f); }
static uint32_t get32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t get16(const unsigned char *p) { return p[0] | (p[1] << 8); }

bool writeWav(const std::string &path, const std::vector<double> &samples, double fs)
{
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return false;
    uint32_t n = (uint32_t)samples.size();
    uint32_t bytes = n * 2;
    fwrite("RIFF", 1, 4, f); put32(f, 36 + bytes); fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16); put16(f, 1); put16(f, 1);
    put32(f, (uint32_t)fs); put32(f, (uint32_t)fs * 2);
    put16(f, 2); put16(f, 16);
    fwrite("data", 1, 4, f); put32(f, bytes);
    for (uint32_t i = 0; i < n; i++) {
        double v = samples[i];
        if (v > 0.999) v = 0.999;
        if (v < -0.999) v = -0.999;
        int16_t s = (int16_t)lround(v * 32767.0);
        put16(f, (uint16_t)s);
    }
    fclose(f);
    return true;
}

bool readWav(const std::string &path, std::vector<double> &samples, double &fs)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<unsigned char> buf(44 + 0);
    unsigned char hdr[12];
    if (fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) {
        fclose(f); return false;
    }
    fs = 12000.0;
    while (!feof(f)) {
        unsigned char ch[8];
        if (fread(ch, 1, 8, f) != 8) break;
        uint32_t sz = get32(ch + 4);
        if (!memcmp(ch, "fmt ", 4)) {
            std::vector<unsigned char> fmt(sz);
            if (fread(fmt.data(), 1, sz, f) != sz) break;
            fs = (double)get32(fmt.data() + 4);
        } else if (!memcmp(ch, "data", 4)) {
            uint32_t ns = sz / 2;
            std::vector<unsigned char> d(sz);
            ns = (uint32_t)(fread(d.data(), 1, sz, f) / 2);  // PI-RX files declare more than they hold
            samples.resize(ns);
            for (uint32_t i = 0; i < ns; i++)
                samples[i] = (double)(int16_t)get16(d.data() + 2 * i) / 32768.0;
            fclose(f);
            return true;
        } else {
            fseek(f, sz + (sz & 1), SEEK_CUR);
        }
    }
    fclose(f);
    return false;
}

} // namespace pi4
