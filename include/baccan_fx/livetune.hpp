// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Baccan Live Tune (baccan.livetune): real-time pitch correction for a monophonic voice or
// instrument. It hears the pitch being sung, finds the nearest note of the chosen key and scale and
// moves the voice there while it plays: gently (natural correction), or instantly (Speed 0, the
// robotic "hard tune" effect). Baccan Tune, the pitch editor, does the same note by note on a
// recorded clip; this works live, on the way in.
//
//   Key, Scale    the notes to correct to (Chromatic: every semitone)
//   Speed         how long the voice takes to reach the note, 0 (instant, robotic) .. 400 ms
//   Humanize      the longer a note is held, the gentler the correction, so vibrato survives
//   Amount        how much of the way to the note (100 % = on the note)
//   Transpose     moves the result by semitones
//   Range         the voice's register; it sets the lowest pitch detected and the latency
//   Mix, Output   the corrected voice against the original, and the level
//
// How: the pitch is measured every hop (YIN difference function on a 12 kHz copy, parabolic
// refinement), and the voice is shifted by pitch-synchronous overlap-add (TD-PSOLA): two-period
// Hann grains are cut at analysis marks one period apart and laid down at marks one *target* period
// apart, which changes the pitch and keeps the formants (no chipmunk). Unvoiced sound (breaths,
// consonants) passes through unchanged. The output is delayed by `latency_samples()` (about two
// periods of the lowest pitch: 13 ms in the High range, 34 ms in the Bass range at any sample rate),
// which the host compensates.
//
// Real time: every buffer is allocated in the constructor; process() never allocates or locks.
#pragma once

#include "audio/devices/device.hpp"
#include "baccan_fx/svf.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numbers>
#include <vector>

namespace baccan::fx {

enum class LiveTuneScale : std::uint8_t {
    Chromatic = 0,
    Major,
    NaturalMinor,
    HarmonicMinor,
    MajorPentatonic,
    MinorPentatonic,
    Blues,
    Dorian,
    Mixolydian,
};

enum class LiveTuneRange : std::uint8_t { Bass = 0, Low, Mid, High };

class BaccanLiveTune final : public audio::AudioDevice {
public:
    static constexpr std::uint32_t kScaleCount = 9;
    static constexpr std::uint32_t kRangeCount = 4;
    static constexpr double kMaxRate = 192000.0;
    static constexpr std::size_t kRing = 1U << 15U;   ///< input / output rings (170 ms at 192 kHz)
    static constexpr std::size_t kDetectRing = 4096;  ///< the 12 kHz copy (340 ms)
    static constexpr std::size_t kMarks = 1024;       ///< analysis marks kept
    static constexpr std::size_t kHops = 2048;        ///< pitch track kept (per hop)

    enum ParamId : std::uint8_t {
        Key        = 0,
        Scale      = 1,
        Speed      = 2,
        Humanize   = 3,
        Amount     = 4,
        Transpose  = 5,
        Range      = 6,
        Mix        = 7,
        Output     = 8,
        ParamCount = 9,
    };

    BaccanLiveTune() {
        for (std::uint32_t i = 0; i < ParamCount; ++i) {
            params_[i].store(kParams[i].default_normalized, std::memory_order_relaxed);
        }
        in_.assign(kRing, 0.0F);
        in_r_.assign(kRing, 0.0F);
        acc_.assign(kRing, 0.0F);
        acc_r_.assign(kRing, 0.0F);
        detect_.assign(kDetectRing, 0.0F);
        diff_.assign(kDetectRing, 0.0F);
        activate(48000.0, 1024);
    }

    [[nodiscard]] const char* id() const noexcept override { return "baccan.livetune"; }
    [[nodiscard]] const char* name() const noexcept override { return "Baccan Live Tune"; }
    [[nodiscard]] audio::DeviceKind kind() const noexcept override { return audio::DeviceKind::AudioEffect; }

