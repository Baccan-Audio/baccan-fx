// SPDX-License-Identifier: GPL-3.0-or-later
//
// Baccan Limiter (baccan.limiter): a look-ahead true-peak brickwall limiter.
//
// Signal path, per sample and channel:
//
//   input x Input Gain -> 4x true-peak detector -> "need": the gain (log2, <= 0) that brings this
//   sample and the inter-sample peaks around it down to the ceiling -> stereo link -> sliding
//   minimum over the look-ahead window (a monotonic queue, O(1) per sample) -> release envelope
//   (instant down; a hold, then a program-dependent or manual release up) -> moving average over
//   the attack span -> applied to the input delayed by the look-ahead -> safety stage.
//
// Why the ceiling holds: every value the moving average sees is at or below the need of every
// sample in a window that covers the delayed sample and the true-peak kernel around it (six samples
// either side), so the average is too. The gain is fully down when the peak arrives, and it moves
// along a straight line in dB over the attack span (the look-ahead minus the detector's delay), so
// there is no zipper noise and no overshoot. The final stage clips any sample still above the
// ceiling (it should never act; the telemetry counts it). Guarantee: the output's sample peak never
// exceeds the ceiling; its true peak (4x oversampled, ITU-R BS.1770 style) stays within
// LimiterAnalyzer::kOverToleranceDb of it (tests/audio/test_limiter.cpp measures it).
//
// The look-ahead is the latency, reported through latency_samples() for the host's delay
// compensation. Everything is sized for 5 ms at up to 384 kHz in fixed arrays: process() never
// allocates, locks or does I/O.
#pragma once

#include "audio/devices/device.hpp"
#include "baccan_fx/limiter_telemetry.hpp"
#include "core/true_peak.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace baccan::fx {

class BaccanLimiter final : public audio::AudioDevice {
public:
    enum ParamId : std::uint8_t {
        InputGain   = 0,
        Ceiling     = 1,
        Release     = 2,
        AutoRelease = 3,
        Lookahead   = 4,
        StereoLink  = 5,
        ParamCount  = 6,
    };

    static constexpr std::size_t kRing = 4096;            ///< power of two, > the longest window
    static constexpr std::size_t kRingMask = kRing - 1U;
    static constexpr double kMaxRate = 384000.0;          ///< 5 ms of look-ahead fit up to this rate
    static constexpr std::uint32_t kDetectorDelay = 6;    ///< TruePeakDetector: phase 0 is 6 samples late
    static constexpr std::uint32_t kKernelHalf = 6;       ///< the detector's interpolation span, either side
    static constexpr std::uint32_t kMinDelay = 16;        ///< shortest delay (very low sample rates)
    static constexpr std::uint32_t kMaxDelay = 1920;      ///< 5 ms at 384 kHz
    static constexpr float kMinLookaheadMs = 1.0F;
    static constexpr float kMaxLookaheadMs = 5.0F;
    static constexpr float kMaxHoldMs = 10.0F;            ///< hold: min(10 ms, half the release)
    static constexpr float kAutoFastRatio = 0.15F;        ///< Auto: short peaks release this much faster
    static constexpr float kAutoFastMinMs = 2.0F;
    static constexpr float kAutoSlowAttackMs = 40.0F;     ///< Auto: how fast the sustained level follows
    static constexpr float kRampMs = 10.0F;               ///< Input Gain and Ceiling changes glide this long
    static constexpr double kFixedOne = 4294967296.0;     ///< 2^32: log2 attenuation in fixed point

    explicit BaccanLimiter(bool /*default_full_wet*/ = false) noexcept {
        for (std::uint32_t i = 0; i < ParamCount; ++i) {
            params_[i].store(kParams[i].default_normalized, std::memory_order_relaxed);
        }
        activate(48000.0, 1024);
    }

    [[nodiscard]] const char* id() const noexcept override { return "baccan.limiter"; }
    [[nodiscard]] const char* name() const noexcept override { return "Baccan Limiter"; }
    [[nodiscard]] audio::DeviceKind kind() const noexcept override { return audio::DeviceKind::AudioEffect; }

    void activate(double sample_rate, std::uint32_t /*max_frames*/) noexcept override {
        sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
        published_rate_.store(sample_rate_, std::memory_order_relaxed);
        telemetry_.configure(sample_rate_);
        reset();
    }

