#pragma once

#include "audio/devices/device.hpp"
#include "baccan_fx/dynamics_telemetry.hpp"
#include "baccan_fx/equalizer.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <numbers>

namespace baccan::fx {

// ============================================================================================
// 1. Baccan Stereo Chorus / Ensemble (baccan.chorus)
// ============================================================================================
class BaccanChorus final : public audio::AudioDevice {
public:
    static constexpr std::size_t kBufferSize = 8192;

    enum ParamId : std::uint8_t {
        Rate       = 0,
        Depth      = 1,
        Delay      = 2,
        Feedback   = 3,
        Width      = 4,
        Mix        = 5,
        ParamCount = 6,
    };

    explicit BaccanChorus(bool default_full_wet = false) noexcept {
        for (std::uint32_t i = 0; i < ParamCount; ++i) {
            params_[i].store(kParams[i].default_normalized, std::memory_order_relaxed);
        }
        if (default_full_wet) {
            params_[Mix].store(1.0F, std::memory_order_relaxed);
        }
        activate(48000.0, 1024);
    }

    [[nodiscard]] const char* id() const noexcept override { return "baccan.chorus"; }
    [[nodiscard]] const char* name() const noexcept override { return "Baccan Stereo Chorus"; }
    [[nodiscard]] audio::DeviceKind kind() const noexcept override {
        return audio::DeviceKind::AudioEffect;
    }

    void activate(double sample_rate, std::uint32_t /*max_frames*/) noexcept override {
        sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
        mix_smoother_.set_sample_rate(sample_rate_, 8.0F);
        mix_smoother_.reset(params_[Mix].load(std::memory_order_relaxed));
        reset();
    }

    void reset() noexcept override {
        buf_l_.fill(0.0F);
        buf_r_.fill(0.0F);
        write_pos_ = 0;
        phase_     = 0.0F;
    }

    [[nodiscard]] std::uint32_t param_count() const noexcept override { return ParamCount; }

    [[nodiscard]] audio::ParamInfo param_info(std::uint32_t index) const noexcept override {
        if (index < ParamCount) {
            return kParams[index];
        }
        return {};
    }

    [[nodiscard]] float get_param_normalized(std::uint32_t param_id) const noexcept override {
        if (param_id < ParamCount) {
            return params_[param_id].load(std::memory_order_acquire);
        }
        return 0.0F;
    }

    void set_param_normalized(std::uint32_t param_id, float value) noexcept override {
        if (param_id < ParamCount) {
            params_[param_id].store(std::clamp(value, 0.0F, 1.0F), std::memory_order_release);
        }
    }

    void format_param(std::uint32_t param_id, float normalized, char* buf,
                      std::size_t buf_size) const noexcept override {
        if (buf == nullptr || buf_size == 0) {
            return;
        }
        const float n = std::clamp(normalized, 0.0F, 1.0F);
        switch (param_id) {
        case Rate:
            std::snprintf(buf, buf_size, "%.2f Hz", static_cast<double>(0.1F + 4.9F * n));
            break;
        case Delay:
            std::snprintf(buf, buf_size, "%.1f ms", static_cast<double>(5.0F + 20.0F * n));
            break;
        default:
            std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F));
            break;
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
        for (std::uint32_t i = 0; i < ParamCount; ++i) {
            set_param_normalized(i, kPresets[index].values[i]);
        }
        return true;
    }

    void process(const audio::ProcessContext& ctx) noexcept override {
        if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0) {
            return;
        }
        const auto sr = static_cast<float>(ctx.sample_rate > 1000.0 ? ctx.sample_rate : sample_rate_);
        const float rate_hz  = 0.1F + 4.9F * params_[Rate].load(std::memory_order_relaxed);
        const float depth_ms = 6.0F * params_[Depth].load(std::memory_order_relaxed);
        const float base_ms  = 5.0F + 20.0F * params_[Delay].load(std::memory_order_relaxed);
        const float fb       = 0.70F * params_[Feedback].load(std::memory_order_relaxed);
        const float width    = params_[Width].load(std::memory_order_relaxed);
        mix_smoother_.set_target(params_[Mix].load(std::memory_order_relaxed));

        const float phase_inc = rate_hz / sr;
        constexpr float kTwoPi = 2.0F * std::numbers::pi_v<float>;

