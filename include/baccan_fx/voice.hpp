// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Baccan Voice (baccan.voice): a small voice chain with two dynamic cleaners.
//
//   high-pass -> de-plosive -> gate -> compressor -> tone EQ -> de-esser -> output
//
// De-plosive: a detector compares the sub-band below the chosen frequency with the rest of the voice
// and with its own recent level. Only a sudden, low-dominated burst (a P or B pop) pulls two
// low shelves down; the audio path looks ahead by 5 ms (reported as latency) so that the first
// cycle of the pop is caught. De-esser: the share of energy above the sibilance frequency, relative
// to the whole signal (so it does not depend on the recording level), drives a dynamic high shelf,
// bell or full-band gain. Both filters are transparent (bit exact) while they are not acting, and
// "Listen" plays only what one of them removes.
//
// The audio path allocates nothing and takes no locks. The editor reads gain-reduction history and
// two signal taps that the audio thread publishes.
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

namespace baccan::fx {

class BaccanVoice final : public audio::AudioDevice {
public:
    enum ParamId : std::uint8_t {
        HighPassOn = 0,
        HighPassFreq,
        DeplosiveOn,
        DeplosiveSensitivity,
        DeplosiveFreq,
        DeplosiveRange,
        GateOn,
        GateThreshold,
        GateRange,
        GateRelease,
        CompOn,
        CompThreshold,
        CompRatio,
        CompAttack,
        CompRelease,
        CompMakeup,
        ToneOn,
        Mud,
        Presence,
        PresenceFreq,
        Air,
        DeEssOn,
        DeEssFreq,
        DeEssThreshold,
        DeEssRange,
        DeEssMode,
        Listen,
        OutputGain,
        ParamCount
    };

    enum class SibilanceMode : std::uint8_t { Shelf = 0, Bell = 1, Wideband = 2 };
    enum class ListenTo : std::uint8_t { Off = 0, Sibilance = 1, Plosives = 2 };

    // ---- normalized <-> physical ---------------------------------------------------------------
    static float high_pass_hz(float n) noexcept { return 20.0F * std::pow(20.0F, n); }
    static float deplosive_hz(float n) noexcept { return 60.0F * std::pow(5.0F, n); }
    static float deplosive_range_db(float n) noexcept { return 36.0F * n; }
    static float gate_threshold_db(float n) noexcept { return -80.0F + 60.0F * n; }
    static float gate_range_db(float n) noexcept { return 60.0F * n; }
    static float gate_release_ms(float n) noexcept { return 20.0F * std::pow(50.0F, n); }
    static float comp_threshold_db(float n) noexcept { return -48.0F + 48.0F * n; }
    static float comp_ratio(float n) noexcept { return 1.0F + 11.0F * n * n; }
    static float comp_attack_ms(float n) noexcept { return 0.5F * std::pow(160.0F, n); }
    static float comp_release_ms(float n) noexcept { return 20.0F * std::pow(40.0F, n); }
    static float comp_makeup_db(float n) noexcept { return 18.0F * n; }
    static float mud_db(float n) noexcept { return 30.0F * n - 15.0F; }
    static float tone_db(float n) noexcept { return 24.0F * n - 12.0F; }
    static float presence_hz(float n) noexcept { return 1500.0F * std::pow(16.0F / 3.0F, n); }
    static float deess_hz(float n) noexcept { return 2000.0F * std::pow(6.0F, n); }
    static float deess_threshold_db(float n) noexcept { return -30.0F + 30.0F * n; }
    static float deess_range_db(float n) noexcept { return 24.0F * n; }
    static float output_db(float n) noexcept { return 48.0F * n - 24.0F; }

    static float norm_log(float value, float lo, float hi) noexcept {
        return std::clamp(std::log(value / lo) / std::log(hi / lo), 0.0F, 1.0F);
    }
    static float norm_lin(float value, float lo, float hi) noexcept {
        return std::clamp((value - lo) / (hi - lo), 0.0F, 1.0F);
    }
    static float norm_high_pass_hz(float hz) noexcept { return norm_log(hz, 20.0F, 400.0F); }
    static float norm_deplosive_hz(float hz) noexcept { return norm_log(hz, 60.0F, 300.0F); }
    static float norm_presence_hz(float hz) noexcept { return norm_log(hz, 1500.0F, 8000.0F); }
    static float norm_deess_hz(float hz) noexcept { return norm_log(hz, 2000.0F, 12000.0F); }

    static std::uint32_t step3(float n) noexcept {
        return static_cast<std::uint32_t>(std::lround(std::clamp(n, 0.0F, 1.0F) * 2.0F));
    }

    // ---- fixed shapes, shared with the editor's curves -----------------------------------------
    static constexpr float kButterworth4Q1 = 0.5411961F;
    static constexpr float kButterworth4Q2 = 1.3065630F;
    static constexpr float kPlosiveShelfQ = 0.75F;
    static constexpr float kMudHz = 300.0F;
    static constexpr float kMudQ = 1.0F;
    static constexpr float kPresenceQ = 0.9F;
    static constexpr float kAirHz = 11000.0F;
    static constexpr float kAirQ = 0.7F;
    static constexpr float kSibilanceShelfRatio = 0.8F; ///< shelf corner = ratio x de-ess frequency
    static constexpr float kSibilanceShelfQ = 0.75F;
    static constexpr float kSibilanceBellQ = 1.4F;
    static constexpr double kLookaheadSeconds = 0.005;
    static constexpr std::size_t kDelayFrames = 2048; ///< power of two, covers 5 ms up to 384 kHz

    // ---- meters (read by the UI thread) --------------------------------------------------------
    static constexpr std::size_t kHistory = 1024; ///< chunks of 5 ms: about 5 s
    struct Frame {
        float deess_db = 0.0F;     ///< gain reduction, positive dB
        float deplosive_db = 0.0F; ///< gain reduction, positive dB
        float gate_db = 0.0F;
        float comp_db = 0.0F;
        float in_peak = 0.0F;
        float out_peak = 0.0F;
    };

