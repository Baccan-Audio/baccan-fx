// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Baccan Meter (baccan.meter): compact peak / RMS meters of the signal passing through, with peak
// hold, the highest sample peak and true peak since the last reset, and an over counter.
#pragma once

#include "baccan_fx/analyzer_core.hpp"
#include "core/true_peak.hpp"

#include <cstdio>
#include <limits>

namespace baccan::fx {

/// UI-thread measurements of every sample published on a tap (the host pumps it each frame, also
/// while the editor is closed, so holds and maxima miss nothing).
class MeterAnalyzer {
public:
    static constexpr float kSilenceDb = -120.0F;

    struct Settings {
        float rms_seconds = 0.3F;
        float hold_seconds = 1.5F;      ///< 0 = no hold, infinity = until reset
        float fall_db_per_s = 20.0F;    ///< peak bar and expired hold
        std::uint32_t reset_epoch = 0;  ///< a new value clears holds, maxima and counters
    };

    struct Channel {
        float peak_db = kSilenceDb; ///< bar: rises at once, falls at `fall_db_per_s`
        float hold_db = kSilenceDb; ///< held peak line
        float rms_db = kSilenceDb;  ///< over the RMS window
        double max_peak = 0.0;      ///< linear, since the last reset
        double max_true_peak = 0.0; ///< linear (4x oversampled), since the last reset
        std::uint64_t overs = 0;    ///< samples at or above full scale since the last reset

        [[nodiscard]] float max_peak_db() const noexcept { return amplitude_db(max_peak, kSilenceDb); }
        [[nodiscard]] float max_true_peak_db() const noexcept { return amplitude_db(max_true_peak, kSilenceDb); }
    };

    void pump(const SignalTap& tap, double sample_rate, const Settings& s) {
        if (sample_rate != sample_rate_) {
            sample_rate_ = sample_rate;
            window_.configure(sample_rate);
            reset();
        }
        if (s.reset_epoch != epoch_) {
            epoch_ = s.reset_epoch;
            reset();
        }
        const std::uint64_t until = tap.written();
        while (cursor_ < until) {
            const std::size_t n = tap.read_from(cursor_, left_.data(), right_.data(), left_.size(),
                                                primed_ ? &dropped_ : nullptr);
            primed_ = true;
            for (std::size_t i = 0; i < n; ++i) {
                add(channels_[0], detectors_[0], block_[0], left_[i]);
                add(channels_[1], detectors_[1], block_[1], right_[i]);
                if (window_.push(left_[i], right_[i])) {
                    end_of_chunk(s);
                }
            }
        }
        primed_ = true;
        const StereoWindow::Sums sums = window_.sums(s.rms_seconds);
        channels_[0].rms_db = power_db(sums.mean_square_left(), kSilenceDb);
        channels_[1].rms_db = power_db(sums.mean_square_right(), kSilenceDb);
        if (s.hold_seconds <= 0.0F) {
            channels_[0].hold_db = kSilenceDb;
            channels_[1].hold_db = kSilenceDb;
        }
    }

    /// Clears holds, maxima and counters (the bars and the RMS window keep running).
    void reset() noexcept {
        for (std::size_t c = 0; c < 2; ++c) {
            channels_[c].hold_db = kSilenceDb;
            channels_[c].max_peak = 0.0;
            channels_[c].max_true_peak = 0.0;
            channels_[c].overs = 0;
            hold_age_[c] = 0.0F;
            block_[c] = 0.0F;
            detectors_[c].reset();
        }
        dropped_ = 0;
    }

    /// 0 = left, 1 = right.
    [[nodiscard]] const Channel& channel(std::size_t c) const noexcept { return channels_[c & 1U]; }
    /// Frames that were overwritten before they were read, since the last reset (the maxima may
    /// have missed something: the UI thread was blocked for about a second).
    [[nodiscard]] std::uint64_t dropped_frames() const noexcept { return dropped_; }

private:
    static void add(Channel& ch, core::TruePeakDetector& detector, float& block, float x) noexcept {
        const float mag = std::fabs(x);
        block = std::max(block, mag);
        ch.max_peak = std::max(ch.max_peak, static_cast<double>(mag));
        ch.max_true_peak = std::max({ch.max_true_peak, static_cast<double>(mag), detector.push(x)});
        if (mag >= 1.0F) {
            ++ch.overs;
        }
    }

    void end_of_chunk(const Settings& s) noexcept {
        const float dt = static_cast<float>(static_cast<double>(window_.chunk_frames()) / sample_rate_);
        const float fall = s.fall_db_per_s * dt;
        for (std::size_t c = 0; c < 2; ++c) {
            Channel& ch = channels_[c];
            const float db = amplitude_db(block_[c], kSilenceDb);
            block_[c] = 0.0F;
            ch.peak_db = std::max({db, ch.peak_db - fall, kSilenceDb});
            if (db >= ch.hold_db) {
                ch.hold_db = db;
                hold_age_[c] = 0.0F;
            } else {
                hold_age_[c] += dt;
                if (hold_age_[c] > s.hold_seconds) {
                    ch.hold_db = std::max({db, ch.hold_db - fall, kSilenceDb});
                }
            }
        }
    }

    StereoWindow window_;
    std::array<Channel, 2> channels_{};
    std::array<core::TruePeakDetector, 2> detectors_{};
    std::array<float, 2> block_{};
    std::array<float, 2> hold_age_{};
    std::array<float, 4096> left_{};
    std::array<float, 4096> right_{};
    std::uint64_t cursor_ = 0;
    std::uint64_t dropped_ = 0;
    double sample_rate_ = 0.0;
    std::uint32_t epoch_ = 0;
    bool primed_ = false;
};

class BaccanMeter final : public AnalyzerDevice {
public:
    enum ParamId : std::uint8_t {
        Range = 0,
        RmsWindow = 1,
        PeakHold = 2,
        FallRate = 3,
        Reset = 4,
        ParamCount = 5,
    };

