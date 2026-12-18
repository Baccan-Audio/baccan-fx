// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Baccan Effector (baccan.effector): one box, ten creative effects that the suite did not have yet.
// The Effect parameter picks the algorithm; the same seven knobs (Rate, Depth, Color, Feedback,
// Stereo, Mix, Output) drive every one of them, and what they mean in each mode is shown in their
// displayed value and documented below.
//
//   Phaser        6-stage all-pass sweep with resonance          Color: centre frequency
//   Flanger       short modulated delay, +/- feedback            Color: sweep range (ms)
//   Bitcrusher    8-bit style bit-depth + sample-rate reduction  Depth: bits, Color: rate, Feedback: drive
//   Ring Mod      carrier multiply, sine to square               Color: carrier Hz, Feedback: shape
//   Tremolo       amplitude LFO, sine to square, auto-pan        Color: shape, Stereo 100 % = auto-pan
//   Wavefolder    sine folding with asymmetry                    Depth: drive, Color: bias, Feedback: tone
//   Freq Shifter  Hilbert (Bode) shifter, barber-pole feedback   Color: shift Hz (+/-), Stereo: spread
//   Vowel         three-formant "talking" filter, A E I O U      Color: vowel, Feedback: resonance
//   Stutter       repeats the last slice with a probability      Color: slice length, Depth: chance
//   Resonator     tuned comb (Karplus-like), metallic drones     Color: pitch, Feedback: sustain
//
// Real time: process() never allocates or locks (the stutter memory is allocated in the
// constructor); a change of Effect clears the new algorithm's state and fades its wet path in over
// 10 ms, so switching while playing does not click. At Mix 0 the output is the input times Output.
#pragma once

#include "audio/devices/device.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numbers>
#include <vector>

namespace baccan::fx {

enum class EffectorMode : std::uint8_t {
    Phaser = 0,
    Flanger,
    Bitcrusher,
    RingMod,
    Tremolo,
    Wavefolder,
    FreqShifter,
    Vowel,
    Stutter,
    Resonator,
};

class BaccanEffector final : public audio::AudioDevice {
public:
    static constexpr std::uint32_t kModeCount = 10;
    static constexpr std::size_t kDelaySize = 16384;        ///< flanger and resonator (85 ms at 192 kHz)
    static constexpr std::size_t kStutterSize = 1U << 18U;  ///< 1.36 s at 192 kHz

    enum ParamId : std::uint8_t {
        Effect     = 0,
        Rate       = 1,
        Depth      = 2,
        Color      = 3,
        Feedback   = 4,
        Stereo     = 5,
        Mix        = 6,
        Output     = 7,
        ParamCount = 8,
    };

    explicit BaccanEffector(bool default_full_wet = false) {
        for (std::uint32_t i = 0; i < ParamCount; ++i) {
            params_[i].store(kParams[i].default_normalized, std::memory_order_relaxed);
        }
        if (default_full_wet) {
            params_[Mix].store(1.0F, std::memory_order_relaxed);
        }
        stutter_l_.assign(kStutterSize, 0.0F);
        stutter_r_.assign(kStutterSize, 0.0F);
        activate(48000.0, 1024);
    }

    [[nodiscard]] const char* id() const noexcept override { return "baccan.effector"; }
    [[nodiscard]] const char* name() const noexcept override { return "Baccan Effector"; }
    [[nodiscard]] audio::DeviceKind kind() const noexcept override {
        return audio::DeviceKind::AudioEffect;
    }

    void activate(double sample_rate, std::uint32_t /*max_frames*/) noexcept override {
        sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
        mix_smoother_.set_sample_rate(sample_rate_, 8.0F);
        mix_smoother_.reset(params_[Mix].load(std::memory_order_relaxed));
        gain_smoother_.set_sample_rate(sample_rate_, 8.0F);
        gain_smoother_.reset(db_to_gain(output_db_for(params_[Output].load(std::memory_order_relaxed))));
        reset();
    }

    void reset() noexcept override {
        lfo_phase_ = 0.0F;
        carrier_phase_ = 0.0;
        shift_phase_ = {0.0, 0.0};
        rng_ = 0x9E3779B9U;
        current_mode_ = mode_for(params_[Effect].load(std::memory_order_relaxed));
        clear_mode_state();
        wet_ramp_ = 1.0F;
    }

