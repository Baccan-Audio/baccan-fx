// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// What the pass-through analyzers share (M26): the wait-free tap between the audio and the UI
// thread, the device base class (bit-exact pass-through, parameters, presets) and the windowed
// stereo statistics.
//
// The audio thread only copies each block into the `SignalTap`; everything else (FFT, meters,
// smoothing, trigger search) runs on the UI thread. Drawing lives in `analyzer_ui.hpp`.
#pragma once

#include "audio/devices/device.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>

namespace baccan::fx {

/// Linear amplitude to dB, `floor_db` for silence.
inline float amplitude_db(double linear, float floor_db = -120.0F) noexcept {
    if (!(linear > 0.0)) {
        return floor_db;
    }
    return std::max(floor_db, static_cast<float>(20.0 * std::log10(linear)));
}

/// Mean square to dB (RMS level), `floor_db` for silence.
inline float power_db(double mean_square, float floor_db = -120.0F) noexcept {
    if (!(mean_square > 0.0)) {
        return floor_db;
    }
    return std::max(floor_db, static_cast<float>(10.0 * std::log10(mean_square)));
}

/// Wait-free stereo ring: one producer (audio thread), readers on the UI thread.
///
/// `read_latest` returns the newest frames (pictures); `read_from` hands a reader every frame once,
/// in order (measurements). A quarter of the ring is a guard against the writer: a reader is never
/// given frames older than `kReadable`, so what it copies is not being overwritten as long as the
/// producer's blocks are shorter than the guard.
class SignalTap {
public:
    static constexpr std::size_t kFrames = std::size_t{1} << 16;
    static constexpr std::size_t kMask = kFrames - 1U;
    static constexpr std::size_t kReadable = kFrames - kFrames / 4; ///< ~1 s at 48 kHz

    /// RT: publishes `frames` stereo samples.
    void push(const float* left, const float* right, std::uint32_t frames) noexcept {
        std::uint64_t w = written_.load(std::memory_order_relaxed);
        for (std::uint32_t i = 0; i < frames; ++i, ++w) {
            ring_l_[w & kMask] = left != nullptr ? left[i] : 0.0F;
            ring_r_[w & kMask] = right != nullptr ? right[i] : (left != nullptr ? left[i] : 0.0F);
        }
        written_.store(w, std::memory_order_release);
    }

    /// Copies the newest `count` frames (oldest first) and returns how many were available.
    std::size_t read_latest(float* left, float* right, std::size_t count) const noexcept {
        count = std::min(count, kReadable);
        const std::uint64_t w = written_.load(std::memory_order_acquire);
        const std::size_t have = static_cast<std::size_t>(std::min<std::uint64_t>(w, count));
        copy(w - have, left, right, have);
        return have;
    }

    /// Copies up to `max` frames published since `cursor` (oldest first), advances the cursor and
    /// returns the count. A reader that fell more than `kReadable` frames behind skips the oldest;
    /// they are added to `*dropped`. A reader consumes up to the `written()` it saw when it started,
    /// so that it also returns when audio arrives faster than it is analysed.
    std::size_t read_from(std::uint64_t& cursor, float* left, float* right, std::size_t max,
                          std::uint64_t* dropped = nullptr) const noexcept {
        const std::uint64_t w = written_.load(std::memory_order_acquire);
        cursor = std::min(cursor, w);
        if (w - cursor > kReadable) {
            if (dropped != nullptr) {
                *dropped += w - cursor - kReadable;
            }
            cursor = w - kReadable;
        }
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(w - cursor, max));
        copy(cursor, left, right, n);
        cursor += n;
        return n;
    }

    [[nodiscard]] std::uint64_t written() const noexcept { return written_.load(std::memory_order_acquire); }

private:
    void copy(std::uint64_t start, float* left, float* right, std::size_t count) const noexcept {
        for (std::size_t i = 0; i < count; ++i) {
            left[i] = ring_l_[(start + i) & kMask];
            right[i] = ring_r_[(start + i) & kMask];
        }
    }

    std::array<float, kFrames> ring_l_{};
    std::array<float, kFrames> ring_r_{};
    std::atomic<std::uint64_t> written_{0};
};

