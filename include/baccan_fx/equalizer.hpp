// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Baccan Equalizer (baccan.eq3, formerly "Baccan 3-Band EQ & Drive").
//
//   high-pass -> 3-band tone section -> 6 parametric bands -> drive -> output
//
// The first section is the original equalizer, parameters 0..6, with its original code: projects,
// presets and automation made for it sound exactly as before. The parametric bands (ids 7 and up)
// are off by default and are skipped entirely while they are off. The frequency response the editor
// draws is computed from the same coefficients the audio path uses.
#pragma once

#include "audio/devices/device.hpp"
#include "baccan_fx/analyzer_core.hpp"
#include "baccan_fx/spectrum.hpp"
#include "baccan_fx/svf.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <numbers>

namespace baccan::fx {

class BaccanEq3 final : public audio::AudioDevice {
public:
    static constexpr std::uint32_t kBands = 6;
    static constexpr std::uint32_t kBandParams = 5;

    enum ParamId : std::uint8_t {
        HighPass     = 0,
        LowGainDb    = 1,
        MidFreq      = 2,
        MidGainDb    = 3,
        HighGainDb   = 4,
        Drive        = 5,
        OutputGainDb = 6,
        FirstBand    = 7,
        ParamCount   = FirstBand + kBands * kBandParams,
    };

    enum BandField : std::uint8_t { BandOn = 0, BandType = 1, BandFreq = 2, BandGain = 3, BandQ = 4 };

    enum class BandShape : std::uint8_t {
        Bell = 0,
        LowShelf,
        HighShelf,
        LowCut,      ///< 12 dB / octave
        LowCutSteep, ///< 24 dB / octave
        HighCut,
        HighCutSteep,
        Notch,
        Count
    };
    static constexpr std::uint32_t kShapes = static_cast<std::uint32_t>(BandShape::Count);

    static constexpr std::uint32_t band_param(std::uint32_t band, BandField field) noexcept {
        return FirstBand + band * kBandParams + field;
    }

    // ---- normalized <-> physical ---------------------------------------------------------------
    static float legacy_high_pass_hz(float n) noexcept { return 20.0F + 380.0F * (n * n); }
    static bool legacy_high_pass_active(float n) noexcept { return n > 0.01F; }
    static float norm_legacy_high_pass_hz(float hz) noexcept {
        return std::sqrt(std::clamp((hz - 20.0F) / 380.0F, 0.0F, 1.0F));
    }
    static float legacy_gain_db(float n) noexcept { return (n * 30.0F) - 15.0F; }
    static float norm_legacy_gain_db(float db) noexcept { return std::clamp((db + 15.0F) / 30.0F, 0.0F, 1.0F); }
    static float legacy_mid_hz(float n) noexcept { return 200.0F * std::pow(25.0F, n); }
    static float norm_legacy_mid_hz(float hz) noexcept {
        return std::clamp(std::log(hz / 200.0F) / std::log(25.0F), 0.0F, 1.0F);
    }
    static float legacy_output_db(float n) noexcept { return (n * 24.0F) - 12.0F; }

    static float band_hz(float n) noexcept { return 20.0F * std::pow(1000.0F, n); }
    static float norm_band_hz(float hz) noexcept {
        return std::clamp(std::log(hz / 20.0F) / std::log(1000.0F), 0.0F, 1.0F);
    }
    static float band_gain_db(float n) noexcept { return (n * 48.0F) - 24.0F; }
    static float norm_band_gain_db(float db) noexcept { return std::clamp((db + 24.0F) / 48.0F, 0.0F, 1.0F); }
    static float band_q(float n) noexcept { return 0.1F * std::pow(180.0F, n); }
    static float norm_band_q(float q) noexcept {
        return std::clamp(std::log(q / 0.1F) / std::log(180.0F), 0.0F, 1.0F);
    }
    static BandShape band_shape(float n) noexcept {
        return static_cast<BandShape>(
            std::lround(std::clamp(n, 0.0F, 1.0F) * static_cast<float>(kShapes - 1U)));
    }
    static float norm_band_shape(BandShape shape) noexcept {
        return static_cast<float>(shape) / static_cast<float>(kShapes - 1U);
    }
    static const char* shape_name(BandShape shape) noexcept {
        static constexpr std::array<const char*, kShapes> kNames{
            "Bell", "Low Shelf", "High Shelf", "Low Cut", "Low Cut Steep", "High Cut", "High Cut Steep", "Notch"};
        return kNames[std::min(static_cast<std::uint32_t>(shape), kShapes - 1U)];
    }
    /// True when the band's gain parameter changes the sound (bells and shelves).
    static bool shape_has_gain(BandShape shape) noexcept {
        return shape == BandShape::Bell || shape == BandShape::LowShelf || shape == BandShape::HighShelf;
    }

