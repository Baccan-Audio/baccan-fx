// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Editor of Baccan Equalizer: the response curve over the live spectrum, one node per band (drag:
// frequency and gain, wheel: Q, double-click: switch a band on or off, right-click: shape) and the
// controls of the selected band. The round nodes 1..6 are the parametric bands, the diamonds the
// original high-pass and 3-band section.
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

using Values = std::vector<std::pair<std::uint32_t, float>>;

/// Nodes 0..5 are the parametric bands, the others the original section.
enum Node : int { kNone = -1, kHighPassNode = 6, kLowNode = 7, kMidNode = 8, kHighNode = 9, kNodes = 10 };

constexpr std::array<ImU32, BaccanEq3::kBands> kBandColours{
    IM_COL32(236, 96, 96, 255),  IM_COL32(245, 160, 60, 255), IM_COL32(226, 210, 74, 255),
    IM_COL32(92, 200, 120, 255), IM_COL32(80, 170, 240, 255), IM_COL32(178, 128, 240, 255)};
/// A band's colour, adapted to the background.
ImU32 band_colour(int band) { return widgets::hue(kBandColours[static_cast<std::size_t>(band)]); }
/// The original section's neutral colour: near-white on a dark background, the label colour on a light one.
ImU32 classic_colour() { return widgets::themed(IM_COL32(205, 210, 220, 255), widgets::kLabel()); }
constexpr std::array<const char*, 4> kClassicLabels{"HP", "L", "M", "H"};
constexpr std::array<const char*, 4> kClassicNames{"High-pass", "Low", "Mid", "High"};
constexpr float kLowNodeHz = 70.0F;   ///< the Low and High gains have a fixed shape: where their
constexpr float kHighNodeHz = 9000.0F; ///< handles sit

std::uint32_t id_of(int band, BaccanEq3::BandField field) {
    return BaccanEq3::band_param(static_cast<std::uint32_t>(band), field);
}

ImVec2 node_position(const Plot& p, const BaccanEq3::Settings& s, int node) {
    if (node < static_cast<int>(BaccanEq3::kBands)) {
        const BaccanEq3::Band& band = s.bands[static_cast<std::size_t>(node)];
        const float db = BaccanEq3::shape_has_gain(band.shape) ? band.gain_db : 0.0F;
        return {p.x(band.hz), std::clamp(p.y(db), p.a.y, p.b.y)};
    }
    float hz = kLowNodeHz;
    float db = s.low_db;
    if (node == kHighPassNode) {
        hz = BaccanEq3::legacy_high_pass_active(s.high_pass_norm)
                 ? BaccanEq3::legacy_high_pass_hz(s.high_pass_norm)
                 : plot::kFmin;
        db = 0.0F;
    } else if (node == kMidNode) {
        hz = s.mid_hz;
        db = s.mid_db;
    } else if (node == kHighNode) {
        hz = kHighNodeHz;
        db = s.high_db;
    }
    // Keep a handle at the left edge fully visible.
    return {std::max(p.x(hz), p.a.x + 11.0F), std::clamp(p.y(db), p.a.y, p.b.y)};
}

/// The node under the mouse: switched-on bands first, then the original section, then the others.
int hit_node(const Plot& p, const BaccanEq3::Settings& s, ImVec2 mouse, float radius) {
    const float reach = (radius + 4.0F) * (radius + 4.0F);
    int best = kNone;
    float best_score = 0.0F;
    for (int n = 0; n < kNodes; ++n) {
        const float d = plot::distance_squared(mouse, node_position(p, s, n));
        if (d > reach) {
            continue;
        }
        const bool is_band = n < static_cast<int>(BaccanEq3::kBands);
        const float rank = is_band ? (s.bands[static_cast<std::size_t>(n)].on ? 0.0F : 2.0F) : 1.0F;
        const float score = rank * 1e6F + d;
        if (best == kNone || score < best_score) {
            best = n;
            best_score = score;
        }
    }
    return best;
}