        auto read_tap = [](const std::array<float, kBufferSize>& b,
                           std::size_t wpos,
                           float delay_samples) noexcept {
            const float rpos = static_cast<float>(wpos + kBufferSize) - delay_samples;
            const std::size_t i0 = static_cast<std::size_t>(rpos) % kBufferSize;
            const std::size_t i1 = (i0 + 1) % kBufferSize;
            const float frac = rpos - std::floor(rpos);
            return b[i0] + frac * (b[i1] - b[i0]);
        };

        for (std::uint32_t i = 0; i < ctx.nframes; ++i) {
            const float in_l = ctx.in_l != nullptr ? ctx.in_l[i] : ctx.out_l[i];
            const float in_r = ctx.in_r != nullptr ? ctx.in_r[i] : ctx.out_r[i];
            const float mix  = mix_smoother_.next();

            const float lfo1_l = std::sin(phase_ * kTwoPi);
            const float lfo1_r = std::sin((phase_ + 0.25F * width) * kTwoPi);
            const float lfo2_l = std::sin((phase_ + 0.50F) * kTwoPi);
            const float lfo2_r = std::sin((phase_ + 0.50F + 0.25F * width) * kTwoPi);

            phase_ += phase_inc;
            if (phase_ >= 1.0F) {
                phase_ -= 1.0F;
            }

            const float d1_l = std::clamp((base_ms + lfo1_l * depth_ms) * 0.001F * sr, 2.0F, 4000.0F);
            const float d1_r = std::clamp((base_ms + lfo1_r * depth_ms) * 0.001F * sr, 2.0F, 4000.0F);
            const float d2_l = std::clamp((base_ms * 1.25F + lfo2_l * depth_ms * 0.7F) * 0.001F * sr, 2.0F, 4000.0F);
            const float d2_r = std::clamp((base_ms * 1.25F + lfo2_r * depth_ms * 0.7F) * 0.001F * sr, 2.0F, 4000.0F);

            const float wet_l = 0.5F * (read_tap(buf_l_, write_pos_, d1_l) +
                                        read_tap(buf_l_, write_pos_, d2_l));
            const float wet_r = 0.5F * (read_tap(buf_r_, write_pos_, d1_r) +
                                        read_tap(buf_r_, write_pos_, d2_r));

            buf_l_[write_pos_] = in_l + wet_l * fb;
            buf_r_[write_pos_] = in_r + wet_r * fb;
            write_pos_ = (write_pos_ + 1) % kBufferSize;

            ctx.out_l[i] = in_l * (1.0F - mix) + wet_l * mix;
            ctx.out_r[i] = in_r * (1.0F - mix) + wet_r * mix;
        }
    }

private:
    struct Preset {
        const char*                   name;
        std::array<float, ParamCount> values;
    };

    static constexpr std::array<audio::ParamInfo, ParamCount> kParams{{
        {Rate,     "Rate",         "Hz", 0.16F, "CHORUS"},
        {Depth,    "Depth",        "%",  0.55F, "CHORUS"},
        {Delay,    "Delay",        "ms", 0.35F, "CHORUS"},
        {Feedback, "Feedback",     "%",  0.20F, "CHORUS"},
        {Width,    "Stereo Width", "%",  0.90F, "OUTPUT"},
        {Mix,      "Mix",          "%",  0.45F, "OUTPUT"},
    }};

    static constexpr std::array<Preset, 4> kPresets{{
        {"Classic 80s Juno Chorus", {0.14F, 0.55F, 0.32F, 0.15F, 1.0F, 0.50F}},
        {"Subtle Stereo Widener",   {0.08F, 0.30F, 0.20F, 0.05F, 1.0F, 0.35F}},
        {"Lush 4-Voice Ensemble",   {0.22F, 0.70F, 0.50F, 0.35F, 1.0F, 0.60F}},
        {"Fast Rotary Vibrato",     {0.75F, 0.65F, 0.15F, 0.25F, 0.8F, 0.75F}},
    }};

    double                                     sample_rate_{48000.0};
    std::array<float, kBufferSize>             buf_l_{};
    std::array<float, kBufferSize>             buf_r_{};
    std::size_t                                write_pos_{0};
    float                                      phase_{0.0F};
    std::array<std::atomic<float>, ParamCount> params_{};
    audio::OnePoleSmoother                     mix_smoother_;
};