    // ---- settings and response -------------------------------------------------------------------
    struct Band {
        bool on = false;
        BandShape shape = BandShape::Bell;
        float hz = 1000.0F;
        float gain_db = 0.0F;
        float q = 0.7071F;
    };
    struct Settings {
        float high_pass_norm = 0.0F;
        float low_db = 0.0F;
        float mid_hz = 1000.0F;
        float mid_db = 0.0F;
        float high_db = 0.0F;
        float drive = 0.0F;
        float output_db = 0.0F;
        std::array<Band, kBands> bands{};
    };

    /// The filter sections of one parametric band (two for the steep cuts).
    struct Sections {
        std::array<SvfCoeffs, 2> coeffs{};
        std::uint32_t count = 1;
    };
    static Sections make_sections(BandShape shape, float hz, float gain_db, float q, double sample_rate) noexcept {
        const float g = svf_prewarp(hz, sample_rate);
        Sections s;
        switch (shape) {
        case BandShape::Bell: s.coeffs[0] = svf_make(SvfShape::Bell, g, q, gain_db); break;
        case BandShape::LowShelf: s.coeffs[0] = svf_make(SvfShape::LowShelf, g, q, gain_db); break;
        case BandShape::HighShelf: s.coeffs[0] = svf_make(SvfShape::HighShelf, g, q, gain_db); break;
        case BandShape::LowCut: s.coeffs[0] = svf_make(SvfShape::HighPass, g, q); break;
        case BandShape::HighCut: s.coeffs[0] = svf_make(SvfShape::LowPass, g, q); break;
        case BandShape::LowCutSteep:
        case BandShape::HighCutSteep: {
            // Fourth-order Butterworth at Q = 0.707; Q sets the resonance of the second section.
            const SvfShape kind = shape == BandShape::LowCutSteep ? SvfShape::HighPass : SvfShape::LowPass;
            s.coeffs[0] = svf_make(kind, g, 0.5411961F);
            s.coeffs[1] = svf_make(kind, g, 1.3065630F * q / 0.70710678F);
            s.count = 2;
            break;
        }
        case BandShape::Notch:
        case BandShape::Count: s.coeffs[0] = svf_make(SvfShape::Notch, g, q); break;
        }
        return s;
    }

    static std::complex<double> band_response(const Band& band, double hz, double sample_rate) noexcept {
        const Sections s = make_sections(band.shape, band.hz, band.gain_db, band.q, sample_rate);
        std::complex<double> h(1.0, 0.0);
        for (std::uint32_t i = 0; i < s.count; ++i) {
            h *= svf_response(s.coeffs[i], hz, sample_rate);
        }
        return h;
    }

