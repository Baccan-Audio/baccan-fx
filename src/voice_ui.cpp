// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Editor of Baccan Voice: the live spectrum with the filters drawn over it (the two cleaners move
// as they act), draggable handles for their frequencies and ranges, gain-reduction meters with a
// few seconds of history, a "Listen" switch for what is being removed, and one column of controls
// per stage.
#include "effect_plot.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

namespace baccan::fx {

namespace {

using plot::Plot;
using widgets::ControlRow;
using widgets::Style;
using V = BaccanVoice;

using Values = std::vector<std::pair<std::uint32_t, float>>;

// Section hues as drawn on a dark background; widgets::hue() adapts them to a light one.
constexpr ImU32 kDeEssColour = IM_COL32(245, 188, 80, 255);
constexpr ImU32 kPlosiveColour = IM_COL32(46, 196, 196, 255);
constexpr ImU32 kGateColour = IM_COL32(140, 150, 170, 255);
constexpr ImU32 kCompColour = IM_COL32(120, 160, 240, 255);
constexpr ImU32 kToneColour = IM_COL32(190, 140, 240, 255);
constexpr ImU32 kHighPassColour = IM_COL32(236, 110, 110, 255);

constexpr float kPlotTop = 15.0F;
constexpr float kPlotBottom = -39.0F;

enum Handle : int { kNoHandle = -1, kHp = 0, kPop, kMud, kPres, kAir, kEss, kHandles };
constexpr std::array<const char*, kHandles> kHandleLabels{"HP", "P", "M", "Pr", "A", "S"};
constexpr std::array<ImU32, kHandles> kHandleColours{kHighPassColour, kPlosiveColour, kToneColour,
                                                     kToneColour,     kToneColour,    kDeEssColour};

float value(const V& dev, std::uint32_t id) { return dev.get_param_normalized(id); }
bool is_on(const V& dev, std::uint32_t id) { return value(dev, id) >= 0.5F; }

std::uint32_t switch_of(int handle) {
    switch (handle) {
    case kHp: return V::HighPassOn;
    case kPop: return V::DeplosiveOn;
    case kEss: return V::DeEssOn;
    default: return V::ToneOn;
    }
}

/// Handles of the cleaners sit at their frequency and at minus their range.
ImVec2 handle_position(const V& dev, const Plot& p, int handle) {
    float hz = 1000.0F;
    float db = 0.0F;
    switch (handle) {
    case kHp:
        hz = V::high_pass_hz(value(dev, V::HighPassFreq));
        db = -3.0F;
        break;
    case kPop:
        hz = V::deplosive_hz(value(dev, V::DeplosiveFreq));
        db = -V::deplosive_range_db(value(dev, V::DeplosiveRange));
        break;
    case kMud:
        hz = V::kMudHz;
        db = V::mud_db(value(dev, V::Mud));
        break;
    case kPres:
        hz = V::presence_hz(value(dev, V::PresenceFreq));
        db = V::tone_db(value(dev, V::Presence));
        break;
    case kAir:
        hz = V::kAirHz;
        db = V::tone_db(value(dev, V::Air));
        break;
    default:
        hz = V::deess_hz(value(dev, V::DeEssFreq));
        db = -V::deess_range_db(value(dev, V::DeEssRange));
        break;
    }
    return {p.x(hz), std::clamp(p.y(db), p.a.y + 2.0F, p.b.y - 2.0F)};
}

int hit_handle(const V& dev, const Plot& p, ImVec2 mouse, float radius) {
    int best = kNoHandle;
    float best_d = (radius + 4.0F) * (radius + 4.0F);
    for (int h = 0; h < kHandles; ++h) {
        const float d = plot::distance_squared(mouse, handle_position(dev, p, h));
        if (d <= best_d) {
            best = h;
            best_d = d;
        }
    }
    return best;
}

/// The parameters a drag of `handle` to (`hz`, `db`) changes. Moving a handle switches its stage on.
Values handle_values(int handle, float hz, float db) {
    Values v{{switch_of(handle), 1.0F}};
    switch (handle) {
    case kHp: v.emplace_back(V::HighPassFreq, V::norm_high_pass_hz(hz)); break;
    case kPop:
        v.emplace_back(V::DeplosiveFreq, V::norm_deplosive_hz(hz));
        v.emplace_back(V::DeplosiveRange, V::norm_lin(-db, 0.0F, 36.0F));
        break;
    case kMud: v.emplace_back(V::Mud, V::norm_lin(db, -15.0F, 15.0F)); break;
    case kPres:
        v.emplace_back(V::PresenceFreq, V::norm_presence_hz(hz));
        v.emplace_back(V::Presence, V::norm_lin(db, -12.0F, 12.0F));
        break;
    case kAir: v.emplace_back(V::Air, V::norm_lin(db, -12.0F, 12.0F)); break;
    default:
        v.emplace_back(V::DeEssFreq, V::norm_deess_hz(hz));
        v.emplace_back(V::DeEssRange, V::norm_lin(-db, 0.0F, 24.0F));
        break;
    }
    return v;
}

void handle_description(const V& dev, int handle, char* text, std::size_t n) {
    const auto format = [&](std::uint32_t id, char* buf, std::size_t size) {
        dev.format_param(id, value(dev, id), buf, size);
    };
    char a[32] = "";
    char b[32] = "";
    switch (handle) {
    case kHp:
        format(V::HighPassFreq, a, sizeof(a));
        std::snprintf(text, n, "High-pass  %s", a);
        break;
    case kPop:
        format(V::DeplosiveFreq, a, sizeof(a));
        format(V::DeplosiveRange, b, sizeof(b));
        std::snprintf(text, n, "De-plosive  below %s  up to %s", a, b);
        break;
    case kMud:
        format(V::Mud, a, sizeof(a));
        std::snprintf(text, n, "Mud (300 Hz)  %s", a);
        break;
    case kPres:
        format(V::PresenceFreq, a, sizeof(a));
        format(V::Presence, b, sizeof(b));
        std::snprintf(text, n, "Presence  %s  %s", a, b);
        break;
    case kAir:
        format(V::Air, a, sizeof(a));
        std::snprintf(text, n, "Air (11 kHz)  %s", a);
        break;
    default:
        format(V::DeEssFreq, a, sizeof(a));
        format(V::DeEssRange, b, sizeof(b));
        std::snprintf(text, n, "De-esser  %s  up to %s", a, b);
        break;
    }
}

/// Largest value of a field over the newest `count` meter chunks.
template <typename Field> float recent(const V& dev, std::uint32_t count, Field field) {
    float v = 0.0F;
    for (std::uint32_t i = 0; i < count; ++i) {
        v = std::max(v, dev.meter_frame(i).*field);
    }
    return v;
}

void draw_plot(const V& dev, const Style& style, ImVec2 size, const ParamSetter& set_param,
               const ParamBatchSetter& set_many) {
    const float scale = style.scale;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float margin = plot::scale_margin(scale);
    const ImVec2 area(size.x - margin, size.y);
    const Plot p{origin, ImVec2(origin.x + area.x, origin.y + area.y), kPlotTop, kPlotBottom};
    ImGui::InvisibleButton("##voice_plot", area, ImGuiButtonFlags_MouseButtonLeft);
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    ImGuiStorage* store = ImGui::GetStateStorage();
    const float radius = 9.0F * scale;
    const ImGuiID drag_id = ImGui::GetID("##drag_handle");
    const int under_mouse = hovered ? hit_handle(dev, p, io.MousePos, radius) : kNoHandle;
    int dragging = store->GetInt(drag_id, kNoHandle);

    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && under_mouse != kNoHandle) {
        const std::uint32_t id = switch_of(under_mouse);
        set_param(id, is_on(dev, id) ? 0.0F : 1.0F);
        dragging = kNoHandle;
    } else if (ImGui::IsItemActivated()) {
        dragging = under_mouse;
        if (under_mouse != kNoHandle) {
            const ImVec2 at = handle_position(dev, p, under_mouse);
            store->SetFloat(ImGui::GetID("##grab_dx"), at.x - io.MousePos.x);
            store->SetFloat(ImGui::GetID("##grab_dy"), at.y - io.MousePos.y);
            store->SetFloat(ImGui::GetID("##grab_x"), io.MousePos.x);
            store->SetFloat(ImGui::GetID("##grab_y"), io.MousePos.y);
            store->SetBool(ImGui::GetID("##moved"), false);
        }
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        dragging = kNoHandle;
    }
    if (dragging != kNoHandle && ImGui::IsItemActive()) {
        const ImGuiID moved_id = ImGui::GetID("##moved");
        const float away = std::fabs(io.MousePos.x - store->GetFloat(ImGui::GetID("##grab_x"), 0.0F)) +
                           std::fabs(io.MousePos.y - store->GetFloat(ImGui::GetID("##grab_y"), 0.0F));
        if (store->GetBool(moved_id) || away > 2.0F) {
            store->SetBool(moved_id, true);
            if (io.MouseDelta.x != 0.0F || io.MouseDelta.y != 0.0F) {
                const float hz = p.hz(io.MousePos.x + store->GetFloat(ImGui::GetID("##grab_dx"), 0.0F));
                const float db = p.db(io.MousePos.y + store->GetFloat(ImGui::GetID("##grab_dy"), 0.0F));
                set_many(handle_values(dragging, hz, db), "Move Voice Handle", true);
            }
        }
    }
    store->SetInt(drag_id, dragging);

