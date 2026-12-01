// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// What the equalizer and voice editors share: a logarithmic frequency plot with a gain axis, the
// live spectrum behind it, draggable nodes, a preset menu and view-only choices. Internal to the UI
// library.
#pragma once

#include "analyzer_widgets.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace baccan::fx::plot {

using widgets::kAmber;
using widgets::kAmberHi;
using widgets::kBg;
using widgets::kGrid;
using widgets::kGridStrong;
using widgets::kLabel;
using widgets::kText;
using widgets::with_alpha;

inline constexpr float kFmin = 20.0F;
inline constexpr float kFmax = 20000.0F;

/// A frequency / gain rectangle on screen.
struct Plot {
    ImVec2 a;
    ImVec2 b;
    float db_top = 12.0F;
    float db_bottom = -12.0F;

    [[nodiscard]] float w() const { return b.x - a.x; }
    [[nodiscard]] float h() const { return b.y - a.y; }
    [[nodiscard]] float x(float hz) const { return a.x + w() * std::log(hz / kFmin) / std::log(kFmax / kFmin); }
    [[nodiscard]] float hz(float px) const {
        return kFmin * std::pow(kFmax / kFmin, std::clamp((px - a.x) / w(), 0.0F, 1.0F));
    }
    [[nodiscard]] float y(float db) const { return a.y + h() * (db_top - db) / (db_top - db_bottom); }
    [[nodiscard]] float db(float py) const { return db_top - (py - a.y) / h() * (db_top - db_bottom); }
    [[nodiscard]] bool contains(ImVec2 p) const { return p.x >= a.x && p.x <= b.x && p.y >= a.y && p.y <= b.y; }
};

inline void frequency_text(float f, char* buf, std::size_t n) {
    if (f >= 999.5F) {
        std::snprintf(buf, n, "%.2f kHz", static_cast<double>(f / 1000.0F));
    } else {
        std::snprintf(buf, n, "%.0f Hz", static_cast<double>(f));
    }
}

/// Width kept free to the right of a plot for the gain scale.
inline float scale_margin(float scale) { return ImGui::CalcTextSize("+00 dB").x + 4.0F * scale; }

/// Frequency lines with labels along the bottom edge, and gain lines labelled in the margin to the
/// right of the plot (where no node can hide them). The clip rectangle must include the margin.
inline void grid(ImDrawList* dl, const Plot& p, float db_step, float scale) {
    const float font = ImGui::GetFontSize();
    for (float decade = 10.0F; decade < kFmax; decade *= 10.0F) {
        for (int m = 1; m <= 9; ++m) {
            const float f = decade * static_cast<float>(m);
            if (f > kFmin && f < kFmax) {
                dl->AddLine(ImVec2(p.x(f), p.a.y), ImVec2(p.x(f), p.b.y), m == 1 ? kGridStrong() : kGrid());
            }
        }
    }
    float step = db_step;
    while (step / (p.db_top - p.db_bottom) * p.h() < font * 1.2F && step < 48.0F) {
        step *= 2.0F;
    }
    for (float db = std::ceil(p.db_bottom / step) * step; db <= p.db_top + 0.01F; db += step) {
        const float y = p.y(db);
        dl->AddLine(ImVec2(p.a.x, y), ImVec2(p.b.x, y), std::fabs(db) < 0.01F ? widgets::ink(60) : kGrid());
        char t[16];
        std::snprintf(t, sizeof(t), std::fabs(db) < 0.01F ? "0 dB" : "%+.0f", static_cast<double>(db));
        const float text_y = std::clamp(y - font * 0.5F, p.a.y, p.b.y - font);
        if (std::fabs(text_y - (y - font * 0.5F)) < font * 0.4F) {
            widgets::text_right(dl, p.b.x + scale_margin(scale), text_y, kLabel(), t);
        }
    }
    float used = -1e9F;
    struct Label {
        float hz;
        const char* text;
    };
    for (const Label label : {Label{50, "50"}, Label{100, "100"}, Label{200, "200"}, Label{500, "500"},
                              Label{1000, "1k"}, Label{2000, "2k"}, Label{5000, "5k"}, Label{10000, "10k"}}) {
        const float tw = ImGui::CalcTextSize(label.text).x;
        const float x = p.x(label.hz) - tw * 0.5F;
        if (x > used + 8.0F * scale && x > p.a.x && x + tw < p.b.x) {
            used = x + tw;
            dl->AddText(ImVec2(x, p.b.y - font - 1.0F * scale), kLabel(), label.text);
        }
    }
}