    /// Response of the original high-pass and 3-band section.
    static std::complex<double> tone_response(const Settings& s, double hz, double sample_rate) noexcept {
        constexpr double kTwoPi = 2.0 * std::numbers::pi;
        const std::complex<double> z1 =
            std::polar(1.0, -kTwoPi * std::min(hz, 0.4999 * sample_rate) / sample_rate); // z^-1
        const auto one_pole = [&](double c) { return c / (1.0 - (1.0 - c) * z1); };
        const auto coeff = [&](double corner) { return 1.0 - std::exp(-kTwoPi * corner / sample_rate); };
        const auto gain = [](double db) { return std::pow(10.0, db * 0.05); };

        const std::complex<double> low = one_pole(coeff(160.0));
        const std::complex<double> upper =
            one_pole(coeff(std::min(static_cast<double>(s.mid_hz) * 1.8, sample_rate * 0.45)));
        std::complex<double> h =
            gain(s.low_db) * low + gain(s.mid_db) * (upper - low) + gain(s.high_db) * (1.0 - upper);
        if (legacy_high_pass_active(s.high_pass_norm)) {
            h *= 1.0 - one_pole(coeff(legacy_high_pass_hz(s.high_pass_norm)));
        }
        return h;
    }

    /// Magnitude in dB of the whole equalizer, without the drive saturation and the output gain.
    static double response_db(const Settings& s, double hz, double sample_rate) noexcept {
        std::complex<double> h = tone_response(s, hz, sample_rate);
        for (const Band& band : s.bands) {
            if (band.on) {
                h *= band_response(band, hz, sample_rate);
            }
        }
        return 20.0 * std::log10(std::abs(h) + 1e-12);
    }

    [[nodiscard]] Settings settings() const noexcept {
        const auto n = [this](std::uint32_t id) { return params_[id].load(std::memory_order_relaxed); };
        Settings s;
        s.high_pass_norm = n(HighPass);
        s.low_db = legacy_gain_db(n(LowGainDb));
        s.mid_hz = legacy_mid_hz(n(MidFreq));
        s.mid_db = legacy_gain_db(n(MidGainDb));
        s.high_db = legacy_gain_db(n(HighGainDb));
        s.drive = n(Drive);
        s.output_db = legacy_output_db(n(OutputGainDb));
        for (std::uint32_t b = 0; b < kBands; ++b) {
            Band& band = s.bands[b];
            band.on = n(band_param(b, BandOn)) >= 0.5F;
            band.shape = band_shape(n(band_param(b, BandType)));
            band.hz = band_hz(n(band_param(b, BandFreq)));
            band.gain_db = band_gain_db(n(band_param(b, BandGain)));
            band.q = band_q(n(band_param(b, BandQ)));
        }
        return s;
    }

    // ---- device -------------------------------------------------------------------------------
    BaccanEq3() noexcept {
        for (std::uint32_t i = 0; i < ParamCount; ++i) {
            params_[i].store(kParams[i].default_normalized, std::memory_order_relaxed);
        }
        activate(48000.0, 1024);
    }

    [[nodiscard]] const char* id() const noexcept override { return "baccan.eq3"; }
    [[nodiscard]] const char* name() const noexcept override { return "Baccan Equalizer"; }
    [[nodiscard]] audio::DeviceKind kind() const noexcept override {
        return audio::DeviceKind::AudioEffect;
    }
    [[nodiscard]] bool has_imgui_editor() const noexcept override { return true; }

    void activate(double sample_rate, std::uint32_t /*max_frames*/) noexcept override {
        sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
        published_rate_.store(sample_rate_, std::memory_order_relaxed);
        reset();
    }

    void reset() noexcept override {
        hp_l_  = 0.0F;
        hp_r_  = 0.0F;
        low_l_ = 0.0F;
        low_r_ = 0.0F;
        mid_l_ = 0.0F;
        mid_r_ = 0.0F;
        for (BandRuntime& band : bands_) {
            band = {};
        }
        control_ = 0;
        snap_ = true;
    }

    [[nodiscard]] std::uint32_t param_count() const noexcept override { return ParamCount; }
    [[nodiscard]] audio::ParamInfo param_info(std::uint32_t index) const noexcept override {
        return index < ParamCount ? kParams[index] : audio::ParamInfo{};
    }
    [[nodiscard]] float get_param_normalized(std::uint32_t param_id) const noexcept override {
        return param_id < ParamCount ? params_[param_id].load(std::memory_order_acquire) : 0.0F;
    }
    void set_param_normalized(std::uint32_t param_id, float value) noexcept override {
        if (param_id < ParamCount && std::isfinite(value)) {
            params_[param_id].store(std::clamp(value, 0.0F, 1.0F), std::memory_order_release);
        }
    }