    BaccanVoice() noexcept {
        for (std::uint32_t i = 0; i < ParamCount; ++i) {
            params_[i].store(kParams[i].default_normalized, std::memory_order_relaxed);
        }
        activate(48000.0, 1024);
    }

    [[nodiscard]] const char* id() const noexcept override { return "baccan.voice"; }
    [[nodiscard]] const char* name() const noexcept override { return "Baccan Voice"; }
    [[nodiscard]] audio::DeviceKind kind() const noexcept override { return audio::DeviceKind::AudioEffect; }
    [[nodiscard]] bool has_imgui_editor() const noexcept override { return true; }
    [[nodiscard]] std::uint32_t latency_samples() const noexcept override {
        return latency_.load(std::memory_order_relaxed);
    }

    void activate(double sample_rate, std::uint32_t /*max_frames*/) noexcept override {
        configure(sample_rate > 1000.0 ? sample_rate : 48000.0);
        reset();
    }

    void reset() noexcept override {
        for (auto* states : {&hp_a_, &hp_b_, &dp_det_a_, &dp_det_b_, &dp_up_, &dp_shelf_a_, &dp_shelf_b_, &mud_,
                             &pres_, &air_, &ds_det_a_, &ds_det_b_, &ds_filter_}) {
            for (SvfState& s : *states) {
                s.reset();
            }
        }
        for (auto& channel : delay_) {
            channel.fill(0.0F);
        }
        delay_pos_ = 0;
        dp_env_low_ = dp_env_up_ = dp_env_slow_ = 0.0F;
        dp_gr_ = 0.0F;
        gate_env_ = 0.0F;
        gate_open_ = false;
        gate_hold_ = 0;
        gate_db_ = 0.0F;
        comp_env_ = 0.0F;
        comp_gr_ = 0.0F;
        makeup_cur_ = 0.0F;
        ds_power_high_ = ds_power_full_ = 0.0F;
        ds_gr_ = 0.0F;
        control_ = 0;
        chunk_pos_ = 0;
        chunk_ = {};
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
        const auto hertz = [&](float hz) {
            if (hz >= 999.5F) {
                number("%.2f kHz", hz * 0.001F);
            } else {
                number("%.0f Hz", hz);
            }
        };
        switch (param_id) {
        case HighPassOn:
        case DeplosiveOn:
        case GateOn:
        case CompOn:
        case ToneOn:
        case DeEssOn: std::snprintf(buf, buf_size, "%s", n >= 0.5F ? "On" : "Off"); break;
        case HighPassFreq: hertz(high_pass_hz(n)); break;
        case DeplosiveSensitivity: number("%.0f %%", 100.0F * n); break;
        case DeplosiveFreq: hertz(deplosive_hz(n)); break;
        case DeplosiveRange: number("%.1f dB", deplosive_range_db(n)); break;
        case GateThreshold: number("%.1f dB", gate_threshold_db(n)); break;
        case GateRange: number("%.1f dB", gate_range_db(n)); break;
        case GateRelease: number("%.0f ms", gate_release_ms(n)); break;
        case CompThreshold: number("%.1f dB", comp_threshold_db(n)); break;
        case CompRatio: number("%.1f:1", comp_ratio(n)); break;
        case CompAttack: number("%.1f ms", comp_attack_ms(n)); break;
        case CompRelease: number("%.0f ms", comp_release_ms(n)); break;
        case CompMakeup: number("%+.1f dB", comp_makeup_db(n)); break;
        case Mud: number("%+.1f dB", mud_db(n)); break;
        case Presence:
        case Air: number("%+.1f dB", tone_db(n)); break;
        case PresenceFreq: hertz(presence_hz(n)); break;
        case DeEssFreq: hertz(deess_hz(n)); break;
        case DeEssThreshold: number("%.1f dB", deess_threshold_db(n)); break;
        case DeEssRange: number("%.1f dB", deess_range_db(n)); break;
        case DeEssMode: {
            static constexpr std::array<const char*, 3> kModes{"Shelf", "Bell", "Wideband"};
            std::snprintf(buf, buf_size, "%s", kModes[step3(n)]);
            break;
        }
        case Listen: {
            static constexpr std::array<const char*, 3> kListen{"Off", "Sibilance", "Plosives"};
            std::snprintf(buf, buf_size, "%s", kListen[step3(n)]);
            break;
        }
        case OutputGain: number("%+.1f dB", output_db(n)); break;
        default: number("%.2f", n); break;
        }
    }

    // ---- factory presets -------------------------------------------------------------------------
    struct Preset {
        const char* name;
        bool hp_on;
        float hp_hz;
        bool dp_on;
        float dp_sens, dp_hz, dp_range;
        bool gate_on;
        float gate_thr, gate_range, gate_rel;
        bool comp_on;
        float comp_thr, comp_ratio, comp_att, comp_rel, comp_makeup;
        bool tone_on;
        float mud, presence, presence_hz, air;
        bool ds_on;
        float ds_hz, ds_thr, ds_range;
        SibilanceMode ds_mode;
        float out_db;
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
        const Preset& p = kPresets[index];
        const auto flag = [](bool on) { return on ? 1.0F : 0.0F; };
        const std::array<float, ParamCount> v{
            flag(p.hp_on),
            norm_high_pass_hz(p.hp_hz),
            flag(p.dp_on),
            p.dp_sens,
            norm_deplosive_hz(p.dp_hz),
            norm_lin(p.dp_range, 0.0F, 36.0F),
            flag(p.gate_on),
            norm_lin(p.gate_thr, -80.0F, -20.0F),
            norm_lin(p.gate_range, 0.0F, 60.0F),
            norm_log(p.gate_rel, 20.0F, 1000.0F),
            flag(p.comp_on),
            norm_lin(p.comp_thr, -48.0F, 0.0F),
            std::sqrt(norm_lin(p.comp_ratio, 1.0F, 12.0F)),
            norm_log(p.comp_att, 0.5F, 80.0F),
            norm_log(p.comp_rel, 20.0F, 800.0F),
            norm_lin(p.comp_makeup, 0.0F, 18.0F),
            flag(p.tone_on),
            norm_lin(p.mud, -15.0F, 15.0F),
            norm_lin(p.presence, -12.0F, 12.0F),
            norm_presence_hz(p.presence_hz),
            norm_lin(p.air, -12.0F, 12.0F),
            flag(p.ds_on),
            norm_deess_hz(p.ds_hz),
            norm_lin(p.ds_thr, -30.0F, 0.0F),
            norm_lin(p.ds_range, 0.0F, 24.0F),
            static_cast<float>(p.ds_mode) * 0.5F,
            0.0F, // presets never leave "Listen" on
            norm_lin(p.out_db, -24.0F, 24.0F),
        };
        for (std::uint32_t i = 0; i < ParamCount; ++i) {
            set_param_normalized(i, v[i]);
        }
        return true;
    }

