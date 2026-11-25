// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Baccan Scope (baccan.scope): waveform (L/R or Mid/Side) with trigger, XY view, zoom and freeze.
#pragma once

#include "baccan_fx/analyzer_core.hpp"

#include <cstdio>
#include <vector>

namespace baccan::fx {

/// Goniometer coordinates of a stereo sample: x to the right, y up. Mid is vertical; a signal that
/// is only on the left points to the upper left, only on the right to the upper right.
inline std::array<float, 2> goniometer_point(float left, float right) noexcept {
    constexpr float k = std::numbers::sqrt2_v<float> * 0.5F;
    return {(right - left) * k, (left + right) * k};
}

enum class ScopeMode : std::uint8_t { Wave = 0, MidSide = 1, XY = 2 };
enum class ScopeTrigger : std::uint8_t { Off = 0, Rising = 1, Falling = 2 };

/// Previous XY frames, kept on the UI thread to draw a fading phosphor trail (normalized points).
struct ScopeTrail {
    static constexpr std::size_t kFrames = 6;
    std::array<std::vector<std::array<float, 2>>, kFrames> frames;
    std::size_t head = 0;
    void clear() noexcept {
        for (auto& f : frames) {
            f.clear();
        }
    }
};

/// A frozen piece of signal (UI thread): zoom and pan move inside it.
struct ScopeCapture {
    std::vector<float> left;
    std::vector<float> right;
    double sample_rate = 48000.0;

    [[nodiscard]] std::size_t size() const noexcept { return left.size(); }
    [[nodiscard]] bool valid() const noexcept { return !left.empty(); }
    void clear() noexcept {
        left.clear();
        right.clear();
    }
};

class BaccanScope final : public AnalyzerDevice {
public:
    enum ParamId : std::uint8_t {
        Time = 0,
        Gain = 1,
        Trigger = 2,
        TriggerLevel = 3,
        Mode = 4,
        Persistence = 5,
        Freeze = 6,
        Position = 7,
        ParamCount = 8,
    };
    /// Frames of the newest signal a freeze keeps (~1 s at 48 kHz).
    static constexpr std::size_t kCaptureFrames = SignalTap::kReadable;

    BaccanScope() noexcept : AnalyzerDevice(kParams, kPresets) {}

    [[nodiscard]] const char* id() const noexcept override { return "baccan.scope"; }
    [[nodiscard]] const char* name() const noexcept override { return "Baccan Scope"; }