    void format_param(std::uint32_t param_id, float normalized, char* buf,
                      std::size_t buf_size) const noexcept override {
        if (buf == nullptr || buf_size == 0) {
            return;
        }
        const float n = std::clamp(normalized, 0.0F, 1.0F);
        const auto number = [&](const char* format, float v) {
            std::snprintf(buf, buf_size, format, static_cast<double>(v));
        };
        if (param_id >= FirstBand && param_id < ParamCount) {
            switch (static_cast<BandField>((param_id - FirstBand) % kBandParams)) {
            case BandOn: std::snprintf(buf, buf_size, "%s", n >= 0.5F ? "On" : "Off"); break;
            case BandType: std::snprintf(buf, buf_size, "%s", shape_name(band_shape(n))); break;
            case BandFreq: {
                const float hz = band_hz(n);
                if (hz >= 999.5F) {
                    number("%.2f kHz", hz * 0.001F);
                } else {
                    number(hz < 99.95F ? "%.1f Hz" : "%.0f Hz", hz);
                }
                break;
            }
            case BandGain: number("%+.1f dB", band_gain_db(n)); break;
            case BandQ: number("%.2f", band_q(n)); break;
            }
            return;
        }
        switch (param_id) {
        case HighPass: number("%.0f Hz", legacy_high_pass_hz(n)); break;
        case MidFreq: number("%.0f Hz", legacy_mid_hz(n)); break;
        case LowGainDb:
        case MidGainDb:
        case HighGainDb: number("%+.1f dB", legacy_gain_db(n)); break;
        case OutputGainDb: number("%+.1f dB", legacy_output_db(n)); break;
        default: number("%.0f %%", n * 100.0F); break;
        }
    }

    // ---- factory presets ------------------------------------------------------------------------
    struct PresetBand {
        BandShape shape;
        float hz;
        float gain_db;
        float q;
    };
    struct Preset {
        const char* name;
        std::array<float, FirstBand> tone; ///< normalized values of ids 0..6
        std::uint32_t used;                ///< bands switched on, taken from the start of `bands`
        std::array<PresetBand, kBands> bands;
    };

    [[nodiscard]] std::uint32_t preset_count() const noexcept override {
        return static_cast<std::uint32_t>(kPresets.size());
    }
    [[nodiscard]] const char* preset_name(std::uint32_t index) const noexcept override {
        return index < kPresets.size() ? kPresets[index].name : "";
    }
    bool load_preset(std::uint32_t index) noexcept override {
        if (index >= kPresets.size()) {
            return false;
        }
        const Preset& preset = kPresets[index];
        for (std::uint32_t i = 0; i < FirstBand; ++i) {
            set_param_normalized(i, preset.tone[i]);
        }
        for (std::uint32_t b = 0; b < kBands; ++b) {
            for (std::uint32_t f = 0; f < kBandParams; ++f) {
                const std::uint32_t id = band_param(b, static_cast<BandField>(f));
                float v = kParams[id].default_normalized;
                if (b < preset.used) {
                    const PresetBand& band = preset.bands[b];
                    switch (static_cast<BandField>(f)) {
                    case BandOn: v = 1.0F; break;
                    case BandType: v = norm_band_shape(band.shape); break;
                    case BandFreq: v = norm_band_hz(band.hz); break;
                    case BandGain: v = norm_band_gain_db(band.gain_db); break;
                    case BandQ: v = norm_band_q(band.q); break;
                    }
                }
                set_param_normalized(id, v);
            }
        }
        return true;
    }

    // ---- analysis (UI thread) -------------------------------------------------------------------
    [[nodiscard]] SpectrumAnalyzer& input_analyzer() const noexcept { return in_analyzer_; }
    [[nodiscard]] SpectrumAnalyzer& output_analyzer() const noexcept { return out_analyzer_; }
    [[nodiscard]] const SignalTap& input_tap() const noexcept { return in_tap_; }
    [[nodiscard]] const SignalTap& output_tap() const noexcept { return out_tap_; }
    [[nodiscard]] double sample_rate() const noexcept { return published_rate_.load(std::memory_order_relaxed); }