    // ---- analysis (UI thread) --------------------------------------------------------------------
    /// Magnitude in dB of the filters at `hz` for the current settings: high-pass and tone EQ, plus
    /// the two cleaners at the given gain reductions (positive dB, 0 = not acting). Wideband
    /// de-essing counts as a flat gain. Gate, compressor and output gain are not included.
    [[nodiscard]] double response_db(double hz, double sample_rate, float deplosive_db,
                                     float deess_db) const noexcept {
        const Targets t = read_targets();
        std::complex<double> h(1.0, 0.0);
        const auto apply = [&](SvfShape shape, double corner, float q, float gain_db) {
            h *= svf_response(svf_make(shape, svf_prewarp(corner, sample_rate), q, gain_db), hz, sample_rate);
        };
        if (t.hp_on) {
            apply(SvfShape::HighPass, t.hp_hz, kButterworth4Q1, 0.0F);
            apply(SvfShape::HighPass, t.hp_hz, kButterworth4Q2, 0.0F);
        }
        if (t.tone_on) {
            apply(SvfShape::Bell, kMudHz, kMudQ, t.mud);
            apply(SvfShape::Bell, t.presence_hz, kPresenceQ, t.presence);
            apply(SvfShape::HighShelf, kAirHz, kAirQ, t.air);
        }
        if (deplosive_db > 0.0F) {
            apply(SvfShape::LowShelf, t.dp_hz, kPlosiveShelfQ, -0.5F * deplosive_db);
            apply(SvfShape::LowShelf, t.dp_hz, kPlosiveShelfQ, -0.5F * deplosive_db);
        }
        if (deess_db > 0.0F) {
            switch (t.ds_mode) {
            case SibilanceMode::Shelf:
                apply(SvfShape::HighShelf, kSibilanceShelfRatio * t.ds_hz, kSibilanceShelfQ, -deess_db);
                break;
            case SibilanceMode::Bell: apply(SvfShape::Bell, t.ds_hz, kSibilanceBellQ, -deess_db); break;
            case SibilanceMode::Wideband: h *= std::pow(10.0, -0.05 * static_cast<double>(deess_db)); break;
            }
        }
        return 20.0 * std::log10(std::abs(h) + 1e-12);
    }
    [[nodiscard]] SpectrumAnalyzer& input_analyzer() const noexcept { return in_analyzer_; }
    [[nodiscard]] SpectrumAnalyzer& output_analyzer() const noexcept { return out_analyzer_; }
    [[nodiscard]] const SignalTap& input_tap() const noexcept { return in_tap_; }
    [[nodiscard]] const SignalTap& output_tap() const noexcept { return out_tap_; }
    [[nodiscard]] double sample_rate() const noexcept { return published_rate_.load(std::memory_order_relaxed); }
    /// Number of 5 ms meter chunks published since construction.
    [[nodiscard]] std::uint32_t meter_chunks() const noexcept { return history_written_.load(std::memory_order_acquire); }
    /// The chunk `age` positions before the newest (0 = newest); zeros when there is none.
    [[nodiscard]] Frame meter_frame(std::uint32_t age) const noexcept {
        const std::uint32_t written = meter_chunks();
        if (age >= written || age >= kHistory - 8U) {
            return {};
        }
        const std::size_t i = (written - 1U - age) % kHistory;
        const auto load = [&](std::size_t field) { return history_[i][field].load(std::memory_order_relaxed); };
        return {load(0), load(1), load(2), load(3), load(4), load(5)};
    }

    void process(const audio::ProcessContext& ctx) noexcept override {
        if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0) {
            return;
        }
        if (ctx.sample_rate > 1000.0 && ctx.sample_rate != sample_rate_) {
            configure(ctx.sample_rate);
            reset();
        }
        const float* in_l = ctx.in_l != nullptr ? ctx.in_l : ctx.out_l;
        const float* in_r = ctx.in_r != nullptr ? ctx.in_r : ctx.out_r;
        in_tap_.push(in_l, in_r, ctx.nframes); // before processing: the buffers may be the same
        const Targets t = read_targets();
        if (snap_) {
            snap(t);
        }

