// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Baccan Visualizer (baccan.visualizer): the classic music visualizer (spectrum bars, mirrored bars,
// a radial ring, a glowing waveform) over a themed background, reacting to the beat. The audio
// passes through bit for bit; the picture is built from the signal at the insert point.
//
// The same picture is drawn twice: live in the editor (ImGui, `visualizer_ui.cpp`) and offline,
// frame by frame, into an RGB image the host encodes into a video (File > Export Video). Both
// draw the `VisualScene` that `build_visual_scene()` makes from a `VisualizerAnalyzer`, so the
// export looks like the preview. Everything here is deterministic: the same audio, settings and
// frame rate give the same frames.
#pragma once

#include "baccan_fx/analyzer_core.hpp"
#include "baccan_fx/spectrum.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <numbers>
#include <vector>

namespace baccan::fx {

enum class VisualStyle : std::uint8_t { Bars = 0, Mirror = 1, Radial = 2, Wave = 3 };
enum class VisualBackground : std::uint8_t { Black = 0, Gradient = 1, Pulse = 2, Stars = 3 };
enum class VisualPalette : std::uint8_t { Neon = 0, Sunset = 1, Ocean = 2, Fire = 3, Aurora = 4, Mono = 5 };

inline constexpr std::array<const char*, 4> kVisualStyleNames{"Bars", "Mirror", "Radial", "Wave"};
inline constexpr std::array<const char*, 4> kVisualBackgroundNames{"Black", "Gradient", "Pulse", "Stars"};
inline constexpr std::array<const char*, 6> kVisualPaletteNames{"Neon", "Sunset", "Ocean", "Fire", "Aurora", "Mono"};
inline constexpr std::array<int, 7> kVisualBandCounts{16, 24, 32, 48, 64, 96, 128};

/// Linear RGB(A), components 0..1.
struct VisColor {
    float r = 0.0F;
    float g = 0.0F;
    float b = 0.0F;
    float a = 1.0F;
};

inline VisColor vis_mix(const VisColor& x, const VisColor& y, float t) noexcept {
    t = std::clamp(t, 0.0F, 1.0F);
    return {x.r + (y.r - x.r) * t, x.g + (y.g - x.g) * t, x.b + (y.b - x.b) * t, x.a + (y.a - x.a) * t};
}
inline VisColor vis_alpha(VisColor c, float a) noexcept {
    c.a = std::clamp(a, 0.0F, 1.0F);
    return c;
}
inline VisColor vis_scale(VisColor c, float k) noexcept {
    return {std::min(1.0F, c.r * k), std::min(1.0F, c.g * k), std::min(1.0F, c.b * k), c.a};
}

/// The colour of `palette` at `t` (0 = low frequencies / start, 1 = high / end).
inline VisColor palette_color(VisualPalette palette, float t) noexcept {
    struct Stops {
        VisColor a, b, c;
    };
    const auto rgb = [](int r, int g, int b) {
        return VisColor{static_cast<float>(r) / 255.0F, static_cast<float>(g) / 255.0F, static_cast<float>(b) / 255.0F, 1.0F};
    };
    Stops s{};
    switch (palette) {
    case VisualPalette::Neon: s = {rgb(0, 240, 255), rgb(140, 90, 255), rgb(255, 40, 200)}; break;
    case VisualPalette::Sunset: s = {rgb(255, 196, 60), rgb(255, 96, 96), rgb(170, 60, 200)}; break;
    case VisualPalette::Ocean: s = {rgb(40, 230, 190), rgb(30, 150, 240), rgb(70, 70, 220)}; break;
    case VisualPalette::Fire: s = {rgb(200, 20, 10), rgb(255, 120, 0), rgb(255, 236, 120)}; break;
    case VisualPalette::Aurora: s = {rgb(60, 255, 140), rgb(40, 200, 220), rgb(190, 110, 255)}; break;
    case VisualPalette::Mono: s = {rgb(235, 235, 240), rgb(200, 205, 215), rgb(255, 255, 255)}; break;
    }
    t = std::clamp(t, 0.0F, 1.0F);
    return t < 0.5F ? vis_mix(s.a, s.b, t * 2.0F) : vis_mix(s.b, s.c, (t - 0.5F) * 2.0F);
}

/// The settings a picture is drawn with (the device's parameters, decoded).
struct VisualSettings {
    VisualStyle style = VisualStyle::Bars;
    VisualPalette palette = VisualPalette::Neon;
    int bands = 64;
    float sensitivity_db = 0.0F; ///< added to every level before the display range
    float smoothing = 0.5F;      ///< 0 = instant fall, 1 = slow
    float glow = 0.6F;           ///< 0..1
    VisualBackground background = VisualBackground::Gradient;
    float pulse = 0.5F;          ///< how much the picture breathes with the bass, 0..1
};

// ---- analysis --------------------------------------------------------------------------------

/// Turns the newest audio into what the picture shows: band levels (0..1) with release smoothing
/// and falling peak caps, a bass level for the beat pulse, the latest waveform and the travel of
/// the star field. Not thread-safe: one per user (the editor, an export).
class VisualizerAnalyzer {
public:
    static constexpr std::size_t kFftSize = 4096;
    static constexpr std::size_t kWavePoints = 512;
    static constexpr float kFloorDb = -54.0F; ///< 0 on the display
    static constexpr float kTopDb = -6.0F;    ///< 1 on the display (with 0 dB sensitivity)
    static constexpr float kLowHz = 32.0F;
    static constexpr float kHighHz = 16000.0F;

