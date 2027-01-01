// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU

#pragma once
#include <cstddef>

/// Rational resampler (the bridge: SoXR; WS: Resampler.cpp's polyphase
/// windowed sinc). Create two separate instances for I and Q to preserve
/// phase coherence.
class Resampler {
public:
    Resampler(int input_rate, int output_rate, int quality = 5);
    ~Resampler();

    // Non-copyable
    Resampler(const Resampler&) = delete;
    Resampler& operator=(const Resampler&) = delete;

    /// Process n_in input samples into output (room for n_out). Returns samples
    /// written. Pointer + size, not std::span: the tree builds as C++17 (Qt 5.15's
    /// MinGW 8.1 has no C++20).
    size_t process(const float* input, size_t n_in, float* output, size_t n_out);

    int inputRate() const { return input_rate_; }
    int outputRate() const { return output_rate_; }

private:
    int input_rate_;
    int output_rate_;
    void* soxr_;  // the bridge: soxr_t; WS: its ResamplerState (opaque)
};