    // picture
    const double rate = dev.sample_rate();
    const float deess_now = recent(dev, 4, &V::Frame::deess_db);
    const float plosive_now = recent(dev, 4, &V::Frame::deplosive_db);
    dl->AddRectFilled(p.a, p.b, widgets::kBg(), 4.0F);
    dl->PushClipRect(p.a, p.b, true);
    (void)plot::spectrum(dl, p, dev.input_analyzer(), dev.input_tap(), rate,
                         widgets::hue(IM_COL32(110, 130, 165, 58)), widgets::hue(IM_COL32(130, 150, 185, 110)), scale);
    (void)plot::spectrum(dl, p, dev.output_analyzer(), dev.output_tap(), rate,
                         widgets::hue(IM_COL32(60, 190, 190, 22)), widgets::hue(IM_COL32(80, 214, 214, 165)), scale);
    dl->PushClipRect(p.a, ImVec2(p.b.x + margin, p.b.y), true); // within the window (it may scroll)
    plot::grid(dl, p, 6.0F, scale);
    dl->PopClipRect();

    // How far each cleaner may go (faint), the steady filters (grey) and what happens now (amber).
    const auto dashed = [&](const std::vector<ImVec2>& points, ImU32 colour) {
        for (std::size_t i = 0; i + 1 < points.size(); i += 3) {
            dl->AddLine(points[i], points[i + 1], colour, 1.0F * scale);
        }
    };
    if (is_on(dev, V::DeplosiveOn)) {
        const float range = V::deplosive_range_db(value(dev, V::DeplosiveRange));
        dashed(plot::curve(p, [&](double hz) { return dev.response_db(hz, rate, range, 0.0F); }, scale),
               widgets::with_alpha(widgets::hue(kPlosiveColour), 0.55F));
    }
    if (is_on(dev, V::DeEssOn)) {
        const float range = V::deess_range_db(value(dev, V::DeEssRange));
        dashed(plot::curve(p, [&](double hz) { return dev.response_db(hz, rate, 0.0F, range); }, scale),
               widgets::with_alpha(widgets::hue(kDeEssColour), 0.55F));
    }
    const auto steady = plot::curve(p, [&](double hz) { return dev.response_db(hz, rate, 0.0F, 0.0F); }, scale);
    const auto live =
        plot::curve(p, [&](double hz) { return dev.response_db(hz, rate, plosive_now, deess_now); }, scale);
    for (std::size_t i = 0; i + 1 < live.size() && i + 1 < steady.size(); ++i) { // what is being cut, shaded
        if (live[i].y - steady[i].y > 0.5F) {
            dl->AddQuadFilled(steady[i], steady[i + 1], live[i + 1], live[i],
                              widgets::with_alpha(widgets::kAmber(), 0.28F));
        }
    }
    dl->AddPolyline(steady.data(), static_cast<int>(steady.size()), widgets::ink(150), 1.2F * scale,
                    ImDrawFlags_None);
    dl->AddPolyline(live.data(), static_cast<int>(live.size()), widgets::kAmberHi(), 2.2F * scale, ImDrawFlags_None);
    dl->PopClipRect();