    void activate(double sample_rate, std::uint32_t /*max_frames*/) noexcept override {
        sample_rate_ = std::min(sample_rate > 1000.0 ? sample_rate : 48000.0, kMaxRate);
        published_rate_.store(sample_rate_, std::memory_order_relaxed);
        decimation_ = std::max<std::uint32_t>(1U, static_cast<std::uint32_t>(std::lround(sample_rate_ / 12000.0)));
        const auto sr = static_cast<float>(sample_rate_);
        const float detect_sr = sr / static_cast<float>(decimation_);
        anti_alias_ = svf_make(SvfShape::LowPass, svf_prewarp(0.4 * detect_sr, sample_rate_), 0.707F);
        hop_ = std::max<std::uint32_t>(64U, static_cast<std::uint32_t>(std::lround(sample_rate_ * 0.005)));
        mix_smoother_.set_sample_rate(sample_rate_, 8.0F);
        mix_smoother_.reset(params_[Mix].load(std::memory_order_relaxed));
        gain_smoother_.set_sample_rate(sample_rate_, 8.0F);
        gain_smoother_.reset(db_to_gain(output_db_for(params_[Output].load(std::memory_order_relaxed))));
        reset();
    }

    void reset() noexcept override {
        std::fill(in_.begin(), in_.end(), 0.0F);
        std::fill(in_r_.begin(), in_r_.end(), 0.0F);
        std::fill(acc_.begin(), acc_.end(), 0.0F);
        std::fill(acc_r_.begin(), acc_r_.end(), 0.0F);
        std::fill(detect_.begin(), detect_.end(), 0.0F);
        aa_[0].reset();
        aa_[1].reset();
        range_ = range_for(params_[Range].load(std::memory_order_relaxed));
        delay_ = delay_for(range_, sample_rate_);
        now_ = static_cast<std::int64_t>(kRing); // keeps every index positive
        detect_count_ = 0;
        decimate_phase_ = 0;
        hop_phase_ = 0;
        hops_.fill(HopInfo{});
        hop_index_ = 0;
        marks_.fill(Mark{});
        mark_count_ = 0;
        next_mark_ = static_cast<double>(now_);
        // The first grain sits one delay after the first mark.
        next_grain_ = static_cast<double>(now_) + static_cast<double>(delay_);
        grain_offset_ = static_cast<std::int64_t>(delay_);
        shift_ = 0.0F;
        held_note_ = -1000;
        held_s_ = 0.0F;
        readout_detected_.store(0.0F, std::memory_order_relaxed);
        readout_target_.store(0.0F, std::memory_order_relaxed);
    }

