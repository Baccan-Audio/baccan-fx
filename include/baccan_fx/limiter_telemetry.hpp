// SPDX-License-Identifier: GPL-3.0-or-later
//
// What the Baccan Limiter shows of its work. The audio thread sums every few milliseconds of levels
// and gain reduction into a fixed-size, wait-free ring of slices, and keeps the last few hundred
// milliseconds sample by sample (the input as it reaches the gain stage, the output and the gain)
// for the close-up. Nothing allocates or locks. The UI thread turns the slices into meters, holds
// and maxima and measures the output's loudness from a `SignalTap`, as the Bus Compressor does.
// The compressor's own telemetry (dynamics_telemetry.hpp) is untouched by this sibling.
#pragma once

#include "baccan_fx/analyzer_core.hpp"
#include "baccan_fx/dynamics_telemetry.hpp"
#include "core/loudness.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>

namespace baccan::fx {

/// A few milliseconds of the limiter, as the audio thread saw them. Levels are linear and are the
/// largest of either channel; the input is the signal after the Input Gain, aligned with the output
/// (that is, delayed by the look-ahead).
struct LimiterSlice {
    float input_peak = 0.0F;        ///< sample peak entering the gain stage
    float input_true_peak = 0.0F;   ///< its true peak (4x oversampled)
    float output_peak = 0.0F;       ///< sample peak leaving the limiter
    float output_true_peak = 0.0F;  ///< its true peak (4x oversampled, after the safety stage)
    float gain_db = 0.0F;           ///< the deepest gain change of the slice (<= 0)
    float ceiling_db = -1.0F;       ///< the highest ceiling the slice's output samples were held to
    std::uint32_t safety_clips = 0; ///< samples the final safety stage had to clip (should stay 0)
    std::uint32_t flags = 0;        ///< kAutoRelease
    std::uint32_t frames = 0;

    static constexpr std::uint32_t kAutoRelease = 1U;
};

/// Wait-free ring of slices: one producer (the audio thread), readers on other threads. Readers are
/// only given slices well behind the writer.
class LimiterTelemetry {
public:
    static constexpr std::size_t kSlices = std::size_t{1} << 12; ///< ~10 s of 2.5 ms slices
    static constexpr std::size_t kMask = kSlices - 1U;
    static constexpr std::size_t kReadable = kSlices - kSlices / 4;
    static constexpr double kSliceSeconds = 0.0025;

    /// RT (activate): the slice length for this sample rate.
    void configure(double sample_rate) noexcept {
        slice_frames_ = std::max<std::uint32_t>(
            16U, static_cast<std::uint32_t>(std::lround(sample_rate * kSliceSeconds)));
        sample_rate_.store(sample_rate, std::memory_order_relaxed);
        current_ = LimiterSlice{};
        ceiling_max_ = 0.0F;
    }

    /// RT: one frame. `ceiling` (linear) is the ceiling this output sample was held to: while the
    /// ceiling moves, the samples leaving are those measured against it a look-ahead earlier.
    void add(float input_peak, float input_true_peak, float output_peak, float output_true_peak, float gain_db,
             float ceiling, bool safety_clip) noexcept {
        LimiterSlice& s = current_;
        ceiling_max_ = std::max(ceiling_max_, ceiling);
        s.input_peak = std::max(s.input_peak, input_peak);
        s.input_true_peak = std::max(s.input_true_peak, input_true_peak);
        s.output_peak = std::max(s.output_peak, output_peak);
        s.output_true_peak = std::max(s.output_true_peak, output_true_peak);
        s.gain_db = std::min(s.gain_db, gain_db);
        s.safety_clips += safety_clip ? 1U : 0U;
        if (++s.frames >= slice_frames_) {
            s.ceiling_db = amplitude_db(ceiling_max_, -120.0F);
            const std::uint64_t w = written_.load(std::memory_order_relaxed);
            ring_[w & kMask] = s;
            written_.store(w + 1U, std::memory_order_release);
            const std::uint32_t flags = s.flags;
            s = LimiterSlice{};
            s.flags = flags;
            ceiling_max_ = 0.0F;
        }
    }
    /// RT: what the block does (kept for the slices it ends in).
    void set_flags(std::uint32_t flags) noexcept { current_.flags = flags; }

