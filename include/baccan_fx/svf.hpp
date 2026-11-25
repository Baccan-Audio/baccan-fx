// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Trapezoidal-integration state-variable filter (A. Simper, "linear trap" SVF), shared by the
// equalizer and the voice processor. It stays stable while its parameters are modulated, and a
// bell or shelf at exactly 0 dB returns its input unchanged (m0 = 1, m1 = m2 = 0), so a dynamic
// filter that is not acting is perfectly transparent. The same coefficients give the analytic
// frequency response the editors draw.
#pragma once

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <numbers>

namespace baccan::fx {

enum class SvfShape : std::uint8_t { Bell, LowShelf, HighShelf, HighPass, LowPass, Notch };

struct SvfCoeffs {
    float g = 0.1F;
    float k = 1.0F;
    float a1 = 1.0F;
    float a2 = 0.0F;
    float a3 = 0.0F;
    float m0 = 1.0F;
    float m1 = 0.0F;
    float m2 = 0.0F;
};

/// The bilinear-transform prewarp `tan(pi f / fs)` of a corner frequency, kept below Nyquist.
inline float svf_prewarp(double hz, double sample_rate) noexcept {
    const double f = std::clamp(hz, 1.0, 0.49 * sample_rate);
    return static_cast<float>(std::tan(std::numbers::pi * f / sample_rate));
}

/// Coefficients of a section with prewarped corner `g0`. `gain_db` is ignored by the cut and notch
/// shapes.
inline SvfCoeffs svf_make(SvfShape shape, float g0, float q, float gain_db = 0.0F) noexcept {
    SvfCoeffs c;
    const float safe_q = std::max(0.025F, q);
    const float a = gain_db == 0.0F ? 1.0F : std::pow(10.0F, gain_db * 0.025F);
    c.g = g0;
    c.k = 1.0F / safe_q;
    switch (shape) {
    case SvfShape::Bell:
        c.k = 1.0F / (safe_q * a);
        c.m0 = 1.0F;
        c.m1 = c.k * (a * a - 1.0F);
        c.m2 = 0.0F;
        break;
    case SvfShape::LowShelf:
        c.g = g0 / std::sqrt(a);
        c.m0 = 1.0F;
        c.m1 = c.k * (a - 1.0F);
        c.m2 = a * a - 1.0F;
        break;
    case SvfShape::HighShelf:
        c.g = g0 * std::sqrt(a);
        c.m0 = a * a;
        c.m1 = c.k * (1.0F - a) * a;
        c.m2 = 1.0F - a * a;
        break;
    case SvfShape::HighPass:
        c.m0 = 1.0F;
        c.m1 = -c.k;
        c.m2 = -1.0F;
        break;
    case SvfShape::LowPass:
        c.m0 = 0.0F;
        c.m1 = 0.0F;
        c.m2 = 1.0F;
        break;
    case SvfShape::Notch:
        c.m0 = 1.0F;
        c.m1 = -c.k;
        c.m2 = 0.0F;
        break;
    }
    c.a1 = 1.0F / (1.0F + c.g * (c.g + c.k));
    c.a2 = c.g * c.a1;
    c.a3 = c.g * c.a2;
    return c;
}

/// One channel of one section.
struct SvfState {
    float ic1 = 0.0F;
    float ic2 = 0.0F;

    float tick(const SvfCoeffs& c, float v0) noexcept {
        const float v3 = v0 - ic2;
        const float v1 = c.a1 * ic1 + c.a2 * v3;
        const float v2 = ic2 + c.a2 * ic1 + c.a3 * v3;
        ic1 = 2.0F * v1 - ic1;
        ic2 = 2.0F * v2 - ic2;
        return c.m0 * v0 + c.m1 * v1 + c.m2 * v2;
    }
    void reset() noexcept {
        ic1 = 0.0F;
        ic2 = 0.0F;
    }
    /// Clears a state that has decayed towards denormals or was poisoned by a non-finite input.
    /// Call once per block (the engine does not enable flush-to-zero).
    void flush() noexcept {
        if (!(std::fabs(ic1) > 1e-18F && std::fabs(ic1) < 1e9F)) {
            ic1 = 0.0F;
        }
        if (!(std::fabs(ic2) > 1e-18F && std::fabs(ic2) < 1e9F)) {
            ic2 = 0.0F;
        }
    }
};

/// Complex response of a section at `hz`.
inline std::complex<double> svf_response(const SvfCoeffs& c, double hz, double sample_rate) noexcept {
    const double f = std::clamp(hz, 0.001, 0.4999 * sample_rate);
    const std::complex<double> s(0.0, std::tan(std::numbers::pi * f / sample_rate) / static_cast<double>(c.g));
    const std::complex<double> den = s * s + static_cast<double>(c.k) * s + 1.0;
    return (static_cast<double>(c.m0) * den + static_cast<double>(c.m1) * s + static_cast<double>(c.m2)) / den;
}

} // namespace baccan::fx