    /// Samples the output is delayed by (about two periods of the range's lowest pitch).
    [[nodiscard]] std::uint32_t latency_samples() const noexcept override {
        return delay_for(range_for(params_[Range].load(std::memory_order_relaxed)),
                         published_rate_.load(std::memory_order_relaxed));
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

    // ---- parameter mapping (public so tests and the host share it) -----------------------------
    static std::uint32_t step_of(float n, std::uint32_t steps) noexcept {
        return static_cast<std::uint32_t>(std::lround(std::clamp(n, 0.0F, 1.0F) * static_cast<float>(steps - 1U)));
    }
    static float step_normalized(std::uint32_t step, std::uint32_t steps) noexcept {
        return static_cast<float>(std::min(step, steps - 1U)) / static_cast<float>(steps - 1U);
    }
    static int key_for(float n) noexcept { return static_cast<int>(step_of(n, 12)); }
    static float key_normalized(int key) noexcept { return step_normalized(static_cast<std::uint32_t>(((key % 12) + 12) % 12), 12); }
    static LiveTuneScale scale_for(float n) noexcept { return static_cast<LiveTuneScale>(step_of(n, kScaleCount)); }
    static float scale_normalized(LiveTuneScale s) noexcept { return step_normalized(static_cast<std::uint32_t>(s), kScaleCount); }
    static LiveTuneRange range_for(float n) noexcept { return static_cast<LiveTuneRange>(step_of(n, kRangeCount)); }
    static float range_normalized(LiveTuneRange r) noexcept { return step_normalized(static_cast<std::uint32_t>(r), kRangeCount); }
    static float speed_ms_for(float n) noexcept { return 400.0F * std::clamp(n, 0.0F, 1.0F) * std::clamp(n, 0.0F, 1.0F); }
    static int transpose_for(float n) noexcept { return static_cast<int>(step_of(n, 25)) - 12; }
    static float transpose_normalized(int st) noexcept { return step_normalized(static_cast<std::uint32_t>(std::clamp(st, -12, 12) + 12), 25); }
    static float output_db_for(float n) noexcept { return -12.0F + 24.0F * std::clamp(n, 0.0F, 1.0F); }
    static float range_low_hz(LiveTuneRange r) noexcept {
        static constexpr std::array<float, kRangeCount> kLow{60.0F, 80.0F, 110.0F, 160.0F};
        return kLow[static_cast<std::size_t>(r)];
    }
    static float range_high_hz(LiveTuneRange r) noexcept {
        static constexpr std::array<float, kRangeCount> kHigh{500.0F, 700.0F, 1000.0F, 1400.0F};
        return kHigh[static_cast<std::size_t>(r)];
    }
    static std::uint32_t delay_for(LiveTuneRange r, double sample_rate) noexcept {
        const double sr = std::min(sample_rate > 1000.0 ? sample_rate : 48000.0, kMaxRate);
        return static_cast<std::uint32_t>(std::ceil(2.0 * sr / static_cast<double>(range_low_hz(r)))) + 64U;
    }
    static const char* key_name(int key) noexcept {
        static constexpr std::array<const char*, 12> kNames{"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
        return kNames[static_cast<std::size_t>(((key % 12) + 12) % 12)];
    }
    static const char* scale_name(LiveTuneScale s) noexcept {
        static constexpr std::array<const char*, kScaleCount> kNames{
            "Chromatic", "Major", "Minor", "Harmonic Minor", "Major Pentatonic", "Minor Pentatonic", "Blues", "Dorian", "Mixolydian"};
        return kNames[static_cast<std::size_t>(s)];
    }
    static const char* range_name(LiveTuneRange r) noexcept {
        static constexpr std::array<const char*, kRangeCount> kNames{"Bass", "Low", "Mid", "High"};
        return kNames[static_cast<std::size_t>(r)];
    }
    /// Pitch classes of a scale from its root, as bits (bit 0 = the root).
    static std::uint16_t scale_mask(LiveTuneScale s) noexcept {
        static constexpr std::array<std::uint16_t, kScaleCount> kMasks{
            0x0FFF,                                                              // chromatic
            (1 << 0) | (1 << 2) | (1 << 4) | (1 << 5) | (1 << 7) | (1 << 9) | (1 << 11),  // major
            (1 << 0) | (1 << 2) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 8) | (1 << 10),  // natural minor
            (1 << 0) | (1 << 2) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 8) | (1 << 11),  // harmonic minor
            (1 << 0) | (1 << 2) | (1 << 4) | (1 << 7) | (1 << 9),                         // major pentatonic
            (1 << 0) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 10),                        // minor pentatonic
            (1 << 0) | (1 << 3) | (1 << 5) | (1 << 6) | (1 << 7) | (1 << 10),             // blues
            (1 << 0) | (1 << 2) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 9) | (1 << 10),  // dorian
            (1 << 0) | (1 << 2) | (1 << 4) | (1 << 5) | (1 << 7) | (1 << 9) | (1 << 10),  // mixolydian
        };
        return kMasks[static_cast<std::size_t>(s)];
    }
    /// The note of the key and scale nearest to `midi` (a tie goes down).
    static int nearest_note(double midi, int key, LiveTuneScale scale) noexcept {
        const std::uint16_t mask = scale_mask(scale);
        const auto centre = static_cast<int>(std::lround(midi));
        int best = centre;
        double best_d = 1e9;
        for (int n = centre - 6; n <= centre + 6; ++n) {
            const int pc = ((n - key) % 12 + 12) % 12;
            if ((mask & (1U << static_cast<unsigned>(pc))) == 0U) {
                continue;
            }
            const double d = std::fabs(static_cast<double>(n) - midi);
            if (d < best_d - 1e-9) {
                best_d = d;
                best = n;
            }
        }
        return best;
    }

    void format_param(std::uint32_t param_id, float normalized, char* buf,
                      std::size_t buf_size) const noexcept override {
        if (buf == nullptr || buf_size == 0) {
            return;
        }
        const float n = std::clamp(normalized, 0.0F, 1.0F);
        switch (param_id) {
        case Key: std::snprintf(buf, buf_size, "%s", key_name(key_for(n))); break;
        case Scale: std::snprintf(buf, buf_size, "%s", scale_name(scale_for(n))); break;
        case Speed: {
            const float ms = speed_ms_for(n);
            if (ms < 0.5F) {
                std::snprintf(buf, buf_size, "Instant (robot)");
            } else {
                std::snprintf(buf, buf_size, "%.0f ms", static_cast<double>(ms));
            }
            break;
        }
        case Transpose: std::snprintf(buf, buf_size, "%+d st", transpose_for(n)); break;
        case Range: {
            const LiveTuneRange r = range_for(n);
            std::snprintf(buf, buf_size, "%s (%.0f-%.0f Hz)", range_name(r), static_cast<double>(range_low_hz(r)),
                          static_cast<double>(range_high_hz(r)));
            break;
        }
        case Output: std::snprintf(buf, buf_size, "%+.1f dB", static_cast<double>(output_db_for(n))); break;
        default: std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F)); break;
        }
    }

    [[nodiscard]] std::uint32_t preset_count() const noexcept override {
        return static_cast<std::uint32_t>(kPresets.size());
    }
    [[nodiscard]] const char* preset_name(std::uint32_t index) const noexcept override {
        return index < kPresets.size() ? kPresets[index].name : "";
    }
    /// Presets set the sound, not the key and scale (those belong to the song).
    bool load_preset(std::uint32_t index) noexcept override {
        if (index >= kPresets.size()) {
            return false;
        }
        const Preset& p = kPresets[index];
        set_param_normalized(Speed, p.speed);
        set_param_normalized(Humanize, p.humanize);
        set_param_normalized(Amount, p.amount);
        set_param_normalized(Mix, p.mix);
        return true;
    }

    /// Last detected pitch and the note it is being moved to (MIDI numbers; 0 = unvoiced), for
    /// tests and readouts. Any thread.
    [[nodiscard]] float detected_midi() const noexcept { return readout_detected_.load(std::memory_order_relaxed); }
    [[nodiscard]] float target_midi() const noexcept { return readout_target_.load(std::memory_order_relaxed); }

    void process(const audio::ProcessContext& ctx) noexcept override {
        if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0) {
            return;
        }
        if (ctx.sample_rate > 1000.0 && std::fabs(std::min(ctx.sample_rate, kMaxRate) - sample_rate_) > 0.5) {
            activate(ctx.sample_rate, ctx.nframes);
        }
        const LiveTuneRange range = range_for(params_[Range].load(std::memory_order_relaxed));
        if (range != range_) { // a new latency: start clean (the host re-aligns the track)
            reset();
        }
        Block b;
        b.key = key_for(params_[Key].load(std::memory_order_relaxed));
        b.scale = scale_for(params_[Scale].load(std::memory_order_relaxed));
        b.speed_ms = speed_ms_for(params_[Speed].load(std::memory_order_relaxed));
        b.humanize = params_[Humanize].load(std::memory_order_relaxed);
        b.amount = params_[Amount].load(std::memory_order_relaxed);
        b.transpose = static_cast<float>(transpose_for(params_[Transpose].load(std::memory_order_relaxed)));
        mix_smoother_.set_target(params_[Mix].load(std::memory_order_relaxed));
        gain_smoother_.set_target(db_to_gain(output_db_for(params_[Output].load(std::memory_order_relaxed))));

        bool finite = true;
        for (std::uint32_t i = 0; i < ctx.nframes; ++i) {
            const float xl = ctx.in_l != nullptr ? ctx.in_l[i] : ctx.out_l[i];
            const float xr = ctx.in_r != nullptr ? ctx.in_r[i] : ctx.out_r[i];
            push_input(xl, xr, b);
            const std::size_t slot = ring(now_);
            const float wet_l = acc_[slot];
            const float wet_r = acc_r_[slot];
            acc_[slot] = 0.0F;
            acc_r_[slot] = 0.0F;
            const std::size_t dry_slot = ring(now_ - static_cast<std::int64_t>(delay_));
            const float dry_l = in_[dry_slot];
            const float dry_r = in_r_[dry_slot];
            const float mix = mix_smoother_.next();
            const float gain = gain_smoother_.next();
            const float yl = gain * (dry_l + mix * (wet_l - dry_l));
            const float yr = gain * (dry_r + mix * (wet_r - dry_r));
            finite = finite && std::isfinite(yl) && std::isfinite(yr);
            ctx.out_l[i] = yl;
            ctx.out_r[i] = yr;
            ++now_;
        }
        aa_[0].flush();
        aa_[1].flush();
        if (!finite) {
            std::fill_n(ctx.out_l, ctx.nframes, 0.0F);
            std::fill_n(ctx.out_r, ctx.nframes, 0.0F);
            reset();
        }
    }