    [[nodiscard]] std::uint32_t param_count() const noexcept override { return ParamCount; }
    [[nodiscard]] audio::ParamInfo param_info(std::uint32_t index) const noexcept override {
        return index < ParamCount ? kParams[index] : audio::ParamInfo{};
    }
    [[nodiscard]] float get_param_normalized(std::uint32_t param_id) const noexcept override {
        return param_id < ParamCount ? params_[param_id].load(std::memory_order_acquire) : 0.0F;
    }
    void set_param_normalized(std::uint32_t param_id, float value) noexcept override {
        if (param_id < ParamCount) {
            params_[param_id].store(std::clamp(value, 0.0F, 1.0F), std::memory_order_release);
        }
    }

    // ---- parameter mapping (public so tests and editors share it) ------------------------------
    static std::uint32_t step_of(float n, std::uint32_t steps) noexcept {
        return static_cast<std::uint32_t>(std::lround(std::clamp(n, 0.0F, 1.0F) * static_cast<float>(steps - 1U)));
    }
    static EffectorMode mode_for(float n) noexcept { return static_cast<EffectorMode>(step_of(n, kModeCount)); }
    static float mode_normalized(EffectorMode m) noexcept {
        return static_cast<float>(static_cast<std::uint32_t>(m)) / static_cast<float>(kModeCount - 1U);
    }
    static const char* mode_name(EffectorMode m) noexcept {
        static constexpr std::array<const char*, kModeCount> kNames{
            "Phaser", "Flanger", "Bitcrusher", "Ring Mod", "Tremolo",
            "Wavefolder", "Freq Shifter", "Vowel", "Stutter", "Resonator"};
        return kNames[static_cast<std::size_t>(m)];
    }
    static float rate_hz_for(float n) noexcept { return 0.02F * std::pow(1000.0F, std::clamp(n, 0.0F, 1.0F)); }
    static float output_db_for(float n) noexcept { return -12.0F + 24.0F * std::clamp(n, 0.0F, 1.0F); }
    static float phaser_centre_hz(float c) noexcept { return 150.0F * std::exp2(5.0F * c); }   // 150..4800 Hz
    static float flanger_range_ms(float c) noexcept { return 0.5F + 9.5F * c; }               // 0.5..10 ms
    static float crush_bits(float d) noexcept { return 16.0F - 14.0F * d; }                   // 16..2 bits
    static float crush_rate_ratio(float c) noexcept { return std::exp2(-7.0F * c); }          // 1 .. 1/128
    static float ring_carrier_hz(float c) noexcept { return 20.0F * std::exp2(8.0F * c); }    // 20..5120 Hz
    static float shift_hz(float c) noexcept {                                                 // -1000..+1000 Hz
        const float b = 2.0F * std::clamp(c, 0.0F, 1.0F) - 1.0F;
        return 1000.0F * b * std::fabs(b);
    }
    static float stutter_ms(float c) noexcept { return 20.0F * std::exp2(5.0F * c); }         // 20..640 ms
    static float resonator_hz(float c) noexcept { return 40.0F * std::exp2(5.6F * c); }       // 40..~1940 Hz