    VisualizerAnalyzer() {
        fft_.resize(kFftSize);
        db_.assign(kFftSize / 2, kFloorDb);
        wave_.fill(0.0F);
    }

    /// `left` / `right`: the newest `count` frames (oldest first; fewer than kFftSize is padded with
    /// silence in front). `dt`: seconds since the previous update.
    void update(const float* left, const float* right, std::size_t count, double sample_rate,
                const VisualSettings& s, float dt) {
        dt = std::clamp(dt, 0.0F, 0.5F);
        const std::size_t n = kFftSize;
        const std::size_t pad = count < n ? n - count : 0;
        const std::size_t skip = count > n ? count - n : 0;
        const auto mono = [&](std::size_t i) {
            if (i < pad || left == nullptr) {
                return 0.0F;
            }
            const std::size_t at = skip + i - pad;
            return 0.5F * (left[at] + (right != nullptr ? right[at] : left[at]));
        };
        fft_.magnitudes(mono, db_.data());

        // Waveform: the newest ~21 ms (1024 frames at 48 kHz), resampled to kWavePoints.
        const std::size_t span = std::min<std::size_t>(n, static_cast<std::size_t>(std::max(64.0, sample_rate * 0.021)));
        for (std::size_t i = 0; i < kWavePoints; ++i) {
            const std::size_t at = n - span + i * span / kWavePoints;
            wave_[i] = mono(at);
        }

        // Band levels on a log axis, with a +3 dB/oct tilt around 1 kHz (music falls with
        // frequency; the tilt lets the highs move too).
        const int bands = std::clamp(s.bands, 4, 256);
        if (static_cast<int>(levels_.size()) != bands) {
            levels_.assign(static_cast<std::size_t>(bands), 0.0F);
            peaks_.assign(static_cast<std::size_t>(bands), 0.0F);
            peak_hold_.assign(static_cast<std::size_t>(bands), 0.0F);
        }
        const float bin_hz = static_cast<float>(sample_rate) / static_cast<float>(n);
        const float nyquist = static_cast<float>(sample_rate) * 0.5F;
        const float high = std::min(kHighHz, nyquist * 0.95F);
        const float ratio = std::log(high / kLowHz);
        const float release = 0.04F + 0.9F * s.smoothing;  // seconds to fall most of the way
        const float fall = 1.0F - std::exp(-dt / release);
        const float attack = 1.0F - std::exp(-dt / 0.012F);
        for (int b = 0; b < bands; ++b) {
            const float f0 = kLowHz * std::exp(ratio * static_cast<float>(b) / static_cast<float>(bands));
            const float f1 = kLowHz * std::exp(ratio * static_cast<float>(b + 1) / static_cast<float>(bands));
            const float k0 = f0 / bin_hz;
            const float k1 = f1 / bin_hz;
            float level_db = -200.0F;
            if (k1 - k0 < 1.0F) { // narrower than a bin: interpolate at the centre
                const float kc = 0.5F * (k0 + k1);
                const auto i0 = static_cast<std::size_t>(std::clamp(kc, 1.0F, static_cast<float>(n / 2 - 2)));
                const float frac = std::clamp(kc - static_cast<float>(i0), 0.0F, 1.0F);
                level_db = db_[i0] + (db_[i0 + 1] - db_[i0]) * frac;
            } else {
                const auto i0 = static_cast<std::size_t>(std::max(1.0F, std::floor(k0)));
                const auto i1 = static_cast<std::size_t>(std::min(static_cast<float>(n / 2 - 1), std::ceil(k1)));
                for (std::size_t k = i0; k <= i1; ++k) {
                    level_db = std::max(level_db, db_[k]);
                }
            }
            const float centre = std::sqrt(f0 * f1);
            level_db += 3.0F * std::log2(centre / 1000.0F) + s.sensitivity_db;
            // A gentle curve keeps quiet bands low and lets the loud ones jump.
            const float target = std::pow(std::clamp((level_db - kFloorDb) / (kTopDb - kFloorDb), 0.0F, 1.0F), 1.3F);
            float& v = levels_[static_cast<std::size_t>(b)];
            v += (target - v) * (target > v ? attack : fall);
            float& p = peaks_[static_cast<std::size_t>(b)];
            float& hold = peak_hold_[static_cast<std::size_t>(b)];
            if (v >= p) {
                p = v;
                hold = 0.35F;
            } else if (hold > 0.0F) {
                hold -= dt;
            } else {
                p = std::max(v, p - 0.9F * dt);
            }
        }

        // Bass (40..140 Hz): the beat pulse. A fast attack and a short release make it kick.
        float bass_db = -200.0F;
        for (auto k = static_cast<std::size_t>(std::max(1.0F, 40.0F / bin_hz));
             k <= static_cast<std::size_t>(140.0F / bin_hz) && k < n / 2; ++k) {
            bass_db = std::max(bass_db, db_[k]);
        }
        const float bass_target = std::clamp((bass_db + s.sensitivity_db + 27.0F) / 24.0F, 0.0F, 1.0F);
        bass_ += (bass_target - bass_) * (bass_target > bass_ ? 1.0F - std::exp(-dt / 0.01F)
                                                               : 1.0F - std::exp(-dt / 0.18F));
        // The beat: how far the bass stands above its own recent average (a kick, not a held bass).
        bass_avg_ += (bass_ - bass_avg_) * (1.0F - std::exp(-dt / 0.9F));
        beat_ = std::clamp((bass_ - bass_avg_) * 3.0F + 0.15F * bass_, 0.0F, 1.0F);
        travel_ += dt * (0.12F + 1.6F * beat_ * s.pulse);
        time_ += dt;
    }