// ============================================================================================
// 2. Baccan Equalizer (baccan.eq3): see equalizer.hpp
// ============================================================================================

// ============================================================================================
// 3. Baccan Bus Compressor (baccan.compressor): a feed-forward peak compressor with a hard knee,
//    followed by an optional soft (tanh) limiter stage and a parallel mix. The soft limiter is a
//    saturating curve, not a look-ahead brickwall limiter: it rounds peaks off without a ceiling
//    and adds no latency. The editor (compressor_ui.cpp) shows what each stage does.
// ============================================================================================
class BaccanCompressor final : public audio::AudioDevice {
public:
    enum ParamId : std::uint8_t {
        ThresholdDb = 0,
        Ratio       = 1,
        AttackMs    = 2,
        ReleaseMs   = 3,
        MakeupDb    = 4,
        SoftLimiter = 5,
        Mix         = 6,
        ParamCount  = 7,
    };

    explicit BaccanCompressor(bool /*default_full_wet*/ = false) noexcept {
        for (std::uint32_t i = 0; i < ParamCount; ++i) {
            params_[i].store(kParams[i].default_normalized, std::memory_order_relaxed);
        }
        activate(48000.0, 1024);
    }

    [[nodiscard]] const char* id() const noexcept override { return "baccan.compressor"; }
    [[nodiscard]] const char* name() const noexcept override { return "Baccan Bus Compressor"; }
    [[nodiscard]] audio::DeviceKind kind() const noexcept override {
        return audio::DeviceKind::AudioEffect;
    }

    void activate(double sample_rate, std::uint32_t /*max_frames*/) noexcept override {
        sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
        telemetry_.configure(sample_rate_);
        reset();
    }

    void reset() noexcept override { env_db_ = -96.0F; }

    // ---- What the editor, MCP and the CLI show (UI thread) -------------------------------------
    [[nodiscard]] bool has_imgui_editor() const noexcept override { return true; }
    /// Every frame, editor open or not: meters, holds and maxima. The output's loudness and true
    /// peak only while someone looks (watch()): they cost K-weighting and oversampling per sample.
    void pump_analysis() override {
        analyzer_.pump(telemetry_, output_tap_, reset_epoch_.load(std::memory_order_acquire),
                       watched_frames_ > 0, bypassed_.load(std::memory_order_relaxed));
        if (watched_frames_ > 0) {
            --watched_frames_;
        }
    }
    /// The editor is drawn or MCP reads: measure everything, now and for the next `frames` pumps.
    void update_analysis(std::uint32_t frames = 120) const {
        watched_frames_ = std::max(watched_frames_, frames);
        analyzer_.pump(telemetry_, output_tap_, reset_epoch_.load(std::memory_order_acquire), true,
                       bypassed_.load(std::memory_order_relaxed));
    }
    /// The host skips this insert: the readings show no activity and say so.
    void set_bypassed(bool bypassed) noexcept override { bypassed_.store(bypassed, std::memory_order_relaxed); }
    /// Clears the maxima and the integrated loudness at the next update (not a project change).
    void request_reset() const noexcept { reset_epoch_.fetch_add(1, std::memory_order_acq_rel); }
    [[nodiscard]] const DynamicsAnalyzer& analyzer() const noexcept { return analyzer_; }
    [[nodiscard]] const DynamicsTelemetry& telemetry() const noexcept { return telemetry_; }