    const int highlighted = dragging != kNoHandle ? dragging : under_mouse;
    for (int h = 0; h < kHandles; ++h) {
        plot::node(dl, handle_position(dev, p, h), radius, widgets::hue(kHandleColours[static_cast<std::size_t>(h)]),
                   kHandleLabels[static_cast<std::size_t>(h)], is_on(dev, switch_of(h)), h == highlighted);
    }
    if (highlighted != kNoHandle) {
        char text[128];
        handle_description(dev, highlighted, text, sizeof(text));
        widgets::readout(dl, p.a, p.b, handle_position(dev, p, highlighted), text, scale);
    }
    const auto listen = V::step3(value(dev, V::Listen));
    if (listen != 0U) {
        const char* banner = listen == 1U ? "LISTENING TO THE REMOVED SIBILANCE" : "LISTENING TO THE REMOVED PLOSIVES";
        const ImVec2 ts = ImGui::CalcTextSize(banner);
        const float x = std::max(p.a.x + 4.0F, 0.5F * (p.a.x + p.b.x - ts.x));
        const ImU32 banner_fill = widgets::hue(IM_COL32(190, 60, 50, 235));
        dl->AddRectFilled(ImVec2(x - 8.0F, p.a.y + 6.0F), ImVec2(x + ts.x + 8.0F, p.a.y + 10.0F + ts.y),
                          banner_fill, 4.0F);
        dl->AddText(ImVec2(x, p.a.y + 8.0F), widgets::text_on(banner_fill), banner);
    }
    ImGui::SameLine(0.0F, 0.0F);
    ImGui::Dummy(ImVec2(margin, area.y)); // the gain scale
}

/// Four gain-reduction meters (they grow downwards) with the largest value of the last second.
void draw_meters(const V& dev, const Style& style, ImVec2 size) {
    const float scale = style.scale;
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const ImVec2 b(a.x + size.x, a.y + size.y);
    ImGui::Dummy(size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, widgets::kBg(), 4.0F);
    struct Meter {
        const char* name;
        float V::Frame::* field;
        std::uint32_t enabled;
        ImU32 colour;
    };
    const std::array<Meter, 4> meters{{{"S", &V::Frame::deess_db, V::DeEssOn, widgets::hue(kDeEssColour)},
                                       {"P", &V::Frame::deplosive_db, V::DeplosiveOn, widgets::hue(kPlosiveColour)},
                                       {"Gate", &V::Frame::gate_db, V::GateOn, widgets::hue(kGateColour)},
                                       {"Comp", &V::Frame::comp_db, V::CompOn, widgets::hue(kCompColour)}}};
    const float font = ImGui::GetFontSize();
    const float column = size.x / static_cast<float>(meters.size());
    const float top = a.y + font * 1.5F;
    const float bottom = b.y - font * 1.5F;
    constexpr float kFull = 24.0F; // dB of reduction at the bottom of a meter
    for (std::size_t i = 0; i < meters.size(); ++i) {
        const Meter& m = meters[i];
        const float x0 = a.x + column * static_cast<float>(i);
        const bool on = is_on(dev, m.enabled);
        widgets::text_centred(dl, ImVec2(x0, a.y), ImVec2(x0 + column, a.y + font * 1.5F),
                              on ? m.colour : widgets::kLabel(), m.name);
        const float left = x0 + column * 0.3F;
        const float right = x0 + column * 0.7F;
        dl->AddRectFilled(ImVec2(left, top), ImVec2(right, bottom), widgets::kPanel(), 2.0F);
        const float now = recent(dev, 3, m.field);
        const float hold = recent(dev, 200, m.field);
        const auto y = [&](float db) { return top + std::clamp(db / kFull, 0.0F, 1.0F) * (bottom - top); };
        if (now > 0.05F) {
            dl->AddRectFilled(ImVec2(left, top), ImVec2(right, y(now)), m.colour, 2.0F);
        }
        if (hold > 0.05F) {
            dl->AddLine(ImVec2(left - 2.0F * scale, y(hold)), ImVec2(right + 2.0F * scale, y(hold)),
                        widgets::ink(230), 2.0F * scale);
        }
        char text[16];
        std::snprintf(text, sizeof(text), hold > 0.05F ? "-%.0f" : "0", static_cast<double>(hold));
        widgets::text_centred(dl, ImVec2(x0, bottom), ImVec2(x0 + column, b.y), widgets::kText(), text);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Gain reduction in dB: de-esser, de-plosive, gate, compressor.\n"
                          "The line is the largest value of the last second.");
    }
}