    [[nodiscard]] const std::vector<float>& levels() const noexcept { return levels_; }
    [[nodiscard]] const std::vector<float>& peaks() const noexcept { return peaks_; }
    [[nodiscard]] const std::array<float, kWavePoints>& wave() const noexcept { return wave_; }
    [[nodiscard]] float bass() const noexcept { return bass_; }
    /// 0..1: a kick in the bass (the bass above its average of the last second).
    [[nodiscard]] float beat() const noexcept { return beat_; }
    [[nodiscard]] float travel() const noexcept { return travel_; }
    [[nodiscard]] float time() const noexcept { return time_; }

private:
    WindowedFft fft_;
    std::vector<float> db_;
    std::vector<float> levels_;
    std::vector<float> peaks_;
    std::vector<float> peak_hold_;
    std::array<float, kWavePoints> wave_{};
    float bass_ = 0.0F;
    float bass_avg_ = 0.0F;
    float beat_ = 0.0F;
    float travel_ = 0.0F;
    float time_ = 0.0F;
};

// ---- scene -----------------------------------------------------------------------------------

/// A convex quad: `p[0]`, `p[1]` the base, `p[2]`, `p[3]` the far edge (in order around it);
/// `base` / `tip` the colours there (a gradient along the quad).
struct VisQuad {
    std::array<std::array<float, 2>, 4> p{};
    VisColor base;
    VisColor tip;
};
/// A disc with a soft edge (`softness` 0 = crisp, 1 = fades from the centre).
struct VisDisc {
    float x = 0.0F;
    float y = 0.0F;
    float radius = 1.0F;
    VisColor color;
    float softness = 0.0F;
};
/// An open polyline, `width` pixels wide, with a soft edge like VisDisc.
struct VisLine {
    std::vector<std::array<float, 2>> points;
    float width = 2.0F;
    VisColor color;
    float softness = 0.0F;
};

/// What one frame shows, in pixels (origin top-left), drawn in this order: background gradient,
/// discs (stars, halos), then glow quads, quads and lines.
struct VisualScene {
    float width = 0.0F;
    float height = 0.0F;
    VisColor bg_top;
    VisColor bg_bottom;
    std::vector<VisDisc> discs;
    std::vector<VisQuad> quads;
    std::vector<VisLine> lines;
};

namespace detail {
/// A deterministic pseudo-random number in [0, 1) for `i` (star positions).
inline float hash01(std::uint32_t i) noexcept {
    i ^= i >> 16U;
    i *= 0x7feb352dU;
    i ^= i >> 15U;
    i *= 0x846ca68bU;
    i ^= i >> 16U;
    return static_cast<float>(i & 0xFFFFFFU) / static_cast<float>(0x1000000U);
}

inline VisQuad bar(float x0, float x1, float y_base, float y_tip, VisColor base, VisColor tip) noexcept {
    VisQuad q;
    q.p = {{{x0, y_base}, {x1, y_base}, {x1, y_tip}, {x0, y_tip}}};
    q.base = base;
    q.tip = tip;
    return q;
}
} // namespace detail

/// Builds the picture of `a` with `s` for a `width` x `height` frame.
inline void build_visual_scene(const VisualizerAnalyzer& a, const VisualSettings& s, float width, float height,
                               VisualScene& out) {
    out.width = width;
    out.height = height;
    out.discs.clear();
    out.quads.clear();
    out.lines.clear();
    const float bass = a.bass();
    const float beat = a.beat() * s.pulse;
    const float unit = std::min(width, height);

    // Background.
    const VisColor deep = vis_scale(palette_color(s.palette, 0.85F), 0.16F);
    const VisColor floor_col = vis_scale(palette_color(s.palette, 0.2F), 0.10F);
    switch (s.background) {
    case VisualBackground::Black:
        out.bg_top = {0.0F, 0.0F, 0.0F, 1.0F};
        out.bg_bottom = {0.0F, 0.0F, 0.0F, 1.0F};
        break;
    case VisualBackground::Gradient:
        out.bg_top = {0.02F, 0.02F, 0.035F, 1.0F};
        out.bg_bottom = deep;
        break;
    case VisualBackground::Pulse:
        out.bg_top = vis_mix({0.01F, 0.01F, 0.02F, 1.0F}, vis_scale(deep, 1.6F), beat * 0.9F);
        out.bg_bottom = vis_mix(floor_col, vis_scale(palette_color(s.palette, 0.5F), 0.45F), beat);
        break;
    case VisualBackground::Stars: {
        out.bg_top = {0.0F, 0.0F, 0.01F, 1.0F};
        out.bg_bottom = vis_scale(deep, 0.7F);
        constexpr std::uint32_t kStars = 140;
        const float cx = width * 0.5F;
        const float cy = height * 0.5F;
        const float reach = 0.5F * std::sqrt(width * width + height * height);
        for (std::uint32_t i = 0; i < kStars; ++i) {
            const float ang = 2.0F * std::numbers::pi_v<float> * detail::hash01(i * 3U + 1U);
            const float speed = 0.35F + 0.65F * detail::hash01(i * 3U + 2U);
            float d = detail::hash01(i * 3U + 3U) + a.travel() * speed * 0.5F;
            d -= std::floor(d);
            const float r = d * d * reach;
            VisDisc star;
            star.x = cx + std::cos(ang) * r;
            star.y = cy + std::sin(ang) * r;
            star.radius = std::max(0.8F, unit * 0.0035F * (0.4F + d * 1.6F));
            star.color = vis_alpha(vis_mix({1.0F, 1.0F, 1.0F, 1.0F}, palette_color(s.palette, speed), 0.35F),
                                   std::min(1.0F, d * 2.2F));
            star.softness = 0.5F;
            out.discs.push_back(star);
        }
        break;
    }
    }

    const std::vector<float>& lv = a.levels();
    const std::vector<float>& pk = a.peaks();
    const int n = static_cast<int>(lv.size());
    const float glow = s.glow;
    const auto add_glow = [&](const VisQuad& q, float spread) {
        if (glow <= 0.0F) {
            return;
        }
        for (int layer = 2; layer >= 1; --layer) {
            const float grow = spread * static_cast<float>(layer) * glow;
            VisQuad g = q;
            float cx = 0.0F;
            float cy = 0.0F;
            for (const auto& p : q.p) {
                cx += p[0] * 0.25F;
                cy += p[1] * 0.25F;
            }
            for (auto& p : g.p) {
                const float dx = p[0] - cx;
                const float dy = p[1] - cy;
                const float len = std::max(1e-3F, std::sqrt(dx * dx + dy * dy));
                p[0] += dx / len * grow;
                p[1] += dy / len * grow;
            }
            const float alpha = 0.10F * glow / static_cast<float>(layer);
            g.base = vis_alpha(q.base, alpha);
            g.tip = vis_alpha(q.tip, alpha);
            out.quads.push_back(g);
        }
    };

    switch (s.style) {
    case VisualStyle::Bars:
    case VisualStyle::Mirror: {
        if (n == 0) {
            break;
        }
        const bool mirror = s.style == VisualStyle::Mirror;
        const float margin = width * 0.06F;
        const float span = width - 2.0F * margin;
        // Mirror: low frequencies in the middle, spreading to both sides.
        const int slots = mirror ? 2 * n : n;
        const float slot = span / static_cast<float>(slots);
        const float gap = std::max(1.0F, slot * 0.22F);
        const float base_y = mirror ? height * 0.5F : height * 0.86F;
        const float max_h = (mirror ? height * 0.40F : height * 0.72F) * (1.0F + 0.10F * beat);
        for (int i = 0; i < slots; ++i) {
            const int band = mirror ? (i < n ? n - 1 - i : i - n) : i;
            const float v = lv[static_cast<std::size_t>(band)];
            const float t = static_cast<float>(band) / static_cast<float>(std::max(1, n - 1));
            const float x0 = margin + static_cast<float>(i) * slot + gap * 0.5F;
            const float x1 = x0 + slot - gap;
            const float h = std::max(unit * 0.004F, v * max_h);
            const VisColor tip = palette_color(s.palette, t);
            const VisColor base = vis_scale(palette_color(s.palette, t * 0.6F), 0.75F);
            if (mirror) {
                const VisQuad up = detail::bar(x0, x1, base_y, base_y - h, base, tip);
                const VisQuad down = detail::bar(x0, x1, base_y, base_y + h, base, vis_alpha(tip, 0.85F));
                add_glow(up, slot * 0.6F);
                add_glow(down, slot * 0.6F);
                out.quads.push_back(up);
                out.quads.push_back(down);
            } else {
                const VisQuad q = detail::bar(x0, x1, base_y, base_y - h, base, tip);
                add_glow(q, slot * 0.6F);
                out.quads.push_back(q);
                // Reflection on the floor.
                const float rh = h * 0.28F;
                out.quads.push_back(detail::bar(x0, x1, base_y + unit * 0.006F, base_y + unit * 0.006F + rh,
                                                vis_alpha(base, 0.30F), vis_alpha(base, 0.0F)));
                // Peak cap.
                const float py = base_y - std::max(h, pk[static_cast<std::size_t>(band)] * max_h) - unit * 0.012F;
                const float cap = std::max(1.5F, unit * 0.006F);
                out.quads.push_back(detail::bar(x0, x1, py + cap, py, vis_alpha({1.0F, 1.0F, 1.0F, 1.0F}, 0.85F),
                                                vis_alpha(tip, 0.95F)));
            }
        }
        break;
    }
    case VisualStyle::Radial: {
        if (n == 0) {
            break;
        }
        const float cx = width * 0.5F;
        const float cy = height * 0.5F;
        const float r0 = unit * 0.20F * (1.0F + 0.16F * beat);
        const float max_len = unit * 0.24F;
        const int slots = 2 * n; // mirrored left / right, lows at the top
        const float step = 2.0F * std::numbers::pi_v<float> / static_cast<float>(slots);
        const float half_w = 0.5F * step * r0 * 0.72F;
        // Halo and core disc.
        VisDisc halo{cx, cy, r0 * (1.25F + 0.35F * beat), vis_alpha(palette_color(s.palette, 0.2F), 0.10F + 0.30F * beat * glow), 1.0F};
        out.discs.push_back(halo);
        VisDisc core{cx, cy, r0 * 0.92F, vis_alpha(vis_scale(palette_color(s.palette, 0.1F), 0.18F + 0.3F * beat), 1.0F), 0.08F};
        out.discs.push_back(core);
        for (int i = 0; i < slots; ++i) {
            const int band = i < n ? i : slots - 1 - i;
            const float v = lv[static_cast<std::size_t>(band)];
            const float t = static_cast<float>(band) / static_cast<float>(std::max(1, n - 1));
            const float ang = -std::numbers::pi_v<float> * 0.5F + (static_cast<float>(i) + 0.5F) * step;
            const float dx = std::cos(ang);
            const float dy = std::sin(ang);
            const float px = -dy; // across the bar
            const float py = dx;
            const float len = std::max(unit * 0.006F, v * max_len);
            const float bx = cx + dx * r0;
            const float by = cy + dy * r0;
            const float tx = cx + dx * (r0 + len);
            const float ty = cy + dy * (r0 + len);
            VisQuad q;
            q.p = {{{bx - px * half_w, by - py * half_w},
                    {bx + px * half_w, by + py * half_w},
                    {tx + px * half_w, ty + py * half_w},
                    {tx - px * half_w, ty - py * half_w}}};
            q.base = vis_scale(palette_color(s.palette, t * 0.5F), 0.8F);
            q.tip = palette_color(s.palette, t);
            add_glow(q, half_w * 1.4F);
            out.quads.push_back(q);
        }
        break;
    }
    case VisualStyle::Wave: {
        const auto& w = a.wave();
        const float cy = height * 0.5F;
        const float amp = height * 0.36F * (1.0F + 0.12F * beat);
        const float gain = std::pow(10.0F, s.sensitivity_db / 20.0F);
        VisLine line;
        line.points.reserve(w.size());
        for (std::size_t i = 0; i < w.size(); ++i) {
            const float x = width * 0.04F + width * 0.92F * static_cast<float>(i) / static_cast<float>(w.size() - 1);
            line.points.push_back({x, cy - std::clamp(w[i] * gain, -1.2F, 1.2F) * amp});
        }
        const VisColor col = palette_color(s.palette, 0.15F + 0.7F * std::min(1.0F, bass));
        line.width = std::max(1.5F, unit * 0.006F);
        line.color = col;
        if (glow > 0.0F) {
            VisLine halo = line;
            halo.width = line.width * (4.0F + 6.0F * glow);
            halo.color = vis_alpha(col, 0.16F * glow);
            halo.softness = 1.0F;
            out.lines.push_back(std::move(halo));
        }
        out.lines.push_back(std::move(line));
        // Dim spectrum under the wave.
        if (n > 0) {
            const float slot = width / static_cast<float>(n);
            for (int b = 0; b < n; ++b) {
                const float t = static_cast<float>(b) / static_cast<float>(std::max(1, n - 1));
                const float h = lv[static_cast<std::size_t>(b)] * height * 0.22F;
                const VisColor c = palette_color(s.palette, t);
                out.quads.push_back(detail::bar(static_cast<float>(b) * slot + 1.0F, static_cast<float>(b + 1) * slot - 1.0F,
                                                height, height - h, vis_alpha(c, 0.22F), vis_alpha(c, 0.04F)));
            }
        }
        break;
    }
    }
}

// ---- software renderer (video export) ---------------------------------------------------------

/// An 8-bit RGB frame (rows top to bottom, no padding).
struct VisImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgb;
};