    void format_param(std::uint32_t param_id, float normalized, char* buf,
                      std::size_t buf_size) const noexcept override {
        if (buf == nullptr || buf_size == 0) {
            return;
        }
        const float n = std::clamp(normalized, 0.0F, 1.0F);
        const EffectorMode mode = mode_for(params_[Effect].load(std::memory_order_relaxed));
        const auto pct = [&] { std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F)); };
        switch (param_id) {
        case Effect: std::snprintf(buf, buf_size, "%s", mode_name(mode_for(n))); break;
        case Rate: std::snprintf(buf, buf_size, "%.2f Hz", static_cast<double>(rate_hz_for(n))); break;
        case Output: std::snprintf(buf, buf_size, "%+.1f dB", static_cast<double>(output_db_for(n))); break;
        case Depth:
            if (mode == EffectorMode::Bitcrusher) {
                std::snprintf(buf, buf_size, "%.1f bit", static_cast<double>(crush_bits(n)));
            } else {
                pct();
            }
            break;
        case Color:
            switch (mode) {
            case EffectorMode::Phaser: std::snprintf(buf, buf_size, "%.0f Hz", static_cast<double>(phaser_centre_hz(n))); break;
            case EffectorMode::Flanger: std::snprintf(buf, buf_size, "%.2f ms", static_cast<double>(flanger_range_ms(n))); break;
            case EffectorMode::Bitcrusher:
                std::snprintf(buf, buf_size, "%.0f Hz", static_cast<double>(crush_rate_ratio(n)) * sample_rate_);
                break;
            case EffectorMode::RingMod: std::snprintf(buf, buf_size, "%.1f Hz", static_cast<double>(ring_carrier_hz(n))); break;
            case EffectorMode::FreqShifter: std::snprintf(buf, buf_size, "%+.1f Hz", static_cast<double>(shift_hz(n))); break;
            case EffectorMode::Stutter: std::snprintf(buf, buf_size, "%.0f ms", static_cast<double>(stutter_ms(n))); break;
            case EffectorMode::Resonator: std::snprintf(buf, buf_size, "%.1f Hz", static_cast<double>(resonator_hz(n))); break;
            case EffectorMode::Vowel: std::snprintf(buf, buf_size, "%.2f", static_cast<double>(4.0F * n)); break;
            default: pct(); break;
            }
            break;
        default: pct(); break;
        }
    }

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
        const Preset& p = kPresets[index];
        set_param_normalized(Effect, mode_normalized(p.mode));
        for (std::uint32_t i = 1; i < ParamCount; ++i) {
            set_param_normalized(i, p.values[i - 1U]);
        }
        return true;
    }

    void process(const audio::ProcessContext& ctx) noexcept override {
        if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0) {
            return;
        }
        const double sr_d = ctx.sample_rate > 1000.0 ? ctx.sample_rate : sample_rate_;
        if (sr_d != sample_rate_) {
            sample_rate_ = sr_d;
        }
        const auto sr = static_cast<float>(sr_d);

        const EffectorMode mode = mode_for(params_[Effect].load(std::memory_order_relaxed));
        if (mode != current_mode_) {
            current_mode_ = mode;
            clear_mode_state();
            wet_ramp_ = 0.0F;
        }
        const float ramp_step = 1.0F / (0.010F * sr);

        Block b;
        b.sr = sr;
        b.rate = rate_hz_for(params_[Rate].load(std::memory_order_relaxed));
        b.depth = params_[Depth].load(std::memory_order_relaxed);
        b.color = params_[Color].load(std::memory_order_relaxed);
        b.feedback = params_[Feedback].load(std::memory_order_relaxed);
        b.stereo = params_[Stereo].load(std::memory_order_relaxed);
        mix_smoother_.set_target(params_[Mix].load(std::memory_order_relaxed));
        gain_smoother_.set_target(db_to_gain(output_db_for(params_[Output].load(std::memory_order_relaxed))));
        prepare_block(b);

        const float lfo_inc = b.rate / sr;
        const float right_offset = 0.5F * b.stereo;
        bool finite = true;
        for (std::uint32_t i = 0; i < ctx.nframes; ++i) {
            const float in_l = ctx.in_l != nullptr ? ctx.in_l[i] : ctx.out_l[i];
            const float in_r = ctx.in_r != nullptr ? ctx.in_r[i] : ctx.out_r[i];
            const float lfo_l = lfo_phase_;
            float lfo_r = lfo_phase_ + right_offset;
            if (lfo_r >= 1.0F) {
                lfo_r -= 1.0F;
            }
            lfo_phase_ += lfo_inc;
            if (lfo_phase_ >= 1.0F) {
                lfo_phase_ -= 1.0F;
            }

            float wet_l = in_l;
            float wet_r = in_r;
            process_sample(b, in_l, in_r, lfo_l, lfo_r, wet_l, wet_r);

            if (wet_ramp_ < 1.0F) {
                wet_ramp_ = std::min(1.0F, wet_ramp_ + ramp_step);
                wet_l = in_l + wet_ramp_ * (wet_l - in_l);
                wet_r = in_r + wet_ramp_ * (wet_r - in_r);
            }
            const float mix = mix_smoother_.next();
            const float gain = gain_smoother_.next();
            const float out_l = gain * (in_l + mix * (wet_l - in_l));
            const float out_r = gain * (in_r + mix * (wet_r - in_r));
            finite = finite && std::isfinite(out_l) && std::isfinite(out_r);
            ctx.out_l[i] = out_l;
            ctx.out_r[i] = out_r;
        }
        if (!finite) { // a blown-up feedback path (never expected): pass the input and start over
            for (std::uint32_t i = 0; i < ctx.nframes; ++i) {
                ctx.out_l[i] = ctx.in_l != nullptr ? ctx.in_l[i] : 0.0F;
                ctx.out_r[i] = ctx.in_r != nullptr ? ctx.in_r[i] : 0.0F;
            }
            clear_mode_state();
            wet_ramp_ = 0.0F;
        }
    }