/// The last few seconds: input level (grey, from below) and the two cleaners (from above).
void draw_history(const V& dev, const Style& style, ImVec2 size) {
    const float scale = style.scale;
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const ImVec2 b(a.x + size.x, a.y + size.y);
    ImGui::Dummy(size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, widgets::kBg(), 4.0F);
    dl->PushClipRect(a, b, true);
    constexpr std::uint32_t kChunks = 800; // 4 s
    const float step = size.x / static_cast<float>(kChunks);
    const std::uint32_t per_column = std::max(1U, static_cast<std::uint32_t>(std::ceil(1.5F / std::max(0.01F, step))));
    const std::uint32_t written = dev.meter_chunks();
    // Columns are aligned to chunk numbers, so that they do not flicker while scrolling.
    const std::uint32_t offset = written % per_column;
    for (std::uint32_t end = 0; end < kChunks; end += per_column) {
        V::Frame f;
        for (std::uint32_t i = 0; i < per_column; ++i) {
            const V::Frame c = dev.meter_frame(end + offset + i);
            f.deess_db = std::max(f.deess_db, c.deess_db);
            f.deplosive_db = std::max(f.deplosive_db, c.deplosive_db);
            f.in_peak = std::max(f.in_peak, c.in_peak);
        }
        const float x1 = b.x - step * static_cast<float>(end + offset);
        const float x0 = x1 - step * static_cast<float>(per_column);
        if (x1 < a.x) {
            break;
        }
        const float level = std::clamp((amplitude_db(f.in_peak) + 60.0F) / 60.0F, 0.0F, 1.0F);
        if (level > 0.0F) {
            dl->AddRectFilled(ImVec2(x0, b.y - level * size.y), ImVec2(x1, b.y),
                              widgets::hue(IM_COL32(110, 130, 165, 70)));
        }
        if (f.deplosive_db > 0.1F) {
            dl->AddRectFilled(ImVec2(x0, a.y), ImVec2(x1, a.y + std::min(1.0F, f.deplosive_db / 30.0F) * size.y),
                              widgets::with_alpha(widgets::hue(kPlosiveColour), 0.75F));
        }
        if (f.deess_db > 0.1F) {
            dl->AddRectFilled(ImVec2(x0, a.y), ImVec2(x1, a.y + std::min(1.0F, f.deess_db / 30.0F) * size.y),
                              widgets::with_alpha(widgets::hue(kDeEssColour), 0.75F));
        }
    }
    dl->PopClipRect();
    const char* legend = "last 4 s:  input   de-esser   de-plosive";
    if (ImGui::CalcTextSize(legend).x + 20.0F * scale < size.x) {
        ImVec2 at(a.x + 8.0F * scale, b.y - ImGui::GetFontSize() - 2.0F * scale);
        const auto word = [&](const char* text, ImU32 colour) {
            dl->AddText(at, colour, text);
            at.x += ImGui::CalcTextSize(text).x;
        };
        word("last 4 s:  ", widgets::kLabel());
        word("input   ", widgets::hue(IM_COL32(150, 170, 205, 255)));
        word("de-esser   ", widgets::hue(kDeEssColour));
        word("de-plosive", widgets::hue(kPlosiveColour));
    }
}