        const std::uint32_t lookahead = latency_.load(std::memory_order_relaxed);
        for (std::uint32_t i = 0; i < ctx.nframes; ++i) {
            if (control_ == 0) {
                update_control(t);
            }
            control_ = (control_ + 1U) % kControlInterval;

            std::array<float, 2> raw{in_l[i], in_r[i]};
            for (float& v : raw) {
                if (!std::isfinite(v)) {
                    v = 0.0F;
                }
            }
            const float in_peak = std::max(std::fabs(raw[0]), std::fabs(raw[1]));

            // The detector hears the input `lookahead` samples before the audio path does.
            const float dp_target = detect_plosive(raw, t);
            std::array<float, 2> x{};
            const std::size_t read = (delay_pos_ + kDelayFrames - lookahead) & (kDelayFrames - 1U);
            for (std::size_t c = 0; c < 2; ++c) {
                delay_[c][delay_pos_] = raw[c];
                x[c] = delay_[c][read];
            }
            delay_pos_ = (delay_pos_ + 1U) & (kDelayFrames - 1U);

            // 1. high-pass (24 dB / octave)
            hp_mix_ = approach(hp_mix_, t.hp_on ? 1.0F : 0.0F, ramp_step_);
            for (std::size_t c = 0; c < 2; ++c) {
                const float y = hp_b_[c].tick(hp_coeffs_b_, hp_a_[c].tick(hp_coeffs_a_, x[c]));
                if (hp_mix_ >= 1.0F) {
                    x[c] = y;
                } else if (hp_mix_ > 0.0F) {
                    x[c] += hp_mix_ * (y - x[c]);
                }
            }

            // 2. de-plosive: two low shelves, each taking half of the reduction
            dp_gr_ = follow(dp_gr_, dp_target, dp_attack_, dp_release_);
            if (dp_target <= 0.0F && dp_gr_ < 0.01F) {
                dp_gr_ = 0.0F;
            }
            const SvfCoeffs shelf = dp_gr_ > 0.0F
                                        ? svf_make(SvfShape::LowShelf, dp_g_, kPlosiveShelfQ, -0.5F * dp_gr_)
                                        : dp_identity_;
            std::array<float, 2> removed_plosive{};
            for (std::size_t c = 0; c < 2; ++c) {
                const float y = dp_shelf_b_[c].tick(shelf, dp_shelf_a_[c].tick(shelf, x[c]));
                removed_plosive[c] = x[c] - y;
                x[c] = y;
            }

            // 3. gate
            const float gate_gain = gate_step(std::max(std::fabs(x[0]), std::fabs(x[1])), t);
            x[0] *= gate_gain;
            x[1] *= gate_gain;

            // 4. compressor
            const float comp_gain = comp_step(std::max(std::fabs(x[0]), std::fabs(x[1])), t);
            x[0] *= comp_gain;
            x[1] *= comp_gain;

            // 5. tone EQ
            tone_mix_ = approach(tone_mix_, t.tone_on ? 1.0F : 0.0F, ramp_step_);
            for (std::size_t c = 0; c < 2; ++c) {
                const float y = air_[c].tick(air_coeffs_, pres_[c].tick(pres_coeffs_, mud_[c].tick(mud_coeffs_, x[c])));
                if (tone_mix_ >= 1.0F) {
                    x[c] = y;
                } else if (tone_mix_ > 0.0F) {
                    x[c] += tone_mix_ * (y - x[c]);
                }
            }

            // 6. de-esser
            const float ds_target = detect_sibilance(x, t);
            ds_gr_ = follow(ds_gr_, ds_target, ds_attack_, ds_release_);
            if (ds_target <= 0.0F && ds_gr_ < 0.01F) {
                ds_gr_ = 0.0F;
            }
            std::array<float, 2> removed_sibilance{};
            {
                SvfCoeffs c_ds = ds_identity_;
                float wide = 1.0F;
                if (ds_gr_ > 0.0F) {
                    switch (t.ds_mode) {
                    case SibilanceMode::Shelf:
                        c_ds = svf_make(SvfShape::HighShelf, ds_g_shelf_, kSibilanceShelfQ, -ds_gr_);
                        break;
                    case SibilanceMode::Bell:
                        c_ds = svf_make(SvfShape::Bell, ds_g_bell_, kSibilanceBellQ, -ds_gr_);
                        break;
                    case SibilanceMode::Wideband: wide = db_to_gain(-ds_gr_); break;
                    }
                }
                for (std::size_t c = 0; c < 2; ++c) {
                    const float y = ds_filter_[c].tick(c_ds, x[c]) * wide;
                    removed_sibilance[c] = x[c] - y;
                    x[c] = y;
                }
            }

            // output, or what one of the cleaners is removing
            output_gain_ += smooth_sample_ * (output_target_ - output_gain_);
            switch (t.listen) {
            case ListenTo::Off:
                x[0] *= output_gain_;
                x[1] *= output_gain_;
                break;
            case ListenTo::Sibilance: x = removed_sibilance; break;
            case ListenTo::Plosives: x = removed_plosive; break;
            }
            ctx.out_l[i] = x[0];
            ctx.out_r[i] = x[1];

            chunk_.deess_db = std::max(chunk_.deess_db, ds_gr_);
            chunk_.deplosive_db = std::max(chunk_.deplosive_db, dp_gr_);
            chunk_.gate_db = std::max(chunk_.gate_db, gate_db_);
            chunk_.comp_db = std::max(chunk_.comp_db, comp_gr_);
            chunk_.in_peak = std::max(chunk_.in_peak, in_peak);
            chunk_.out_peak = std::max({chunk_.out_peak, std::fabs(x[0]), std::fabs(x[1])});
            if (++chunk_pos_ >= chunk_frames_) {
                publish_chunk();
            }
        }
        flush_states();
        out_tap_.push(ctx.out_l, ctx.out_r, ctx.nframes);
    }

private:
    static constexpr std::uint32_t kControlInterval = 16;
    static constexpr float kPowerFloor = 1e-12F;

    struct Targets {
        bool hp_on = false, dp_on = false, gate_on = false, comp_on = false, tone_on = false, ds_on = false;
        float hp_hz = 80.0F;
        float dp_sens = 0.5F, dp_hz = 140.0F, dp_range = 24.0F;
        float gate_thr = -50.0F, gate_range = 18.0F, gate_rel = 160.0F;
        float comp_thr = -20.0F, comp_ratio = 3.0F, comp_att = 8.0F, comp_rel = 120.0F, comp_makeup = 0.0F;
        float mud = 0.0F, presence = 0.0F, presence_hz = 4000.0F, air = 0.0F;
        float ds_hz = 6000.0F, ds_thr = -12.0F, ds_range = 12.0F;
        SibilanceMode ds_mode = SibilanceMode::Shelf;
        ListenTo listen = ListenTo::Off;
        float out_db = 0.0F;
    };