    void format_param(std::uint32_t param_id, float normalized, char* buf, std::size_t buf_size) const noexcept override {
        if (buf == nullptr || buf_size == 0) {
            return;
        }
        const float n = std::clamp(normalized, 0.0F, 1.0F);
        switch (param_id) {
        case Time: std::snprintf(buf, buf_size, "%.1f ms", static_cast<double>(time_ms_for(n))); break;
        case Gain: std::snprintf(buf, buf_size, "%+.1f dB", static_cast<double>(gain_db_for(n))); break;
        case Trigger: {
            static constexpr const char* kNames[] = {"Off", "Rising", "Falling"};
            std::snprintf(buf, buf_size, "%s", kNames[static_cast<std::size_t>(trigger_for(n))]);
            break;
        }
        case TriggerLevel: std::snprintf(buf, buf_size, "%+.2f", static_cast<double>(trigger_level_for(n))); break;
        case Mode: {
            static constexpr const char* kNames[] = {"Wave L/R", "Mid / Side", "XY (Lissajous)"};
            std::snprintf(buf, buf_size, "%s", kNames[static_cast<std::size_t>(mode_for(n))]);
            break;
        }
        case Persistence: std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F)); break;
        case Freeze: std::snprintf(buf, buf_size, "%s", freeze_for(n) ? "Frozen" : "Live"); break;
        case Position: std::snprintf(buf, buf_size, "%.1f %%", static_cast<double>(n * 100.0F)); break;
        default: std::snprintf(buf, buf_size, "%.2f", static_cast<double>(n)); break;
        }
    }

    // ---- analysis (UI thread) ------------------------------------------------------------
    [[nodiscard]] ScopeTrail& trail() const noexcept { return trail_; }
    [[nodiscard]] const ScopeCapture& capture() const noexcept { return capture_; }

    /// Takes or drops the frozen capture to match the Freeze parameter. The host calls it every
    /// frame, so a freeze holds the signal of that moment even while the editor is closed. A scope
    /// that is already frozen when it is created (a reopened project) waits for a first sound.
    void pump_analysis() override { update_capture(); }
    void update_capture() const {
        if (!freeze_for(get_param_normalized(Freeze))) {
            capture_.clear();
            was_live_ = true;
            return;
        }
        if (capture_.valid()) {
            return;
        }
        const double sr = sample_rate();
        const std::size_t window = window_frames(sr, get_param_normalized(Time));
        std::vector<float> l(kCaptureFrames);
        std::vector<float> r(kCaptureFrames);
        const std::size_t have = tap().read_latest(l.data(), r.data(), kCaptureFrames);
        if (have < window) {
            return;
        }
        if (!was_live_) {
            float loudest = 0.0F;
            for (std::size_t i = 0; i < have; ++i) {
                loudest = std::max({loudest, std::fabs(l[i]), std::fabs(r[i])});
            }
            if (loudest <= 0.0F) {
                return;
            }
        }
        // End the capture one window after the trigger point the live view shows, so that the
        // frozen view at Position 100 % is the picture that was on screen.
        const ScopeMode mode = mode_for(get_param_normalized(Mode));
        std::size_t end = have;
        if (mode != ScopeMode::XY) {
            const std::size_t from = have - std::min(have, window * 2);
            std::vector<float> seen(have);
            for (std::size_t i = from; i < have; ++i) {
                seen[i] = mode == ScopeMode::MidSide ? 0.5F * (l[i] + r[i]) : l[i];
            }
            const std::size_t at = find_trigger(seen.data(), from, have - window,
                                                trigger_for(get_param_normalized(Trigger)),
                                                trigger_threshold());
            if (trigger_for(get_param_normalized(Trigger)) != ScopeTrigger::Off) {
                end = at + window;
            }
        }
        capture_.left.assign(l.begin(), l.begin() + static_cast<std::ptrdiff_t>(end));
        capture_.right.assign(r.begin(), r.begin() + static_cast<std::ptrdiff_t>(end));
        capture_.sample_rate = sr;
        trail_.clear();
    }

    /// The signal level the trigger waits for (the level marker is drawn after the display gain).
    [[nodiscard]] float trigger_threshold() const noexcept {
        const float gain = std::pow(10.0F, gain_db_for(get_param_normalized(Gain)) / 20.0F);
        return trigger_level_for(get_param_normalized(TriggerLevel)) / std::max(gain, 1e-6F);
    }

    // ---- view math (shared by the editor and the tests) -------------------------------------
    static std::size_t window_frames(double sample_rate, float time_normalized) noexcept {
        return static_cast<std::size_t>(
            std::max(16.0, sample_rate * static_cast<double>(time_ms_for(time_normalized)) * 0.001));
    }
    /// First sample of a `window` long view of a capture of `size` samples. `position` is where the
    /// middle of the view wants to be (0 = oldest, 1 = newest); the view stays inside the capture,
    /// so 1 shows the newest samples whatever the zoom.
    static std::size_t view_start(std::size_t size, std::size_t window, float position) noexcept {
        if (size <= window) {
            return 0;
        }
        const double centre = static_cast<double>(std::clamp(position, 0.0F, 1.0F)) * static_cast<double>(size);
        const double start = std::floor(centre - 0.5 * static_cast<double>(window) + 0.5);
        return static_cast<std::size_t>(std::clamp(start, 0.0, static_cast<double>(size - window)));
    }
    /// The `position` whose view starts at `start` (dragging).
    static float position_for_start(std::size_t size, std::size_t window, double start) noexcept {
        if (size <= window) {
            return 1.0F;
        }
        const double clamped = std::clamp(start, 0.0, static_cast<double>(size - window));
        if (clamped >= static_cast<double>(size - window)) {
            return 1.0F;
        }
        if (clamped <= 0.0) {
            return 0.0F;
        }
        return static_cast<float>((clamped + 0.5 * static_cast<double>(window)) / static_cast<double>(size));
    }

    // ---- parameter mapping --------------------------------------------------------------------
    static float time_ms_for(float n) noexcept { return std::pow(200.0F, std::clamp(n, 0.0F, 1.0F)); } // 1 .. 200 ms
    static float time_normalized_for_ms(float ms) noexcept {
        return std::clamp(std::log(std::max(ms, 1.0F)) / std::log(200.0F), 0.0F, 1.0F);
    }
    static float gain_db_for(float n) noexcept { return -24.0F + 48.0F * std::clamp(n, 0.0F, 1.0F); }
    static ScopeTrigger trigger_for(float n) noexcept { return static_cast<ScopeTrigger>(step_of(n, 3)); }
    static float trigger_level_for(float n) noexcept { return -1.0F + 2.0F * std::clamp(n, 0.0F, 1.0F); }
    static ScopeMode mode_for(float n) noexcept { return static_cast<ScopeMode>(step_of(n, 3)); }
    static bool freeze_for(float n) noexcept { return n >= 0.5F; }

    /// First frame in `l` (a mono view of the signal) where the trigger fires, searching from
    /// `from` up to `to`; `from` when the trigger is off or nothing fires.
    static std::size_t find_trigger(const float* l, std::size_t from, std::size_t to, ScopeTrigger t,
                                    float level) noexcept {
        if (t == ScopeTrigger::Off || to <= from + 1) {
            return from;
        }
        for (std::size_t i = from + 1; i < to; ++i) {
            const bool rising = l[i - 1] < level && l[i] >= level;
            const bool falling = l[i - 1] > level && l[i] <= level;
            if ((t == ScopeTrigger::Rising && rising) || (t == ScopeTrigger::Falling && falling)) {
                return i;
            }
        }
        return from;
    }