/// Reads the newest audio of `tap` into `analyzer` and draws it between -84 dB (bottom) and 0 dB
/// (top), tilted by 4.5 dB per octave so that voice and music look level. False without audio.
inline bool spectrum(ImDrawList* dl, const Plot& p, SpectrumAnalyzer& analyzer, const SignalTap& tap,
                     double sample_rate, ImU32 fill, ImU32 line, float scale) {
    SpectrumAnalyzer::Settings settings;
    settings.fft_size = 4096;
    settings.release_db_per_s = 36.0F;
    settings.tilt_db_per_octave = 4.5F;
    if (!analyzer.update(tap, sample_rate, settings, widgets::frame_dt())) {
        return false;
    }
    const std::vector<float>& levels = analyzer.smoothed();
    const std::size_t bins = analyzer.bins();
    const float bin_hz = static_cast<float>(sample_rate) / static_cast<float>(analyzer.fft_size());
    constexpr float kTop = 0.0F;
    constexpr float kBottom = -84.0F;
    const auto level_y = [&](float db) {
        return p.a.y + (kTop - std::clamp(db, kBottom, kTop)) / (kTop - kBottom) * p.h();
    };
    const int columns = std::max(8, static_cast<int>(p.w() / (2.0F * scale)));
    std::vector<ImVec2> points;
    points.reserve(static_cast<std::size_t>(columns) + 1U);
    for (int c = 0; c <= columns; ++c) {
        const float x = p.a.x + p.w() * static_cast<float>(c) / static_cast<float>(columns);
        const float next = p.a.x + p.w() * static_cast<float>(c + 1) / static_cast<float>(columns);
        const float b0 = p.hz(x) / bin_hz;
        const float b1 = p.hz(next) / bin_hz;
        float v = -200.0F;
        if (b1 - b0 < 1.0F) { // narrower than a bin: interpolate between the neighbours
            const float centre = std::clamp(0.5F * (b0 + b1), 0.0F, static_cast<float>(bins - 2));
            const auto i = static_cast<std::size_t>(centre);
            v = levels[i] + (levels[i + 1] - levels[i]) * (centre - static_cast<float>(i));
        } else {
            const auto i0 = static_cast<std::size_t>(std::clamp(b0, 0.0F, static_cast<float>(bins - 1)));
            const auto i1 = static_cast<std::size_t>(std::clamp(b1, 0.0F, static_cast<float>(bins - 1)));
            for (std::size_t i = i0; i <= i1; ++i) {
                v = std::max(v, levels[i]);
            }
        }
        points.emplace_back(x, level_y(v));
    }
    if ((fill >> IM_COL32_A_SHIFT) != 0U) {
        for (std::size_t i = 0; i + 1 < points.size(); ++i) {
            const float top = std::min(points[i].y, points[i + 1].y);
            if (top < p.b.y - 0.5F) {
                dl->AddRectFilledMultiColor(ImVec2(points[i].x, top), ImVec2(points[i + 1].x, p.b.y), fill, fill,
                                            fill & 0x00FFFFFFU, fill & 0x00FFFFFFU);
            }
        }
    }
    if ((line >> IM_COL32_A_SHIFT) != 0U) {
        dl->AddPolyline(points.data(), static_cast<int>(points.size()), line, 1.0F * scale, ImDrawFlags_None);
    }
    return true;
}

/// The points of a response curve, one per ~2 px. `gain(hz)` returns dB.
template <typename Gain> std::vector<ImVec2> curve(const Plot& p, const Gain& gain, float scale) {
    const int columns = std::max(16, static_cast<int>(p.w() / (2.0F * scale)));
    std::vector<ImVec2> points;
    points.reserve(static_cast<std::size_t>(columns) + 1U);
    for (int c = 0; c <= columns; ++c) {
        const float x = p.a.x + p.w() * static_cast<float>(c) / static_cast<float>(columns);
        const auto db = static_cast<float>(gain(static_cast<double>(p.hz(x))));
        points.emplace_back(x, std::clamp(p.y(db), p.a.y - 4.0F, p.b.y + 4.0F));
    }
    return points;
}