    void reset() noexcept override {
        for (Channel& c : ch_) {
            c.need.fill(0.0F);
            c.box.fill(0);
            c.box_sum = 0;
            c.queue_head = 0;
            c.queue_tail = 0;
            c.env = 0.0F;
            c.slow = 0.0F;
            c.hold = 0;
            c.delay.fill(0.0F);
            c.tp.reset();
            c.out_tp.reset();
        }
        in_gain_ = gain_for_db(input_gain_db_for(params_[InputGain].load(std::memory_order_relaxed)));
        ceiling_ = gain_for_db(ceiling_db_for(params_[Ceiling].load(std::memory_order_relaxed)));
        delay_ceiling_.fill(ceiling_);
        delay_tp_.fill(0.0F);
        pos_ = 0;
        delay_ = delay_for(params_[Lookahead].load(std::memory_order_relaxed), sample_rate_);
        in_gain_ = gain_for_db(input_gain_db_for(params_[InputGain].load(std::memory_order_relaxed)));
        ceiling_ = gain_for_db(ceiling_db_for(params_[Ceiling].load(std::memory_order_relaxed)));
        closeup_.clear();
    }

    // ---- Parameter mapping (the same expressions process() uses) --------------------------------
    static float input_gain_db_for(float n) noexcept { return 24.0F * std::clamp(n, 0.0F, 1.0F); }
    static float ceiling_db_for(float n) noexcept { return -12.0F + 12.0F * std::clamp(n, 0.0F, 1.0F); }
    static float release_ms_for(float n) noexcept { return std::pow(10.0F, 3.0F * std::clamp(n, 0.0F, 1.0F)); }
    static float lookahead_ms_for(float n) noexcept {
        return kMinLookaheadMs + (kMaxLookaheadMs - kMinLookaheadMs) * std::clamp(n, 0.0F, 1.0F);
    }
    static float input_gain_normalized(float db) noexcept { return std::clamp(db / 24.0F, 0.0F, 1.0F); }
    static float ceiling_normalized(float db) noexcept { return std::clamp((db + 12.0F) / 12.0F, 0.0F, 1.0F); }
    static float release_normalized(float ms) noexcept {
        return std::clamp(std::log10(std::max(ms, 1.0F)) / 3.0F, 0.0F, 1.0F);
    }
    static float lookahead_normalized(float ms) noexcept {
        return std::clamp((ms - kMinLookaheadMs) / (kMaxLookaheadMs - kMinLookaheadMs), 0.0F, 1.0F);
    }
    static float gain_for_db(float db) noexcept { return db == 0.0F ? 1.0F : std::pow(10.0F, db * 0.05F); }
    /// The look-ahead in samples at `sample_rate`: the delay of the audio and the latency reported.
    static std::uint32_t delay_for(float lookahead_n, double sample_rate) noexcept {
        const double sr = std::min(sample_rate > 1000.0 ? sample_rate : 48000.0, kMaxRate);
        const auto d = static_cast<std::uint32_t>(std::lround(lookahead_ms_for(lookahead_n) * 0.001 * sr));
        return std::clamp(d, kMinDelay, kMaxDelay);
    }
    /// Samples the gain takes to come down before a peak (the moving average's length).
    static std::uint32_t attack_for(std::uint32_t delay) noexcept { return delay - 2U * kKernelHalf; }
    /// Samples the sliding minimum spans.
    static std::uint32_t window_for(std::uint32_t delay) noexcept { return delay + 2U; }

    [[nodiscard]] std::uint32_t latency_samples() const noexcept override {
        return delay_for(params_[Lookahead].load(std::memory_order_relaxed),
                         published_rate_.load(std::memory_order_relaxed));
    }
    [[nodiscard]] double sample_rate() const noexcept { return published_rate_.load(std::memory_order_relaxed); }