    [[nodiscard]] Targets read_targets() const noexcept {
        const auto n = [this](ParamId p) { return params_[p].load(std::memory_order_relaxed); };
        const auto on = [&](ParamId p) { return n(p) >= 0.5F; };
        Targets t;
        t.hp_on = on(HighPassOn);
        t.hp_hz = high_pass_hz(n(HighPassFreq));
        t.dp_on = on(DeplosiveOn);
        t.dp_sens = n(DeplosiveSensitivity);
        t.dp_hz = deplosive_hz(n(DeplosiveFreq));
        t.dp_range = deplosive_range_db(n(DeplosiveRange));
        t.gate_on = on(GateOn);
        t.gate_thr = gate_threshold_db(n(GateThreshold));
        t.gate_range = gate_range_db(n(GateRange));
        t.gate_rel = gate_release_ms(n(GateRelease));
        t.comp_on = on(CompOn);
        t.comp_thr = comp_threshold_db(n(CompThreshold));
        t.comp_ratio = comp_ratio(n(CompRatio));
        t.comp_att = comp_attack_ms(n(CompAttack));
        t.comp_rel = comp_release_ms(n(CompRelease));
        t.comp_makeup = comp_makeup_db(n(CompMakeup));
        t.tone_on = on(ToneOn);
        t.mud = mud_db(n(Mud));
        t.presence = tone_db(n(Presence));
        t.presence_hz = presence_hz(n(PresenceFreq));
        t.air = tone_db(n(Air));
        t.ds_on = on(DeEssOn);
        t.ds_hz = deess_hz(n(DeEssFreq));
        t.ds_thr = deess_threshold_db(n(DeEssThreshold));
        t.ds_range = deess_range_db(n(DeEssRange));
        t.ds_mode = static_cast<SibilanceMode>(step3(n(DeEssMode)));
        t.listen = static_cast<ListenTo>(step3(n(Listen)));
        t.out_db = output_db(n(OutputGain));
        return t;
    }

    static float db_to_gain(float db) noexcept { return std::pow(10.0F, db * 0.05F); }
    static float amp_db(float v) noexcept { return 20.0F * std::log10(v + 1e-9F); }
    static float power_to_db(float p) noexcept { return 10.0F * std::log10(p + kPowerFloor); }
    /// One-pole coefficient reaching 63 % after `ms`.
    [[nodiscard]] float coeff(float ms) const noexcept {
        return 1.0F - std::exp(-1.0F / (static_cast<float>(sample_rate_) * std::max(0.01F, ms) * 0.001F));
    }
    static float follow(float state, float target, float rise, float fall) noexcept {
        return state + (target > state ? rise : fall) * (target - state);
    }
    static float approach(float value, float target, float step) noexcept {
        return value < target ? std::min(target, value + step) : std::max(target, value - step);
    }

    void configure(double sample_rate) noexcept {
        sample_rate_ = sample_rate;
        published_rate_.store(sample_rate, std::memory_order_relaxed);
        const auto frames = static_cast<std::uint32_t>(std::lround(sample_rate * kLookaheadSeconds));
        latency_.store(std::min<std::uint32_t>(frames, kDelayFrames - 1U), std::memory_order_relaxed);
        chunk_frames_ = std::max<std::uint32_t>(1U, static_cast<std::uint32_t>(std::lround(sample_rate * 0.005)));
        ramp_step_ = static_cast<float>(1.0 / (sample_rate * 0.005));
        smooth_sample_ = coeff(10.0F);
        smooth_control_ = 1.0F - std::exp(-static_cast<float>(kControlInterval) /
                                          (static_cast<float>(sample_rate) * 0.02F));
        dp_attack_ = coeff(1.0F);
        dp_release_ = coeff(50.0F);
        dp_env_attack_ = coeff(0.7F);
        dp_env_release_ = coeff(35.0F);
        dp_slow_rise_ = coeff(250.0F);
        dp_slow_fall_ = coeff(150.0F);
        gate_env_release_ = coeff(20.0F);
        gate_env_attack_ = coeff(0.2F);
        gate_open_coeff_ = coeff(1.0F);
        gate_hold_frames_ = static_cast<std::uint32_t>(sample_rate * 0.08);
        comp_env_release_ = coeff(10.0F);
        ds_power_attack_ = coeff(0.5F);
        ds_power_release_ = coeff(12.0F);
        ds_attack_ = coeff(0.5F);
        ds_release_ = coeff(30.0F);
    }

    /// First block after a reset: parameters take effect at once.
    void snap(const Targets& t) noexcept {
        snap_ = false;
        hp_log_ = std::log(t.hp_hz);
        mud_cur_ = t.mud;
        pres_cur_ = t.presence;
        pres_log_ = std::log(t.presence_hz);
        air_cur_ = t.air;
        hp_mix_ = t.hp_on ? 1.0F : 0.0F;
        tone_mix_ = t.tone_on ? 1.0F : 0.0F;
        output_gain_ = db_to_gain(t.out_db);
        gate_db_ = t.gate_on ? t.gate_range : 0.0F; // a gate starts closed
        makeup_cur_ = t.comp_on ? t.comp_makeup : 0.0F;
        control_ = 0;
    }

    static float glide(float cur, float target, float c) noexcept {
        const float next = cur + c * (target - cur);
        return std::fabs(target - next) < 1e-4F ? target : next;
    }