/// Draws `scene` into `img` (resized to the scene) with anti-aliased edges. CPU only, no state.
class VisualRasterizer {
public:
    void render(const VisualScene& scene, VisImage& img) {
        const int w = std::max(1, static_cast<int>(std::lround(scene.width)));
        const int h = std::max(1, static_cast<int>(std::lround(scene.height)));
        img.width = w;
        img.height = h;
        img.rgb.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 3U);
        acc_.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 3U);
        w_ = w;
        h_ = h;
        for (int y = 0; y < h; ++y) {
            const VisColor c = vis_mix(scene.bg_top, scene.bg_bottom, static_cast<float>(y) / static_cast<float>(std::max(1, h - 1)));
            float* row = acc_.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 3U;
            for (int x = 0; x < w; ++x) {
                row[x * 3] = c.r;
                row[x * 3 + 1] = c.g;
                row[x * 3 + 2] = c.b;
            }
        }
        for (const VisDisc& d : scene.discs) {
            disc(d);
        }
        for (const VisQuad& q : scene.quads) {
            quad(q);
        }
        for (const VisLine& l : scene.lines) {
            line(l);
        }
        // Ordered 4x4 dither hides the banding of dark gradients in 8 bits.
        static constexpr std::array<float, 16> kBayer{0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const float dither = (kBayer[static_cast<std::size_t>((y & 3) * 4 + (x & 3))] + 0.5F) / 16.0F;
                const std::size_t i = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 3U;
                for (std::size_t c = 0; c < 3; ++c) {
                    const float v = std::clamp(acc_[i + c], 0.0F, 1.0F) * 255.0F + dither;
                    img.rgb[i + c] = static_cast<std::uint8_t>(std::min(255.0F, v));
                }
            }
        }
    }