    // ---- What the editor, MCP and the CLI show (UI thread) -------------------------------------
    [[nodiscard]] bool has_imgui_editor() const noexcept override { return true; }
    void pump_analysis() override {
        analyzer_.pump(telemetry_, output_tap_, reset_epoch_.load(std::memory_order_acquire), watched_frames_ > 0,
                       bypassed_.load(std::memory_order_relaxed));
        if (watched_frames_ > 0) {
            --watched_frames_;
        }
    }
    /// The editor is drawn or MCP reads: measure the loudness too, now and for the next `frames` pumps.
    void update_analysis(std::uint32_t frames = 120) const {
        watched_frames_ = std::max(watched_frames_, frames);
        analyzer_.pump(telemetry_, output_tap_, reset_epoch_.load(std::memory_order_acquire), true,
                       bypassed_.load(std::memory_order_relaxed));
    }
    void set_bypassed(bool bypassed) noexcept override { bypassed_.store(bypassed, std::memory_order_relaxed); }
    [[nodiscard]] bool bypassed() const noexcept { return bypassed_.load(std::memory_order_relaxed); }
    /// Clears the maxima, the over count and the integrated loudness at the next update.
    void request_reset() const noexcept { reset_epoch_.fetch_add(1, std::memory_order_acq_rel); }
    [[nodiscard]] const LimiterAnalyzer& analyzer() const noexcept { return analyzer_; }
    [[nodiscard]] const LimiterTelemetry& telemetry() const noexcept { return telemetry_; }
    [[nodiscard]] const LimiterCloseUpTap& closeup() const noexcept { return closeup_; }

    // ---- Parameters -----------------------------------------------------------------------------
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