    void process(const audio::ProcessContext& ctx) noexcept override {
        if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0) {
            return;
        }
        const auto sr = static_cast<float>(ctx.sample_rate > 1000.0 ? ctx.sample_rate : sample_rate_);
        in_tap_.push(ctx.in_l != nullptr ? ctx.in_l : ctx.out_l, ctx.in_r != nullptr ? ctx.in_r : ctx.out_r,
                     ctx.nframes); // before processing: the buffers may be the same
        const float hp_norm   = params_[HighPass].load(std::memory_order_relaxed);
        const float hp_hz     = legacy_high_pass_hz(hp_norm);
        const float low_db    = legacy_gain_db(params_[LowGainDb].load(std::memory_order_relaxed));
        const float mid_hz    = legacy_mid_hz(params_[MidFreq].load(std::memory_order_relaxed));
        const float mid_db    = legacy_gain_db(params_[MidGainDb].load(std::memory_order_relaxed));
        const float high_db   = legacy_gain_db(params_[HighGainDb].load(std::memory_order_relaxed));
        const float drive     = params_[Drive].load(std::memory_order_relaxed);
        const float out_db    = legacy_output_db(params_[OutputGainDb].load(std::memory_order_relaxed));

        const float low_gain  = std::pow(10.0F, low_db * 0.05F);
        const float mid_gain  = std::pow(10.0F, mid_db * 0.05F);
        const float high_gain = std::pow(10.0F, high_db * 0.05F);
        const float out_gain  = std::pow(10.0F, out_db * 0.05F);

        constexpr float kTwoPi = 2.0F * std::numbers::pi_v<float>;
        const float hp_c  = 1.0F - std::exp(-kTwoPi * hp_hz / sr);
        const float low_c = 1.0F - std::exp(-kTwoPi * 160.0F / sr);
        const float mid_c = 1.0F - std::exp(-kTwoPi * std::min(mid_hz * 1.8F, sr * 0.45F) / sr);

        // The parametric bands run only while one is on or still fading out.
        const Settings wanted = settings();
        bool parametric = false;
        for (std::uint32_t b = 0; b < kBands; ++b) {
            parametric = parametric || wanted.bands[b].on || bands_[b].mix > 0.0F;
        }
        const auto rate = static_cast<double>(sr);
        const float fade_step = 1.0F / (sr * 0.008F);
        const float glide = 1.0F - std::exp(-static_cast<float>(kControlInterval) / (sr * 0.015F));
        if (snap_) {
            for (std::uint32_t b = 0; b < kBands; ++b) {
                bands_[b].adopt(wanted.bands[b], rate);
                bands_[b].mix = wanted.bands[b].on ? 1.0F : 0.0F;
            }
            snap_ = false;
        }

