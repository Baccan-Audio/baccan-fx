// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Baccan Spectrum (baccan.spectrum): FFT curve and scrolling spectrogram of the signal passing
// through. The spectrogram is a view of this device because both pictures share the FFT size,
// channel, range and slope, and one editor can show them over the same frequency axis.
#pragma once

#include "baccan_fx/analyzer_core.hpp"

#include <complex>
#include <cstdio>
#include <utility>
#include <vector>

namespace baccan::fx {

/// In-place iterative radix-2 FFT of a power-of-two sized buffer.
inline void fft_inplace(std::vector<std::complex<float>>& a) noexcept {
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1U;
        for (; (j & bit) != 0U; bit >>= 1U) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(a[i], a[j]);
        }
    }
    for (std::size_t len = 2; len <= n; len <<= 1U) {
        const float ang = -2.0F * std::numbers::pi_v<float> / static_cast<float>(len);
        const std::complex<float> wl(std::cos(ang), std::sin(ang));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<float> w(1.0F, 0.0F);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const std::complex<float> u = a[i + k];
                const std::complex<float> v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

enum class SpectrumChannel : std::uint8_t { Mono = 0, Mid = 1, Side = 2, Left = 3, Right = 4 };
enum class SpectrumView : std::uint8_t { Curve = 0, Spectrogram = 1, Both = 2 };

/// The signal a spectrum looks at.
inline float channel_mix(SpectrumChannel c, float left, float right) noexcept {
    switch (c) {
    case SpectrumChannel::Mono:
    case SpectrumChannel::Mid: return 0.5F * (left + right);
    case SpectrumChannel::Side: return 0.5F * (left - right);
    case SpectrumChannel::Left: return left;
    case SpectrumChannel::Right: return right;
    }
    return 0.0F;
}

/// Hann-windowed magnitude spectrum in dBFS (a full-scale sine reads 0 dB). UI thread.
class WindowedFft {
public:
    void resize(std::size_t n) {
        buf_.assign(n, {});
        window_.assign(n, 0.0F);
        window_sum_ = 0.0F;
        for (std::size_t i = 0; i < n; ++i) {
            window_[i] = 0.5F - 0.5F * std::cos(2.0F * std::numbers::pi_v<float> * static_cast<float>(i) /
                                                static_cast<float>(n));
            window_sum_ += window_[i];
        }
    }
    [[nodiscard]] std::size_t size() const noexcept { return buf_.size(); }
    /// `sample(i)` gives the i-th of `size()` input samples; writes `size() / 2` levels to `db`.
    template <typename Sample> void magnitudes(const Sample& sample, float* db) noexcept {
        const std::size_t n = buf_.size();
        for (std::size_t i = 0; i < n; ++i) {
            buf_[i] = std::complex<float>(sample(i) * window_[i], 0.0F);
        }
        fft_inplace(buf_);
        const float norm = 2.0F / window_sum_; // a full-scale sine -> amplitude 1 -> 0 dBFS
        for (std::size_t k = 0; k < n / 2; ++k) {
            const float mag = std::abs(buf_[k]) * norm;
            db[k] = mag <= 1e-9F ? -200.0F : 20.0F * std::log10(mag);
        }
    }

private:
    std::vector<std::complex<float>> buf_;
    std::vector<float> window_;
    float window_sum_ = 1.0F;
};

/// UI-thread spectrum analysis of the latest audio of a `SignalTap`: magnitude in dBFS with
/// per-bin release smoothing and peak hold.
class SpectrumAnalyzer {
public:
    static constexpr std::array<std::size_t, 5> kFftSizes{1024, 2048, 4096, 8192, 16384};

    struct Settings {
        std::size_t fft_size = 4096;
        SpectrumChannel channel = SpectrumChannel::Mono;
        float release_db_per_s = 60.0F; ///< how fast the curve falls
        float hold_seconds = 0.0F;      ///< 0 = no peak hold
        float tilt_db_per_octave = 0.0F; ///< display tilt around 1 kHz
    };

    /// Reads the tap, updates `smoothed()` / `peaks()`; `dt` is the time since the previous call.
    /// Returns false when the tap does not yet hold `fft_size` frames.
    bool update(const SignalTap& tap, double sample_rate, const Settings& s, float dt) {
        const std::size_t n = s.fft_size;
        if (n != fft_.size()) {
            resize(n);
        }
        if (tap.read_latest(scratch_l_.data(), scratch_r_.data(), n) < n) {
            return false;
        }
        fft_.magnitudes([&](std::size_t i) { return channel_mix(s.channel, scratch_l_[i], scratch_r_[i]); },
                        raw_.data());
        const float fall = s.release_db_per_s * std::max(0.0F, dt);
        const float bin_hz = static_cast<float>(sample_rate) / static_cast<float>(n);
        for (std::size_t k = 0; k < n / 2; ++k) {
            float db = raw_[k];
            if (s.tilt_db_per_octave != 0.0F && k > 0) {
                db += s.tilt_db_per_octave * std::log2(std::max(1.0F, static_cast<float>(k) * bin_hz) / 1000.0F);
                raw_[k] = db;
            }
            smoothed_[k] = db > smoothed_[k] ? db : std::max(db, smoothed_[k] - fall);
            if (s.hold_seconds <= 0.0F) {
                peaks_[k] = -200.0F;
                hold_age_[k] = 0.0F;
            } else if (db >= peaks_[k]) {
                peaks_[k] = db;
                hold_age_[k] = 0.0F;
            } else {
                hold_age_[k] += dt;
                if (hold_age_[k] > s.hold_seconds) {
                    peaks_[k] = std::max(db, peaks_[k] - 40.0F * dt);
                }
            }
        }
        return true;
    }

    [[nodiscard]] std::size_t bins() const noexcept { return fft_.size() / 2; }
    [[nodiscard]] const std::vector<float>& raw() const noexcept { return raw_; }
    [[nodiscard]] const std::vector<float>& smoothed() const noexcept { return smoothed_; }
    [[nodiscard]] const std::vector<float>& peaks() const noexcept { return peaks_; }
    [[nodiscard]] std::size_t fft_size() const noexcept { return fft_.size(); }

private:
    void resize(std::size_t n) {
        fft_.resize(n);
        scratch_l_.assign(n, 0.0F);
        scratch_r_.assign(n, 0.0F);
        raw_.assign(n / 2, -200.0F);
        smoothed_.assign(n / 2, -200.0F);
        peaks_.assign(n / 2, -200.0F);
        hold_age_.assign(n / 2, 0.0F);
    }

    WindowedFft fft_;
    std::vector<float> scratch_l_;
    std::vector<float> scratch_r_;
    std::vector<float> raw_;
    std::vector<float> smoothed_;
    std::vector<float> peaks_;
    std::vector<float> hold_age_;
};

/// UI-thread history of spectra over audio time: one column every `history / kColumns` seconds of
/// signal (so the scroll speed does not depend on the frame rate), each reduced to `kRows` bands on
/// a logarithmic frequency axis. A change of settings or audio that was missed (the editor was
/// closed for longer than the tap holds) starts a new history.
class SpectrogramAnalyzer {
public:
    static constexpr std::size_t kColumns = 512;
    static constexpr std::size_t kRows = 256;
    static constexpr float kFmin = 20.0F;
    static constexpr float kFmax = 20000.0F;

    struct Settings {
        std::size_t fft_size = 4096;
        SpectrumChannel channel = SpectrumChannel::Mono;
        float history_seconds = 8.0F; ///< time covered by `kColumns` columns
    };

    /// Lower edge of band `row` (0 = lowest); `row_low_hz(kRows)` is the top of the axis.
    static float row_low_hz(float row) noexcept {
        return kFmin * std::pow(kFmax / kFmin, row / static_cast<float>(kRows));
    }
    static float row_centre_hz(std::size_t row) noexcept { return row_low_hz(static_cast<float>(row) + 0.5F); }
    /// The band that holds `hz` (clamped to the axis).
    static std::size_t row_for_hz(float hz) noexcept {
        const float t = std::log(std::max(hz, kFmin) / kFmin) / std::log(kFmax / kFmin);
        return std::min(kRows - 1, static_cast<std::size_t>(t * static_cast<float>(kRows)));
    }

    /// Consumes the audio published since the previous call; returns the number of new columns.
    std::size_t update(const SignalTap& tap, double sample_rate, const Settings& s) {
        if (s.fft_size != fft_.size() || s.channel != settings_.channel ||
            s.history_seconds != settings_.history_seconds || sample_rate != sample_rate_) {
            settings_ = s;
            sample_rate_ = sample_rate;
            configure();
        }
        std::size_t made = 0;
        const std::uint64_t until = tap.written();
        while (cursor_ < until) {
            std::uint64_t missed = 0;
            const std::size_t n = tap.read_from(cursor_, scratch_l_.data(), scratch_r_.data(), scratch_l_.size(), &missed);
            if (missed > 0) {
                clear();
                made = 0;
            }
            for (std::size_t i = 0; i < n; ++i) {
                mono_[mono_pos_] = channel_mix(settings_.channel, scratch_l_[i], scratch_r_[i]);
                mono_pos_ = (mono_pos_ + 1U) % mono_.size();
                if (--until_column_ == 0) {
                    until_column_ = hop_;
                    add_column();
                    ++made;
                }
            }
        }
        return std::min(made, kColumns);
    }

    /// Columns held (at most `kColumns`).
    [[nodiscard]] std::size_t columns() const noexcept { return count_; }
    /// Levels (dBFS, `kRows` values, lowest band first) of a column; age 0 is the newest.
    [[nodiscard]] const float* column(std::size_t age) const noexcept {
        return history_.data() + ((head_ + kColumns - age) % kColumns) * kRows;
    }
    [[nodiscard]] std::uint64_t total_columns() const noexcept { return total_; }
    [[nodiscard]] double column_seconds() const noexcept { return static_cast<double>(hop_) / sample_rate_; }
    [[nodiscard]] float history_seconds() const noexcept { return settings_.history_seconds; }

    /// Forgets the history (keeps the settings and the read position).
    void clear() noexcept {
        std::fill(mono_.begin(), mono_.end(), 0.0F);
        std::fill(history_.begin(), history_.end(), -200.0F);
        mono_pos_ = 0;
        head_ = 0;
        count_ = 0;
        total_ = 0;
        until_column_ = std::max<std::size_t>(1, fft_.size()); // the first column needs a full window
    }

private:
    void configure() {
        fft_.resize(settings_.fft_size);
        mono_.assign(settings_.fft_size, 0.0F);
        scratch_l_.assign(4096, 0.0F);
        scratch_r_.assign(4096, 0.0F);
        bins_.assign(settings_.fft_size / 2, -200.0F);
        history_.assign(kColumns * kRows, -200.0F);
        hop_ = std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(
                                            static_cast<double>(settings_.history_seconds) * sample_rate_ /
                                            static_cast<double>(kColumns))));
        clear();
        cursor_ = 0; // refill from what the tap still holds
    }

    void add_column() noexcept {
        const std::size_t n = fft_.size();
        fft_.magnitudes([&](std::size_t i) { return mono_[(mono_pos_ + i) % n]; }, bins_.data());
        head_ = (head_ + 1U) % kColumns;
        float* out = history_.data() + head_ * kRows;
        const float bin_hz = static_cast<float>(sample_rate_) / static_cast<float>(n);
        const std::size_t top = bins_.size() - 1U;
        for (std::size_t row = 0; row < kRows; ++row) {
            const float b0 = row_low_hz(static_cast<float>(row)) / bin_hz;
            const float b1 = row_low_hz(static_cast<float>(row + 1)) / bin_hz;
            const auto first = static_cast<std::size_t>(std::ceil(b0));
            const auto end = static_cast<std::size_t>(std::ceil(b1));
            float v = -200.0F;
            if (first < end) { // the loudest of the bins inside the band
                for (std::size_t k = first; k < end && k <= top; ++k) {
                    v = std::max(v, bins_[k]);
                }
            } else { // a band narrower than a bin: between its neighbours
                const float centre = 0.5F * (b0 + b1);
                const auto k = std::min(top - 1U, static_cast<std::size_t>(centre));
                const float f = std::clamp(centre - static_cast<float>(k), 0.0F, 1.0F);
                v = bins_[k] + (bins_[k + 1U] - bins_[k]) * f;
            }
            out[row] = v;
        }
        count_ = std::min(count_ + 1U, kColumns);
        ++total_;
    }

    Settings settings_{0, SpectrumChannel::Mono, 0.0F};
    double sample_rate_ = 48000.0;
    WindowedFft fft_;
    std::vector<float> mono_; ///< ring of the last `fft_size` samples
    std::vector<float> scratch_l_;
    std::vector<float> scratch_r_;
    std::vector<float> bins_;
    std::vector<float> history_;
    std::uint64_t cursor_ = 0;
    std::uint64_t total_ = 0;
    std::size_t mono_pos_ = 0;
    std::size_t until_column_ = 1;
    std::size_t hop_ = 1;
    std::size_t head_ = 0;
    std::size_t count_ = 0;
};