private:
    static constexpr std::array<audio::ParamInfo, ParamCount> kParams{{
        {Time, "Time", "ms", 0.5F, "TIMEBASE"},
        {Gain, "Gain", "dB", 0.5F, "DISPLAY"},
        {Trigger, "Trigger", "", 0.5F, "TIMEBASE"},
        {TriggerLevel, "Trigger Level", "", 0.5F, "TIMEBASE"},
        {Mode, "Mode", "", 0.0F, "DISPLAY"},
        {Persistence, "Persistence", "%", 0.4F, "DISPLAY"},
        {Freeze, "Freeze", "", 0.0F, "FREEZE"},
        {Position, "Position", "%", 1.0F, "FREEZE"},
    }};
    static constexpr std::array<Preset, 4> kPresets{{
        {"Waveform (14 ms)", {0.5F, 0.5F, 0.5F, 0.5F, 0.0F, 0.4F, 0.0F, 1.0F}},
        {"Kick Detail (4 ms)", {0.26F, 0.5F, 0.5F, 0.5F, 0.0F, 0.2F, 0.0F, 1.0F}},
        {"Stereo Field (XY)", {0.5F, 0.5F, 0.0F, 0.5F, 1.0F, 0.7F, 0.0F, 1.0F}},
        {"Mid / Side Check", {0.55F, 0.5F, 0.5F, 0.5F, 0.5F, 0.4F, 0.0F, 1.0F}},
    }};

    mutable ScopeTrail trail_;     ///< UI thread only
    mutable ScopeCapture capture_; ///< UI thread only
    mutable bool was_live_ = false; ///< UI thread only: Freeze has been seen off
};

} // namespace baccan::fx