        for (std::uint32_t i = 0; i < ctx.nframes; ++i) {
            const float in_l = ctx.in_l != nullptr ? ctx.in_l[i] : ctx.out_l[i];
            const float in_r = ctx.in_r != nullptr ? ctx.in_r[i] : ctx.out_r[i];

            hp_l_ += hp_c * (in_l - hp_l_);
            hp_r_ += hp_c * (in_r - hp_r_);
            const float x_l = (hp_norm > 0.01F) ? (in_l - hp_l_) : in_l;
            const float x_r = (hp_norm > 0.01F) ? (in_r - hp_r_) : in_r;

            low_l_ += low_c * (x_l - low_l_);
            low_r_ += low_c * (x_r - low_r_);
            mid_l_ += mid_c * (x_l - mid_l_);
            mid_r_ += mid_c * (x_r - mid_r_);

            const float band_low_l  = low_l_;
            const float band_mid_l  = mid_l_ - low_l_;
            const float band_high_l = x_l - mid_l_;

            const float band_low_r  = low_r_;
            const float band_mid_r  = mid_r_ - low_r_;
            const float band_high_r = x_r - mid_r_;

            float y_l = (band_low_l * low_gain) + (band_mid_l * mid_gain) + (band_high_l * high_gain);
            float y_r = (band_low_r * low_gain) + (band_mid_r * mid_gain) + (band_high_r * high_gain);

            if (parametric) {
                if (control_ == 0) {
                    for (std::uint32_t b = 0; b < kBands; ++b) {
                        bands_[b].control(wanted.bands[b], glide, rate);
                    }
                }
                control_ = (control_ + 1U) % kControlInterval;
                for (std::uint32_t b = 0; b < kBands; ++b) {
                    bands_[b].process(wanted.bands[b], fade_step, rate, y_l, y_r);
                }
            }

            if (drive > 0.001F) {
                const float dg = 1.0F + drive * 2.0F;
                y_l = (y_l * dg) / (1.0F + drive * std::abs(y_l * dg));
                y_r = (y_r * dg) / (1.0F + drive * std::abs(y_r * dg));
            }

            ctx.out_l[i] = y_l * out_gain;
            ctx.out_r[i] = y_r * out_gain;
        }
        const auto flush_one = [](float& s) noexcept {
            if (!std::isfinite(s) || std::fabs(s) < 1e-20F) {
                s = 0.0F;
            }
        };
        flush_one(hp_l_);
        flush_one(hp_r_);
        flush_one(low_l_);
        flush_one(low_r_);
        flush_one(mid_l_);
        flush_one(mid_r_);
        for (BandRuntime& band : bands_) {
            for (auto& channel : band.state) {
                for (SvfState& s : channel) {
                    s.flush();
                }
            }
        }
        out_tap_.push(ctx.out_l, ctx.out_r, ctx.nframes);
    }

private:
    static constexpr std::uint32_t kControlInterval = 16;

    /// Audio-thread state of one parametric band: smoothed values, coefficients and the fade used
    /// when it is switched on, off or to another shape.
    struct BandRuntime {
        BandShape shape = BandShape::Bell;
        float log_hz = 0.0F;
        float gain_db = 0.0F;
        float log_q = 0.0F;
        float mix = 0.0F;
        Sections sections{};
        std::array<std::array<SvfState, 2>, 2> state{}; ///< [channel][section]

        void update(double sample_rate) noexcept {
            sections = make_sections(shape, std::exp(log_hz), gain_db, std::exp(log_q), sample_rate);
        }
        /// Takes the wanted values at once and starts from silence.
        void adopt(const Band& wanted, double sample_rate) noexcept {
            shape = wanted.shape;
            log_hz = std::log(wanted.hz);
            gain_db = wanted.gain_db;
            log_q = std::log(wanted.q);
            state = {};
            update(sample_rate);
        }
        static float step_towards(float cur, float target, float c) noexcept {
            const float next = cur + c * (target - cur);
            return std::fabs(target - next) < 1e-4F ? target : next;
        }
        void control(const Band& wanted, float c, double sample_rate) noexcept {
            if (mix <= 0.0F || wanted.shape != shape) {
                return; // silent, or fading out before a change of shape (see process())
            }
            const float hz = std::log(wanted.hz);
            const float q = std::log(wanted.q);
            if (hz != log_hz || wanted.gain_db != gain_db || q != log_q) {
                log_hz = step_towards(log_hz, hz, c);
                gain_db = step_towards(gain_db, wanted.gain_db, c);
                log_q = step_towards(log_q, q, c);
                update(sample_rate);
            }
        }
        void process(const Band& wanted, float fade_step, double sample_rate, float& left, float& right) noexcept {
            if (mix <= 0.0F && wanted.on) {
                adopt(wanted, sample_rate); // about to fade in
            }
            const float target = wanted.on && wanted.shape == shape ? 1.0F : 0.0F;
            if (mix <= 0.0F && target <= 0.0F) {
                return;
            }
            mix = mix < target ? std::min(target, mix + fade_step) : std::max(target, mix - fade_step);
            float l = left;
            float r = right;
            for (std::uint32_t s = 0; s < sections.count; ++s) {
                l = state[0][s].tick(sections.coeffs[s], l);
                r = state[1][s].tick(sections.coeffs[s], r);
            }
            if (mix >= 1.0F) {
                left = l;
                right = r;
            } else {
                left += mix * (l - left);
                right += mix * (r - right);
            }
        }
    };