void reset_band(const BaccanEq3& dev, int band, const ParamBatchSetter& set_many) {
    Values values;
    for (const auto field : {BaccanEq3::BandType, BaccanEq3::BandFreq, BaccanEq3::BandGain, BaccanEq3::BandQ}) {
        const std::uint32_t id = id_of(band, field);
        values.emplace_back(id, dev.param_info(id).default_normalized);
    }
    set_many(values, "Reset EQ Band", false);
}

/// Switches the first free band on where the mouse is; returns it, or kNone when all are in use.
int add_band(const BaccanEq3::Settings& s, const Plot& p, ImVec2 mouse, const ParamBatchSetter& set_many) {
    for (int b = 0; b < static_cast<int>(BaccanEq3::kBands); ++b) {
        if (s.bands[static_cast<std::size_t>(b)].on) {
            continue;
        }
        const float hz = p.hz(mouse.x);
        const BaccanEq3::BandShape shape = hz < 40.0F      ? BaccanEq3::BandShape::LowCut
                                           : hz > 14000.0F ? BaccanEq3::BandShape::HighCut
                                                           : BaccanEq3::BandShape::Bell;
        const float db = BaccanEq3::shape_has_gain(shape) ? p.db(mouse.y) : 0.0F;
        const Values values{{id_of(b, BaccanEq3::BandOn), 1.0F},
                            {id_of(b, BaccanEq3::BandType), BaccanEq3::norm_band_shape(shape)},
                            {id_of(b, BaccanEq3::BandFreq), BaccanEq3::norm_band_hz(hz)},
                            {id_of(b, BaccanEq3::BandGain), BaccanEq3::norm_band_gain_db(db)},
                            {id_of(b, BaccanEq3::BandQ), BaccanEq3::norm_band_q(0.7071F)}};
        set_many(values, "Add EQ Band", false);
        return b;
    }
    return kNone;
}

void node_description(const BaccanEq3& dev, const BaccanEq3::Settings& s, int node, char* text, std::size_t n) {
    if (node < static_cast<int>(BaccanEq3::kBands)) {
        const BaccanEq3::Band& band = s.bands[static_cast<std::size_t>(node)];
        char freq[24];
        plot::frequency_text(band.hz, freq, sizeof(freq));
        char gain[24] = "";
        if (BaccanEq3::shape_has_gain(band.shape)) {
            std::snprintf(gain, sizeof(gain), "  %+.1f dB", static_cast<double>(band.gain_db));
        }
        std::snprintf(text, n, "Band %d  %s  %s%s  Q %.2f%s", node + 1, BaccanEq3::shape_name(band.shape), freq, gain,
                      static_cast<double>(band.q), band.on ? "" : "  (off)");
        return;
    }
    char value[48];
    switch (node) {
    case kHighPassNode:
        if (BaccanEq3::legacy_high_pass_active(s.high_pass_norm)) {
            dev.format_param(BaccanEq3::HighPass, dev.get_param_normalized(BaccanEq3::HighPass), value, sizeof(value));
        } else {
            std::snprintf(value, sizeof(value), "off");
        }
        std::snprintf(text, n, "High-pass (6 dB/oct)  %s", value);
        break;
    case kLowNode: std::snprintf(text, n, "Low  below 160 Hz  %+.1f dB", static_cast<double>(s.low_db)); break;
    case kMidNode:
        std::snprintf(text, n, "Mid  %.0f Hz  %+.1f dB", static_cast<double>(s.mid_hz), static_cast<double>(s.mid_db));
        break;
    default: std::snprintf(text, n, "High  %+.1f dB", static_cast<double>(s.high_db)); break;
    }
}

/// Mouse position and parameter values when a node was grabbed: drags are relative to them, so that
/// holding Shift can slow them down and a node does not jump to the mouse.
struct Grab {
    float x = 0.0F;
    float y = 0.0F;
};