    void format_param(std::uint32_t param_id, float normalized, char* buf, std::size_t buf_size) const noexcept override {
        if (buf == nullptr || buf_size == 0) {
            return;
        }
        const float n = std::clamp(normalized, 0.0F, 1.0F);
        switch (param_id) {
        case InputGain:
            std::snprintf(buf, buf_size, "+%.1f dB", static_cast<double>(input_gain_db_for(n)));
            break;
        case Ceiling:
            std::snprintf(buf, buf_size, "%.1f dBTP", static_cast<double>(ceiling_db_for(n)));
            break;
        case Release: {
            const float ms = release_ms_for(n);
            std::snprintf(buf, buf_size, ms < 10.0F ? "%.1f ms" : "%.0f ms", static_cast<double>(ms));
            break;
        }
        case AutoRelease:
            std::snprintf(buf, buf_size, "%s", n >= 0.5F ? "On" : "Off");
            break;
        case Lookahead:
            std::snprintf(buf, buf_size, "%.1f ms", static_cast<double>(lookahead_ms_for(n)));
            break;
        default:
            std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F));
            break;
        }
    }

    /// Typed values land exactly where they say ("5 ms" is 5.0 ms, "-3" is -3.0 dBTP, "0.2 s" is
    /// 200 ms); the switch is left to the host's text matching.
    bool parse_param_text(std::uint32_t param_id, const char* text, float& normalized_out) const noexcept override {
        if (text == nullptr || param_id == AutoRelease || param_id >= ParamCount) {
            return false;
        }
        char* end = nullptr; // NOLINT(misc-const-correctness)
        const double v = std::strtod(text, &end);
        if (end == text || !std::isfinite(v)) {
            return false;
        }
        while (*end == ' ') {
            ++end;
        }
        const auto value = static_cast<float>(v);
        switch (param_id) {
        case InputGain: normalized_out = input_gain_normalized(value); break;
        case Ceiling: normalized_out = ceiling_normalized(value); break;
        case Release:
            normalized_out = release_normalized((end[0] == 's' || end[0] == 'S') ? value * 1000.0F : value);
            break;
        case Lookahead: normalized_out = lookahead_normalized(value); break;
        default: normalized_out = std::clamp(value / 100.0F, 0.0F, 1.0F); break;
        }
        return true;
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

    // ---- Audio ----------------------------------------------------------------------------------
    void process(const audio::ProcessContext& ctx) noexcept override {
        if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0) {
            return;
        }
        const double sr = ctx.sample_rate > 1000.0 ? ctx.sample_rate : sample_rate_;
        const float in_n = params_[InputGain].load(std::memory_order_relaxed);
        const float ceil_n = params_[Ceiling].load(std::memory_order_relaxed);
        const float release_ms = release_ms_for(params_[Release].load(std::memory_order_relaxed));
        const bool auto_release = params_[AutoRelease].load(std::memory_order_relaxed) >= 0.5F;
        const float link = params_[StereoLink].load(std::memory_order_relaxed);
        const std::uint32_t delay = delay_for(params_[Lookahead].load(std::memory_order_relaxed), sr);
        if (delay != delay_) {
            change_delay(delay);
        }
        const std::uint32_t window = window_for(delay_);
        const std::uint32_t attack = attack_for(delay_);
        const double inv_attack = 1.0 / (static_cast<double>(attack) * kFixedOne);

        const auto coeff = [sr](float ms) {
            return 1.0F - std::exp(-1.0F / (static_cast<float>(sr) * std::max(0.01F, ms) * 0.001F));
        };
        const float rel = coeff(auto_release ? std::max(kAutoFastMinMs, release_ms * kAutoFastRatio) : release_ms);
        const float slow_att = coeff(kAutoSlowAttackMs);
        const float slow_rel = coeff(release_ms);
        const auto hold = static_cast<std::uint32_t>(std::lround(std::min(kMaxHoldMs, 0.5F * release_ms) * 0.001 * sr));

        const float in_target = gain_for_db(input_gain_db_for(in_n));
        const float ceil_target = gain_for_db(ceiling_db_for(ceil_n));
        const float ramp = static_cast<float>(1.0 / (sr * kRampMs * 0.001));
        telemetry_.set_flags(auto_release ? LimiterSlice::kAutoRelease : 0U);

        for (std::uint32_t i = 0; i < ctx.nframes; ++i) {
            // read both inputs before writing an output: the host may pass one buffer for both
            const float raw_l = ctx.in_l != nullptr ? ctx.in_l[i] : ctx.out_l[i];
            const float raw_r = ctx.in_r != nullptr ? ctx.in_r[i] : ctx.out_r[i];
            in_gain_ = glide(in_gain_, in_target, ramp * std::max({1.0F, in_target, in_gain_}));
            ceiling_ = glide(ceiling_, ceil_target, ramp);
            const std::size_t w = pos_ & kRingMask;
            const std::array<float, 2> x{finite(raw_l) * in_gain_, finite(raw_r) * in_gain_};

            // 1. detection: what each channel needs for the sample and the inter-sample peaks the
            //    detector reports now (they lie between the samples 6 and 5 back)
            //    Each is measured against the lowest of the ceiling now and the ceilings the two samples
            //    will be clamped at (they differ only while the ceiling glides), so the safety stage
            //    stays idle when the ceiling moves too.
            delay_ceiling_[w] = ceiling_;
            const float measure = std::min({ceiling_, delay_ceiling_[(pos_ - kDetectorDelay) & kRingMask],
                                            delay_ceiling_[(pos_ - kDetectorDelay + 1U) & kRingMask]});
            std::array<float, 2> need{};
            float in_tp = 0.0F;
            for (std::size_t c = 0; c < 2; ++c) {
                Channel& ch = ch_[c];
                ch.delay[w] = x[c];
                const auto tp = static_cast<float>(ch.tp.push(x[c]));
                const float peak = std::max({tp, std::fabs(ch.delay[(pos_ - kDetectorDelay) & kRingMask]),
                                             std::fabs(ch.delay[(pos_ - kDetectorDelay + 1U) & kRingMask])});
                in_tp = std::max(in_tp, tp);
                need[c] = peak > measure ? std::log2(measure / peak) : 0.0F;
            }
            delay_tp_[(pos_ - kDetectorDelay) & kRingMask] = in_tp; // the true peak around that sample

            // 2. stereo link: towards the louder channel's need (still within each channel's own)
            const float linked = std::min(need[0], need[1]);
            const std::size_t out_pos = (pos_ - delay_) & kRingMask;
            std::array<float, 2> y{};
            std::array<float, 2> g{};
            bool clipped = false;
            float gain_lg = 0.0F;
            for (std::size_t c = 0; c < 2; ++c) {
                Channel& ch = ch_[c];
                const float n_c = need[c] + link * (linked - need[c]);
                ch.need[w] = n_c;
                // 3. sliding minimum over the window
                const float h = slide_min(ch, n_c, window);
                // 4. release envelope: instant down, hold, then up
                if (h <= ch.env) { // (re)starts the hold while the need stays this deep
                    ch.env = h;
                    ch.hold = hold;
                } else if (ch.hold > 0) {
                    --ch.hold;
                } else {
                    ch.env = approach(ch.env, h, rel);
                }
                float env = ch.env;
                if (auto_release) {
                    // the sustained level: follows slowly down and releases at the release time
                    ch.slow = approach(ch.slow, h, h < ch.slow ? slow_att : slow_rel);
                    env = std::min(env, ch.slow);
                } else {
                    ch.slow = env;
                }
                // 5. moving average over the attack span, in fixed point so that it returns to an
                //    exact 0 (unity gain) and never drifts; rounded towards more reduction
                const auto q = static_cast<std::int64_t>(std::ceil(static_cast<double>(-env) * kFixedOne));
                ch.box_sum += q - ch.box[(pos_ - attack) & kRingMask];
                ch.box[w] = q;
                const double avg = static_cast<double>(ch.box_sum) * inv_attack;
                g[c] = ch.box_sum == 0 ? 1.0F : static_cast<float>(std::exp2(-avg));
                gain_lg = std::min(gain_lg, static_cast<float>(-avg));
                // 6. the delayed sample, the gain, and the safety stage
                const float limit = delay_ceiling_[out_pos];
                float v = ch.delay[out_pos] * g[c];
                if (std::fabs(v) > limit) {
                    clipped = clipped || std::fabs(v) > limit * 1.0001F;
                    v = std::copysign(limit, v);
                }
                y[c] = v;
            }
            ctx.out_l[i] = y[0];
            ctx.out_r[i] = y[1];

            const float in_l = ch_[0].delay[out_pos];
            const float in_r = ch_[1].delay[out_pos];
            const float out_tp = static_cast<float>(std::max(ch_[0].out_tp.push(y[0]), ch_[1].out_tp.push(y[1])));
            telemetry_.add(std::max(std::fabs(in_l), std::fabs(in_r)), delay_tp_[out_pos],
                           std::max(std::fabs(y[0]), std::fabs(y[1])), out_tp, gain_lg * kDbPerLog2,
                           // the output true peak describes the sample the detector's delay back
                           std::max(delay_ceiling_[out_pos], delay_ceiling_[(out_pos - kDetectorDelay) & kRingMask]),
                           clipped);
            closeup_.write(in_l, in_r, y[0], y[1], g[0], g[1]);
            ++pos_;
        }
        closeup_.publish();
        output_tap_.push(ctx.out_l, ctx.out_r, ctx.nframes);
    }