// ============================================================================================
// Baccan Spectrum (baccan.spectrum)
// ============================================================================================
class BaccanSpectrum final : public AnalyzerDevice {
public:
    enum ParamId : std::uint8_t {
        FftSize = 0,
        Smoothing = 1,
        Range = 2,
        Slope = 3,
        PeakHold = 4,
        Channel = 5,
        View = 6,
        History = 7,
        ParamCount = 8,
    };

    BaccanSpectrum() noexcept : AnalyzerDevice(kParams, kPresets) {}

    [[nodiscard]] const char* id() const noexcept override { return "baccan.spectrum"; }
    [[nodiscard]] const char* name() const noexcept override { return "Baccan Spectrum"; }

    void format_param(std::uint32_t param_id, float normalized, char* buf, std::size_t buf_size) const noexcept override {
        if (buf == nullptr || buf_size == 0) {
            return;
        }
        const float n = std::clamp(normalized, 0.0F, 1.0F);
        switch (param_id) {
        case FftSize: std::snprintf(buf, buf_size, "%zu", fft_size_for(n)); break;
        case Smoothing: std::snprintf(buf, buf_size, "%.0f dB/s", static_cast<double>(release_for(n))); break;
        case Range: std::snprintf(buf, buf_size, "%.0f dB", static_cast<double>(floor_db_for(n))); break;
        case Slope: std::snprintf(buf, buf_size, "%.1f dB/oct", static_cast<double>(slope_for(n))); break;
        case PeakHold:
            if (hold_for(n) <= 0.0F) {
                std::snprintf(buf, buf_size, "Off");
            } else {
                std::snprintf(buf, buf_size, "%.1f s", static_cast<double>(hold_for(n)));
            }
            break;
        case Channel: std::snprintf(buf, buf_size, "%s", channel_name(channel_for(n))); break;
        case View: {
            static constexpr const char* kNames[] = {"Curve", "Spectrogram", "Curve + Spectrogram"};
            std::snprintf(buf, buf_size, "%s", kNames[static_cast<std::size_t>(view_for(n))]);
            break;
        }
        case History: std::snprintf(buf, buf_size, "%.1f s", static_cast<double>(history_seconds_for(n))); break;
        default: std::snprintf(buf, buf_size, "%.2f", static_cast<double>(n)); break;
        }
    }