/// Sums over a sliding window of the latest stereo audio, kept in 10 ms chunks (UI thread, fixed
/// size, no allocation). The window covers the newest complete chunks, so it advances in 10 ms
/// steps.
class StereoWindow {
public:
    static constexpr std::size_t kChunks = 300; ///< 3 s

    struct Sums {
        double ll = 0.0;
        double rr = 0.0;
        double lr = 0.0;
        std::size_t frames = 0;

        [[nodiscard]] double mean_square_left() const noexcept {
            return frames > 0 ? ll / static_cast<double>(frames) : 0.0;
        }
        [[nodiscard]] double mean_square_right() const noexcept {
            return frames > 0 ? rr / static_cast<double>(frames) : 0.0;
        }
        /// False when a channel is silent (below -100 dBFS RMS): the correlation is undefined then.
        [[nodiscard]] bool correlation_valid() const noexcept {
            return mean_square_left() > 1e-10 && mean_square_right() > 1e-10;
        }
        /// Phase correlation in [-1, +1]; 0 when undefined.
        [[nodiscard]] float correlation() const noexcept {
            if (!correlation_valid()) {
                return 0.0F;
            }
            return static_cast<float>(std::clamp(lr / std::sqrt(ll * rr), -1.0, 1.0));
        }
        /// Share of the Side signal in Mid + Side energy: 0 mono, 0.5 uncorrelated, 1 anti-phase.
        [[nodiscard]] float width() const noexcept {
            const double side = ll + rr - 2.0 * lr;
            const double mid = ll + rr + 2.0 * lr;
            const double total = side + mid;
            return total > 0.0 ? static_cast<float>(std::clamp(side / total, 0.0, 1.0)) : 0.0F;
        }
    };

    void configure(double sample_rate) noexcept {
        chunk_frames_ = std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(sample_rate * 0.01)));
        clear();
    }
    void clear() noexcept {
        ring_.fill({});
        current_ = {};
        head_ = 0;
        count_ = 0;
    }
    /// Adds one frame; true when it completed a chunk.
    bool push(float left, float right) noexcept {
        const double l = left;
        const double r = right;
        current_.ll += l * l;
        current_.rr += r * r;
        current_.lr += l * r;
        if (++current_.frames < chunk_frames_) {
            return false;
        }
        head_ = (head_ + 1U) % kChunks;
        ring_[head_] = current_;
        count_ = std::min(count_ + 1U, kChunks);
        current_ = {};
        return true;
    }
    /// Sums over the newest `seconds` (rounded to chunks, at least one).
    [[nodiscard]] Sums sums(float seconds) const noexcept {
        const auto wanted = static_cast<std::size_t>(std::max(1L, std::lround(static_cast<double>(seconds) * 100.0)));
        const std::size_t n = std::min(wanted, count_);
        Sums s;
        for (std::size_t i = 0; i < n; ++i) {
            const Sums& c = ring_[(head_ + kChunks - i) % kChunks];
            s.ll += c.ll;
            s.rr += c.rr;
            s.lr += c.lr;
            s.frames += c.frames;
        }
        return s;
    }
    [[nodiscard]] std::size_t chunk_frames() const noexcept { return chunk_frames_; }

private:
    std::array<Sums, kChunks> ring_{};
    Sums current_{};
    std::size_t chunk_frames_ = 480;
    std::size_t head_ = 0;
    std::size_t count_ = 0;
};

/// Base of the analyzers: an effect that passes the audio through bit for bit, publishes it on a
/// `SignalTap` and keeps self-describing parameters and factory presets (parameter ids are the
/// indices into the table; ids are appended, never renumbered).
class AnalyzerDevice : public audio::AudioDevice {
public:
    static constexpr std::uint32_t kMaxParams = 8;
    struct Preset {
        const char* name;
        std::array<float, kMaxParams> values;
    };

    [[nodiscard]] audio::DeviceKind kind() const noexcept final { return audio::DeviceKind::AudioEffect; }
    [[nodiscard]] bool has_imgui_editor() const noexcept final { return true; }

    void activate(double sample_rate, std::uint32_t /*max_frames*/) noexcept override {
        sample_rate_.store(sample_rate > 1000.0 ? sample_rate : 48000.0, std::memory_order_relaxed);
    }
    void reset() noexcept override {}