private:
    static constexpr float kTwoPi = 2.0F * std::numbers::pi_v<float>;
    static constexpr std::size_t kPhaserStages = 6;

    struct Preset {
        const char*          name;
        EffectorMode         mode;
        std::array<float, 7> values; ///< Rate, Depth, Color, Feedback, Stereo, Mix, Output
    };

    /// Per-block values derived from the parameters.
    struct Block {
        float sr = 48000.0F;
        float rate = 1.0F;
        float depth = 0.5F;
        float color = 0.5F;
        float feedback = 0.0F;
        float stereo = 0.0F;
        // derived
        float a = 0.0F;
        float b = 0.0F;
        float c = 0.0F;
        float d = 0.0F;
    };

    /// First-order all-pass section (phaser).
    struct AllPass1 {
        float s = 0.0F;
        float run(float x, float a) noexcept {
            const float y = a * x + s;
            s = x - a * y;
            return y;
        }
    };

    /// Second-order all-pass of the Hilbert pair: y = a2 (x + y[n-2]) - x[n-2].
    struct AllPass2 {
        float x1 = 0.0F, x2 = 0.0F, y1 = 0.0F, y2 = 0.0F;
        float run(float x, float a2) noexcept {
            const float y = a2 * (x + y2) - x2;
            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = y;
            return y;
        }
    };

    /// 90-degree phase-difference network (O. Niemitalo's 8th-order IIR Hilbert pair).
    struct Hilbert {
        std::array<AllPass2, 4> re{};
        std::array<AllPass2, 4> im{};
        float re_delay = 0.0F;
        void run(float x, float& out_re, float& out_im) noexcept {
            static constexpr std::array<float, 4> kA{0.6923878F, 0.9360654322959F, 0.9882295226860F, 0.9987488452737F};
            static constexpr std::array<float, 4> kB{0.4021921162426F, 0.8561710882420F, 0.9722909545651F, 0.9952884791278F};
            float a = x;
            float b = x;
            for (std::size_t k = 0; k < 4; ++k) {
                a = re[k].run(a, kA[k] * kA[k]);
                b = im[k].run(b, kB[k] * kB[k]);
            }
            out_re = re_delay; // the first path is delayed by one sample
            re_delay = a;
            out_im = b;
        }
    };

    /// Trapezoidal SVF band-pass with unity peak gain (A. Simper).
    struct BandPass {
        float ic1 = 0.0F, ic2 = 0.0F;
        float run(float x, float g, float k) noexcept {
            const float a1 = 1.0F / (1.0F + g * (g + k));
            const float a2 = g * a1;
            const float a3 = g * a2;
            const float v3 = x - ic2;
            const float v1 = a1 * ic1 + a2 * v3;
            const float v2 = ic2 + a2 * ic1 + a3 * v3;
            ic1 = 2.0F * v1 - ic1;
            ic2 = 2.0F * v2 - ic2;
            return k * v1;
        }
    };

    struct Channel {
        std::array<AllPass1, kPhaserStages> phaser{};
        float phaser_last = 0.0F;
        std::array<float, kDelaySize> delay{};
        float delay_last = 0.0F;
        float damp = 0.0F;
        float hold = 0.0F;
        float hold_phase = 1.0F;
        float tone = 0.0F;
        float dc_x = 0.0F, dc_y = 0.0F;
        Hilbert hilbert{};
        float shift_last = 0.0F;
        std::array<BandPass, 3> formant{};
    };

    static float db_to_gain(float db) noexcept { return std::pow(10.0F, db * 0.05F); }
    static float sine(float phase) noexcept { return std::sin(phase * kTwoPi); }
    static float triangle(float phase) noexcept { return 4.0F * std::fabs(phase - 0.5F) - 1.0F; }
    static float soft_square(float s, float hardness) noexcept {
        const float k = 1.0F + 20.0F * hardness;
        return std::tanh(s * k) / std::tanh(k);
    }

    float read_delay(const Channel& ch, float delay_samples) const noexcept {
        const float d = std::clamp(delay_samples, 1.0F, static_cast<float>(kDelaySize - 2U));
        const float rpos = static_cast<float>(delay_pos_ + kDelaySize) - d;
        const auto i0 = static_cast<std::size_t>(rpos);
        const float frac = rpos - static_cast<float>(i0);
        const float s0 = ch.delay[i0 % kDelaySize];
        const float s1 = ch.delay[(i0 + 1U) % kDelaySize];
        return s0 + frac * (s1 - s0);
    }

    std::uint32_t next_random() noexcept {
        rng_ = rng_ * 1664525U + 1013904223U;
        return rng_;
    }

    void clear_mode_state() noexcept {
        for (Channel* ch : {&left_, &right_}) {
            ch->phaser = {};
            ch->phaser_last = 0.0F;
            ch->delay.fill(0.0F);
            ch->delay_last = 0.0F;
            ch->damp = 0.0F;
            ch->hold = 0.0F;
            ch->hold_phase = 1.0F;
            ch->tone = 0.0F;
            ch->dc_x = 0.0F;
            ch->dc_y = 0.0F;
            ch->hilbert = {};
            ch->shift_last = 0.0F;
            ch->formant = {};
        }
        delay_pos_ = 0;
        stutter_write_ = 0;
        stutter_count_ = 0;
        stutter_len_ = 0;
        stutter_start_ = 0;
        stutter_active_ = false;
        stutter_gain_ = 1.0F;
        stutter_mix_ = 0.0F;
        formant_counter_ = 0;
    }

    void prepare_block(Block& b) noexcept {
        switch (current_mode_) {
        case EffectorMode::Bitcrusher: {
            b.a = std::exp2(crush_bits(b.depth) - 1.0F);         // quantizer steps per unit
            b.b = crush_rate_ratio(b.color);                     // held samples per input sample
            b.c = 1.0F + 9.0F * b.feedback;                      // drive into the clipper
            break;
        }
        case EffectorMode::Wavefolder: {
            b.a = 1.0F + 11.0F * b.depth;                         // drive
            b.b = b.color - 0.5F;                                 // bias (even harmonics)
            const float fc = 20000.0F * std::exp2(-6.0F * b.feedback);
            b.c = 1.0F - std::exp(-kTwoPi * std::min(fc, 0.45F * b.sr) / b.sr); // tone low-pass
            b.d = 1.0F - 2.0F * std::numbers::pi_v<float> * 10.0F / b.sr;      // DC blocker pole
            break;
        }
        default: break;
        }
    }

    void process_sample(const Block& b, float in_l, float in_r, float lfo_l, float lfo_r,
                        float& out_l, float& out_r) noexcept {
        switch (current_mode_) {
        case EffectorMode::Phaser: {
            const float fb = 0.85F * b.feedback;
            const float centre = phaser_centre_hz(b.color);
            const auto run = [&](Channel& ch, float x, float lfo) {
                const float f = std::min(centre * std::exp2(2.5F * b.depth * sine(lfo)), 0.45F * b.sr);
                const float t = std::tan(std::numbers::pi_v<float> * f / b.sr);
                const float a = (t - 1.0F) / (t + 1.0F);
                float y = x + fb * ch.phaser_last;
                for (auto& st : ch.phaser) {
                    y = st.run(y, a);
                }
                ch.phaser_last = std::tanh(y);
                return 0.5F * (x + y);
            };
            out_l = run(left_, in_l, lfo_l);
            out_r = run(right_, in_r, lfo_r);
            break;
        }
        case EffectorMode::Flanger: {
            const float fb = 0.92F * (2.0F * b.feedback - 1.0F);
            const float range = flanger_range_ms(b.color);
            const auto run = [&](Channel& ch, float x, float lfo) {
                const float ms = 0.1F + 0.5F * range * (1.0F + b.depth * triangle(lfo));
                const float d = read_delay(ch, ms * 0.001F * b.sr);
                ch.delay[delay_pos_] = x + fb * std::tanh(d); // saturating loop: loud input cannot run away
                return 0.5F * (x + d);
            };
            out_l = run(left_, in_l, lfo_l);
            out_r = run(right_, in_r, lfo_r);
            delay_pos_ = (delay_pos_ + 1U) % kDelaySize;
            break;
        }
        case EffectorMode::Bitcrusher: {
            const auto run = [&](Channel& ch, float x, float ratio) {
                ch.hold_phase += ratio;
                if (ch.hold_phase >= 1.0F) {
                    ch.hold_phase -= std::floor(ch.hold_phase);
                    const float driven = std::clamp(x * b.c, -1.0F, 1.0F);
                    ch.hold = std::round(driven * b.a) / b.a;
                }
                return ch.hold;
            };
            out_l = run(left_, in_l, b.b);
            out_r = run(right_, in_r, std::min(1.0F, b.b * (1.0F + 0.25F * b.stereo)));
            break;
        }
        case EffectorMode::RingMod: {
            const float vib = std::exp2(b.depth * sine(lfo_l));
            const double inc = static_cast<double>(ring_carrier_hz(b.color) * vib / b.sr);
            const float phase = static_cast<float>(carrier_phase_);
            float phase_r = phase + 0.5F * b.stereo;
            phase_r -= std::floor(phase_r);
            out_l = in_l * soft_square(sine(phase), b.feedback);
            out_r = in_r * soft_square(sine(phase_r), b.feedback);
            carrier_phase_ += inc;
            carrier_phase_ -= std::floor(carrier_phase_);
            break;
        }
        case EffectorMode::Tremolo: {
            const auto gain = [&](float lfo) {
                return 1.0F - b.depth * 0.5F * (1.0F - soft_square(sine(lfo), b.color));
            };
            out_l = in_l * gain(lfo_l);
            out_r = in_r * gain(lfo_r);
            break;
        }
        case EffectorMode::Wavefolder: {
            constexpr float kHalfPi = 0.5F * std::numbers::pi_v<float>;
            const float rest = std::sin(kHalfPi * b.b);
            const auto run = [&](Channel& ch, float x) {
                float y = 0.7F * (std::sin(kHalfPi * (x * b.a + b.b)) - rest);
                ch.tone += b.c * (y - ch.tone);
                y = ch.tone;
                const float dc = y - ch.dc_x + b.d * ch.dc_y; // DC blocker
                ch.dc_x = y;
                ch.dc_y = dc;
                return dc;
            };
            out_l = run(left_, in_l);
            out_r = run(right_, in_r);
            break;
        }
        case EffectorMode::FreqShifter: {
            const float fb = 0.9F * b.feedback;
            const float base = shift_hz(b.color) + 250.0F * b.depth * sine(lfo_l);
            const std::array<float, 2> shift{base, base * (1.0F - 2.0F * b.stereo)};
            const auto run = [&](Channel& ch, float x, std::size_t side) {
                float re = 0.0F;
                float im = 0.0F;
                ch.hilbert.run(x + fb * ch.shift_last, re, im);
                const auto th = static_cast<float>(shift_phase_[side]) * kTwoPi;
                const float y = re * std::cos(th) + im * std::sin(th);
                shift_phase_[side] += static_cast<double>(shift[side] / b.sr);
                shift_phase_[side] -= std::floor(shift_phase_[side]);
                ch.shift_last = std::tanh(y);
                return y;
            };
            out_l = run(left_, in_l, 0);
            out_r = run(right_, in_r, 1);
            break;
        }
        case EffectorMode::Vowel: {
            if (formant_counter_ == 0) {
                const float k = 1.0F / (4.0F + 16.0F * b.feedback);
                const auto tune = [&](std::array<float, 3>& g, float lfo) {
                    const float pos = 4.0F * std::clamp(b.color + 0.5F * b.depth * sine(lfo), 0.0F, 1.0F);
                    const auto lo = std::min<std::size_t>(static_cast<std::size_t>(pos), 3U);
                    const float frac = pos - static_cast<float>(lo);
                    for (std::size_t f = 0; f < 3; ++f) {
                        const float hz = std::exp(std::log(kFormants[lo][f]) * (1.0F - frac) +
                                                  std::log(kFormants[lo + 1U][f]) * frac);
                        g[f] = std::tan(std::numbers::pi_v<float> * std::min(hz, 0.45F * b.sr) / b.sr);
                    }
                };
                tune(formant_g_l_, lfo_l);
                tune(formant_g_r_, lfo_r);
                formant_k_ = k;
            }
            formant_counter_ = (formant_counter_ + 1U) % 16U;
            static constexpr std::array<float, 3> kGain{1.6F, 1.0F, 0.6F};
            const auto run = [&](Channel& ch, float x, const std::array<float, 3>& g) {
                float y = 0.0F;
                for (std::size_t f = 0; f < 3; ++f) {
                    y += kGain[f] * ch.formant[f].run(x, g[f], formant_k_);
                }
                return y;
            };
            out_l = run(left_, in_l, formant_g_l_);
            out_r = run(right_, in_r, formant_g_r_);
            break;
        }
        case EffectorMode::Stutter: {
            stutter_l_[stutter_write_] = in_l;
            stutter_r_[stutter_write_] = in_r;
            stutter_write_ = (stutter_write_ + 1U) & (kStutterSize - 1U);
            if (stutter_len_ == 0) {
                stutter_len_ = std::clamp<std::size_t>(static_cast<std::size_t>(stutter_ms(b.color) * 0.001F * b.sr),
                                                       64U, kStutterSize / 2U);
            }
            if (++stutter_count_ >= stutter_len_) { // slice boundary: repeat the slice just heard?
                stutter_count_ = 0;
                const float roll = static_cast<float>(next_random() >> 8U) * (1.0F / 16777216.0F);
                const bool repeat = roll < b.depth;
                if (repeat && !stutter_active_) {
                    stutter_start_ = (stutter_write_ + kStutterSize - stutter_len_) & (kStutterSize - 1U);
                    stutter_gain_ = 1.0F;
                } else if (repeat) {
                    stutter_gain_ *= 1.0F - 0.6F * b.feedback;
                } else {
                    stutter_len_ = std::clamp<std::size_t>(static_cast<std::size_t>(stutter_ms(b.color) * 0.001F * b.sr),
                                                           64U, kStutterSize / 2U);
                }
                stutter_active_ = repeat;
            }
            const float target = stutter_active_ ? 1.0F : 0.0F;
            stutter_mix_ += (target - stutter_mix_) * (1.0F / (0.002F * b.sr));
            float rep_l = 0.0F;
            float rep_r = 0.0F;
            if (stutter_mix_ > 1.0e-4F) {
                const std::size_t pos = (stutter_start_ + stutter_count_) & (kStutterSize - 1U);
                const float edge = 0.003F * b.sr; // fade the loop's ends
                const float n = static_cast<float>(stutter_count_);
                const float w = std::min({1.0F, n / edge, (static_cast<float>(stutter_len_) - n) / edge});
                rep_l = stutter_l_[pos] * w * stutter_gain_;
                rep_r = stutter_r_[pos] * w * stutter_gain_;
            }
            out_l = in_l + stutter_mix_ * (rep_l - in_l);
            out_r = in_r + stutter_mix_ * (rep_r - in_r);
            break;
        }
        case EffectorMode::Resonator: {
            const float fb = 0.5F + 0.495F * b.feedback;
            const float base = resonator_hz(b.color);
            const auto run = [&](Channel& ch, float x, float lfo, float transpose) {
                const float hz = base * transpose * std::exp2(0.125F * b.depth * sine(lfo));
                const float d = read_delay(ch, b.sr / hz);
                ch.damp += 0.6F * (d - ch.damp);
                ch.delay[delay_pos_] = x + fb * ch.damp;
                return 2.0F * (1.0F - fb) * ch.damp;
            };
            out_l = run(left_, in_l, lfo_l, 1.0F);
            out_r = run(right_, in_r, lfo_r, std::exp2(b.stereo * 7.0F / 12.0F)); // up to a fifth
            delay_pos_ = (delay_pos_ + 1U) % kDelaySize;
            break;
        }
        }
    }

    // F1 F2 F3 of A E I O U (Hz)
    static constexpr std::array<std::array<float, 3>, 5> kFormants{{
        {800.0F, 1150.0F, 2900.0F},
        {400.0F, 1700.0F, 2600.0F},
        {270.0F, 2140.0F, 2950.0F},
        {450.0F, 800.0F, 2830.0F},
        {325.0F, 700.0F, 2700.0F},
    }};

    static constexpr std::array<audio::ParamInfo, ParamCount> kParams{{
        {Effect,   "Effect",   "",   0.0F,  "EFFECT"},
        {Rate,     "Rate",     "Hz", 0.45F, "MOTION"},
        {Depth,    "Depth",    "%",  0.6F,  "MOTION"},
        {Color,    "Color",    "",   0.4F,  "TONE"},
        {Feedback, "Feedback", "%",  0.4F,  "TONE"},
        {Stereo,   "Stereo",   "%",  0.3F,  "OUTPUT"},
        {Mix,      "Mix",      "%",  0.6F,  "OUTPUT"},
        {Output,   "Output",   "dB", 0.5F,  "OUTPUT"},
    }};

    //                                         Rate   Depth  Color  Fdbk   Stereo Mix    Output
    static constexpr std::array<Preset, 18> kPresets{{
        {"Phaser - Jet Sweep",          EffectorMode::Phaser,      {0.45F, 0.80F, 0.40F, 0.70F, 0.25F, 1.00F, 0.5F}},
        {"Phaser - Slow Space",         EffectorMode::Phaser,      {0.20F, 0.60F, 0.30F, 0.35F, 0.50F, 1.00F, 0.5F}},
        {"Flanger - Classic Jet",       EffectorMode::Flanger,     {0.25F, 0.90F, 0.55F, 0.85F, 0.25F, 1.00F, 0.5F}},
        {"Flanger - Metallic Negative", EffectorMode::Flanger,     {0.55F, 0.70F, 0.20F, 0.08F, 0.50F, 1.00F, 0.5F}},
        {"Bitcrusher - 8-Bit Console",  EffectorMode::Bitcrusher,  {0.45F, 0.571F, 0.38F, 0.25F, 0.00F, 1.00F, 0.5F}},
        {"Bitcrusher - Crunchy Drums",  EffectorMode::Bitcrusher,  {0.45F, 0.714F, 0.50F, 0.60F, 0.30F, 0.80F, 0.45F}},
        {"Bitcrusher - Gentle Lo-Fi",   EffectorMode::Bitcrusher,  {0.45F, 0.286F, 0.22F, 0.05F, 0.00F, 0.70F, 0.5F}},
        {"Ring Mod - Robot Voice",      EffectorMode::RingMod,     {0.40F, 0.00F, 0.46F, 0.00F, 0.00F, 1.00F, 0.55F}},
        {"Ring Mod - Sci-Fi Bells",     EffectorMode::RingMod,     {0.55F, 0.35F, 0.70F, 0.20F, 0.50F, 0.70F, 0.5F}},
        {"Tremolo - Helicopter",        EffectorMode::Tremolo,     {0.75F, 1.00F, 0.90F, 0.00F, 0.00F, 1.00F, 0.5F}},
        {"Tremolo - Stereo Auto-Pan",   EffectorMode::Tremolo,     {0.50F, 0.85F, 0.10F, 0.00F, 1.00F, 1.00F, 0.5F}},
        {"Wavefolder - Warm Fold",      EffectorMode::Wavefolder,  {0.45F, 0.25F, 0.55F, 0.30F, 0.00F, 0.70F, 0.5F}},
        {"Wavefolder - West Coast",     EffectorMode::Wavefolder,  {0.45F, 0.75F, 0.65F, 0.15F, 0.00F, 1.00F, 0.45F}},
        {"Freq Shifter - Barber Pole",  EffectorMode::FreqShifter, {0.30F, 0.00F, 0.40F, 0.75F, 1.00F, 0.70F, 0.5F}},
        {"Freq Shifter - Alien Detune", EffectorMode::FreqShifter, {0.35F, 0.10F, 0.52F, 0.00F, 1.00F, 0.50F, 0.5F}},
        {"Vowel - Talking Synth",       EffectorMode::Vowel,       {0.45F, 0.90F, 0.50F, 0.55F, 0.30F, 1.00F, 0.5F}},
        {"Stutter - Glitch Repeats",    EffectorMode::Stutter,     {0.45F, 0.40F, 0.40F, 0.20F, 0.00F, 1.00F, 0.5F}},
        {"Resonator - Metallic Drone",  EffectorMode::Resonator,   {0.30F, 0.10F, 0.35F, 0.85F, 0.60F, 0.60F, 0.5F}},
    }};

    double                                     sample_rate_{48000.0};
    std::array<std::atomic<float>, ParamCount> params_{};
    audio::OnePoleSmoother                     mix_smoother_;
    audio::OnePoleSmoother                     gain_smoother_;
    EffectorMode                               current_mode_{EffectorMode::Phaser};
    float                                      wet_ramp_{1.0F};
    float                                      lfo_phase_{0.0F};
    double                                     carrier_phase_{0.0};
    std::array<double, 2>                      shift_phase_{};
    std::uint32_t                              rng_{0x9E3779B9U};

    Channel     left_{};
    Channel     right_{};
    std::size_t delay_pos_{0};

    std::array<float, 3> formant_g_l_{};
    std::array<float, 3> formant_g_r_{};
    float                formant_k_{0.2F};
    std::uint32_t        formant_counter_{0};

    std::vector<float> stutter_l_;
    std::vector<float> stutter_r_;
    std::size_t        stutter_write_{0};
    std::size_t        stutter_count_{0};
    std::size_t        stutter_len_{0};
    std::size_t        stutter_start_{0};
    bool               stutter_active_{false};
    float              stutter_gain_{1.0F};
    float              stutter_mix_{0.0F};
};

} // namespace baccan::fx
