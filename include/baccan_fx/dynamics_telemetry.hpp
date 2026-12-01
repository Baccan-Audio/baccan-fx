// SPDX-License-Identifier: GPL-3.0-or-later
//
// What the Baccan Bus Compressor shows of its work: the audio thread sums every few milliseconds
// of levels and gain reduction into a fixed-size, wait-free ring of slices (no allocation, no lock),
// and the UI thread turns them into the history, the meters, the holds and the maxima. The output
// itself is published on a `SignalTap`, so its peaks, true peak and loudness are measured with the
// same code as the Meter and the Loudness panel.
#pragma once

#include "baccan_fx/analyzer_core.hpp"
#include "core/loudness.hpp"
#include "core/true_peak.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>

namespace baccan::fx {

/// A few milliseconds of a dynamics processor, as the audio thread saw them. Levels are linear
/// sample peaks (the largest |sample| of either channel); gains are in dB.
struct DynamicsSlice {
    float input_peak = 0.0F;      ///< the signal entering the processor
    float detector_peak = 0.0F;   ///< what the detector listened to (the key with a sidechain)
    float pre_limiter_peak = 0.0F; ///< after the gain (and makeup), before the soft limiter
    float wet_peak = 0.0F;        ///< after the soft limiter (the processed signal before the mix)
    float output_peak = 0.0F;     ///< after the parallel mix (what leaves the processor)
    float gain_db = 0.0F;         ///< the compressor's gain change, the deepest of the slice (<= 0)
    float envelope_db = -96.0F;   ///< the detector's envelope at its highest in the slice
    std::uint32_t flags = 0;      ///< kKeyed, kLimiter
    std::uint32_t frames = 0;

    static constexpr std::uint32_t kKeyed = 1U;   ///< the detector followed a sidechain key
    static constexpr std::uint32_t kLimiter = 2U; ///< the soft limiter was on

    /// Reduction of the soft limiter at the slice's highest peak (dB, <= 0): tanh is monotonic, so
    /// the peak after it is tanh(peak before it).
    [[nodiscard]] float limiter_db() const noexcept {
        if ((flags & kLimiter) == 0U || !(pre_limiter_peak > 1e-9F)) {
            return 0.0F;
        }
        return std::min(0.0F, 20.0F * std::log10(std::tanh(pre_limiter_peak) / pre_limiter_peak));
    }
};

/// Wait-free ring of slices: one producer (the audio thread), readers on other threads. As with
/// `SignalTap`, readers are only given slices well behind the writer.
class DynamicsTelemetry {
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
        current_ = DynamicsSlice{};
    }

    /// RT: one frame. `gain_db` is the compressor's gain change (<= 0, without makeup).
    void add(float input_peak, float detector_peak, float pre_limiter_peak, float wet_peak, float output_peak,
             float gain_db, float envelope_db) noexcept {
        DynamicsSlice& s = current_;
        s.input_peak = std::max(s.input_peak, input_peak);
        s.detector_peak = std::max(s.detector_peak, detector_peak);
        s.pre_limiter_peak = std::max(s.pre_limiter_peak, pre_limiter_peak);
        s.wet_peak = std::max(s.wet_peak, wet_peak);
        s.output_peak = std::max(s.output_peak, output_peak);
        s.gain_db = std::min(s.gain_db, gain_db);
        s.envelope_db = s.frames == 0 ? envelope_db : std::max(s.envelope_db, envelope_db);
        if (++s.frames >= slice_frames_) {
            const std::uint64_t w = written_.load(std::memory_order_relaxed);
            ring_[w & kMask] = s;
            written_.store(w + 1U, std::memory_order_release);
            const std::uint32_t flags = s.flags;
            s = DynamicsSlice{};
            s.flags = flags;
        }
    }
    /// RT: what the block did (kept for the slices it ends in).
    void set_flags(std::uint32_t flags) noexcept { current_.flags = flags; }

    /// Copies the newest `count` slices (oldest first); returns how many there were.
    std::size_t read_latest(DynamicsSlice* out, std::size_t count) const noexcept {
        count = std::min(count, kReadable);
        const std::uint64_t w = written_.load(std::memory_order_acquire);
        const auto have = static_cast<std::size_t>(std::min<std::uint64_t>(w, count));
        for (std::size_t i = 0; i < have; ++i) {
            out[i] = ring_[(w - have + i) & kMask];
        }
        return have;
    }