    // ---- analysis (UI thread) ------------------------------------------------------------
    /// The editor calls it while it shows the spectrogram; from then until the editor is closed
    /// the host's per-frame pump keeps the history complete, also while the window is hidden.
    void update_spectrogram() const {
        watched_ = true;
        (void)spectrogram_.update(tap(), sample_rate(), spectrogram_settings());
    }
    void pump_analysis() override {
        if (watched_ && view_for(get_param_normalized(View)) != SpectrumView::Curve) {
            update_spectrogram();
        }
    }
    void editor_closed() override { watched_ = false; } // no FFTs for a window nobody has
    [[nodiscard]] SpectrumAnalyzer& analyzer() const noexcept { return analyzer_; }
    [[nodiscard]] SpectrogramAnalyzer& spectrogram() const noexcept { return spectrogram_; }
    [[nodiscard]] SpectrumAnalyzer::Settings analyzer_settings() const noexcept {
        SpectrumAnalyzer::Settings s;
        s.fft_size = fft_size_for(get_param_normalized(FftSize));
        s.channel = channel_for(get_param_normalized(Channel));
        s.release_db_per_s = release_for(get_param_normalized(Smoothing));
        s.hold_seconds = hold_for(get_param_normalized(PeakHold));
        s.tilt_db_per_octave = slope_for(get_param_normalized(Slope));
        return s;
    }
    [[nodiscard]] SpectrogramAnalyzer::Settings spectrogram_settings() const noexcept {
        SpectrogramAnalyzer::Settings s;
        s.fft_size = fft_size_for(get_param_normalized(FftSize));
        s.channel = channel_for(get_param_normalized(Channel));
        s.history_seconds = history_seconds_for(get_param_normalized(History));
        return s;
    }

