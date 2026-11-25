// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Baccan Vectorscope (baccan.vectorscope): stereo image of the signal passing through - goniometer
// or polar picture, phase correlation with its recent history, balance and width.
#pragma once

#include "baccan_fx/scope.hpp"

namespace baccan::fx {

enum class VectorscopeView : std::uint8_t { Goniometer = 0, Polar = 1 };

/// Polar picture of a stereo sample, folded into the upper half plane (a sample and its negative
/// are the same point): up is Mid, +-45 degrees are the single channels, horizontal is anti-phase.
inline std::array<float, 2> polar_point(float left, float right) noexcept {
    std::array<float, 2> p = goniometer_point(left, right);
    if (p[1] < 0.0F) {
        p = {-p[0], -p[1]};
    }
    return p;
}

/// UI-thread stereo measurements over audio time.
class StereoAnalyzer {
public:
    static constexpr std::size_t kHistory = 400;          ///< correlation points kept
    static constexpr std::size_t kChunksPerPoint = 5;     ///< one every 50 ms of audio (20 s in all)
    static constexpr float kNoCorrelation = 2.0F;         ///< history value while undefined

    /// Consumes the audio published since the previous call. A gap (audio the tap no longer holds)
    /// or another sample rate starts over.
    void pump(const SignalTap& tap, double sample_rate, float window_seconds) {
        if (sample_rate != sample_rate_) {
            sample_rate_ = sample_rate;
            window_.configure(sample_rate);
            clear_history();
        }
        window_seconds_ = window_seconds;
        const std::uint64_t until = tap.written();
        while (cursor_ < until) {
            std::uint64_t missed = 0;
            const std::size_t n = tap.read_from(cursor_, left_.data(), right_.data(), left_.size(), &missed);
            if (missed > 0) {
                window_.clear();
                clear_history();
            }
            for (std::size_t i = 0; i < n; ++i) {
                if (window_.push(left_[i], right_[i]) && ++chunks_ >= kChunksPerPoint) {
                    chunks_ = 0;
                    const StereoWindow::Sums s = window_.sums(window_seconds_);
                    head_ = (head_ + 1U) % kHistory;
                    history_[head_] = s.correlation_valid() ? s.correlation() : kNoCorrelation;
                    count_ = std::min(count_ + 1U, kHistory);
                }
            }
        }
        sums_ = window_.sums(window_seconds_);
    }

    /// Sums over the integration window at the end of the last `pump`.
    [[nodiscard]] const StereoWindow::Sums& sums() const noexcept { return sums_; }
    [[nodiscard]] bool correlation_valid() const noexcept { return sums_.correlation_valid(); }
    [[nodiscard]] float correlation() const noexcept { return sums_.correlation(); }
    /// Right minus left level in dB (positive: the right channel is louder), 0 in silence.
    [[nodiscard]] float balance_db() const noexcept {
        const double l = sums_.mean_square_left();
        const double r = sums_.mean_square_right();
        if (l <= 1e-10 && r <= 1e-10) {
            return 0.0F;
        }
        return std::clamp(power_db(r) - power_db(l), -60.0F, 60.0F);
    }
    [[nodiscard]] std::size_t history_size() const noexcept { return count_; }
    /// Correlation `age` points ago (0 = newest), `kNoCorrelation` where it was undefined.
    [[nodiscard]] float history(std::size_t age) const noexcept {
        return history_[(head_ + kHistory - age) % kHistory];
    }
    /// The lowest correlation in the history, 1 when there is none.
    [[nodiscard]] float lowest_correlation() const noexcept {
        float low = 1.0F;
        for (std::size_t i = 0; i < count_; ++i) {
            const float v = history(i);
            if (v < kNoCorrelation) {
                low = std::min(low, v);
            }
        }
        return low;
    }
    void clear_history() noexcept {
        head_ = 0;
        count_ = 0;
        chunks_ = 0;
    }

    /// Display gain that makes the recent peak radius fill the picture: it drops at once when the
    /// signal gets louder and rises slowly.
    float auto_gain(float peak_radius, float dt) noexcept {
        radius_ = std::max(peak_radius, radius_ * std::exp(-std::max(0.0F, dt) / 1.5F));
        return std::clamp(0.92F / std::max(radius_, 1e-4F), 0.25F, 1000.0F);
    }

private:
    StereoWindow window_;
    StereoWindow::Sums sums_;
    std::array<float, 4096> left_{};
    std::array<float, 4096> right_{};
    std::array<float, kHistory> history_{};
    std::uint64_t cursor_ = 0;
    double sample_rate_ = 0.0;
    float window_seconds_ = 0.3F;
    float radius_ = 0.0F;
    std::size_t head_ = 0;
    std::size_t count_ = 0;
    std::size_t chunks_ = 0;
};

class BaccanVectorscope final : public AnalyzerDevice {
public:
    enum ParamId : std::uint8_t {
        View = 0,
        Style = 1,
        Gain = 2,
        AutoGain = 3,
        Persistence = 4,
        Window = 5,
        ParamCount = 6,
    };