    /// Copies up to `max` slices published since `cursor`, advances it; skips what fell behind.
    std::size_t read_from(std::uint64_t& cursor, DynamicsSlice* out, std::size_t max) const noexcept {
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
    /// Length of one slice in seconds at the current rate.
    [[nodiscard]] double slice_seconds() const noexcept {
        const double sr = sample_rate();
        return sr > 0.0 ? static_cast<double>(slice_frames_) / sr : kSliceSeconds;
    }

private:
    std::array<DynamicsSlice, kSlices> ring_{};
    std::atomic<std::uint64_t> written_{0};
    std::atomic<double> sample_rate_{48000.0};
    DynamicsSlice current_{}; ///< audio thread only
    std::uint32_t slice_frames_ = 120;
};

/// UI-thread readings of a dynamics processor: meters with peak hold, the deepest reductions since
/// the last reset, and the output's peaks and loudness. The host pumps it every frame, also while
/// the editor is closed, so the maxima miss nothing.
class DynamicsAnalyzer {
public:
    static constexpr float kSilenceDb = -120.0F;
    static constexpr float kHoldSeconds = 1.5F;
    static constexpr float kFallDbPerSecond = 20.0F;

    /// A meter bar: rises at once, falls at kFallDbPerSecond, with a held peak line.
    struct Bar {
        float db = kSilenceDb;
        float hold_db = kSilenceDb;
        float hold_age = 0.0F;
    };
    /// A reduction bar (0 = none; more negative = more reduction): the same, upside down.
    struct ReductionBar {
        float db = 0.0F;
        float hold_db = 0.0F;
        float hold_age = 0.0F;
    };

    struct Readings {
        Bar input;
        Bar output;
        ReductionBar compressor;
        ReductionBar limiter;
        float max_compressor_db = 0.0F; ///< deepest compressor reduction since the last reset
        float max_limiter_db = 0.0F;    ///< deepest soft-limiter reduction since the last reset
        float max_output_peak_db = kSilenceDb;
        float max_output_true_peak_db = kSilenceDb;
        double momentary_lufs = -std::numeric_limits<double>::infinity();
        double short_term_lufs = -std::numeric_limits<double>::infinity();
        double integrated_lufs = -std::numeric_limits<double>::infinity(); ///< since the last reset
        float envelope_db = -96.0F;   ///< the detector's latest envelope
        float gain_db = 0.0F;         ///< the compressor's latest gain change
        bool keyed = false;           ///< the detector follows a sidechain key now
        bool limiter_on = false;
        bool output_measured = false; ///< the loudness and true peak are being measured now
        bool bypassed = false;        ///< the effect is bypassed: no processing, nothing to show
        std::uint64_t slices = 0;     ///< slices seen since the device started
    };