    // ---- parameter mapping (public so the UI and tests share it) ---------------------------
    static std::size_t fft_size_for(float n) noexcept { return SpectrumAnalyzer::kFftSizes[step_of(n, 5)]; }
    static float release_for(float n) noexcept { return 200.0F - 188.0F * std::clamp(n, 0.0F, 1.0F); } // 200 .. 12 dB/s
    static float floor_db_for(float n) noexcept { return -60.0F - 60.0F * std::clamp(n, 0.0F, 1.0F); }  // -60 .. -120
    static float slope_for(float n) noexcept { return 6.0F * std::clamp(n, 0.0F, 1.0F); }               // 0 .. 6 dB/oct
    static float hold_for(float n) noexcept { return n < 0.04F ? 0.0F : 6.0F * std::clamp(n, 0.0F, 1.0F); }
    static SpectrumChannel channel_for(float n) noexcept { return static_cast<SpectrumChannel>(step_of(n, 5)); }
    static SpectrumView view_for(float n) noexcept { return static_cast<SpectrumView>(step_of(n, 3)); }
    static float history_seconds_for(float n) noexcept { // 2 .. 20 s
        return 2.0F * std::pow(10.0F, std::clamp(n, 0.0F, 1.0F));
    }
    static const char* channel_name(SpectrumChannel c) noexcept {
        switch (c) {
        case SpectrumChannel::Mono: return "L+R";
        case SpectrumChannel::Mid: return "Mid";
        case SpectrumChannel::Side: return "Side";
        case SpectrumChannel::Left: return "Left";
        case SpectrumChannel::Right: return "Right";
        }
        return "L+R";
    }

private:
    static constexpr std::array<audio::ParamInfo, ParamCount> kParams{{
        {FftSize, "FFT Size", "", 0.5F, "ANALYSIS"},
        {Smoothing, "Smoothing", "dB/s", 0.55F, "ANALYSIS"},
        {Range, "Range", "dB", 0.5F, "DISPLAY"},
        {Slope, "Slope", "dB/oct", 0.75F, "DISPLAY"},
        {PeakHold, "Peak Hold", "s", 0.3F, "DISPLAY"},
        {Channel, "Channel", "", 0.0F, "ANALYSIS"},
        {View, "View", "", 0.0F, "DISPLAY"},
        {History, "History", "s", 0.60206F, "DISPLAY"}, // 8 s
    }};
    static constexpr std::array<Preset, 6> kPresets{{
        {"Mix Check (4.5 dB/oct)", {0.5F, 0.55F, 0.5F, 0.75F, 0.3F, 0.0F, 0.0F, 0.60206F}},
        {"Fast Transients", {0.25F, 0.15F, 0.35F, 0.5F, 0.0F, 0.0F, 0.0F, 0.60206F}},
        {"Bass Detail (16384)", {1.0F, 0.75F, 0.6F, 0.5F, 0.5F, 0.0F, 0.0F, 0.60206F}},
        {"Stereo Side Check", {0.5F, 0.55F, 0.5F, 0.75F, 0.3F, 0.5F, 0.0F, 0.60206F}},
        {"Spectrogram (8 s)", {0.5F, 0.55F, 0.5F, 0.5F, 0.0F, 0.0F, 0.5F, 0.60206F}},
        {"Curve + Spectrogram", {0.5F, 0.55F, 0.5F, 0.75F, 0.3F, 0.0F, 1.0F, 0.60206F}},
    }};

    mutable SpectrumAnalyzer analyzer_;       ///< UI thread only
    mutable SpectrogramAnalyzer spectrogram_; ///< UI thread only
    mutable bool watched_ = false;            ///< UI thread only
};

} // namespace baccan::fx