void drag_node(const BaccanEq3& dev, const Plot& p, int node, ImVec2 delta, const ParamBatchSetter& set_many) {
    ImGuiStorage* store = ImGui::GetStateStorage();
    const float from_x = store->GetFloat(ImGui::GetID("##grab_node_x"), 0.0F);
    const float from_y = store->GetFloat(ImGui::GetID("##grab_node_y"), 0.0F);
    const float hz = p.hz(from_x + delta.x);
    const float db = p.db(from_y + delta.y);
    if (node < static_cast<int>(BaccanEq3::kBands)) {
        const BaccanEq3::BandShape shape =
            BaccanEq3::band_shape(dev.get_param_normalized(id_of(node, BaccanEq3::BandType)));
        Values values{{id_of(node, BaccanEq3::BandOn), 1.0F},
                      {id_of(node, BaccanEq3::BandFreq), BaccanEq3::norm_band_hz(hz)}};
        if (BaccanEq3::shape_has_gain(shape)) {
            values.emplace_back(id_of(node, BaccanEq3::BandGain), BaccanEq3::norm_band_gain_db(db));
        }
        set_many(values, "Move EQ Band", true);
        return;
    }
    Values values;
    switch (node) {
    case kHighPassNode:
        values.emplace_back(BaccanEq3::HighPass, hz <= 21.0F ? 0.0F : BaccanEq3::norm_legacy_high_pass_hz(hz));
        break;
    case kLowNode: values.emplace_back(BaccanEq3::LowGainDb, BaccanEq3::norm_legacy_gain_db(db)); break;
    case kMidNode:
        values.emplace_back(BaccanEq3::MidFreq, BaccanEq3::norm_legacy_mid_hz(hz));
        values.emplace_back(BaccanEq3::MidGainDb, BaccanEq3::norm_legacy_gain_db(db));
        break;
    default: values.emplace_back(BaccanEq3::HighGainDb, BaccanEq3::norm_legacy_gain_db(db)); break;
    }
    set_many(values, "Move EQ Band", true);
}