/// A slider for a column of controls: the name and the value are written inside it.
void stacked_slider(const V& dev, const char* label, std::uint32_t id, float width, const ParamSetter& set_param,
                    bool enabled) {
    Style inside;
    inside.scale = std::max(0.5F, ImGui::GetStyle().FontScaleDpi);
    inside.compact = true;
    float v = dev.get_param_normalized(id);
    char shown[48];
    dev.format_param(id, v, shown, sizeof(shown));
    ImGui::PushID(static_cast<int>(id));
    ImGui::BeginDisabled(!enabled);
    ImGui::SetNextItemWidth(width);
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, IM_COL32(0, 0, 0, 0));
    if (ImGui::SliderFloat("##v", &v, 0.0F, 1.0F, "")) {
        set_param(id, v);
    }
    ImGui::PopStyleColor(2);
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 b = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float to = a.x + std::clamp(v, 0.0F, 1.0F) * (b.x - a.x);
    dl->AddRectFilled(ImVec2(a.x, b.y - 2.0F * inside.scale), ImVec2(to, b.y),
                      ImGui::GetColorU32(widgets::kAmber()));
    const ImVec2 ls = ImGui::CalcTextSize(label);
    const ImVec2 vs = ImGui::CalcTextSize(shown);
    const float y = std::floor(a.y + (b.y - a.y - ls.y) * 0.5F);
    dl->PushClipRect(a, b, true);
    if (ls.x + vs.x + 14.0F * inside.scale <= b.x - a.x) {
        dl->AddText(ImVec2(a.x + 5.0F * inside.scale, y), ImGui::GetColorU32(widgets::kLabel()), label);
        widgets::text_right(dl, b.x - 5.0F * inside.scale, y, ImGui::GetColorU32(widgets::kText()), shown);
    } else {
        widgets::text_centred(dl, a, b, ImGui::GetColorU32(widgets::kText()), shown);
    }
    dl->PopClipRect();
    if (enabled && (ImGui::IsItemClicked(ImGuiMouseButton_Right) ||
                    (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)))) {
        set_param(id, dev.param_info(id).default_normalized);
    }
    widgets::tooltip(dev.param_info(id).name);
    ImGui::EndDisabled();
    ImGui::PopID();
}