inline void fill_to_zero(ImDrawList* dl, const Plot& p, const std::vector<ImVec2>& points, ImU32 colour) {
    const float zero = std::clamp(p.y(0.0F), p.a.y, p.b.y);
    for (std::size_t i = 0; i + 1 < points.size(); ++i) {
        const float y = 0.5F * (points[i].y + points[i + 1].y);
        if (std::fabs(y - zero) > 0.5F) {
            dl->AddRectFilled(ImVec2(points[i].x, std::min(y, zero)), ImVec2(points[i + 1].x, std::max(y, zero)),
                              colour);
        }
    }
}

/// A draggable round handle with a short label inside.
inline void node(ImDrawList* dl, ImVec2 at, float radius, ImU32 colour, const char* label, bool enabled,
                 bool highlighted) {
    if (highlighted) {
        dl->AddCircle(at, radius + 3.5F, widgets::ink(190), 0, 1.5F);
    }
    if (enabled) {
        dl->AddCircleFilled(at, radius, colour);
        widgets::text_centred(dl, ImVec2(at.x - radius, at.y - radius), ImVec2(at.x + radius, at.y + radius),
                              widgets::themed(IM_COL32(12, 12, 14, 255), widgets::text_on(colour)), label);
    } else {
        dl->AddCircleFilled(at, radius, with_alpha(kBg(), 200.0F / 255.0F));
        dl->AddCircle(at, radius, with_alpha(colour, 0.55F), 0, 1.5F);
        widgets::text_centred(dl, ImVec2(at.x - radius, at.y - radius), ImVec2(at.x + radius, at.y + radius),
                              with_alpha(colour, 0.75F), label);
    }
}

inline float distance_squared(ImVec2 a, ImVec2 b) {
    return (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y);
}

/// Buttons choosing a view option of the editor (not a parameter); `value` is kept by the caller.
inline bool view_choice(widgets::ControlRow& row, const widgets::Style& style, const char* label,
                        std::initializer_list<const char*> names, int& value) {
    float width = 2.0F * static_cast<float>(names.size() - 1);
    for (const char* n : names) {
        width += widgets::button_width(n);
    }
    if (!style.compact) {
        width = std::max(width, ImGui::CalcTextSize(label).x);
    }
    row.next(width);
    bool changed = false;
    ImGui::BeginGroup();
    if (!style.compact) {
        widgets::control_label(label);
    }
    ImGui::PushID(label);
    int i = 0;
    for (const char* n : names) {
        if (i > 0) {
            ImGui::SameLine(0.0F, 2.0F);
        }
        if (widgets::lit_button(n, i == value) && i != value) {
            value = i;
            changed = true;
        }
        widgets::tooltip(label);
        ++i;
    }
    ImGui::PopID();
    ImGui::EndGroup();
    return changed;
}

/// A menu of the factory presets of `Device`. Choosing one changes every parameter in one undo step.
template <typename Device>
void preset_menu(widgets::ControlRow& row, const widgets::Style& style, const Device& dev,
                 const ParamBatchSetter& set_many) {
    const float width = (style.compact ? 120.0F : 200.0F) * style.scale;
    row.next(width);
    ImGui::BeginGroup();
    if (!style.compact) {
        widgets::control_label("Factory preset");
    }
    ImGui::SetNextItemWidth(width);
    if (ImGui::BeginCombo("##factory_preset", "Load...")) {
        for (std::uint32_t i = 0; i < dev.preset_count(); ++i) {
            if (ImGui::Selectable(dev.preset_name(i))) {
                const auto scratch = std::make_unique<Device>();
                if (scratch->load_preset(i)) {
                    std::vector<std::pair<std::uint32_t, float>> values;
                    values.reserve(scratch->param_count());
                    for (std::uint32_t k = 0; k < scratch->param_count(); ++k) {
                        const std::uint32_t id = scratch->param_info(k).id;
                        values.emplace_back(id, scratch->get_param_normalized(id));
                    }
                    const std::string label = std::string("Load Preset: ") + dev.preset_name(i);
                    set_many(values, label.c_str(), false);
                }
            }
        }
        ImGui::EndCombo();
    }
    ImGui::EndGroup();
}

} // namespace baccan::fx::plot