    static constexpr std::array<audio::ParamInfo, ParamCount> kParams{{
        {HighPass,     "High-Pass",   "Hz", 0.0F,  "FILTERS"},
        {LowGainDb,    "Low Gain",    "dB", 0.50F, "EQ BANDS"},
        {MidFreq,      "Mid Freq",    "Hz", 0.50F, "EQ BANDS"},
        {MidGainDb,    "Mid Gain",    "dB", 0.50F, "EQ BANDS"},
        {HighGainDb,   "High Gain",   "dB", 0.50F, "EQ BANDS"},
        {Drive,        "Drive",       "%",  0.0F,  "OUTPUT"},
        {OutputGainDb, "Output Gain", "dB", 0.50F, "OUTPUT"},
        // Parametric bands (appended). Frequencies: 40, 140, 350, 2500, 6000 and 16000 Hz.
        {7,  "Band 1 On",        "",   0.0F,      "BAND 1"},
        {8,  "Band 1 Type",      "",   0.428571F, "BAND 1"},
        {9,  "Band 1 Frequency", "Hz", 0.100343F, "BAND 1"},
        {10, "Band 1 Gain",      "dB", 0.5F,      "BAND 1"},
        {11, "Band 1 Q",         "",   0.376666F, "BAND 1"},
        {12, "Band 2 On",        "",   0.0F,      "BAND 2"},
        {13, "Band 2 Type",      "",   0.142857F, "BAND 2"},
        {14, "Band 2 Frequency", "Hz", 0.281699F, "BAND 2"},
        {15, "Band 2 Gain",      "dB", 0.5F,      "BAND 2"},
        {16, "Band 2 Q",         "",   0.376666F, "BAND 2"},
        {17, "Band 3 On",        "",   0.0F,      "BAND 3"},
        {18, "Band 3 Type",      "",   0.0F,      "BAND 3"},
        {19, "Band 3 Frequency", "Hz", 0.414346F, "BAND 3"},
        {20, "Band 3 Gain",      "dB", 0.5F,      "BAND 3"},
        {21, "Band 3 Q",         "",   0.376666F, "BAND 3"},
        {22, "Band 4 On",        "",   0.0F,      "BAND 4"},
        {23, "Band 4 Type",      "",   0.0F,      "BAND 4"},
        {24, "Band 4 Frequency", "Hz", 0.698970F, "BAND 4"},
        {25, "Band 4 Gain",      "dB", 0.5F,      "BAND 4"},
        {26, "Band 4 Q",         "",   0.376666F, "BAND 4"},
        {27, "Band 5 On",        "",   0.0F,      "BAND 5"},
        {28, "Band 5 Type",      "",   0.285714F, "BAND 5"},
        {29, "Band 5 Frequency", "Hz", 0.825707F, "BAND 5"},
        {30, "Band 5 Gain",      "dB", 0.5F,      "BAND 5"},
        {31, "Band 5 Q",         "",   0.376666F, "BAND 5"},
        {32, "Band 6 On",        "",   0.0F,      "BAND 6"},
        {33, "Band 6 Type",      "",   0.714286F, "BAND 6"},
        {34, "Band 6 Frequency", "Hz", 0.967697F, "BAND 6"},
        {35, "Band 6 Gain",      "dB", 0.5F,      "BAND 6"},
        {36, "Band 6 Q",         "",   0.376666F, "BAND 6"},
    }};

    static constexpr PresetBand kUnused{BandShape::Bell, 1000.0F, 0.0F, 0.7071F};
    static constexpr std::array<float, FirstBand> kFlatTone{0.0F, 0.50F, 0.50F, 0.50F, 0.50F, 0.0F, 0.50F};