struct Control {
    const char* label;
    std::uint32_t id;
};

/// One column per stage; the columns wrap to further rows in narrow windows.
void draw_modules(const V& dev, const Style& style, const ParamSetter& set_param) {
    const float scale = style.scale;
    const float gap = 8.0F * scale;
    const float available = ImGui::GetContentRegionAvail().x;
    constexpr int kModules = 7;
    int per_row = std::clamp(static_cast<int>((available + gap) / (128.0F * scale + gap)), 1, kModules);
    if (per_row >= 4 && per_row < kModules) {
        per_row = 4; // 4 + 3 reads better than 6 + 1
    }
    const float width = std::floor((available - gap * static_cast<float>(per_row - 1)) / static_cast<float>(per_row));
    int index = 0;
    const auto module = [&](const char* title, int switch_id, ImU32 section_hue,
                            std::initializer_list<Control> controls, bool with_mode) {
        const ImU32 colour = widgets::hue(section_hue);
        if (index % per_row != 0) {
            ImGui::SameLine(0.0F, gap);
        }
        ++index;
        ImGui::PushID(title);
        ImGui::BeginGroup();
        bool on = true;
        if (switch_id >= 0) {
            const auto id = static_cast<std::uint32_t>(switch_id);
            on = is_on(dev, id);
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  on ? widgets::with_alpha(colour, 0.85F) : widgets::palette().button);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, widgets::with_alpha(colour, on ? 1.0F : 0.35F));
            const ImU32 on_text = widgets::themed(IM_COL32(12, 12, 14, 255), widgets::text_on(colour));
            ImGui::PushStyleColor(ImGuiCol_Text, on ? on_text : widgets::kText());
            if (ImGui::Button(title, ImVec2(width, 0.0F))) {
                set_param(id, on ? 0.0F : 1.0F);
            }
            ImGui::PopStyleColor(3);
            widgets::tooltip(on ? "On: click to bypass this stage" : "Off: click to switch this stage on");
        } else {
            const ImVec2 a = ImGui::GetCursorScreenPos();
            ImGui::Dummy(ImVec2(width, ImGui::GetFrameHeight()));
            widgets::text_centred(ImGui::GetWindowDrawList(), a,
                                  ImVec2(a.x + width, a.y + ImGui::GetFrameHeight()), widgets::kLabel(), title);
        }
        for (const Control& c : controls) {
            stacked_slider(dev, c.label, c.id, width, set_param, on);
        }
        if (with_mode) {
            static constexpr std::array<const char*, 3> kModes{"Shelf", "Bell", "Wide"};
            const auto current = V::step3(value(dev, V::DeEssMode));
            ImGui::BeginDisabled(!on);
            const float each = std::floor((width - 4.0F) / 3.0F);
            for (std::uint32_t m = 0; m < kModes.size(); ++m) {
                if (m > 0) {
                    ImGui::SameLine(0.0F, 2.0F);
                }
                ImGui::PushID(static_cast<int>(m));
                const ImU32 fill = widgets::with_alpha(widgets::kAmber(), 0.9F);
                ImGui::PushStyleColor(ImGuiCol_Button, m == current ? fill : widgets::palette().button);
                ImGui::PushStyleColor(ImGuiCol_Text, m == current ? widgets::text_on(fill) : widgets::kText());
                if (ImGui::Button(kModes[m], ImVec2(each, 0.0F))) {
                    set_param(V::DeEssMode, static_cast<float>(m) * 0.5F);
                }
                ImGui::PopStyleColor(2);
                widgets::tooltip("De-ess mode: high shelf, bell around the frequency, or the whole signal");
                ImGui::PopID();
            }
            ImGui::EndDisabled();
        }
        ImGui::EndGroup();
        ImGui::PopID();
    };
    module("De-esser", V::DeEssOn, kDeEssColour,
           {{"Freq", V::DeEssFreq}, {"Thresh", V::DeEssThreshold}, {"Range", V::DeEssRange}}, true);
    module("De-plosive", V::DeplosiveOn, kPlosiveColour,
           {{"Sens", V::DeplosiveSensitivity}, {"Freq", V::DeplosiveFreq}, {"Range", V::DeplosiveRange}}, false);
    module("High-pass", V::HighPassOn, kHighPassColour, {{"Freq", V::HighPassFreq}}, false);
    module("Gate", V::GateOn, kGateColour,
           {{"Thresh", V::GateThreshold}, {"Range", V::GateRange}, {"Release", V::GateRelease}}, false);
    module("Compressor", V::CompOn, kCompColour,
           {{"Thresh", V::CompThreshold},
            {"Ratio", V::CompRatio},
            {"Attack", V::CompAttack},
            {"Release", V::CompRelease},
            {"Makeup", V::CompMakeup}},
           false);
    module("Tone EQ", V::ToneOn, kToneColour,
           {{"Mud", V::Mud}, {"Presence", V::Presence}, {"Pres. freq", V::PresenceFreq}, {"Air", V::Air}}, false);
    module("Output", -1, kGateColour, {{"Gain", V::OutputGain}}, false);
}

} // namespace