    BaccanVectorscope() noexcept : AnalyzerDevice(kParams, kPresets) {}

    [[nodiscard]] const char* id() const noexcept override { return "baccan.vectorscope"; }
    [[nodiscard]] const char* name() const noexcept override { return "Baccan Vectorscope"; }

    void format_param(std::uint32_t param_id, float normalized, char* buf, std::size_t buf_size) const noexcept override {
        if (buf == nullptr || buf_size == 0) {
            return;
        }
        const float n = std::clamp(normalized, 0.0F, 1.0F);
        switch (param_id) {
        case View:
            std::snprintf(buf, buf_size, "%s", view_for(n) == VectorscopeView::Polar ? "Polar" : "Goniometer");
            break;
        case Style: std::snprintf(buf, buf_size, "%s", dots_for(n) ? "Dots" : "Lines"); break;
        case Gain: std::snprintf(buf, buf_size, "%+.1f dB", static_cast<double>(gain_db_for(n))); break;
        case AutoGain: std::snprintf(buf, buf_size, "%s", auto_gain_for(n) ? "On" : "Off"); break;
        case Persistence: std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F)); break;
        case Window: std::snprintf(buf, buf_size, "%.0f ms", static_cast<double>(window_seconds_for(n) * 1000.0F)); break;
        default: std::snprintf(buf, buf_size, "%.2f", static_cast<double>(n)); break;
        }
    }

    // ---- analysis (UI thread) ------------------------------------------------------------
    [[nodiscard]] StereoAnalyzer& analyzer() const noexcept { return analyzer_; }
    [[nodiscard]] ScopeTrail& trail() const noexcept { return trail_; }
    /// The editor calls it; from then on the host's per-frame pump keeps the correlation history
    /// complete while the editor is hidden.
    void update_analysis() const {
        watched_ = true;
        analyzer_.pump(tap(), sample_rate(), window_seconds_for(get_param_normalized(Window)));
    }
    void pump_analysis() override {
        if (watched_) {
            update_analysis();
        }
    }

    // ---- parameter mapping -----------------------------------------------------------------
    static VectorscopeView view_for(float n) noexcept { return static_cast<VectorscopeView>(step_of(n, 2)); }
    static bool dots_for(float n) noexcept { return n >= 0.5F; }
    static float gain_db_for(float n) noexcept { return -12.0F + 48.0F * std::clamp(n, 0.0F, 1.0F); }
    static bool auto_gain_for(float n) noexcept { return n >= 0.5F; }
    static float window_seconds_for(float n) noexcept { // 50 ms .. 3 s
        return 0.05F * std::pow(60.0F, std::clamp(n, 0.0F, 1.0F));
    }

private:
    static constexpr std::array<audio::ParamInfo, ParamCount> kParams{{
        {View, "View", "", 0.0F, "DISPLAY"},
        {Style, "Style", "", 0.0F, "DISPLAY"},
        {Gain, "Gain", "dB", 0.25F, "DISPLAY"},
        {AutoGain, "Auto Gain", "", 0.0F, "DISPLAY"},
        {Persistence, "Persistence", "%", 0.4F, "DISPLAY"},
        {Window, "Window", "ms", 0.43759F, "METER"}, // 300 ms
    }};
    static constexpr std::array<Preset, 4> kPresets{{
        {"Mix Bus (300 ms)", {0.0F, 0.0F, 0.25F, 0.0F, 0.4F, 0.43759F}},
        {"Mono Check (1 s)", {0.0F, 0.0F, 0.25F, 0.0F, 0.6F, 0.73166F}},
        {"Quiet Material (Auto Gain)", {0.0F, 1.0F, 0.25F, 1.0F, 0.7F, 0.43759F}},
        {"Polar (Fast)", {1.0F, 1.0F, 0.25F, 0.0F, 0.6F, 0.16929F}},
    }};

    mutable StereoAnalyzer analyzer_; ///< UI thread only
    mutable ScopeTrail trail_;        ///< UI thread only
    mutable bool watched_ = false;    ///< UI thread only
};

} // namespace baccan::fx