    // ---- Parameter mapping (the same expressions process() uses) --------------------------------
    static float threshold_db_for(float n) noexcept { return -48.0F + 48.0F * n; }
    static float ratio_for(float n) noexcept { return 1.0F + 19.0F * (n * n); }
    static float attack_ms_for(float n) noexcept { return 0.5F + 99.5F * (n * n); }
    static float release_ms_for(float n) noexcept { return 10.0F + 990.0F * (n * n); }
    static float makeup_db_for(float n) noexcept { return 24.0F * n; }
    static float threshold_normalized(float db) noexcept { return std::clamp((db + 48.0F) / 48.0F, 0.0F, 1.0F); }
    static float ratio_normalized(float ratio) noexcept {
        return std::sqrt(std::clamp((ratio - 1.0F) / 19.0F, 0.0F, 1.0F));
    }
    /// The static curve: output level (dBFS, before the mix) of a steady input at `in_db`, with or
    /// without the soft limiter.
    static float wet_level_db(float in_db, float thresh_db, float ratio, float makeup_db, bool limiter) noexcept {
        float out_db = in_db + makeup_db;
        if (in_db > thresh_db) {
            out_db -= (in_db - thresh_db) * (1.0F - 1.0F / ratio);
        }
        if (limiter) {
            const float lin = std::pow(10.0F, out_db * 0.05F);
            out_db = 20.0F * std::log10(std::max(std::tanh(lin), 1e-9F));
        }
        return out_db;
    }
    /// The same after the parallel mix (dry and processed are in phase, so their peaks add).
    static float output_level_db(float in_db, float thresh_db, float ratio, float makeup_db, bool limiter,
                                 float mix) noexcept {
        const float dry = std::pow(10.0F, in_db * 0.05F);
        const float wet = std::pow(10.0F, wet_level_db(in_db, thresh_db, ratio, makeup_db, limiter) * 0.05F);
        return 20.0F * std::log10(std::max(dry * (1.0F - mix) + wet * mix, 1e-9F));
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

    void format_param(std::uint32_t param_id, float normalized, char* buf,
                      std::size_t buf_size) const noexcept override {
        if (buf == nullptr || buf_size == 0) {
            return;
        }
        const float n = std::clamp(normalized, 0.0F, 1.0F);
        switch (param_id) {
        case ThresholdDb:
            std::snprintf(buf, buf_size, "%.1f dB", static_cast<double>(-48.0F + 48.0F * n));
            break;
        case Ratio:
            std::snprintf(buf, buf_size, "%.1f:1", static_cast<double>(1.0F + 19.0F * (n * n)));
            break;
        case AttackMs:
            std::snprintf(buf, buf_size, "%.1f ms", static_cast<double>(0.5F + 99.5F * (n * n)));
            break;
        case ReleaseMs:
            std::snprintf(buf, buf_size, "%.0f ms", static_cast<double>(10.0F + 990.0F * (n * n)));
            break;
        case MakeupDb:
            std::snprintf(buf, buf_size, "+%.1f dB", static_cast<double>(24.0F * n));
            break;
        case SoftLimiter:
            std::snprintf(buf, buf_size, "%s", n >= 0.5F ? "On" : "Off");
            break;
        default:
            std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F));
            break;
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
        for (std::uint32_t i = 0; i < ParamCount; ++i) {
            set_param_normalized(i, kPresets[index].values[i]);
        }
        return true;
    }

    /// External sidechain: when the host passes a key signal, the detector listens to it instead of
    /// the input (the gain reduction is still applied to the input).
    [[nodiscard]] bool supports_sidechain() const noexcept override { return true; }

    void process(const audio::ProcessContext& ctx) noexcept override {
        if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0) {
            return;
        }
        const auto sr = static_cast<float>(ctx.sample_rate > 1000.0 ? ctx.sample_rate : sample_rate_);
        const bool keyed = ctx.sidechain_l != nullptr && ctx.sidechain_r != nullptr;
        const float thresh_db  = -48.0F + 48.0F * params_[ThresholdDb].load(std::memory_order_relaxed);
        const float ratio_n    = params_[Ratio].load(std::memory_order_relaxed);
        const float ratio      = 1.0F + 19.0F * (ratio_n * ratio_n);
        const float att_n      = params_[AttackMs].load(std::memory_order_relaxed);
        const float attack_ms  = 0.5F + 99.5F * (att_n * att_n);
        const float rel_n      = params_[ReleaseMs].load(std::memory_order_relaxed);
        const float release_ms = 10.0F + 990.0F * (rel_n * rel_n);
        const float makeup_db  = 24.0F * params_[MakeupDb].load(std::memory_order_relaxed);
        const bool limiter_on  = params_[SoftLimiter].load(std::memory_order_relaxed) >= 0.5F;
        const float mix        = params_[Mix].load(std::memory_order_relaxed);

        const float att_coeff = std::exp(-1.0F / (sr * attack_ms * 0.001F));
        const float rel_coeff = std::exp(-1.0F / (sr * release_ms * 0.001F));
        const float slope     = 1.0F - (1.0F / ratio);