void draw_plot(const BaccanEq3& dev, const Style& style, ImVec2 size, int analyzer, float range_db, int& selected,
               const ParamSetter& set_param, const ParamBatchSetter& set_many) {
    const float scale = style.scale;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float margin = plot::scale_margin(scale);
    const ImVec2 area(size.x - margin, size.y);
    Plot p{origin, ImVec2(origin.x + area.x, origin.y + area.y), range_db, -range_db};
    ImGui::InvisibleButton("##eq_plot", area, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const float radius = 9.0F * scale;
    BaccanEq3::Settings s = dev.settings();
    ImGuiStorage* store = ImGui::GetStateStorage();
    const ImGuiID drag_id = ImGui::GetID("##drag_node");
    const ImGuiID menu_id = ImGui::GetID("##menu_node");
    const int under_mouse = hovered ? hit_node(p, s, io.MousePos, radius) : kNone;
    int dragging = store->GetInt(drag_id, kNone);

    // ---- gestures ---------------------------------------------------------------------------
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        if (under_mouse >= 0 && under_mouse < static_cast<int>(BaccanEq3::kBands)) {
            const bool on = s.bands[static_cast<std::size_t>(under_mouse)].on;
            set_param(id_of(under_mouse, BaccanEq3::BandOn), on ? 0.0F : 1.0F);
            selected = under_mouse;
        } else if (under_mouse >= static_cast<int>(BaccanEq3::kBands)) {
            const std::uint32_t id = under_mouse == kHighPassNode ? BaccanEq3::HighPass
                                     : under_mouse == kLowNode    ? BaccanEq3::LowGainDb
                                     : under_mouse == kMidNode    ? BaccanEq3::MidGainDb
                                                                  : BaccanEq3::HighGainDb;
            set_param(id, dev.param_info(id).default_normalized);
        } else {
            const int added = add_band(s, p, io.MousePos, set_many);
            if (added != kNone) {
                selected = added;
            }
        }
        dragging = kNone;
    } else if (ImGui::IsItemActivated() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        dragging = under_mouse;
        if (under_mouse != kNone) {
            selected = under_mouse;
            const ImVec2 at = node_position(p, s, under_mouse);
            store->SetFloat(ImGui::GetID("##grab_node_x"), at.x);
            store->SetFloat(ImGui::GetID("##grab_node_y"), at.y);
            store->SetFloat(ImGui::GetID("##grab_x"), io.MousePos.x);
            store->SetFloat(ImGui::GetID("##grab_y"), io.MousePos.y);
            store->SetBool(ImGui::GetID("##moved"), false);
        }
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        dragging = kNone;
    }
    if (dragging != kNone && ImGui::IsItemActive()) {
        ImVec2 delta(io.MousePos.x - store->GetFloat(ImGui::GetID("##grab_x"), 0.0F),
                     io.MousePos.y - store->GetFloat(ImGui::GetID("##grab_y"), 0.0F));
        const ImGuiID moved_id = ImGui::GetID("##moved");
        // A click that moves less than 2 px only selects.
        if (store->GetBool(moved_id) || std::fabs(delta.x) + std::fabs(delta.y) > 2.0F) {
            store->SetBool(moved_id, true);
            if (io.KeyShift) {
                delta = ImVec2(delta.x * 0.2F, delta.y * 0.2F);
            }
            if (io.MouseDelta.x != 0.0F || io.MouseDelta.y != 0.0F) {
                drag_node(dev, p, dragging, delta, set_many);
            }
        }
    }
    store->SetInt(drag_id, dragging);

    // Wheel: Q of the node under the mouse, or of the selected band.
    if (hovered) {
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        int target = under_mouse != kNone ? under_mouse : selected;
        if (io.MouseWheel != 0.0F && target >= 0 && target < static_cast<int>(BaccanEq3::kBands) &&
            (under_mouse != kNone || s.bands[static_cast<std::size_t>(target)].on)) {
            const std::uint32_t id = id_of(target, BaccanEq3::BandQ);
            const float step = io.KeyShift ? 0.008F : 0.04F;
            set_param(id, std::clamp(dev.get_param_normalized(id) + io.MouseWheel * step, 0.0F, 1.0F));
            selected = target;
        }
    }
    // Routed to the focused window, like the other panels: hovering the curve while a clip is
    // selected in the Timeline must not act on both.
    if ((ImGui::Shortcut(ImGuiKey_Delete) || ImGui::Shortcut(ImGuiKey_Backspace)) && selected >= 0 &&
        selected < static_cast<int>(BaccanEq3::kBands) && s.bands[static_cast<std::size_t>(selected)].on) {
        set_param(id_of(selected, BaccanEq3::BandOn), 0.0F);
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && under_mouse >= 0 &&
        under_mouse < static_cast<int>(BaccanEq3::kBands)) {
        selected = under_mouse;
        store->SetInt(menu_id, under_mouse);
        ImGui::OpenPopup("##band_menu");
    }
    if (ImGui::BeginPopup("##band_menu")) {
        const int band = std::clamp(store->GetInt(menu_id, 0), 0, static_cast<int>(BaccanEq3::kBands) - 1);
        const bool on = s.bands[static_cast<std::size_t>(band)].on;
        ImGui::TextDisabled("Band %d", band + 1);
        ImGui::Separator();
        for (std::uint32_t i = 0; i < BaccanEq3::kShapes; ++i) {
            const auto shape = static_cast<BaccanEq3::BandShape>(i);
            if (ImGui::MenuItem(BaccanEq3::shape_name(shape), nullptr,
                                s.bands[static_cast<std::size_t>(band)].shape == shape)) {
                const Values values{{id_of(band, BaccanEq3::BandOn), 1.0F},
                                    {id_of(band, BaccanEq3::BandType), BaccanEq3::norm_band_shape(shape)}};
                set_many(values, "Change EQ Band Shape", false);
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem(on ? "Switch band off" : "Switch band on")) {
            set_param(id_of(band, BaccanEq3::BandOn), on ? 0.0F : 1.0F);
        }
        if (ImGui::MenuItem("Reset band")) {
            reset_band(dev, band, set_many);
        }
        ImGui::EndPopup();
    }

    // ---- picture ----------------------------------------------------------------------------
    s = dev.settings(); // as just edited
    const double rate = dev.sample_rate();
    dl->AddRectFilled(p.a, p.b, widgets::kBg(), 4.0F);
    dl->PushClipRect(p.a, p.b, true);
    if (analyzer == 1 || analyzer == 3) {
        (void)plot::spectrum(dl, p, dev.input_analyzer(), dev.input_tap(), rate,
                             widgets::hue(IM_COL32(110, 130, 165, 62)), widgets::hue(IM_COL32(130, 150, 185, 110)),
                             scale);
    }
    if (analyzer == 2 || analyzer == 3) {
        (void)plot::spectrum(dl, p, dev.output_analyzer(), dev.output_tap(), rate,
                             widgets::hue(analyzer == 2 ? IM_COL32(60, 190, 190, 62) : IM_COL32(60, 190, 190, 24)),
                             widgets::hue(IM_COL32(80, 214, 214, 170)), scale);
    }
    dl->PushClipRect(p.a, ImVec2(p.b.x + margin, p.b.y), true); // within the window (it may scroll)
    plot::grid(dl, p, 3.0F, scale);
    dl->PopClipRect();
    for (int b = 0; b < static_cast<int>(BaccanEq3::kBands); ++b) {
        const BaccanEq3::Band& band = s.bands[static_cast<std::size_t>(b)];
        if (!band.on) {
            continue;
        }
        const auto points = plot::curve(
            p, [&](double hz) { return 20.0 * std::log10(std::abs(BaccanEq3::band_response(band, hz, rate)) + 1e-12); },
            scale);
        const ImU32 colour = band_colour(b);
        plot::fill_to_zero(dl, p, points, widgets::with_alpha(colour, b == selected ? 0.30F : 0.14F));
        dl->AddPolyline(points.data(), static_cast<int>(points.size()), widgets::with_alpha(colour, 0.65F), 1.0F * scale,
                        ImDrawFlags_None);
    }
    const auto total = plot::curve(p, [&](double hz) { return BaccanEq3::response_db(s, hz, rate); }, scale);
    dl->AddPolyline(total.data(), static_cast<int>(total.size()), widgets::kAmberHi(), 2.2F * scale, ImDrawFlags_None);
    dl->PopClipRect();

    const int highlighted = dragging != kNone ? dragging : under_mouse;
    for (int n = kNodes - 1; n >= 0; --n) {
        const ImVec2 at = node_position(p, s, n);
        if (n < static_cast<int>(BaccanEq3::kBands)) {
            const char label[2] = {static_cast<char>('1' + n), '\0'};
            plot::node(dl, at, radius, band_colour(n), label,
                       s.bands[static_cast<std::size_t>(n)].on, n == highlighted || n == selected);
        } else {
            const float r = radius * 1.15F;
            const std::array<ImVec2, 4> diamond{ImVec2(at.x, at.y - r), ImVec2(at.x + r, at.y), ImVec2(at.x, at.y + r),
                                                ImVec2(at.x - r, at.y)};
            dl->AddConvexPolyFilled(diamond.data(), 4, widgets::with_alpha(widgets::kPanel(), 225.0F / 255.0F));
            dl->AddPolyline(diamond.data(), 4,
                            n == highlighted || n == selected ? widgets::ink(220)
                                                              : widgets::with_alpha(classic_colour(), 0.6F),
                            1.4F * scale, ImDrawFlags_Closed);
            const char* label = kClassicLabels[static_cast<std::size_t>(n - kHighPassNode)];
            const float small = ImGui::GetFontSize() * 0.75F;
            const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(small, FLT_MAX, 0.0F, label);
            dl->AddText(ImGui::GetFont(), small, ImVec2(at.x - ts.x * 0.5F, at.y - ts.y * 0.5F), classic_colour(),
                        label);
        }
    }

    if (highlighted != kNone) {
        char text[160];
        node_description(dev, s, highlighted, text, sizeof(text));
        widgets::readout(dl, p.a, p.b, node_position(p, s, highlighted), text, scale);
    } else if (hovered) {
        char freq[24];
        char text[64];
        plot::frequency_text(p.hz(io.MousePos.x), freq, sizeof(freq));
        std::snprintf(text, sizeof(text), "%s   %+.1f dB", freq,
                      BaccanEq3::response_db(s, static_cast<double>(p.hz(io.MousePos.x)), rate));
        widgets::readout(dl, p.a, p.b, io.MousePos, text, scale);
    }
    const char* hint = "Double-click: add band   Drag: frequency / gain   Wheel: Q   Right-click: shape";
    if (ImGui::CalcTextSize(hint).x + 90.0F * scale < p.w() && p.h() > 200.0F * scale) {
        dl->AddText(ImVec2(p.a.x + 8.0F * scale, p.a.y + 6.0F * scale), widgets::with_alpha(widgets::kLabel(), 0.75F),
                    hint);
    }
}

/// The buttons that select a node, and the controls of the selected one.
void draw_controls(const BaccanEq3& dev, const Style& style, int& selected, const ParamSetter& set_param) {
    const float scale = style.scale;
    ControlRow chips(style);
    for (int n = 0; n < kNodes; ++n) {
        const bool is_band = n < static_cast<int>(BaccanEq3::kBands);
        char text[16];
        if (is_band) {
            std::snprintf(text, sizeof(text), "%d##chip%d", n + 1, n);
        } else {
            std::snprintf(text, sizeof(text), "%s##chip%d", kClassicNames[static_cast<std::size_t>(n - 6)], n);
        }
        const float width = std::max(30.0F * scale, widgets::button_width(text));
        chips.next(width);
        const bool on = is_band && dev.get_param_normalized(id_of(n, BaccanEq3::BandOn)) >= 0.5F;
        const ImU32 colour = is_band ? band_colour(n) : classic_colour();
        ImGui::PushStyleColor(ImGuiCol_Button, on ? widgets::with_alpha(colour, 0.85F) : widgets::palette().button);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, widgets::with_alpha(colour, on ? 1.0F : 0.35F));
        const ImU32 on_text = widgets::themed(IM_COL32(12, 12, 14, 255), widgets::text_on(colour));
        ImGui::PushStyleColor(ImGuiCol_Text, on ? on_text : widgets::kText());
        if (ImGui::Button(text, ImVec2(width, 0.0F))) {
            selected = n;
        }
        ImGui::PopStyleColor(3);
        if (is_band && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            set_param(id_of(n, BaccanEq3::BandOn), on ? 0.0F : 1.0F);
        }
        if (n == selected) {
            ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                                widgets::ink(210), ImGui::GetStyle().FrameRounding,
                                                1.5F * scale);
        }
        widgets::tooltip(is_band ? "Select band (double-click: on / off)" : "Original tone section");
    }

    ControlRow row(style);
    if (selected < static_cast<int>(BaccanEq3::kBands)) {
        const std::uint32_t type_id = id_of(selected, BaccanEq3::BandType);
        const BaccanEq3::BandShape shape = BaccanEq3::band_shape(dev.get_param_normalized(type_id));
        widgets::toggle(row, style, "Band", "Off", "On", id_of(selected, BaccanEq3::BandOn), dev, set_param);
        const float combo = 130.0F * scale;
        row.next(combo);
        ImGui::BeginGroup();
        if (!style.compact) {
            widgets::control_label("Shape");
        }
        ImGui::SetNextItemWidth(combo);
        ImGui::PushID(static_cast<int>(type_id));
        if (ImGui::BeginCombo("##shape", BaccanEq3::shape_name(shape))) {
            for (std::uint32_t i = 0; i < BaccanEq3::kShapes; ++i) {
                const auto option = static_cast<BaccanEq3::BandShape>(i);
                if (ImGui::Selectable(BaccanEq3::shape_name(option), option == shape)) {
                    set_param(type_id, BaccanEq3::norm_band_shape(option));
                }
            }
            ImGui::EndCombo();
        }
        ImGui::PopID();
        ImGui::EndGroup();
        widgets::param_slider(row, style, "Frequency", id_of(selected, BaccanEq3::BandFreq), dev, set_param);
        widgets::param_slider(row, style, "Gain", id_of(selected, BaccanEq3::BandGain), dev, set_param,
                              BaccanEq3::shape_has_gain(shape));
        widgets::param_slider(row, style, "Q", id_of(selected, BaccanEq3::BandQ), dev, set_param);
    } else if (selected == kHighPassNode) {
        widgets::param_slider(row, style, "High-pass", BaccanEq3::HighPass, dev, set_param);
    } else if (selected == kLowNode) {
        widgets::param_slider(row, style, "Low gain", BaccanEq3::LowGainDb, dev, set_param);
    } else if (selected == kMidNode) {
        widgets::param_slider(row, style, "Mid frequency", BaccanEq3::MidFreq, dev, set_param);
        widgets::param_slider(row, style, "Mid gain", BaccanEq3::MidGainDb, dev, set_param);
    } else {
        widgets::param_slider(row, style, "High gain", BaccanEq3::HighGainDb, dev, set_param);
    }
    widgets::param_slider(row, style, "Drive", BaccanEq3::Drive, dev, set_param);
    widgets::param_slider(row, style, "Output", BaccanEq3::OutputGainDb, dev, set_param);
}

} // namespace