void draw_voice_editor(const BaccanVoice& dev, ImVec2 size, const ParamSetter& set_param,
                       const ParamBatchSetter& set_many) {
    const Style style = widgets::editor_style(size);
    const float scale = style.scale;
    ImGuiStorage* store = ImGui::GetStateStorage();

    ControlRow top(style);
    plot::preset_menu(top, style, dev, set_many);
    widgets::segmented(top, style, "Listen to what is removed", BaccanVoice::Listen, dev,
                       {"Off", "Sibilance", "Plosives"}, set_param);

    // Top: plot and meters. Middle: history (when there is room). Bottom: the stages, which scroll
    // in small windows.
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float spacing = ImGui::GetStyle().ItemSpacing.y;
    const float height = size.y > 0.0F ? std::min(size.y, avail.y) : avail.y;
    const ImGuiID needed_id = ImGui::GetID("##modules_height");
    const float needed = store->GetFloat(needed_id, 6.0F * ImGui::GetFrameHeightWithSpacing());
    const float modules = std::min(needed, std::max(ImGui::GetFrameHeightWithSpacing() * 2.0F, height * 0.48F));
    const bool history = height - modules > 260.0F * scale;
    const float history_height = history ? 56.0F * scale : 0.0F;
    const float plot_height =
        std::max(70.0F * scale, height - modules - spacing - (history ? history_height + spacing : 0.0F));
    const bool meters = avail.x > 460.0F * scale;
    const float meter_width = meters ? std::min(190.0F * scale, avail.x * 0.28F) : 0.0F;
    const float plot_width = std::max(120.0F, avail.x - (meters ? meter_width + spacing : 0.0F));
    draw_plot(dev, style, ImVec2(plot_width, plot_height), set_param, set_many);
    if (meters) {
        ImGui::SameLine(0.0F, spacing);
        draw_meters(dev, style, ImVec2(meter_width, plot_height));
    }
    if (history) {
        draw_history(dev, style, ImVec2(std::max(120.0F, avail.x), history_height));
    }
    if (ImGui::BeginChild("##voice_modules", ImVec2(0.0F, std::max(1.0F, ImGui::GetContentRegionAvail().y)),
                          ImGuiChildFlags_None)) {
        const float start = ImGui::GetCursorPosY();
        draw_modules(dev, style, set_param);
        store->SetFloat(needed_id, ImGui::GetCursorPosY() - start);
    }
    ImGui::EndChild();
}

} // namespace baccan::fx