    /// Copies the newest `count` slices (oldest first); returns how many there were.
    std::size_t read_latest(LimiterSlice* out, std::size_t count) const noexcept {
        count = std::min(count, kReadable);
        const std::uint64_t w = written_.load(std::memory_order_acquire);
        const auto have = static_cast<std::size_t>(std::min<std::uint64_t>(w, count));
        for (std::size_t i = 0; i < have; ++i) {
            out[i] = ring_[(w - have + i) & kMask];
        }
        return have;
    }

    /// Copies up to `max` slices published since `cursor`, advances it; skips what fell behind.
    std::size_t read_from(std::uint64_t& cursor, LimiterSlice* out, std::size_t max) const noexcept {
        const std::uint64_t w = written_.load(std::memory_order_acquire);
        cursor = std::min(cursor, w);
        if (w - cursor > kReadable) {
            cursor = w - kReadable;
        }
        const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(w - cursor, max));
        for (std::size_t i = 0; i < n; ++i) {
            out[i] = ring_[(cursor + i) & kMask];
        }
        cursor += n;
        return n;
    }

    [[nodiscard]] std::uint64_t written() const noexcept { return written_.load(std::memory_order_acquire); }
    [[nodiscard]] double sample_rate() const noexcept { return sample_rate_.load(std::memory_order_relaxed); }
    [[nodiscard]] double slice_seconds() const noexcept {
        const double sr = sample_rate();
        return sr > 0.0 ? static_cast<double>(slice_frames_) / sr : kSliceSeconds;
    }

private:
    std::array<LimiterSlice, kSlices> ring_{};
    std::atomic<std::uint64_t> written_{0};
    std::atomic<double> sample_rate_{48000.0};
    LimiterSlice current_{}; ///< audio thread only
    float ceiling_max_ = 0.0F; ///< audio thread only
    std::uint32_t slice_frames_ = 120;
};

/// The last few hundred milliseconds of the limiter, frame by frame: the input as it reaches the
/// gain stage (after the Input Gain and the look-ahead delay), the output and the gain applied, so
/// that the close-up can show which part of the wave the limiter removed and how the gain moved
/// before the peak arrived. One producer; readers get frames well behind the writer.
class LimiterCloseUpTap {
public:
    static constexpr std::size_t kFrames = std::size_t{1} << 14; ///< ~340 ms at 48 kHz
    static constexpr std::size_t kMask = kFrames - 1U;
    static constexpr std::size_t kReadable = kFrames - kFrames / 4;

    struct Frame {
        std::array<float, 2> in{};   ///< left, right
        std::array<float, 2> out{};
        std::array<float, 2> gain{}; ///< linear, <= 1
    };

    /// RT: one frame (published by `publish()` at the end of the block).
    void write(float in_l, float in_r, float out_l, float out_r, float gain_l, float gain_r) noexcept {
        Frame& f = ring_[pending_ & kMask];
        f.in = {in_l, in_r};
        f.out = {out_l, out_r};
        f.gain = {gain_l, gain_r};
        ++pending_;
    }
    /// RT: makes the frames written so far readable.
    void publish() noexcept { written_.store(pending_, std::memory_order_release); }
    /// RT: forget everything (reset).
    void clear() noexcept {
        pending_ = written_.load(std::memory_order_relaxed);
    }

    /// Copies the frames [end - count, end) (oldest first) where `end` <= written(); returns how
    /// many were still available (the newest of them, at the end of `out`).
    std::size_t read_ending_at(std::uint64_t end, Frame* out, std::size_t count) const noexcept {
        const std::uint64_t w = written_.load(std::memory_order_acquire);
        end = std::min(end, w);
        count = std::min({count, kReadable, static_cast<std::size_t>(end)});
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = ring_[(end - count + i) & kMask];
        }
        return count;
    }
    [[nodiscard]] std::uint64_t written() const noexcept { return written_.load(std::memory_order_acquire); }

private:
    std::array<Frame, kFrames> ring_{};
    std::atomic<std::uint64_t> written_{0};
    std::uint64_t pending_ = 0; ///< audio thread only
};

