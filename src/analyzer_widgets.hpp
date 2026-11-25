// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// What the analyzer editors share: colours, a control row that wraps, parameter widgets, the plot
// background and small text helpers. Internal to the UI library.
#pragma once

#include "baccan_fx/analyzer_ui.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>

namespace baccan::fx::widgets {

inline constexpr ImU32 kBg = IM_COL32(12, 13, 16, 255);
inline constexpr ImU32 kGrid = IM_COL32(255, 255, 255, 16);
inline constexpr ImU32 kGridStrong = IM_COL32(255, 255, 255, 36);
inline constexpr ImU32 kLabel = IM_COL32(138, 144, 156, 255);
inline constexpr ImU32 kText = IM_COL32(232, 234, 238, 255);
inline constexpr ImU32 kAmber = IM_COL32(224, 160, 48, 255);
inline constexpr ImU32 kAmberHi = IM_COL32(245, 188, 80, 255);
inline constexpr ImU32 kSea = IM_COL32(88, 150, 235, 255);
inline constexpr ImU32 kTeal = IM_COL32(46, 196, 196, 255);
inline constexpr ImU32 kRed = IM_COL32(232, 84, 72, 255);
inline constexpr ImU32 kPeak = IM_COL32(235, 238, 245, 170);
inline constexpr ImU32 kPanel = IM_COL32(24, 26, 31, 255);

inline ImU32 with_alpha(ImU32 c, float a) {
    const auto alpha = static_cast<ImU32>(std::clamp(a, 0.0F, 1.0F) * 255.0F);
    return (c & 0x00FFFFFFU) | (alpha << 24U);
}

/// Pixel scale and whether the window is small enough to drop the labels above the controls.
struct Style {
    float scale = 1.0F;
    bool compact = false;
};

inline Style editor_style(ImVec2 size) {
    Style s;
    s.scale = std::max(0.5F, ImGui::GetStyle().FontScaleDpi);
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float w = size.x > 0.0F ? std::min(size.x, avail.x) : avail.x;
    const float h = size.y > 0.0F ? std::min(size.y, avail.y) : avail.y;
    s.compact = h < 440.0F * s.scale || w < 700.0F * s.scale;
    return s;
}

/// Places controls left to right and starts a new line when the next one does not fit.
class ControlRow {
public:
    explicit ControlRow(const Style& style)
        : gap_((style.compact ? 8.0F : 16.0F) * style.scale)
        , right_(ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x) {}
    /// Call right before drawing a control `width` wide (each control is one ImGui item or group).
    void next(float width) {
        if (any_ && ImGui::GetItemRectMax().x + gap_ + width <= right_ + 0.5F) {
            ImGui::SameLine(0.0F, gap_);
        }
        any_ = true;
    }

private:
    float gap_;
    float right_;
    bool any_ = false;
};

inline void tooltip(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", text);
    }
}

inline void control_label(const char* label) {
    ImGui::AlignTextToFramePadding(); // the same baseline for the first control of a row and the rest
    ImGui::PushStyleColor(ImGuiCol_Text, kLabel);
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
}

inline bool lit_button(const char* text, bool on) {
    ImGui::PushStyleColor(ImGuiCol_Button, on ? with_alpha(kAmber, 0.9F) : IM_COL32(40, 43, 50, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, on ? kAmberHi : IM_COL32(58, 62, 72, 255));
    ImGui::PushStyleColor(ImGuiCol_Text, on ? IM_COL32(20, 14, 4, 255) : IM_COL32(205, 210, 220, 255));
    const bool pressed = ImGui::Button(text);
    ImGui::PopStyleColor(3);
    return pressed;
}

inline float button_width(const char* text) {
    return ImGui::CalcTextSize(text, nullptr, true).x + 2.0F * ImGui::GetStyle().FramePadding.x;
}

/// A row of mutually exclusive buttons for a stepped parameter (`names.size()` values over 0..1).
inline void segmented(ControlRow& row, const Style& style, const char* label, std::uint32_t id,
                      const audio::AudioDevice& dev, std::initializer_list<const char*> names,
                      const ParamSetter& set_param) {
    const auto steps = static_cast<int>(names.size());
    float width = 2.0F * static_cast<float>(steps - 1);
    for (const char* n : names) {
        width += button_width(n);
    }
    if (!style.compact) {
        width = std::max(width, ImGui::CalcTextSize(label).x);
    }
    row.next(width);
    const float v = dev.get_param_normalized(id);
    const int current = static_cast<int>(std::lround(v * static_cast<float>(steps - 1)));
    ImGui::BeginGroup();
    if (!style.compact) {
        control_label(label);
    }
    ImGui::PushID(static_cast<int>(id));
    int i = 0;
    for (const char* n : names) {
        if (i > 0) {
            ImGui::SameLine(0.0F, 2.0F);
        }
        if (lit_button(n, i == current) && i != current) {
            set_param(id, static_cast<float>(i) / static_cast<float>(steps - 1));
        }
        tooltip(label);
        ++i;
    }
    ImGui::PopID();
    ImGui::EndGroup();
}

/// A slider that shows the formatted parameter value inside it (and its name there when compact);
/// the amount is a fill from the left, so that no handle covers the text. Right-click or
/// double-click resets it.
inline void param_slider(ControlRow& row, const Style& style, const char* label, std::uint32_t id,
                         const audio::AudioDevice& dev, const ParamSetter& set_param, bool enabled = true) {
    float v = dev.get_param_normalized(id);
    char value[48];
    dev.format_param(id, v, value, sizeof(value));
    char text[96];
    if (style.compact) {
        std::snprintf(text, sizeof(text), "%s %s", label, value);
    } else {
        std::snprintf(text, sizeof(text), "%s", value);
    }
    float width = 112.0F * style.scale;
    if (style.compact) { // wide enough for the name and the longest value
        width = std::max(ImGui::CalcTextSize(label).x + ImGui::CalcTextSize("-000.0 dB/s").x, width);
    }
    row.next(width);
    ImGui::BeginGroup();
    ImGui::BeginDisabled(!enabled);
    if (!style.compact) {
        control_label(label);
    }
    ImGui::SetNextItemWidth(width);
    ImGui::PushID(static_cast<int>(id));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, IM_COL32(0, 0, 0, 0));
    if (ImGui::SliderFloat("##v", &v, 0.0F, 1.0F, "")) {
        set_param(id, v);
    }
    ImGui::PopStyleColor(2);
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 b = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float to = std::floor(a.x + std::clamp(v, 0.0F, 1.0F) * (b.x - a.x));
    if (to > a.x + 1.0F) {
        const float rounding = std::min(ImGui::GetStyle().FrameRounding, 0.5F * (to - a.x));
        dl->AddRectFilled(a, ImVec2(to, b.y), ImGui::GetColorU32(with_alpha(kAmber, 0.24F)), rounding,
                          to >= b.x - 1.0F ? ImDrawFlags_RoundCornersAll : ImDrawFlags_RoundCornersLeft);
        dl->AddRectFilled(ImVec2(a.x + rounding, b.y - 2.0F * style.scale), ImVec2(to, b.y),
                          ImGui::GetColorU32(kAmber));
    }
    const ImVec2 ts = ImGui::CalcTextSize(text);
    dl->AddText(ImVec2(std::floor(a.x + (b.x - a.x - ts.x) * 0.5F), std::floor(a.y + (b.y - a.y - ts.y) * 0.5F)),
                ImGui::GetColorU32(kText), text);
    if (enabled && (ImGui::IsItemClicked(ImGuiMouseButton_Right) ||
                    (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)))) {
        set_param(id, dev.param_info(id).default_normalized);
    }
    ImGui::PopID();
    ImGui::EndDisabled();
    ImGui::EndGroup();
}