    void update_control(const Targets& t) noexcept {
        const float c = smooth_control_;
        hp_log_ = glide(hp_log_, std::log(t.hp_hz), c);
        mud_cur_ = glide(mud_cur_, t.mud, c);
        pres_cur_ = glide(pres_cur_, t.presence, c);
        pres_log_ = glide(pres_log_, std::log(t.presence_hz), c);
        air_cur_ = glide(air_cur_, t.air, c);
        output_target_ = db_to_gain(t.out_db);
        gate_close_ = coeff(t.gate_rel);
        comp_attack_ = coeff(t.comp_att);
        comp_release_ = coeff(t.comp_rel);

        const float hp_g = svf_prewarp(std::exp(hp_log_), sample_rate_);
        hp_coeffs_a_ = svf_make(SvfShape::HighPass, hp_g, kButterworth4Q1);
        hp_coeffs_b_ = svf_make(SvfShape::HighPass, hp_g, kButterworth4Q2);
        mud_coeffs_ = svf_make(SvfShape::Bell, svf_prewarp(kMudHz, sample_rate_), kMudQ, mud_cur_);
        pres_coeffs_ = svf_make(SvfShape::Bell, svf_prewarp(std::exp(pres_log_), sample_rate_), kPresenceQ, pres_cur_);
        air_coeffs_ = svf_make(SvfShape::HighShelf, svf_prewarp(kAirHz, sample_rate_), kAirQ, air_cur_);

        // De-plosive: detector sub-band below the shelf corner, reference band well above it.
        dp_g_ = svf_prewarp(t.dp_hz, sample_rate_);
        dp_identity_ = svf_make(SvfShape::LowShelf, dp_g_, kPlosiveShelfQ, 0.0F);
        const float det_g = svf_prewarp(0.75F * t.dp_hz, sample_rate_);
        dp_det_coeffs_a_ = svf_make(SvfShape::LowPass, det_g, kButterworth4Q1);
        dp_det_coeffs_b_ = svf_make(SvfShape::LowPass, det_g, kButterworth4Q2);
        dp_up_coeffs_ = svf_make(SvfShape::HighPass, svf_prewarp(2.5F * t.dp_hz, sample_rate_), 0.7071F);

        // De-esser
        const float shelf_g = svf_prewarp(kSibilanceShelfRatio * t.ds_hz, sample_rate_);
        const float bell_g = svf_prewarp(t.ds_hz, sample_rate_);
        ds_g_shelf_ = shelf_g;
        ds_g_bell_ = bell_g;
        ds_identity_ = t.ds_mode == SibilanceMode::Bell ? svf_make(SvfShape::Bell, bell_g, kSibilanceBellQ, 0.0F)
                                                        : svf_make(SvfShape::HighShelf, shelf_g, kSibilanceShelfQ, 0.0F);
        const float high_g = svf_prewarp(0.75F * t.ds_hz, sample_rate_);
        ds_det_coeffs_a_ = svf_make(SvfShape::HighPass, high_g, kButterworth4Q1);
        ds_det_coeffs_b_ = svf_make(SvfShape::HighPass, high_g, kButterworth4Q2);
    }

    /// Wanted plosive reduction in dB. Both must hold: the sub-band dominates the rest of the voice
    /// (a vowel has formants above it) and it is far above its own recent level (a held low note is
    /// not).
    float detect_plosive(const std::array<float, 2>& raw, const Targets& t) noexcept {
        float low = 0.0F;
        float up = 0.0F;
        for (std::size_t c = 0; c < 2; ++c) {
            const float l = dp_det_b_[c].tick(dp_det_coeffs_b_, dp_det_a_[c].tick(dp_det_coeffs_a_, raw[c]));
            low = std::max(low, std::fabs(l));
            up = std::max(up, std::fabs(dp_up_[c].tick(dp_up_coeffs_, raw[c])));
        }
        dp_env_low_ = follow(dp_env_low_, low, dp_env_attack_, dp_env_release_);
        dp_env_up_ = follow(dp_env_up_, up, dp_env_attack_, dp_env_release_);
        dp_env_slow_ = follow(dp_env_slow_, dp_env_low_, dp_slow_rise_, dp_slow_fall_);
        if (!t.dp_on || dp_env_low_ < 0.0025F) { // below -52 dBFS nothing counts as a pop
            return 0.0F;
        }
        const float low_db = amp_db(dp_env_low_);
        const float dominance = low_db - amp_db(dp_env_up_) - (12.0F - 18.0F * t.dp_sens);
        const float burst = low_db - amp_db(dp_env_slow_) - (12.0F - 12.0F * t.dp_sens);
        const float weight = std::clamp((low_db + 52.0F) * 0.1F, 0.0F, 1.0F);
        return std::clamp(3.0F * std::min(dominance, burst), 0.0F, t.dp_range) * weight;
    }

    /// Wanted sibilance reduction in dB, from the share of the energy above the sibilance corner.
    float detect_sibilance(const std::array<float, 2>& x, const Targets& t) noexcept {
        float high = 0.0F;
        float full = 0.0F;
        for (std::size_t c = 0; c < 2; ++c) {
            const float h = ds_det_b_[c].tick(ds_det_coeffs_b_, ds_det_a_[c].tick(ds_det_coeffs_a_, x[c]));
            high = std::max(high, h * h);
            full = std::max(full, x[c] * x[c]);
        }
        ds_power_high_ = follow(ds_power_high_, high, ds_power_attack_, ds_power_release_);
        ds_power_full_ = follow(ds_power_full_, full, ds_power_attack_, ds_power_release_);
        if (!t.ds_on || ds_power_high_ < 1e-6F) { // below -60 dB nothing counts as sibilance
            return 0.0F;
        }
        const float high_db = power_to_db(ds_power_high_);
        const float share = high_db - power_to_db(ds_power_full_);
        const float weight = std::clamp((high_db + 60.0F) / 12.0F, 0.0F, 1.0F);
        return std::clamp(2.0F * (share - t.ds_thr), 0.0F, t.ds_range) * weight;
    }

    float gate_step(float level, const Targets& t) noexcept {
        gate_env_ = follow(gate_env_, level, gate_env_attack_, gate_env_release_);
        float target = 0.0F;
        if (t.gate_on) {
            const float db = amp_db(gate_env_);
            if (db > t.gate_thr) {
                gate_open_ = true;
                gate_hold_ = gate_hold_frames_;
            } else if (db < t.gate_thr - 4.0F) {
                if (gate_hold_ > 0U) {
                    --gate_hold_;
                } else {
                    gate_open_ = false;
                }
            }
            target = gate_open_ ? 0.0F : t.gate_range;
        }
        // reduction: opening is fast, closing follows the release time
        gate_db_ = follow(gate_db_, target, gate_close_, gate_open_coeff_);
        if (target <= 0.0F && gate_db_ < 0.01F) {
            gate_db_ = 0.0F;
        }
        return gate_db_ > 0.0F ? db_to_gain(-gate_db_) : 1.0F;
    }