        telemetry_.set_flags((keyed ? DynamicsSlice::kKeyed : 0U) | (limiter_on ? DynamicsSlice::kLimiter : 0U));

        // The audio path below is unchanged since the first release (tests/audio/test_compressor_
        // telemetry.cpp holds it bit for bit); the telemetry only reads what it computes.
        for (std::uint32_t i = 0; i < ctx.nframes; ++i) {
            const float in_l = ctx.in_l != nullptr ? ctx.in_l[i] : ctx.out_l[i];
            const float in_r = ctx.in_r != nullptr ? ctx.in_r[i] : ctx.out_r[i];

            const float peak = keyed ? std::max({std::abs(ctx.sidechain_l[i]),
                                                 std::abs(ctx.sidechain_r[i]), 1e-5F})
                                     : std::max({std::abs(in_l), std::abs(in_r), 1e-5F});
            const float det_db = 20.0F * std::log10(peak);

            if (det_db > env_db_) {
                env_db_ = att_coeff * env_db_ + (1.0F - att_coeff) * det_db;
            } else {
                env_db_ = rel_coeff * env_db_ + (1.0F - rel_coeff) * det_db;
            }

            float gr_db = 0.0F;
            if (env_db_ > thresh_db) {
                gr_db = -(env_db_ - thresh_db) * slope;
            }
            const float gain = std::pow(10.0F, (gr_db + makeup_db) * 0.05F);

            float comp_l = in_l * gain;
            float comp_r = in_r * gain;
            const float pre_limiter = std::max(std::abs(comp_l), std::abs(comp_r));
            if (limiter_on) {
                comp_l = std::tanh(comp_l);
                comp_r = std::tanh(comp_r);
            }

            const float out_l = in_l * (1.0F - mix) + comp_l * mix;
            const float out_r = in_r * (1.0F - mix) + comp_r * mix;
            ctx.out_l[i] = out_l;
            ctx.out_r[i] = out_r;

            telemetry_.add(std::max(std::abs(in_l), std::abs(in_r)), peak, pre_limiter,
                           std::max(std::abs(comp_l), std::abs(comp_r)),
                           std::max(std::abs(out_l), std::abs(out_r)), gr_db, env_db_);
        }
        output_tap_.push(ctx.out_l, ctx.out_r, ctx.nframes);
    }

private:
    struct Preset {
        const char*                   name;
        std::array<float, ParamCount> values;
    };

    static constexpr std::array<audio::ParamInfo, ParamCount> kParams{{
        {ThresholdDb, "Threshold",    "dB", 0.62F, "DYNAMICS"},
        {Ratio,       "Ratio",        "",   0.35F, "DYNAMICS"},
        {AttackMs,    "Attack",       "ms", 0.30F, "TIMING"},
        {ReleaseMs,   "Release",      "ms", 0.35F, "TIMING"},
        {MakeupDb,    "Makeup Gain",  "dB", 0.15F, "OUTPUT"},
        {SoftLimiter, "Soft Limiter", "",   1.0F,  "OUTPUT"},
        {Mix,         "Parallel Mix", "%",  1.0F,  "OUTPUT"},
    }};

    static constexpr std::array<Preset, 4> kPresets{{
        {"Gentle Master Bus Glue",   {0.72F, 0.25F, 0.45F, 0.40F, 0.12F, 1.0F, 1.0F}},
        {"Punchy Synth & Drum",      {0.55F, 0.48F, 0.22F, 0.25F, 0.22F, 1.0F, 1.0F}},
        {"NY Parallel Crush",        {0.35F, 0.75F, 0.12F, 0.20F, 0.40F, 1.0F, 0.50F}},
        {"Soft Safety Limiter",      {0.88F, 1.0F,  0.02F, 0.15F, 0.05F, 1.0F, 1.0F}},
    }};

    double                                     sample_rate_{48000.0};
    float                                      env_db_{-96.0F};
    std::array<std::atomic<float>, ParamCount> params_{};
    DynamicsTelemetry                          telemetry_;
    SignalTap                                  output_tap_;
    mutable std::atomic<std::uint32_t>         reset_epoch_{0};
    mutable DynamicsAnalyzer                   analyzer_; ///< UI thread only
    mutable std::uint32_t                      watched_frames_ = 0; ///< UI thread only
    std::atomic<bool>                          bypassed_{false};
};

} // namespace baccan::fx