    void process(const audio::ProcessContext& ctx) noexcept final {
        if (ctx.out_l == nullptr || ctx.nframes == 0) {
            return;
        }
        const float* in_l = ctx.in_l != nullptr ? ctx.in_l : ctx.out_l;
        const float* in_r = ctx.in_r != nullptr ? ctx.in_r : (ctx.out_r != nullptr ? ctx.out_r : in_l);
        if (ctx.sample_rate > 1000.0) {
            sample_rate_.store(ctx.sample_rate, std::memory_order_relaxed);
        }
        tap_.push(in_l, in_r, ctx.nframes);
        if (ctx.in_l != nullptr && ctx.in_l != ctx.out_l) { // pass-through when not processed in place
            std::copy(ctx.in_l, ctx.in_l + ctx.nframes, ctx.out_l);
        }
        if (ctx.out_r != nullptr && ctx.in_r != nullptr && ctx.in_r != ctx.out_r) {
            std::copy(ctx.in_r, ctx.in_r + ctx.nframes, ctx.out_r);
        }
    }

    [[nodiscard]] std::uint32_t param_count() const noexcept final {
        return static_cast<std::uint32_t>(info_.size());
    }
    [[nodiscard]] audio::ParamInfo param_info(std::uint32_t index) const noexcept final {
        return index < info_.size() ? info_[index] : audio::ParamInfo{};
    }
    [[nodiscard]] float get_param_normalized(std::uint32_t param_id) const noexcept final {
        return param_id < info_.size() ? params_[param_id].load(std::memory_order_acquire) : 0.0F;
    }
    void set_param_normalized(std::uint32_t param_id, float value) noexcept final {
        if (param_id < info_.size()) {
            const float v = std::clamp(value, 0.0F, 1.0F);
            const float old = params_[param_id].exchange(v, std::memory_order_acq_rel);
            on_param_changed(param_id, old, v);
        }
    }

    [[nodiscard]] std::uint32_t preset_count() const noexcept final {
        return static_cast<std::uint32_t>(presets_.size());
    }
    [[nodiscard]] const char* preset_name(std::uint32_t index) const noexcept final {
        return index < presets_.size() ? presets_[index].name : "";
    }
    bool load_preset(std::uint32_t index) noexcept final {
        if (index >= presets_.size()) {
            return false;
        }
        for (std::uint32_t i = 0; i < param_count(); ++i) {
            if (preset_sets(i)) {
                set_param_normalized(i, presets_[index].values[i]);
            }
        }
        return true;
    }

    // ---- analysis (UI thread) -------------------------------------------------------------
    [[nodiscard]] const SignalTap& tap() const noexcept { return tap_; }
    [[nodiscard]] double sample_rate() const noexcept { return sample_rate_.load(std::memory_order_relaxed); }

protected:
    /// `info` and `presets` must have static storage.
    AnalyzerDevice(std::span<const audio::ParamInfo> info, std::span<const Preset> presets) noexcept
        : info_(info)
        , presets_(presets) {
        for (std::size_t i = 0; i < info_.size() && i < kMaxParams; ++i) {
            params_[i].store(info_[i].default_normalized, std::memory_order_relaxed);
        }
    }

    /// Called after every parameter write (any thread, must stay real-time safe).
    virtual void on_param_changed(std::uint32_t /*id*/, float /*old_value*/, float /*value*/) noexcept {}
    /// False for parameters a factory preset leaves alone (triggers).
    [[nodiscard]] virtual bool preset_sets(std::uint32_t /*id*/) const noexcept { return true; }

    /// Stepped parameter: `steps` values spread over 0..1.
    static std::uint32_t step_of(float normalized, std::uint32_t steps) noexcept {
        return static_cast<std::uint32_t>(
            std::lround(std::clamp(normalized, 0.0F, 1.0F) * static_cast<float>(steps - 1U)));
    }

private:
    std::span<const audio::ParamInfo> info_;
    std::span<const Preset> presets_;
    SignalTap tap_;
    std::array<std::atomic<float>, kMaxParams> params_{};
    std::atomic<double> sample_rate_{48000.0};
};

} // namespace baccan::fx