    float comp_step(float level, const Targets& t) noexcept {
        comp_env_ = level > comp_env_ ? level : comp_env_ + comp_env_release_ * (level - comp_env_);
        float target = 0.0F;
        if (t.comp_on) {
            constexpr float kKnee = 6.0F;
            const float over = amp_db(comp_env_) - t.comp_thr;
            const float slope = 1.0F - 1.0F / t.comp_ratio;
            if (over >= 0.5F * kKnee) {
                target = slope * over;
            } else if (over > -0.5F * kKnee) {
                const float k = over + 0.5F * kKnee;
                target = slope * k * k / (2.0F * kKnee);
            }
        }
        comp_gr_ = follow(comp_gr_, target, comp_attack_, comp_release_);
        if (target <= 0.0F && comp_gr_ < 0.01F) {
            comp_gr_ = 0.0F;
        }
        const float makeup = t.comp_on ? t.comp_makeup : 0.0F;
        makeup_cur_ += smooth_sample_ * (makeup - makeup_cur_);
        if (std::fabs(makeup_cur_ - makeup) < 1e-3F) {
            makeup_cur_ = makeup;
        }
        const float db = makeup_cur_ - comp_gr_;
        return db != 0.0F ? db_to_gain(db) : 1.0F;
    }

    void publish_chunk() noexcept {
        const std::uint32_t written = history_written_.load(std::memory_order_relaxed);
        auto& slot = history_[written % kHistory];
        const std::array<float, 6> v{chunk_.deess_db, chunk_.deplosive_db, chunk_.gate_db,
                                     chunk_.comp_db,  chunk_.in_peak,      chunk_.out_peak};
        for (std::size_t f = 0; f < v.size(); ++f) {
            slot[f].store(v[f], std::memory_order_relaxed);
        }
        history_written_.store(written + 1U, std::memory_order_release);
        chunk_ = {};
        chunk_pos_ = 0;
    }

    void flush_states() noexcept {
        for (auto* states : {&hp_a_, &hp_b_, &dp_det_a_, &dp_det_b_, &dp_up_, &dp_shelf_a_, &dp_shelf_b_, &mud_,
                             &pres_, &air_, &ds_det_a_, &ds_det_b_, &ds_filter_}) {
            for (SvfState& s : *states) {
                s.flush();
            }
        }
        for (float* env : {&dp_env_low_, &dp_env_up_, &dp_env_slow_, &gate_env_, &comp_env_, &ds_power_high_,
                           &ds_power_full_}) {
            if (!(*env > 1e-15F && *env < 1e12F)) {
                *env = 0.0F;
            }
        }
    }

    static constexpr std::array<audio::ParamInfo, ParamCount> kParams{{
        {HighPassOn, "High-pass", "", 1.0F, "HIGH-PASS"},
        {HighPassFreq, "High-pass Frequency", "Hz", 0.462756F, "HIGH-PASS"},
        {DeplosiveOn, "De-plosive", "", 1.0F, "DE-PLOSIVE"},
        {DeplosiveSensitivity, "De-plosive Sensitivity", "%", 0.5F, "DE-PLOSIVE"},
        {DeplosiveFreq, "De-plosive Frequency", "Hz", 0.526456F, "DE-PLOSIVE"},
        {DeplosiveRange, "De-plosive Range", "dB", 0.666667F, "DE-PLOSIVE"},
        {GateOn, "Gate", "", 0.0F, "GATE"},
        {GateThreshold, "Gate Threshold", "dB", 0.5F, "GATE"},
        {GateRange, "Gate Range", "dB", 0.3F, "GATE"},
        {GateRelease, "Gate Release", "ms", 0.531551F, "GATE"},
        {CompOn, "Compressor", "", 0.0F, "COMPRESSOR"},
        {CompThreshold, "Comp Threshold", "dB", 0.583333F, "COMPRESSOR"},
        {CompRatio, "Comp Ratio", "", 0.426401F, "COMPRESSOR"},
        {CompAttack, "Comp Attack", "ms", 0.546304F, "COMPRESSOR"},
        {CompRelease, "Comp Release", "ms", 0.485719F, "COMPRESSOR"},
        {CompMakeup, "Comp Makeup", "dB", 0.0F, "COMPRESSOR"},
        {ToneOn, "Tone EQ", "", 1.0F, "TONE"},
        {Mud, "Mud", "dB", 0.5F, "TONE"},
        {Presence, "Presence", "dB", 0.5F, "TONE"},
        {PresenceFreq, "Presence Frequency", "Hz", 0.585928F, "TONE"},
        {Air, "Air", "dB", 0.5F, "TONE"},
        {DeEssOn, "De-esser", "", 1.0F, "DE-ESSER"},
        {DeEssFreq, "De-ess Frequency", "Hz", 0.613147F, "DE-ESSER"},
        {DeEssThreshold, "De-ess Threshold", "dB", 0.6F, "DE-ESSER"},
        {DeEssRange, "De-ess Range", "dB", 0.5F, "DE-ESSER"},
        {DeEssMode, "De-ess Mode", "", 0.0F, "DE-ESSER"},
        {Listen, "Listen", "", 0.0F, "OUTPUT"},
        {OutputGain, "Output Gain", "dB", 0.5F, "OUTPUT"},
    }};