    BaccanMeter() noexcept : AnalyzerDevice(kParams, kPresets) {}

    [[nodiscard]] const char* id() const noexcept override { return "baccan.meter"; }
    [[nodiscard]] const char* name() const noexcept override { return "Baccan Meter"; }

    void format_param(std::uint32_t param_id, float normalized, char* buf, std::size_t buf_size) const noexcept override {
        if (buf == nullptr || buf_size == 0) {
            return;
        }
        const float n = std::clamp(normalized, 0.0F, 1.0F);
        switch (param_id) {
        case Range: std::snprintf(buf, buf_size, "%.0f dB", static_cast<double>(floor_db_for(n))); break;
        case RmsWindow: std::snprintf(buf, buf_size, "%.0f ms", static_cast<double>(rms_seconds_for(n) * 1000.0F)); break;
        case PeakHold:
            if (hold_seconds_for(n) <= 0.0F) {
                std::snprintf(buf, buf_size, "Off");
            } else if (std::isinf(hold_seconds_for(n))) {
                std::snprintf(buf, buf_size, "Infinite");
            } else {
                std::snprintf(buf, buf_size, "%.1f s", static_cast<double>(hold_seconds_for(n)));
            }
            break;
        case FallRate: std::snprintf(buf, buf_size, "%.0f dB/s", static_cast<double>(fall_for(n))); break;
        case Reset: std::snprintf(buf, buf_size, "%s", n >= 0.5F ? "B" : "A"); break;
        default: std::snprintf(buf, buf_size, "%.2f", static_cast<double>(n)); break;
        }
    }

    // ---- analysis (UI thread) ------------------------------------------------------------
    void pump_analysis() override { update_analysis(); }
    void update_analysis() const { analyzer_.pump(tap(), sample_rate(), analyzer_settings()); }
    /// Clears holds and maxima at the next update (the editor's button; not a project change).
    void request_reset() const noexcept { reset_epoch_.fetch_add(1, std::memory_order_acq_rel); }
    [[nodiscard]] const MeterAnalyzer& analyzer() const noexcept { return analyzer_; }
    [[nodiscard]] MeterAnalyzer::Settings analyzer_settings() const noexcept {
        MeterAnalyzer::Settings s;
        s.rms_seconds = rms_seconds_for(get_param_normalized(RmsWindow));
        s.hold_seconds = hold_seconds_for(get_param_normalized(PeakHold));
        s.fall_db_per_s = fall_for(get_param_normalized(FallRate));
        s.reset_epoch = reset_epoch_.load(std::memory_order_acquire);
        return s;
    }

    // ---- parameter mapping -----------------------------------------------------------------
    static float floor_db_for(float n) noexcept { return -30.0F - 60.0F * std::clamp(n, 0.0F, 1.0F); } // -30 .. -90
    static float rms_seconds_for(float n) noexcept { // 50 ms .. 3 s
        return 0.05F * std::pow(60.0F, std::clamp(n, 0.0F, 1.0F));
    }
    static float hold_seconds_for(float n) noexcept { // Off, 0.5 .. 10 s, infinite
        if (n < 0.04F) {
            return 0.0F;
        }
        if (n > 0.96F) {
            return std::numeric_limits<float>::infinity();
        }
        return 0.5F + (n - 0.04F) / 0.92F * 9.5F;
    }
    static float fall_for(float n) noexcept { return 8.0F + 40.0F * std::clamp(n, 0.0F, 1.0F); } // 8 .. 48 dB/s

protected:
    /// Reset is a trigger: every flip between the two halves of its range clears the holds (this
    /// is how MCP, the CLI and automation reset the meter).
    void on_param_changed(std::uint32_t param_id, float old_value, float value) noexcept override {
        if (param_id == Reset && (old_value >= 0.5F) != (value >= 0.5F)) {
            request_reset();
        }
    }
    [[nodiscard]] bool preset_sets(std::uint32_t param_id) const noexcept override { return param_id != Reset; }

private:
    static constexpr std::array<audio::ParamInfo, ParamCount> kParams{{
        {Range, "Range", "dB", 0.5F, "DISPLAY"},
        {RmsWindow, "RMS Window", "ms", 0.43759F, "METER"}, // 300 ms
        {PeakHold, "Peak Hold", "s", 0.13684F, "METER"},    // 1.5 s
        {FallRate, "Fall Rate", "dB/s", 0.3F, "METER"},     // 20 dB/s
        {Reset, "Reset", "", 0.0F, "RESET"},
    }};
    static constexpr std::array<Preset, 4> kPresets{{
        {"Mix Bus (300 ms RMS)", {0.5F, 0.43759F, 0.13684F, 0.3F, 0.0F}},
        {"Mastering (Infinite Hold)", {0.25F, 0.43759F, 1.0F, 0.3F, 0.0F}},
        {"Fast Peaks", {0.5F, 0.16929F, 0.08842F, 0.8F, 0.0F}},
        {"Slow RMS (1 s)", {0.5F, 0.73166F, 0.33053F, 0.3F, 0.0F}},
    }};

    mutable std::atomic<std::uint32_t> reset_epoch_{0};
    mutable MeterAnalyzer analyzer_; ///< UI thread only
};

} // namespace baccan::fx
