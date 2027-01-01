// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// The Flex bridge resamples with libsoxr. WS does not link libsoxr, so this
// is a small polyphase windowed-sinc resampler for the rational ratios the
// driver asks for: the slice's DAX audio (24, 48 or 96 kHz) to 48 kHz, and
// 48 kHz transmit audio to the slice's DAX TX rate. WS-MAP and EME65 use only
// the DAX IQ stream and never call it; WS's FlexRadio rig does (until
// 2026-11-26 this was a pass-through, and 24 kHz audio went to WS as 48 kHz).
//
// Per output sample: 24 taps of a Kaiser-windowed (beta 8) sinc low-pass,
// cut at 90 % of the lower Nyquist frequency -- far more than FT8 and its
// kin need (they use 0-3 kHz), and cheap at audio rates. State is kept
// between calls, so a stream can be fed in packets of any size.
#include "Resampler.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace {
constexpr int kTapsPerPhase = 24;
constexpr double kKaiserBeta = 8.0;
constexpr double kPi = 3.14159265358979323846;

double besselI0(double x)
{
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 50; ++k) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
        if (term < 1e-12 * sum) break;
    }
    return sum;
}
}

struct ResamplerState {
    int L = 1, M = 1;                 // output = input * L / M
    std::vector<float> h;             // kTapsPerPhase * L taps
    std::vector<float> buf;           // input history + new input
    long long pos = 0;                // next output's time, in 1/(input rate * L)
};

Resampler::Resampler(int input_rate, int output_rate, int /*quality*/)
    : input_rate_(input_rate), output_rate_(output_rate), soxr_(nullptr)
{
    auto* st = new ResamplerState;
    const int in = std::max(input_rate, 1), out = std::max(output_rate, 1);
    const int g = std::gcd(in, out);
    st->L = out / g;
    st->M = in / g;
    if (st->L != st->M) {
        const int N = kTapsPerPhase * st->L;
        const double fc = 0.5 * 0.9 / std::max(st->L, st->M);   // cycles per upsampled sample
        const double centre = 0.5 * (N - 1);
        const double i0b = besselI0(kKaiserBeta);
        st->h.resize(static_cast<size_t>(N));
        for (int n = 0; n < N; ++n) {
            const double t = n - centre;
            const double sinc = t == 0.0 ? 1.0 : std::sin(2.0 * kPi * fc * t) / (2.0 * kPi * fc * t);
            const double r = 2.0 * t / (N - 1);
            const double w = besselI0(kKaiserBeta * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0b;
            st->h[static_cast<size_t>(n)] = static_cast<float>(st->L * 2.0 * fc * sinc * w);
        }
        st->buf.assign(kTapsPerPhase - 1, 0.0f);
    }
    soxr_ = st;
}

Resampler::~Resampler()
{
    delete static_cast<ResamplerState*>(soxr_);
}

size_t Resampler::process(const float* input, size_t n_in, float* output, size_t n_out)
{
    auto* st = static_cast<ResamplerState*>(soxr_);
    if (st->L == st->M) {                                   // same rate
        const size_t n = std::min(n_in, n_out);
        std::copy_n(input, n, output);
        return n;
    }
    st->buf.insert(st->buf.end(), input, input + n_in);
    const long long L = st->L;
    const size_t K = kTapsPerPhase;
    size_t written = 0;
    while (written < n_out) {
        const size_t base = static_cast<size_t>(st->pos / L);
        if (base + K > st->buf.size()) break;               // needs more input
        const size_t phase = static_cast<size_t>(st->pos % L);
        const float* x = st->buf.data() + base + K - 1;     // newest sample in the window
        float acc = 0.0f;
        for (size_t k = 0; k < K; ++k)
            acc += st->h[phase + k * static_cast<size_t>(L)] * *(x - k);
        output[written++] = acc;
        st->pos += st->M;
    }
    // drop the input no later output needs
    const size_t drop = std::min(static_cast<size_t>(st->pos / L), st->buf.size());
    if (drop) {
        st->buf.erase(st->buf.begin(), st->buf.begin() + static_cast<long>(drop));
        st->pos -= static_cast<long long>(drop) * L;
    }
    return written;
}