    // The first preset equals the defaults.
    static constexpr std::array<Preset, 10> kPresets{{
        {"Default Cleanup", true, 80, true, 0.5F, 140, 24, false, -50, 18, 160, false, -20, 3, 8, 120, 0, true, 0, 0,
         4000, 0, true, 6000, -12, 12, SibilanceMode::Shelf, 0},
        {"Spoken - Podcast", true, 80, true, 0.6F, 140, 24, true, -50, 12, 180, true, -22, 3, 8, 120, 4, true, -3,
         2.5F, 4000, 1, true, 6000, -12, 10, SibilanceMode::Shelf, 0},
        {"Spoken - Broadcast Radio", true, 90, true, 0.65F, 150, 28, true, -48, 18, 160, true, -26, 4.5F, 5, 100, 6,
         true, -4, 4, 3500, 3, true, 6500, -14, 12, SibilanceMode::Shelf, 0},
        {"Spoken - Gentle Cleanup", true, 70, true, 0.45F, 130, 18, false, -55, 12, 200, false, -20, 2, 10, 150, 0,
         true, 0, 0, 4000, 0, true, 6500, -10, 8, SibilanceMode::Shelf, 0},
        {"Spoken - Noisy Room", true, 100, true, 0.55F, 150, 24, true, -42, 30, 250, true, -22, 2.5F, 8, 140, 3, true,
         -2, 2, 4000, 0, true, 6000, -12, 10, SibilanceMode::Shelf, 0},
        {"Sung - Lead Vocal", true, 90, true, 0.4F, 130, 24, false, -50, 12, 200, true, -20, 3, 12, 150, 3, true, -2, 2,
         5000, 2.5F, true, 7000, -12, 8, SibilanceMode::Shelf, 0},
        {"Sung - Soft and Airy", true, 100, true, 0.4F, 130, 20, false, -55, 12, 250, true, -24, 2.5F, 15, 200, 3, true,
         -1.5F, 1, 5000, 4, true, 7500, -14, 10, SibilanceMode::Shelf, 0},
        {"Sung - Powerful Belt", true, 100, true, 0.4F, 130, 20, false, -50, 12, 200, true, -18, 4, 6, 100, 3, true, -2,
         -1, 3000, 1.5F, true, 5500, -11, 10, SibilanceMode::Bell, 0},
        {"Tool - De-esser Only", false, 80, false, 0.5F, 140, 24, false, -50, 18, 160, false, -20, 3, 8, 120, 0, false,
         0, 0, 4000, 0, true, 6000, -12, 12, SibilanceMode::Shelf, 0},
        {"Tool - De-plosive Only", false, 80, true, 0.5F, 140, 24, false, -50, 18, 160, false, -20, 3, 8, 120, 0, false,
         0, 0, 4000, 0, false, 6000, -12, 12, SibilanceMode::Shelf, 0},
    }};

    std::array<std::atomic<float>, ParamCount> params_{};
    double sample_rate_ = 48000.0;
    std::atomic<double> published_rate_{48000.0};
    std::atomic<std::uint32_t> latency_{240};

    // smoothing
    bool snap_ = true;
    std::uint32_t control_ = 0;
    float ramp_step_ = 0.0F;
    float smooth_sample_ = 1.0F;
    float smooth_control_ = 1.0F;
    float hp_log_ = 0.0F, mud_cur_ = 0.0F, pres_cur_ = 0.0F, pres_log_ = 0.0F, air_cur_ = 0.0F;
    float hp_mix_ = 0.0F, tone_mix_ = 0.0F;
    float output_gain_ = 1.0F, output_target_ = 1.0F, makeup_cur_ = 0.0F;

    // coefficients
    SvfCoeffs hp_coeffs_a_, hp_coeffs_b_, mud_coeffs_, pres_coeffs_, air_coeffs_;
    SvfCoeffs dp_det_coeffs_a_, dp_det_coeffs_b_, dp_up_coeffs_, dp_identity_;
    SvfCoeffs ds_det_coeffs_a_, ds_det_coeffs_b_, ds_identity_;
    float dp_g_ = 0.01F, ds_g_shelf_ = 0.1F, ds_g_bell_ = 0.1F;

    // filter states, one per channel
    using Stereo = std::array<SvfState, 2>;
    Stereo hp_a_{}, hp_b_{}, dp_det_a_{}, dp_det_b_{}, dp_up_{}, dp_shelf_a_{}, dp_shelf_b_{}, mud_{}, pres_{}, air_{},
        ds_det_a_{}, ds_det_b_{}, ds_filter_{};
    std::array<std::array<float, kDelayFrames>, 2> delay_{};
    std::size_t delay_pos_ = 0;

    // detectors
    float dp_env_low_ = 0.0F, dp_env_up_ = 0.0F, dp_env_slow_ = 0.0F, dp_gr_ = 0.0F;
    float dp_attack_ = 1.0F, dp_release_ = 1.0F, dp_env_attack_ = 1.0F, dp_env_release_ = 1.0F;
    float dp_slow_rise_ = 1.0F, dp_slow_fall_ = 1.0F;
    float gate_env_ = 0.0F, gate_db_ = 0.0F;
    float gate_env_attack_ = 1.0F, gate_env_release_ = 1.0F, gate_open_coeff_ = 1.0F, gate_close_ = 1.0F;
    bool gate_open_ = false;
    std::uint32_t gate_hold_ = 0, gate_hold_frames_ = 0;
    float comp_env_ = 0.0F, comp_gr_ = 0.0F, comp_env_release_ = 1.0F, comp_attack_ = 1.0F, comp_release_ = 1.0F;
    float ds_power_high_ = 0.0F, ds_power_full_ = 0.0F, ds_gr_ = 0.0F;
    float ds_power_attack_ = 1.0F, ds_power_release_ = 1.0F, ds_attack_ = 1.0F, ds_release_ = 1.0F;

    // meters and taps
    Frame chunk_{};
    std::uint32_t chunk_pos_ = 0, chunk_frames_ = 240;
    static_assert(std::atomic<float>::is_always_lock_free);
    std::array<std::array<std::atomic<float>, 6>, kHistory> history_{};
    std::atomic<std::uint32_t> history_written_{0};
    SignalTap in_tap_;
    SignalTap out_tap_;
    mutable SpectrumAnalyzer in_analyzer_;  ///< UI thread only
    mutable SpectrumAnalyzer out_analyzer_; ///< UI thread only
};

} // namespace baccan::fx