/// An on / off button for a two-state parameter.
inline void toggle(ControlRow& row, const Style& style, const char* label, const char* off_text, const char* on_text,
                   std::uint32_t id, const audio::AudioDevice& dev, const ParamSetter& set_param) {
    const bool on = dev.get_param_normalized(id) >= 0.5F;
    const float width = std::max(button_width(off_text), button_width(on_text));
    row.next(style.compact ? width : std::max(width, ImGui::CalcTextSize(label).x));
    ImGui::BeginGroup();
    if (!style.compact) {
        control_label(label);
    }
    ImGui::PushID(static_cast<int>(id));
    ImGui::PushStyleColor(ImGuiCol_Button, on ? with_alpha(kAmber, 0.9F) : IM_COL32(40, 43, 50, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, on ? kAmberHi : IM_COL32(58, 62, 72, 255));
    ImGui::PushStyleColor(ImGuiCol_Text, on ? IM_COL32(20, 14, 4, 255) : IM_COL32(205, 210, 220, 255));
    if (ImGui::Button(on ? on_text : off_text, ImVec2(width, 0.0F))) {
        set_param(id, on ? 0.0F : 1.0F);
    }
    ImGui::PopStyleColor(3);
    tooltip(label);
    ImGui::PopID();
    ImGui::EndGroup();
}

/// Space for the display below the controls: the rest of the window, limited by the asked size.
inline ImVec2 plot_size(ImVec2 requested, const Style& style) {
    ImGui::Dummy(ImVec2(0.0F, 2.0F * style.scale));
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float w = requested.x > 0.0F ? std::min(requested.x, avail.x) : avail.x;
    return {std::max(120.0F, w), std::max(80.0F * style.scale, avail.y)};
}

inline void text_centred(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col, const char* text) {
    const ImVec2 ts = ImGui::CalcTextSize(text);
    dl->AddText(ImVec2(std::floor(0.5F * (a.x + b.x - ts.x)), std::floor(0.5F * (a.y + b.y - ts.y))), col, text);
}

inline void text_right(ImDrawList* dl, float right, float y, ImU32 col, const char* text) {
    dl->AddText(ImVec2(std::floor(right - ImGui::CalcTextSize(text).x), std::floor(y)), col, text);
}

/// A boxed read-out next to the mouse, kept inside [a, b].
inline void readout(ImDrawList* dl, ImVec2 a, ImVec2 b, ImVec2 mouse, const char* text, float scale) {
    const ImVec2 ts = ImGui::CalcTextSize(text);
    const float pad = 6.0F * scale;
    float x = mouse.x + 14.0F * scale;
    if (x + ts.x + pad > b.x) {
        x = mouse.x - 14.0F * scale - ts.x;
    }
    x = std::max(a.x + pad, x);
    const float y = std::clamp(mouse.y - ts.y - 10.0F * scale, a.y + pad, std::max(a.y + pad, b.y - ts.y - pad));
    dl->AddRectFilled(ImVec2(x - pad, y - 3.0F), ImVec2(x + ts.x + pad, y + ts.y + 3.0F), IM_COL32(8, 9, 11, 232),
                      4.0F);
    dl->AddText(ImVec2(x, y), kText, text);
}

/// "-12.3", or "-inf" at and below the silence floor.
inline const char* db_text(float db, char* buf, std::size_t n) {
    if (db <= -119.0F) {
        std::snprintf(buf, n, "-inf");
    } else {
        std::snprintf(buf, n, "%.1f", static_cast<double>(db));
    }
    return buf;
}

inline const char* kWaiting = "Waiting for audio...";

inline float frame_dt() { return std::clamp(ImGui::GetIO().DeltaTime, 0.001F, 0.25F); }

} // namespace baccan::fx::widgets