    static constexpr std::array<Preset, 10> kPresets{{
        // The four original presets, unchanged.
        {"Flat Reference", {0.0F, 0.50F, 0.50F, 0.50F, 0.50F, 0.0F, 0.50F}, 0,
         {kUnused, kUnused, kUnused, kUnused, kUnused, kUnused}},
        {"Warm Bass & Air", {0.10F, 0.65F, 0.45F, 0.46F, 0.64F, 0.20F, 0.50F}, 0,
         {kUnused, kUnused, kUnused, kUnused, kUnused, kUnused}},
        {"Synth Lead Presence", {0.35F, 0.42F, 0.65F, 0.68F, 0.60F, 0.25F, 0.50F}, 0,
         {kUnused, kUnused, kUnused, kUnused, kUnused, kUnused}},
        {"Lo-Fi Telephone Filter", {0.85F, 0.10F, 0.52F, 0.78F, 0.15F, 0.45F, 0.55F}, 0,
         {kUnused, kUnused, kUnused, kUnused, kUnused, kUnused}},
        {"Voice - Clarity", kFlatTone, 4,
         {{{BandShape::LowCutSteep, 80.0F, 0.0F, 0.7071F},
           {BandShape::Bell, 300.0F, -3.0F, 1.0F},
           {BandShape::Bell, 3500.0F, 3.0F, 0.9F},
           {BandShape::HighShelf, 10000.0F, 2.5F, 0.7071F},
           kUnused, kUnused}}},
        {"Voice - Rumble and Mud", kFlatTone, 3,
         {{{BandShape::LowCutSteep, 70.0F, 0.0F, 0.7071F},
           {BandShape::Bell, 250.0F, -4.0F, 1.4F},
           {BandShape::Bell, 500.0F, -2.0F, 1.2F},
           kUnused, kUnused, kUnused}}},
        {"Voice - Tame Sibilance", kFlatTone, 2,
         {{{BandShape::Bell, 6500.0F, -5.0F, 2.5F},
           {BandShape::HighShelf, 11000.0F, -2.0F, 0.7071F},
           kUnused, kUnused, kUnused, kUnused}}},
        {"Mains Hum 50 Hz", kFlatTone, 4,
         {{{BandShape::Notch, 50.0F, 0.0F, 12.0F},
           {BandShape::Notch, 100.0F, 0.0F, 14.0F},
           {BandShape::Notch, 150.0F, 0.0F, 16.0F},
           {BandShape::Notch, 200.0F, 0.0F, 16.0F},
           kUnused, kUnused}}},
        {"De-Harsh", kFlatTone, 3,
         {{{BandShape::Bell, 3200.0F, -3.5F, 2.0F},
           {BandShape::Bell, 5000.0F, -2.0F, 2.5F},
           {BandShape::HighShelf, 12000.0F, 1.5F, 0.7071F},
           kUnused, kUnused, kUnused}}},
        {"Master - Gentle Smile", kFlatTone, 3,
         {{{BandShape::LowShelf, 90.0F, 1.5F, 0.7071F},
           {BandShape::Bell, 400.0F, -1.0F, 0.6F},
           {BandShape::HighShelf, 10000.0F, 2.0F, 0.7071F},
           kUnused, kUnused, kUnused}}},
    }};

    double                                     sample_rate_{48000.0};
    std::atomic<double>                        published_rate_{48000.0};
    float                                      hp_l_{0.0F};
    float                                      hp_r_{0.0F};
    float                                      low_l_{0.0F};
    float                                      low_r_{0.0F};
    float                                      mid_l_{0.0F};
    float                                      mid_r_{0.0F};
    std::array<BandRuntime, kBands>            bands_{};
    std::uint32_t                              control_{0};
    bool                                       snap_{true};
    std::array<std::atomic<float>, ParamCount> params_{};
    SignalTap                                  in_tap_;
    SignalTap                                  out_tap_;
    mutable SpectrumAnalyzer                   in_analyzer_;  ///< UI thread only
    mutable SpectrumAnalyzer                   out_analyzer_; ///< UI thread only
};

} // namespace baccan::fx