    /// Reads what the audio thread published since the last call. `reset_epoch`: a new value clears
    /// the maxima and the integrated loudness.
    /// `measure_output`: also measure the output's loudness and true peak (the costly part: K-weighting
    /// and 4x oversampling of every sample). The host asks for it only while someone looks (the editor
    /// is drawn, or MCP reads); otherwise those readings pause and the rest stays exact.
    void pump(const DynamicsTelemetry& telemetry, const SignalTap& output, std::uint32_t reset_epoch,
              bool measure_output = true, bool bypassed = false) {
        r_.bypassed = bypassed;
        if (bypassed) {
            // The host skips the processor: nothing it publishes is current. Show no activity (the
            // maxima since the last reset stay).
            slice_cursor_ = telemetry.written();
            audio_cursor_ = output.written();
            measuring_ = false;
            r_.input = Bar{};
            r_.output = Bar{};
            r_.compressor = ReductionBar{};
            r_.limiter = ReductionBar{};
            r_.envelope_db = -96.0F;
            r_.gain_db = 0.0F;
            r_.keyed = false;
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
        // Digital silence for a while (stopped transport): nothing to measure; the windows start
        // again with the sound.
        const bool silent = silent_seconds_ > 3.5F;
        if (!measure_output || silent) {
            audio_cursor_ = audio_until; // nobody looks: skip the costly part
            measuring_ = false;
        } else {
            if (!measuring_) {
                // the loudness windows would mix old and new audio: start them again
                loudness_.reset();
                measuring_ = true;
                // what is still in the tap (about a second) is measured at once
                audio_cursor_ = audio_until > SignalTap::kReadable ? audio_until - SignalTap::kReadable : 0;
            }
            while (audio_cursor_ < audio_until) {
                const std::size_t n = output.read_from(audio_cursor_, left_.data(), right_.data(), left_.size());
                if (n == 0) {
                    break;
                }
                loudness_.process(left_.data(), right_.data(), n);
                true_peak(n);
            }
        }
        r_.max_output_peak_db = amplitude_db(max_peak_, kSilenceDb);
        r_.max_output_true_peak_db = amplitude_db(std::max(max_true_peak_, max_peak_), kSilenceDb);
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

    void add(const DynamicsSlice& s, float dt) noexcept {
        rise_fall(r_.input, amplitude_db(s.input_peak, kSilenceDb), dt);
        rise_fall(r_.output, amplitude_db(s.output_peak, kSilenceDb), dt);
        const float lim = s.limiter_db();
        rise_fall(r_.compressor, s.gain_db, dt);
        rise_fall(r_.limiter, lim, dt);
        r_.max_compressor_db = std::min(r_.max_compressor_db, s.gain_db);
        r_.max_limiter_db = std::min(r_.max_limiter_db, lim);
        max_peak_ = std::max(max_peak_, static_cast<double>(s.output_peak));
        silent_seconds_ = s.output_peak > 1e-6F ? 0.0F : std::min(silent_seconds_ + dt, 60.0F);
        r_.envelope_db = s.envelope_db;
        r_.gain_db = s.gain_db;
        r_.keyed = (s.flags & DynamicsSlice::kKeyed) != 0U;
        r_.limiter_on = (s.flags & DynamicsSlice::kLimiter) != 0U;
    }

    /// 4x-oversampled peaks, only where they can matter: in 64-sample blocks whose sample peak is
    /// above -12 dBFS (an inter-sample peak exceeds its neighbours by a few dB at most). The detectors
    /// are primed with the 12 samples before such a block, so what they report is exact there.
    void true_peak(std::size_t n) noexcept {
        constexpr std::size_t kBlock = 64;
        constexpr float kGate = 0.25F; // -12 dBFS
        for (std::size_t b = 0; b < n; b += kBlock) {
            const std::size_t e = std::min(n, b + kBlock);
            float peak = 0.0F;
            for (std::size_t i = b; i < e; ++i) {
                peak = std::max({peak, std::fabs(left_[i]), std::fabs(right_[i])});
            }
            if (peak < kGate) {
                tp_primed_ = false;
                continue;
            }
            if (!tp_primed_) {
                tp_[0].reset();
                tp_[1].reset();
                for (std::size_t i = b >= core::TruePeakDetector::kTaps ? b - core::TruePeakDetector::kTaps : 0; i < b; ++i) {
                    (void)tp_[0].push(left_[i]);
                    (void)tp_[1].push(right_[i]);
                }
                tp_primed_ = true;
            }
            for (std::size_t i = b; i < e; ++i) {
                max_true_peak_ = std::max({max_true_peak_, tp_[0].push(left_[i]), tp_[1].push(right_[i])});
            }
        }
    }

    void reset_maxima() {
        r_.max_compressor_db = 0.0F;
        r_.max_limiter_db = 0.0F;
        max_peak_ = 0.0;
        max_true_peak_ = 0.0;
        loudness_.reset();
    }

    Readings r_{};
    core::LoudnessMeter loudness_ = [] {
        core::LoudnessMeter m;
        m.set_true_peak_enabled(false); // measured above, only where it can matter
        return m;
    }();
    std::array<DynamicsSlice, 256> slices_{};
    std::array<float, 4096> left_{};
    std::array<float, 4096> right_{};
    std::uint64_t slice_cursor_ = 0;
    std::uint64_t audio_cursor_ = 0;
    double max_peak_ = 0.0;
    double max_true_peak_ = 0.0;
    double sample_rate_ = 0.0;
    std::uint32_t epoch_ = 0;
    bool measuring_ = false;
    float silent_seconds_ = 0.0F;
    std::array<core::TruePeakDetector, 2> tp_{};
    bool tp_primed_ = false;
};

} // namespace baccan::fx