void draw_eq_editor(const BaccanEq3& dev, ImVec2 size, const ParamSetter& set_param, const ParamBatchSetter& set_many) {
    const Style style = widgets::editor_style(size);
    const float scale = style.scale;
    ImGuiStorage* store = ImGui::GetStateStorage();
    const ImGuiID analyzer_id = ImGui::GetID("##analyzer");
    const ImGuiID range_id = ImGui::GetID("##range");
    const ImGuiID selected_id = ImGui::GetID("##selected");
    int analyzer = store->GetInt(analyzer_id, 3);
    int range = store->GetInt(range_id, 1);
    int selected = std::clamp(store->GetInt(selected_id, 2), 0, static_cast<int>(kNodes) - 1);

    ControlRow top(style);
    plot::preset_menu(top, style, dev, set_many);
    (void)plot::view_choice(top, style, "Analyzer", {"Off", "In", "Out", "Both"}, analyzer);
    (void)plot::view_choice(top, style, "Range (dB)", {"6", "12", "18", "30"}, range);
    constexpr std::array<float, 4> kRanges{6.0F, 12.0F, 18.0F, 30.0F};

    // The controls keep their height; the plot takes the rest. In a very small window the controls
    // scroll.
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float spacing = ImGui::GetStyle().ItemSpacing.y;
    const float height = size.y > 0.0F ? std::min(size.y, avail.y) : avail.y;
    const ImGuiID needed_id = ImGui::GetID("##controls_height");
    const float guess = (style.compact ? 2.0F : 3.2F) * ImGui::GetFrameHeightWithSpacing();
    const float needed = store->GetFloat(needed_id, guess);
    const float controls = std::min(needed, std::max(ImGui::GetFrameHeightWithSpacing(), height * 0.45F));
    const ImVec2 plot_size(std::max(120.0F, avail.x), std::max(80.0F * scale, height - controls - spacing));
    draw_plot(dev, style, plot_size, analyzer, kRanges[static_cast<std::size_t>(std::clamp(range, 0, 3))], selected,
              set_param, set_many);

    if (ImGui::BeginChild("##eq_controls", ImVec2(0.0F, std::max(1.0F, ImGui::GetContentRegionAvail().y)),
                          ImGuiChildFlags_None)) {
        const float start = ImGui::GetCursorPosY();
        draw_controls(dev, style, selected, set_param);
        store->SetFloat(needed_id, ImGui::GetCursorPosY() - start);
    }
    ImGui::EndChild();

    store->SetInt(analyzer_id, analyzer);
    store->SetInt(range_id, range);
    store->SetInt(selected_id, selected);
}

} // namespace baccan::fx