private:
    void blend(int x, int y, const VisColor& c, float coverage) {
        const float a = c.a * coverage;
        if (a <= 0.0F) {
            return;
        }
        float* px = acc_.data() + (static_cast<std::size_t>(y) * static_cast<std::size_t>(w_) + static_cast<std::size_t>(x)) * 3U;
        px[0] += (c.r - px[0]) * a;
        px[1] += (c.g - px[1]) * a;
        px[2] += (c.b - px[2]) * a;
    }

    void disc(const VisDisc& d) {
        const float feather = std::max(1.0F, d.softness * d.radius);
        const float reach = d.radius + 0.5F;
        const int x0 = std::max(0, static_cast<int>(std::floor(d.x - reach)));
        const int x1 = std::min(w_ - 1, static_cast<int>(std::ceil(d.x + reach)));
        const int y0 = std::max(0, static_cast<int>(std::floor(d.y - reach)));
        const int y1 = std::min(h_ - 1, static_cast<int>(std::ceil(d.y + reach)));
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const float dx = static_cast<float>(x) + 0.5F - d.x;
                const float dy = static_cast<float>(y) + 0.5F - d.y;
                const float dist = std::sqrt(dx * dx + dy * dy);
                const float cov = std::clamp((d.radius - dist) / feather + (d.softness > 0.0F ? 0.0F : 0.5F), 0.0F, 1.0F);
                blend(x, y, d.color, cov);
            }
        }
    }

    void quad(const VisQuad& q) {
        // Signed distances to the four edges (inside positive, either winding).
        std::array<std::array<float, 3>, 4> edge{};
        float area = 0.0F;
        for (std::size_t i = 0; i < 4; ++i) {
            const auto& a = q.p[i];
            const auto& b = q.p[(i + 1) % 4];
            area += a[0] * b[1] - b[0] * a[1];
        }
        if (std::fabs(area) < 1e-6F) {
            return;
        }
        const float sign = area > 0.0F ? 1.0F : -1.0F;
        float minx = q.p[0][0];
        float maxx = minx;
        float miny = q.p[0][1];
        float maxy = miny;
        for (std::size_t i = 0; i < 4; ++i) {
            const auto& a = q.p[i];
            const auto& b = q.p[(i + 1) % 4];
            float nx = -(b[1] - a[1]);
            float ny = b[0] - a[0];
            const float len = std::sqrt(nx * nx + ny * ny);
            if (len < 1e-6F) {
                edge[i] = {0.0F, 0.0F, 1e6F};
            } else {
                nx = nx / len * sign;
                ny = ny / len * sign;
                edge[i] = {nx, ny, -(nx * a[0] + ny * a[1])};
            }
            minx = std::min(minx, a[0]);
            maxx = std::max(maxx, a[0]);
            miny = std::min(miny, a[1]);
            maxy = std::max(maxy, a[1]);
        }
        // Gradient axis: from the middle of the base to the middle of the far edge.
        const float bx = 0.5F * (q.p[0][0] + q.p[1][0]);
        const float by = 0.5F * (q.p[0][1] + q.p[1][1]);
        const float ax = 0.5F * (q.p[2][0] + q.p[3][0]) - bx;
        const float ay = 0.5F * (q.p[2][1] + q.p[3][1]) - by;
        const float alen2 = std::max(1e-6F, ax * ax + ay * ay);
        const int x0 = std::max(0, static_cast<int>(std::floor(minx - 1.0F)));
        const int x1 = std::min(w_ - 1, static_cast<int>(std::ceil(maxx + 1.0F)));
        const int y0 = std::max(0, static_cast<int>(std::floor(miny - 1.0F)));
        const int y1 = std::min(h_ - 1, static_cast<int>(std::ceil(maxy + 1.0F)));
        for (int y = y0; y <= y1; ++y) {
            const float fy = static_cast<float>(y) + 0.5F;
            for (int x = x0; x <= x1; ++x) {
                const float fx = static_cast<float>(x) + 0.5F;
                float inside = 1e9F;
                for (const auto& e : edge) {
                    inside = std::min(inside, e[0] * fx + e[1] * fy + e[2]);
                }
                const float cov = std::clamp(inside + 0.5F, 0.0F, 1.0F);
                if (cov <= 0.0F) {
                    continue;
                }
                const float t = ((fx - bx) * ax + (fy - by) * ay) / alen2;
                blend(x, y, vis_mix(q.base, q.tip, t), cov);
            }
        }
    }

    void line(const VisLine& l) {
        if (l.points.size() < 2) {
            return;
        }
        const float half = 0.5F * l.width;
        const float feather = std::max(1.0F, l.softness * half);
        float minx = 1e9F;
        float maxx = -1e9F;
        float miny = 1e9F;
        float maxy = -1e9F;
        for (const auto& p : l.points) {
            minx = std::min(minx, p[0]);
            maxx = std::max(maxx, p[0]);
            miny = std::min(miny, p[1]);
            maxy = std::max(maxy, p[1]);
        }
        const int x0 = std::max(0, static_cast<int>(std::floor(minx - half - 1.0F)));
        const int x1 = std::min(w_ - 1, static_cast<int>(std::ceil(maxx + half + 1.0F)));
        const int y0 = std::max(0, static_cast<int>(std::floor(miny - half - 1.0F)));
        const int y1 = std::min(h_ - 1, static_cast<int>(std::ceil(maxy + half + 1.0F)));
        if (x1 < x0 || y1 < y0) {
            return;
        }
        const int bw = x1 - x0 + 1;
        const int bh = y1 - y0 + 1;
        cover_.assign(static_cast<std::size_t>(bw) * static_cast<std::size_t>(bh), 0.0F);
        // Each segment raises the coverage of the pixels near it; the line is blended once, so
        // joints are not drawn twice.
        for (std::size_t s = 0; s + 1 < l.points.size(); ++s) {
            const auto& a = l.points[s];
            const auto& b = l.points[s + 1];
            const int sx0 = std::max(x0, static_cast<int>(std::floor(std::min(a[0], b[0]) - half - 1.0F)));
            const int sx1 = std::min(x1, static_cast<int>(std::ceil(std::max(a[0], b[0]) + half + 1.0F)));
            const int sy0 = std::max(y0, static_cast<int>(std::floor(std::min(a[1], b[1]) - half - 1.0F)));
            const int sy1 = std::min(y1, static_cast<int>(std::ceil(std::max(a[1], b[1]) + half + 1.0F)));
            const float dx = b[0] - a[0];
            const float dy = b[1] - a[1];
            const float len2 = std::max(1e-6F, dx * dx + dy * dy);
            for (int y = sy0; y <= sy1; ++y) {
                for (int x = sx0; x <= sx1; ++x) {
                    const float px = static_cast<float>(x) + 0.5F - a[0];
                    const float py = static_cast<float>(y) + 0.5F - a[1];
                    const float t = std::clamp((px * dx + py * dy) / len2, 0.0F, 1.0F);
                    const float ex = px - dx * t;
                    const float ey = py - dy * t;
                    const float dist = std::sqrt(ex * ex + ey * ey);
                    const float cov = std::clamp((half - dist) / feather + (l.softness > 0.0F ? 0.0F : 0.5F), 0.0F, 1.0F);
                    float& c = cover_[static_cast<std::size_t>(y - y0) * static_cast<std::size_t>(bw) + static_cast<std::size_t>(x - x0)];
                    c = std::max(c, cov);
                }
            }
        }
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const float c = cover_[static_cast<std::size_t>(y - y0) * static_cast<std::size_t>(bw) + static_cast<std::size_t>(x - x0)];
                if (c > 0.0F) {
                    blend(x, y, l.color, c);
                }
            }
        }
    }

    std::vector<float> acc_;
    std::vector<float> cover_;
    int w_ = 0;
    int h_ = 0;
};