/// UI-thread readings of the limiter: meters with peak hold, the deepest reduction and the highest
/// output peaks since the last reset, whether the ceiling was ever passed, and the output's
/// loudness. The host pumps it every frame, also while the editor is closed, so nothing is missed.
class LimiterAnalyzer {
public:
    using Bar = DynamicsAnalyzer::Bar;
    using ReductionBar = DynamicsAnalyzer::ReductionBar;
    static constexpr float kSilenceDb = DynamicsAnalyzer::kSilenceDb;
    static constexpr float kHoldSeconds = DynamicsAnalyzer::kHoldSeconds;
    static constexpr float kFallDbPerSecond = DynamicsAnalyzer::kFallDbPerSecond;
    /// An output true peak this far above the ceiling counts as an over (see docs: the guarantee).
    static constexpr float kOverToleranceDb = 0.1F;
    /// How long the over lamp stays lit after one.
    static constexpr float kOverLampSeconds = 3.0F;

    struct Readings {
        Bar input;          ///< true peak after the Input Gain
        Bar output;         ///< true peak of the output
        ReductionBar reduction;
        float max_reduction_db = 0.0F;  ///< deepest gain reduction since the last reset
        float max_output_peak_db = kSilenceDb;
        float max_output_true_peak_db = kSilenceDb;
        float max_input_true_peak_db = kSilenceDb;
        float ceiling_db = -1.0F;       ///< the ceiling the audio thread used last
        float gain_db = 0.0F;           ///< the latest reduction (<= 0)
        std::uint64_t overs = 0;        ///< slices whose output true peak passed the ceiling + tolerance
        std::uint64_t safety_clips = 0; ///< samples the safety stage clipped since the last reset
        float over_lamp = 0.0F;         ///< seconds the over lamp stays lit (> 0: lit)
        double momentary_lufs = -std::numeric_limits<double>::infinity();
        double short_term_lufs = -std::numeric_limits<double>::infinity();
        double integrated_lufs = -std::numeric_limits<double>::infinity();
        bool auto_release = true;
        bool output_measured = false;   ///< the loudness is being measured now
        bool bypassed = false;
        std::uint64_t slices = 0;
    };

    void pump(const LimiterTelemetry& telemetry, const SignalTap& output, std::uint32_t reset_epoch,
              bool measure_output = true, bool bypassed = false) {
        r_.bypassed = bypassed;
        if (bypassed) {
            slice_cursor_ = telemetry.written();
            audio_cursor_ = output.written();
            measuring_ = false;
            r_.input = Bar{};
            r_.output = Bar{};
            r_.reduction = ReductionBar{};
            r_.gain_db = 0.0F;
            r_.over_lamp = 0.0F;
            r_.momentary_lufs = -std::numeric_limits<double>::infinity();
            r_.short_term_lufs = -std::numeric_limits<double>::infinity();
            r_.output_measured = false;
            return;
        }
        const double sr = telemetry.sample_rate();
        if (sr != sample_rate_) {
            sample_rate_ = sr;
            loudness_.set_sample_rate(sr);
            reset_maxima();
        }
        if (reset_epoch != epoch_) {
            epoch_ = reset_epoch;
            reset_maxima();
        }
        const float dt = static_cast<float>(telemetry.slice_seconds());
        const std::uint64_t until = telemetry.written();
        while (slice_cursor_ < until) {
            const std::size_t n = telemetry.read_from(slice_cursor_, slices_.data(), slices_.size());
            if (n == 0) {
                break;
            }
            for (std::size_t i = 0; i < n; ++i) {
                add(slices_[i], dt);
            }
        }
        const std::uint64_t audio_until = output.written();
        const bool silent = silent_seconds_ > 3.5F;
        if (!measure_output || silent) {
            audio_cursor_ = audio_until;
            measuring_ = false;
        } else {
            if (!measuring_) {
                loudness_.reset();
                measuring_ = true;
                audio_cursor_ = audio_until > SignalTap::kReadable ? audio_until - SignalTap::kReadable : 0;
            }
            while (audio_cursor_ < audio_until) {
                const std::size_t n = output.read_from(audio_cursor_, left_.data(), right_.data(), left_.size());
                if (n == 0) {
                    break;
                }
                loudness_.process(left_.data(), right_.data(), n);
            }
        }
        r_.max_output_peak_db = amplitude_db(max_out_peak_, kSilenceDb);
        r_.max_output_true_peak_db = amplitude_db(std::max(max_out_tp_, max_out_peak_), kSilenceDb);
        r_.max_input_true_peak_db = amplitude_db(max_in_tp_, kSilenceDb);
        r_.momentary_lufs = silent ? -std::numeric_limits<double>::infinity() : loudness_.momentary();
        r_.short_term_lufs = silent ? -std::numeric_limits<double>::infinity() : loudness_.short_term();
        r_.integrated_lufs = loudness_.integrated();
        r_.output_measured = measuring_;
        r_.slices = until;
    }