private:
    static constexpr float kDbPerLog2 = 6.0205999F;

    struct Channel {
        std::array<float, kRing> delay{};      ///< input after the gain
        std::array<float, kRing> need{};       ///< what each sample needs (log2 gain, <= 0)
        std::array<std::int64_t, kRing> box{}; ///< envelope in fixed point (attenuation >= 0)
        std::array<std::uint64_t, kRing> queue_pos{}; ///< monotonic queue: sample positions...
        std::array<float, kRing> queue_val{};         ///< ...and their needs (increasing)
        std::size_t queue_head = 0;
        std::size_t queue_tail = 0;
        std::int64_t box_sum = 0;
        float env = 0.0F;  ///< release envelope (log2 gain)
        float slow = 0.0F; ///< Auto: the sustained level
        std::uint32_t hold = 0;
        core::TruePeakDetector tp;
        core::TruePeakDetector out_tp;
    };

    struct Preset {
        const char* name;
        std::array<float, ParamCount> values;
    };

    static float finite(float v) noexcept { return std::isfinite(v) ? v : 0.0F; }
    static float glide(float now, float target, float step) noexcept {
        if (now == target) {
            return now;
        }
        return now < target ? std::min(target, now + step) : std::max(target, now - step);
    }
    /// One-pole step from `now` towards `target`, landing on it exactly once it is within 0.0001 dB
    /// (so a released gain returns to an exact 1.0 and quiet audio passes bit for bit again).
    static float approach(float now, float target, float coeff) noexcept {
        const float next = now + (target - now) * coeff;
        return std::fabs(target - next) < 1.6e-5F ? target : next;
    }

    /// Pushes this sample's need and returns the smallest of the last `window` needs.
    float slide_min(Channel& ch, float value, std::uint32_t window) noexcept {
        while (ch.queue_tail != ch.queue_head && ch.queue_val[(ch.queue_tail - 1U) & kRingMask] >= value) {
            --ch.queue_tail;
        }
        ch.queue_pos[ch.queue_tail & kRingMask] = pos_;
        ch.queue_val[ch.queue_tail & kRingMask] = value;
        ++ch.queue_tail;
        while (ch.queue_pos[ch.queue_head & kRingMask] + window <= pos_) {
            ++ch.queue_head;
        }
        return ch.queue_val[ch.queue_head & kRingMask];
    }

    /// The look-ahead changed: the audio jumps to the new delay (the safety stage covers the
    /// transition); the queue and the moving average are rebuilt from the needs kept.
    void change_delay(std::uint32_t delay) noexcept {
        delay_ = delay;
        const std::uint32_t window = window_for(delay);
        const std::uint32_t attack = attack_for(delay);
        for (Channel& ch : ch_) {
            ch.queue_head = 0;
            ch.queue_tail = 0;
            for (std::uint64_t p = pos_ >= window - 1U ? pos_ - (window - 1U) : 0; p < pos_; ++p) {
                const float v = ch.need[p & kRingMask];
                while (ch.queue_tail != ch.queue_head && ch.queue_val[(ch.queue_tail - 1U) & kRingMask] >= v) {
                    --ch.queue_tail;
                }
                ch.queue_pos[ch.queue_tail & kRingMask] = p;
                ch.queue_val[ch.queue_tail & kRingMask] = v;
                ++ch.queue_tail;
            }
            // the next sample adds itself and drops the one `attack` back: start from the ones before it
            ch.box_sum = 0;
            for (std::uint32_t j = 1; j <= attack; ++j) {
                ch.box_sum += ch.box[(pos_ - j) & kRingMask];
            }
        }
    }

    static constexpr std::array<audio::ParamInfo, ParamCount> kParams{{
        {InputGain,   "Input Gain",   "dB",   0.0F,    "INPUT"},
        {Ceiling,     "Ceiling",      "dBTP", 11.0F / 12.0F, "OUTPUT"},
        {Release,     "Release",      "ms",   2.0F / 3.0F,   "RELEASE"},
        {AutoRelease, "Auto Release", "",     1.0F,    "RELEASE"},
        {Lookahead,   "Look-ahead",   "ms",   0.125F,  "DETECTION"},
        {StereoLink,  "Stereo Link",  "%",    1.0F,    "DETECTION"},
    }};

    // Input Gain dB / 24, (Ceiling dB + 12) / 12, log10(Release ms) / 3, Auto, (Look-ahead ms - 1) / 4, Link
    static constexpr std::array<Preset, 5> kPresets{{
        {"Transparent Master", {2.0F / 24.0F, 11.0F / 12.0F, 0.8257F, 1.0F, 1.0F, 1.0F}},     // +2 dB, -1.0, 300 ms, 5 ms
        {"Streaming (-1 dBTP)", {0.0F, 11.0F / 12.0F, 0.7670F, 1.0F, 0.5F, 1.0F}},           // 0 dB, -1.0, 200 ms, 3 ms
        {"Loud Master", {6.0F / 24.0F, 11.7F / 12.0F, 0.5927F, 1.0F, 0.125F, 1.0F}},         // +6 dB, -0.3, 60 ms, 1.5 ms
        {"Drum Catch", {3.0F / 24.0F, 11.0F / 12.0F, 0.4337F, 0.0F, 0.0F, 0.8F}},            // +3 dB, -1.0, 20 ms, 1 ms, 80 %
        {"Vocal Safety", {0.0F, 9.0F / 12.0F, 0.6931F, 1.0F, 0.25F, 1.0F}},                  // 0 dB, -3.0, 120 ms, 2 ms
    }};

    double sample_rate_{48000.0};
    std::atomic<double> published_rate_{48000.0};
    std::array<std::atomic<float>, ParamCount> params_{};
    std::array<Channel, 2> ch_{};
    std::array<float, kRing> delay_ceiling_{}; ///< the ceiling each delayed sample was measured against
    std::array<float, kRing> delay_tp_{};      ///< the input's true peak around each delayed sample
    std::uint64_t pos_ = 0;
    std::uint32_t delay_ = 72;
    float in_gain_ = 1.0F;
    float ceiling_ = 1.0F;

    LimiterTelemetry telemetry_;
    LimiterCloseUpTap closeup_;
    SignalTap output_tap_;
    mutable std::atomic<std::uint32_t> reset_epoch_{0};
    mutable LimiterAnalyzer analyzer_; ///< UI thread only
    mutable std::uint32_t watched_frames_ = 0;
    std::atomic<bool> bypassed_{false};
};

} // namespace baccan::fx