// ---- the device ------------------------------------------------------------------------------

class BaccanVisualizer final : public AnalyzerDevice {
public:
    enum ParamId : std::uint8_t {
        Style = 0,
        Palette = 1,
        Bands = 2,
        Sensitivity = 3,
        Smoothing = 4,
        Glow = 5,
        Background = 6,
        Pulse = 7,
        ParamCount = 8,
    };

    BaccanVisualizer() noexcept : AnalyzerDevice(kParams, kPresets) {}

    [[nodiscard]] const char* id() const noexcept override { return "baccan.visualizer"; }
    [[nodiscard]] const char* name() const noexcept override { return "Baccan Visualizer"; }

    void format_param(std::uint32_t param_id, float normalized, char* buf, std::size_t buf_size) const noexcept override {
        if (buf == nullptr || buf_size == 0) {
            return;
        }
        const float n = std::clamp(normalized, 0.0F, 1.0F);
        switch (param_id) {
        case Style: std::snprintf(buf, buf_size, "%s", kVisualStyleNames[static_cast<std::size_t>(style_for(n))]); break;
        case Palette: std::snprintf(buf, buf_size, "%s", kVisualPaletteNames[static_cast<std::size_t>(palette_for(n))]); break;
        case Bands: std::snprintf(buf, buf_size, "%d bands", bands_for(n)); break;
        case Sensitivity: std::snprintf(buf, buf_size, "%+.1f dB", static_cast<double>(sensitivity_db_for(n))); break;
        case Background:
            std::snprintf(buf, buf_size, "%s", kVisualBackgroundNames[static_cast<std::size_t>(background_for(n))]);
            break;
        case Smoothing:
        case Glow:
        case Pulse: std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F)); break;
        default: std::snprintf(buf, buf_size, "%.2f", static_cast<double>(n)); break;
        }
    }

    // ---- parameter mapping (shared by the editor, the export and the tests) ---------------------
    static VisualStyle style_for(float n) noexcept { return static_cast<VisualStyle>(step_of(n, 4)); }
    static VisualPalette palette_for(float n) noexcept { return static_cast<VisualPalette>(step_of(n, 6)); }
    static int bands_for(float n) noexcept { return kVisualBandCounts[step_of(n, kVisualBandCounts.size())]; }
    static float sensitivity_db_for(float n) noexcept { return -18.0F + 36.0F * std::clamp(n, 0.0F, 1.0F); }
    static VisualBackground background_for(float n) noexcept { return static_cast<VisualBackground>(step_of(n, 4)); }

    /// The settings that parameter values (indexed by ParamId, normalized) stand for.
    static VisualSettings settings_for(const std::array<float, ParamCount>& v) noexcept {
        VisualSettings s;
        s.style = style_for(v[Style]);
        s.palette = palette_for(v[Palette]);
        s.bands = bands_for(v[Bands]);
        s.sensitivity_db = sensitivity_db_for(v[Sensitivity]);
        s.smoothing = std::clamp(v[Smoothing], 0.0F, 1.0F);
        s.glow = std::clamp(v[Glow], 0.0F, 1.0F);
        s.background = background_for(v[Background]);
        s.pulse = std::clamp(v[Pulse], 0.0F, 1.0F);
        return s;
    }
    /// The defaults of every parameter.
    static std::array<float, ParamCount> default_values() noexcept {
        std::array<float, ParamCount> v{};
        for (std::size_t i = 0; i < ParamCount; ++i) {
            v[i] = kParams[i].default_normalized;
        }
        return v;
    }
    [[nodiscard]] VisualSettings settings() const noexcept {
        std::array<float, ParamCount> v{};
        for (std::uint32_t i = 0; i < ParamCount; ++i) {
            v[i] = get_param_normalized(i);
        }
        return settings_for(v);
    }

    // ---- live picture (UI thread) ---------------------------------------------------------------
    /// Reads the newest audio of the tap and advances the analysis by `dt` seconds.
    void update_live(float dt) const {
        live_l_.resize(VisualizerAnalyzer::kFftSize);
        live_r_.resize(VisualizerAnalyzer::kFftSize);
        const std::size_t have = tap().read_latest(live_l_.data(), live_r_.data(), VisualizerAnalyzer::kFftSize);
        // The newest frames fill the end of the window; what is missing is silence in front.
        live_analyzer_.update(live_l_.data(), live_r_.data(), have, sample_rate(), settings(), dt);
    }
    [[nodiscard]] const VisualizerAnalyzer& live_analyzer() const noexcept { return live_analyzer_; }