    [[nodiscard]] const Readings& readings() const noexcept { return r_; }

private:
    static void rise_fall(Bar& b, float db, float dt) noexcept {
        b.db = std::max({db, b.db - kFallDbPerSecond * dt, kSilenceDb});
        if (db >= b.hold_db) {
            b.hold_db = db;
            b.hold_age = 0.0F;
        } else if ((b.hold_age += dt) > kHoldSeconds) {
            b.hold_db = std::max({db, b.hold_db - kFallDbPerSecond * dt, kSilenceDb});
        }
    }
    static void rise_fall(ReductionBar& b, float db, float dt) noexcept {
        b.db = std::min(db, std::min(0.0F, b.db + kFallDbPerSecond * dt));
        if (db <= b.hold_db) {
            b.hold_db = db;
            b.hold_age = 0.0F;
        } else if ((b.hold_age += dt) > kHoldSeconds) {
            b.hold_db = std::min(db, std::min(0.0F, b.hold_db + kFallDbPerSecond * dt));
        }
    }

    void add(const LimiterSlice& s, float dt) noexcept {
        rise_fall(r_.input, amplitude_db(s.input_true_peak, kSilenceDb), dt);
        rise_fall(r_.output, amplitude_db(s.output_true_peak, kSilenceDb), dt);
        rise_fall(r_.reduction, s.gain_db, dt);
        r_.max_reduction_db = std::min(r_.max_reduction_db, s.gain_db);
        max_out_peak_ = std::max(max_out_peak_, static_cast<double>(s.output_peak));
        max_out_tp_ = std::max(max_out_tp_, static_cast<double>(s.output_true_peak));
        max_in_tp_ = std::max(max_in_tp_, static_cast<double>(s.input_true_peak));
        const bool over = s.output_true_peak > 0.0F &&
                          amplitude_db(s.output_true_peak, kSilenceDb) > s.ceiling_db + kOverToleranceDb;
        if (over) {
            ++r_.overs;
            r_.over_lamp = kOverLampSeconds;
        } else {
            r_.over_lamp = std::max(0.0F, r_.over_lamp - dt);
        }
        r_.safety_clips += s.safety_clips;
        silent_seconds_ = s.output_peak > 1e-6F ? 0.0F : std::min(silent_seconds_ + dt, 60.0F);
        r_.ceiling_db = s.ceiling_db;
        r_.gain_db = s.gain_db;
        r_.auto_release = (s.flags & LimiterSlice::kAutoRelease) != 0U;
    }

    void reset_maxima() {
        r_.max_reduction_db = 0.0F;
        r_.overs = 0;
        r_.safety_clips = 0;
        r_.over_lamp = 0.0F;
        max_out_peak_ = 0.0;
        max_out_tp_ = 0.0;
        max_in_tp_ = 0.0;
        loudness_.reset();
    }

    Readings r_{};
    core::LoudnessMeter loudness_ = [] {
        core::LoudnessMeter m;
        m.set_true_peak_enabled(false); // the audio thread measures the output's true peak
        return m;
    }();
    std::array<LimiterSlice, 256> slices_{};
    std::array<float, 4096> left_{};
    std::array<float, 4096> right_{};
    std::uint64_t slice_cursor_ = 0;
    std::uint64_t audio_cursor_ = 0;
    double max_out_peak_ = 0.0;
    double max_out_tp_ = 0.0;
    double max_in_tp_ = 0.0;
    double sample_rate_ = 0.0;
    std::uint32_t epoch_ = 0;
    bool measuring_ = false;
    float silent_seconds_ = 0.0F;
};

} // namespace baccan::fx