private:
    struct Preset {
        const char* name;
        float speed;
        float humanize;
        float amount;
        float mix;
    };
    struct Block {
        int key = 0;
        LiveTuneScale scale = LiveTuneScale::Chromatic;
        float speed_ms = 50.0F;
        float humanize = 0.0F;
        float amount = 1.0F;
        float transpose = 0.0F;
    };
    /// What one hop of input measured.
    struct HopInfo {
        std::int64_t at = 0;     ///< input sample index the measurement belongs to (window centre)
        float period = 0.0F;     ///< samples, 0 = unvoiced
        float shift = 0.0F;      ///< semitones to apply there
    };
    struct Mark {
        std::int64_t at = 0;
        float period = 0.0F; ///< 0 = an unvoiced mark (fixed spacing, no shift)
    };

    static float db_to_gain(float db) noexcept { return std::pow(10.0F, db / 20.0F); }
    [[nodiscard]] static std::size_t ring(std::int64_t i) noexcept {
        return static_cast<std::size_t>(i) & (kRing - 1U);
    }

    void push_input(float xl, float xr, const Block& b) noexcept {
        const std::size_t slot = ring(now_);
        in_[slot] = xl;
        in_r_[slot] = xr;
        // The 12 kHz copy for the detector.
        const float mono = aa_[1].tick(anti_alias_, aa_[0].tick(anti_alias_, 0.5F * (xl + xr)));
        if (++decimate_phase_ >= decimation_) {
            decimate_phase_ = 0;
            detect_[detect_count_ & (kDetectRing - 1U)] = mono;
            ++detect_count_;
        }
        if (++hop_phase_ >= hop_) {
            hop_phase_ = 0;
            analyse_hop(b);
        }
        place_marks();
        place_grains();
    }

    /// Pitch of the newest window (YIN), the correction for it, stored per hop.
    void analyse_hop(const Block& b) noexcept {
        const auto d = static_cast<double>(decimation_);
        const double detect_sr = sample_rate_ / d;
        const auto max_lag = static_cast<std::size_t>(std::ceil(detect_sr / range_low_hz(range_))) + 2U;
        const auto min_lag = static_cast<std::size_t>(std::floor(detect_sr / range_high_hz(range_)));
        const std::size_t window = max_lag;
        float period = 0.0F;
        if (detect_count_ >= window + max_lag + 1U) {
            const std::size_t start = detect_count_ - window - max_lag;
            const auto at = [&](std::size_t i) { return detect_[(start + i) & (kDetectRing - 1U)]; };
            double energy = 0.0;
            for (std::size_t j = 0; j < window + max_lag; ++j) {
                energy += static_cast<double>(at(j)) * at(j);
            }
            energy /= static_cast<double>(window + max_lag);
            if (energy > 1e-6) { // about -60 dBFS RMS
                diff_[0] = 1.0F;
                double running = 0.0;
                for (std::size_t tau = 1; tau <= max_lag; ++tau) {
                    double s = 0.0;
                    for (std::size_t j = 0; j < window; ++j) {
                        const double e = static_cast<double>(at(j)) - at(j + tau);
                        s += e * e;
                    }
                    running += s;
                    diff_[tau] = running > 0.0 ? static_cast<float>(s * static_cast<double>(tau) / running) : 1.0F;
                }
                std::size_t found = 0;
                for (std::size_t tau = std::max<std::size_t>(2, min_lag); tau < max_lag; ++tau) {
                    if (diff_[tau] < 0.15F) {
                        while (tau + 1 < max_lag && diff_[tau + 1] < diff_[tau]) {
                            ++tau;
                        }
                        found = tau;
                        break;
                    }
                }
                if (found > 0) {
                    const double a = diff_[found - 1];
                    const double c = diff_[found];
                    const double e = diff_[found + 1];
                    const double den = a - 2.0 * c + e;
                    const double frac = std::fabs(den) > 1e-12 ? std::clamp(0.5 * (a - e) / den, -0.5, 0.5) : 0.0;
                    period = static_cast<float>((static_cast<double>(found) + frac) * d);
                }
            }
        }

        // The correction: towards the nearest note of the scale, smoothed by Speed and Humanize.
        const float hop_s = static_cast<float>(hop_) / static_cast<float>(sample_rate_);
        float target_shift = b.transpose;
        if (period > 0.0F) {
            const double hz = sample_rate_ / static_cast<double>(period);
            const double midi = 69.0 + 12.0 * std::log2(hz / 440.0);
            const int note = nearest_note(midi, b.key, b.scale);
            if (note != held_note_) {
                held_note_ = note;
                held_s_ = 0.0F;
            } else {
                held_s_ += hop_s;
            }
            target_shift += b.amount * static_cast<float>(static_cast<double>(note) - midi);
            readout_detected_.store(static_cast<float>(midi), std::memory_order_relaxed);
            readout_target_.store(static_cast<float>(note) + b.transpose, std::memory_order_relaxed);
            const float tau_ms = b.speed_ms + b.humanize * 300.0F * std::min(1.0F, held_s_ / 0.4F);
            if (tau_ms < 0.5F) {
                shift_ = target_shift;
            } else {
                shift_ += (1.0F - std::exp(-hop_s * 1000.0F / tau_ms)) * (target_shift - shift_);
            }
        } else {
            held_note_ = -1000;
            held_s_ = 0.0F;
            readout_detected_.store(0.0F, std::memory_order_relaxed);
            readout_target_.store(0.0F, std::memory_order_relaxed);
        }
        HopInfo& h = hops_[hop_index_ % kHops];
        // The window's centre in full-rate samples (the detector's filter delay is about a sample).
        h.at = now_ - static_cast<std::int64_t>((window_center_lag(max_lag) * decimation_));
        h.period = period;
        h.shift = period > 0.0F ? shift_ : b.transpose;
        ++hop_index_;
    }

    static std::size_t window_center_lag(std::size_t max_lag) noexcept { return max_lag; }

    /// The newest measurement at or before input sample `at`.
    [[nodiscard]] const HopInfo* hop_at(std::int64_t at) const noexcept {
        if (hop_index_ == 0) {
            return nullptr;
        }
        const std::size_t span = std::min<std::size_t>(hop_index_, kHops);
        const HopInfo* best = nullptr;
        for (std::size_t k = 1; k <= span; ++k) {
            const HopInfo& h = hops_[(hop_index_ - k) % kHops];
            if (h.at <= at) {
                best = &h;
                break;
            }
            best = &h; // older than everything: the oldest kept
        }
        return best;
    }

    /// Analysis marks, one period apart (fixed spacing where unvoiced), up to the newest input.
    /// A grain is only cut around a mark once its input is complete.
    void place_marks() noexcept {
        const auto unvoiced_step = static_cast<std::int64_t>(std::max(64.0, sample_rate_ * 0.004));
        while (true) {
            const auto at = static_cast<std::int64_t>(std::llround(next_mark_));
            if (at > now_) {
                return;
            }
            const HopInfo* h = hop_at(at);
            const float period = h != nullptr ? h->period : 0.0F;
            Mark& m = marks_[mark_count_ % kMarks];
            m.at = at;
            m.period = period;
            ++mark_count_;
            // Fractional positions: marks one exact period apart, rounded only when used.
            next_mark_ += std::max(16.0, period > 0.0F ? static_cast<double>(period) : static_cast<double>(unvoiced_step));
        }
    }

    /// The analysis mark nearest to input sample `at`.
    [[nodiscard]] const Mark* mark_near(std::int64_t at) const noexcept {
        if (mark_count_ == 0) {
            return nullptr;
        }
        const std::size_t span = std::min<std::size_t>(mark_count_, kMarks);
        const Mark* best = nullptr;
        std::int64_t best_d = 0;
        for (std::size_t k = 1; k <= span; ++k) {
            const Mark& m = marks_[(mark_count_ - k) % kMarks];
            const std::int64_t dist = m.at > at ? m.at - at : at - m.at;
            if (best == nullptr || dist < best_d) {
                best = &m;
                best_d = dist;
            } else if (m.at < at) {
                break; // older marks are only further away
            }
        }
        return best;
    }

    /// The newest analysis mark at or before input sample `at`.
    [[nodiscard]] const Mark* mark_at_or_before(std::int64_t at) const noexcept {
        const std::size_t span = std::min<std::size_t>(mark_count_, kMarks);
        for (std::size_t k = 1; k <= span; ++k) {
            const Mark& m = marks_[(mark_count_ - k) % kMarks];
            if (m.at <= at) {
                return &m;
            }
        }
        return nullptr;
    }

    /// Synthesis: grains laid one target period apart, `delay_` samples after their source.
    void place_grains() noexcept {
        const auto delay = static_cast<std::int64_t>(delay_);
        const auto unvoiced_step = static_cast<float>(std::max(64.0, sample_rate_ * 0.004));
        // A grain centred at c needs input up to c - delay + period, and must be in the output
        // before c - period is read: place grains up to now + (delay - period).
        while (true) {
            const auto centre = static_cast<std::int64_t>(std::llround(next_grain_));
            // Keep the delay of the last grain while it stays within a period of the nominal one:
            // where nothing is shifted, consecutive grains then come from consecutive marks and
            // the output is the input, delayed. A drift past that jumps back by whole periods.
            const Mark* m = mark_near(centre - grain_offset_);
            if (m == nullptr) {
                return;
            }
            {
                // Never less than the nominal delay (the input would not be there in time), less
                // than a period more.
                const float p = m->period > 0.0F ? m->period : unvoiced_step;
                const std::int64_t offset = centre - m->at;
                if (offset < delay || static_cast<float>(offset - delay) >= p) {
                    m = mark_at_or_before(centre - delay);
                    if (m == nullptr) {
                        return;
                    }
                }
            }
            const float period = m->period > 0.0F ? m->period : unvoiced_step;
            const auto half = static_cast<std::int64_t>(std::ceil(period));
            if (m->at + half > now_ || centre > now_ + delay - half) {
                return;
            }
            if (centre + half - now_ >= static_cast<std::int64_t>(kRing) - 1) {
                return;
            }
            float ratio = 1.0F;
            if (m->period > 0.0F) {
                const HopInfo* h = hop_at(m->at);
                ratio = std::exp2((h != nullptr ? h->shift : 0.0F) / 12.0F);
            }
            const float spacing = std::clamp(period / ratio, 16.0F, 4.0F * period);
            // Hann grains of two analysis periods sum to one when laid one period apart; laid at
            // another spacing they are scaled to keep the level.
            const float scale = spacing / period;
            grain_offset_ = centre - m->at;
            add_grain(m->at, centre, half, scale);
            next_grain_ += static_cast<double>(spacing);
        }
    }

    void add_grain(std::int64_t source, std::int64_t centre, std::int64_t half, float scale) noexcept {
        const float w = std::numbers::pi_v<float> / static_cast<float>(half);
        for (std::int64_t k = -half + 1; k < half; ++k) {
            const float win = 0.5F + 0.5F * std::cos(w * static_cast<float>(k));
            const std::size_t from = ring(source + k);
            const std::size_t to = ring(centre + k);
            acc_[to] += scale * win * in_[from];
            acc_r_[to] += scale * win * in_r_[from];
        }
    }

    static constexpr std::array<audio::ParamInfo, ParamCount> kParams{{
        {Key,       "Key",       "",   0.0F,   "SCALE"},
        {Scale,     "Scale",     "",   0.0F,   "SCALE"},      // chromatic
        {Speed,     "Speed",     "ms", 0.35F,  "CORRECTION"}, // 49 ms
        {Humanize,  "Humanize",  "%",  0.3F,   "CORRECTION"},
        {Amount,    "Amount",    "%",  1.0F,   "CORRECTION"},
        {Transpose, "Transpose", "st", 0.5F,   "CORRECTION"},
        {Range,     "Range",     "",   0.6667F, "VOICE"},     // Mid
        {Mix,       "Mix",       "%",  1.0F,   "OUTPUT"},
        {Output,    "Output",    "dB", 0.5F,   "OUTPUT"},
    }};

    //                                               Speed  Human  Amount Mix
    static constexpr std::array<Preset, 6> kPresets{{
        {"Natural",                                  0.45F, 0.50F, 0.85F, 1.0F},
        {"Tight Pop",                                0.22F, 0.25F, 1.00F, 1.0F},
        {"Hard Tune (Robot)",                        0.00F, 0.00F, 1.00F, 1.0F},
        {"Gentle Guide",                             0.70F, 0.70F, 0.60F, 1.0F},
        {"Live Safety Net",                          0.55F, 0.80F, 0.50F, 1.0F},
        {"Doubled (Half Wet)",                       0.30F, 0.30F, 1.00F, 0.5F},
    }};

    double                                     sample_rate_{48000.0};
    std::atomic<double>                        published_rate_{48000.0};
    std::array<std::atomic<float>, ParamCount> params_{};
    audio::OnePoleSmoother                     mix_smoother_;
    audio::OnePoleSmoother                     gain_smoother_;

    std::vector<float> in_;
    std::vector<float> in_r_;
    std::vector<float> acc_;
    std::vector<float> acc_r_;
    std::vector<float> detect_;
    std::vector<float> diff_;
    SvfCoeffs                anti_alias_{};
    std::array<SvfState, 2>  aa_{};

    LiveTuneRange range_{LiveTuneRange::Mid};
    std::uint32_t delay_{1024};
    std::uint32_t decimation_{4};
    std::uint32_t decimate_phase_{0};
    std::uint32_t hop_{240};
    std::uint32_t hop_phase_{0};
    std::size_t   detect_count_{0};
    std::int64_t  now_{0};

    std::array<HopInfo, kHops> hops_{};
    std::size_t                hop_index_{0};
    std::array<Mark, kMarks>   marks_{};
    std::size_t                mark_count_{0};
    double                     next_mark_{0.0};
    double                     next_grain_{0.0};
    std::int64_t               grain_offset_{0}; ///< output minus input time of the last grain

    float shift_{0.0F};
    int   held_note_{-1000};
    float held_s_{0.0F};

    std::atomic<float> readout_detected_{0.0F};
    std::atomic<float> readout_target_{0.0F};
};

} // namespace baccan::fx