private:
    static constexpr std::array<audio::ParamInfo, ParamCount> kParams{{
        {Style, "Style", "", 0.0F, "LOOK"},
        {Palette, "Palette", "", 0.0F, "LOOK"},
        {Bands, "Bands", "", 4.0F / 6.0F, "LOOK"},
        {Sensitivity, "Sensitivity", "dB", 0.5F, "MOTION"},
        {Smoothing, "Smoothing", "%", 0.45F, "MOTION"},
        {Glow, "Glow", "%", 0.6F, "LOOK"},
        {Background, "Background", "", 1.0F / 3.0F, "LOOK"},
        {Pulse, "Beat Pulse", "%", 0.5F, "MOTION"},
    }};
    static constexpr std::array<Preset, 6> kPresets{{
        {"Neon Bars", {0.0F, 0.0F, 4.0F / 6.0F, 0.5F, 0.45F, 0.6F, 1.0F / 3.0F, 0.5F}},
        {"Sunset Mirror", {1.0F / 3.0F, 0.2F, 5.0F / 6.0F, 0.5F, 0.5F, 0.7F, 2.0F / 3.0F, 0.6F}},
        {"Ocean Ring", {2.0F / 3.0F, 0.4F, 4.0F / 6.0F, 0.55F, 0.4F, 0.8F, 1.0F, 0.7F}},
        {"Fire Scope", {1.0F, 0.6F, 3.0F / 6.0F, 0.5F, 0.3F, 0.9F, 2.0F / 3.0F, 0.5F}},
        {"Aurora Night", {2.0F / 3.0F, 0.8F, 1.0F, 0.5F, 0.55F, 0.7F, 1.0F, 0.8F}},
        {"Minimal Mono", {0.0F, 1.0F, 3.0F / 6.0F, 0.45F, 0.5F, 0.0F, 0.0F, 0.2F}},
    }};

    mutable VisualizerAnalyzer live_analyzer_; ///< UI thread only
    mutable std::vector<float> live_l_;        ///< UI thread only
    mutable std::vector<float> live_r_;        ///< UI thread only
};

} // namespace baccan::fx
