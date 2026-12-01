// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Editor of Baccan Meter: two peak / RMS bars with a dB scale, held peaks, maxima, true peak and
// an over light. Wide, short windows draw horizontal strips; others draw vertical bars.
#include "analyzer_widgets.hpp"

#include <array>
#include <cmath>

namespace baccan::fx {

namespace {

using namespace widgets;

constexpr float kTopDb = 3.0F;
ImU32 low_colour() { return hue(IM_COL32(56, 188, 160, 255)); }
ImU32 hot_colour() { return hue(IM_COL32(240, 120, 56, 255)); }

struct Zone {
    float from_db;
    ImU32 colour;
};
std::array<Zone, 4> zones() {
    return {{{-200.0F, low_colour()}, {-18.0F, kAmber()}, {-6.0F, hot_colour()}, {0.0F, kRed()}}};
}

float position_of(float db, float floor_db) {
    return std::clamp((db - floor_db) / (kTopDb - floor_db), 0.0F, 1.0F);
}

/// dB step of the scale so that labels `needed` pixels apart fit into `length` pixels.
float scale_step(float floor_db, float length, float needed) {
    for (const float step : {3.0F, 6.0F, 12.0F, 18.0F, 24.0F, 36.0F}) {
        if (step / (kTopDb - floor_db) * length >= needed) {
            return step;
        }
    }
    return 48.0F;
}

/// One channel bar: translucent peak level, solid RMS level, hold line. `horizontal` bars grow to
/// the right, vertical ones upwards.
void draw_bar(ImDrawList* dl, ImVec2 a, ImVec2 b, const MeterAnalyzer::Channel& ch, float floor_db, bool horizontal,
              float scale) {
    dl->AddRectFilled(a, b, kBg(), 3.0F * scale);
    const auto span = [&](float db_from, float db_to, ImVec2& p0, ImVec2& p1, float inset) {
        const float t0 = position_of(db_from, floor_db);
        const float t1 = position_of(db_to, floor_db);
        if (horizontal) {
            p0 = ImVec2(a.x + t0 * (b.x - a.x), a.y + inset);
            p1 = ImVec2(a.x + t1 * (b.x - a.x), b.y - inset);
        } else {
            p0 = ImVec2(a.x + inset, b.y - t1 * (b.y - a.y));
            p1 = ImVec2(b.x - inset, b.y - t0 * (b.y - a.y));
        }
        return t1 > t0;
    };
    const float thick = horizontal ? b.y - a.y : b.x - a.x;
    const std::array<Zone, 4> zone_list = zones();
    for (std::size_t z = 0; z < zone_list.size(); ++z) {
        const float from = std::max(floor_db, zone_list[z].from_db);
        const float next = z + 1 < zone_list.size() ? zone_list[z + 1].from_db : kTopDb;
        ImVec2 p0;
        ImVec2 p1;
        if (span(from, std::min(next, ch.peak_db), p0, p1, 1.0F)) {
            dl->AddRectFilled(p0, p1, with_alpha(zone_list[z].colour, 0.42F));
        }
        if (span(from, std::min(next, ch.rms_db), p0, p1, std::floor(thick * 0.18F))) {
            dl->AddRectFilled(p0, p1, zone_list[z].colour);
        }
    }
    if (ch.hold_db > floor_db) {
        const float t = position_of(ch.hold_db, floor_db);
        const ImU32 col = ch.hold_db >= 0.0F ? kRed() : kText();
        if (horizontal) {
            const float x = std::floor(a.x + t * (b.x - a.x));
            dl->AddRectFilled(ImVec2(x - 1.5F * scale, a.y), ImVec2(x + 0.5F * scale, b.y), col);
        } else {
            const float y = std::floor(b.y - t * (b.y - a.y));
            dl->AddRectFilled(ImVec2(a.x, y - 0.5F * scale), ImVec2(b.x, y + 1.5F * scale), col);
        }
    }
}

ImU32 peak_colour(float db) {
    if (db > 0.0F) {
        return kRed();
    }
    return db > -1.0F ? hot_colour() : kText();
}

/// The over light: red with the count once a sample reached full scale. Returns true when clicked.
bool over_light(ImDrawList* dl, ImVec2 a, ImVec2 b, std::uint64_t overs, int id, float scale) {
    ImGui::SetCursorScreenPos(a);
    ImGui::PushID(id);
    const bool clicked = ImGui::InvisibleButton("##over", ImVec2(std::max(1.0F, b.x - a.x), std::max(1.0F, b.y - a.y)));
    tooltip("Samples at or above full scale since the last reset (click to reset)");
    ImGui::PopID();
    dl->AddRectFilled(a, b, overs > 0 ? kRed() : kPanel(), 3.0F * scale);
    char text[24];
    if (overs == 0) {
        std::snprintf(text, sizeof(text), "OVER");
    } else if (overs < 1000) {
        std::snprintf(text, sizeof(text), "%llu", static_cast<unsigned long long>(overs));
    } else {
        std::snprintf(text, sizeof(text), "999+");
    }
    text_centred(dl, a, b, overs > 0 ? text_on(kRed()) : kLabel(), text);
    return clicked;
}

void horizontal_meters(ImDrawList* dl, ImVec2 origin, ImVec2 total, const MeterAnalyzer& an, float floor_db,
                       const BaccanMeter& dev, float scale) {
    const float line = ImGui::GetFontSize();
    const float label_w = line + 6.0F * scale;
    const float column_w = std::max(ImGui::CalcTextSize("-100.0").x + 10.0F * scale, 54.0F * scale);
    const float over_w = ImGui::CalcTextSize("OVER").x + 12.0F * scale;
    const float numbers_w = 3.0F * column_w + over_w + 8.0F * scale;
    const float bar_x0 = origin.x + label_w;
    const float bar_x1 = std::max(bar_x0 + 60.0F * scale, origin.x + total.x - numbers_w - 6.0F * scale);
    const float header_h = line + 4.0F * scale;
    const float scale_h = line + 4.0F * scale;
    const float bar_h = std::clamp((total.y - header_h - scale_h - 8.0F * scale) * 0.5F, 12.0F * scale, 64.0F * scale);
    const float block = header_h + 2.0F * bar_h + 4.0F * scale + scale_h;
    const float top = origin.y + std::max(0.0F, std::floor((total.y - block) * 0.5F));

    const std::array<const char*, 3> titles{"MAX PK", "MAX TP", "RMS"};
    for (std::size_t i = 0; i < titles.size(); ++i) {
        text_right(dl, bar_x1 + 6.0F * scale + static_cast<float>(i + 1) * column_w, top, kLabel(), titles[i]);
    }
    for (std::size_t c = 0; c < 2; ++c) {
        const MeterAnalyzer::Channel& ch = an.channel(c);
        const float y0 = top + header_h + static_cast<float>(c) * (bar_h + 4.0F * scale);
        const float y1 = y0 + bar_h;
        text_centred(dl, ImVec2(origin.x, y0), ImVec2(bar_x0 - 4.0F * scale, y1), kText(), c == 0 ? "L" : "R");
        draw_bar(dl, ImVec2(bar_x0, y0), ImVec2(bar_x1, y1), ch, floor_db, true, scale);
        const float ty = std::floor(0.5F * (y0 + y1 - line));
        char text[16];
        float right = bar_x1 + 6.0F * scale + column_w;
        text_right(dl, right, ty, peak_colour(ch.max_peak_db()), db_text(ch.max_peak_db(), text, sizeof(text)));
        right += column_w;
        text_right(dl, right, ty, peak_colour(ch.max_true_peak_db()),
                   db_text(ch.max_true_peak_db(), text, sizeof(text)));
        right += column_w;
        text_right(dl, right, ty, kText(), db_text(ch.rms_db, text, sizeof(text)));
        const float ox = right + 8.0F * scale;
        const float oh = std::min(bar_h, line + 6.0F * scale);
        const float oy = std::floor(0.5F * (y0 + y1 - oh));
        if (over_light(dl, ImVec2(ox, oy), ImVec2(ox + over_w, oy + oh), ch.overs, static_cast<int>(c), scale)) {
            dev.request_reset();
        }
    }
    // dB scale under the bars
    const float sy = top + header_h + 2.0F * bar_h + 4.0F * scale;
    const float step = scale_step(floor_db, bar_x1 - bar_x0, ImGui::CalcTextSize("-00").x + 10.0F * scale);
    for (float db = 0.0F; db >= floor_db; db -= step) {
        const float x = bar_x0 + position_of(db, floor_db) * (bar_x1 - bar_x0);
        dl->AddLine(ImVec2(x, top + header_h), ImVec2(x, sy), ink(28));
        char text[16];
        std::snprintf(text, sizeof(text), "%.0f", static_cast<double>(db));
        const float tw = ImGui::CalcTextSize(text).x;
        dl->AddText(ImVec2(std::clamp(x - tw * 0.5F, bar_x0, bar_x1 - tw), sy + 2.0F * scale), kLabel(), text);
    }
}

void vertical_meters(ImDrawList* dl, ImVec2 origin, ImVec2 total, const MeterAnalyzer& an, float floor_db,
                     const BaccanMeter& dev, float scale) {
    const float line = ImGui::GetFontSize();
    const float readout_h = 3.0F * (line + 2.0F * scale) + 4.0F * scale;
    const float over_h = line + 8.0F * scale;
    const float scale_w = ImGui::CalcTextSize("-00").x + 14.0F * scale;
    const float title_w = ImGui::CalcTextSize("MAX PK").x + 12.0F * scale;
    const float bar_w = std::clamp((total.x - title_w - scale_w) * 0.34F, 24.0F * scale, 96.0F * scale);
    const float block_w = 2.0F * bar_w + scale_w;
    const float x_left = origin.x + title_w + std::max(0.0F, std::floor((total.x - title_w - block_w) * 0.5F));
    const float y0 = origin.y + over_h + 4.0F * scale;
    const float y1 = std::max(y0 + 40.0F * scale, origin.y + total.y - line - readout_h - 6.0F * scale);
    const std::array<float, 2> x{x_left, x_left + bar_w + scale_w};

    // scale between the bars
    const float step = scale_step(floor_db, y1 - y0, line * 1.35F);
    for (float db = 0.0F; db >= floor_db; db -= step) {
        const float y = y1 - position_of(db, floor_db) * (y1 - y0);
        dl->AddLine(ImVec2(x[0] + bar_w + 1.0F, y), ImVec2(x[0] + bar_w + 4.0F * scale, y), kGridStrong());
        dl->AddLine(ImVec2(x[1] - 4.0F * scale, y), ImVec2(x[1] - 1.0F, y), kGridStrong());
        char text[16];
        std::snprintf(text, sizeof(text), "%.0f", static_cast<double>(db));
        text_centred(dl, ImVec2(x[0] + bar_w, std::min(y, y1 - 0.5F * line) - 0.5F * line),
                     ImVec2(x[1], std::min(y, y1 - 0.5F * line) + 0.5F * line), kLabel(), text);
    }
    const float ry = y1 + line + 8.0F * scale;
    const std::array<const char*, 3> titles{"MAX PK", "MAX TP", "RMS"};
    for (std::size_t i = 0; i < titles.size(); ++i) {
        text_right(dl, x[0] - 8.0F * scale, ry + static_cast<float>(i) * (line + 2.0F * scale), kLabel(), titles[i]);
    }
    for (std::size_t c = 0; c < 2; ++c) {
        const MeterAnalyzer::Channel& ch = an.channel(c);
        const ImVec2 a(x[c], y0);
        const ImVec2 b(x[c] + bar_w, y1);
        if (over_light(dl, ImVec2(a.x, origin.y), ImVec2(b.x, origin.y + over_h), ch.overs, static_cast<int>(c),
                       scale)) {
            dev.request_reset();
        }
        draw_bar(dl, a, b, ch, floor_db, false, scale);
        text_centred(dl, ImVec2(a.x, y1 + 2.0F * scale), ImVec2(b.x, y1 + 2.0F * scale + line), kText(),
                     c == 0 ? "L" : "R");
        const std::array<float, 3> values{ch.max_peak_db(), ch.max_true_peak_db(), ch.rms_db};
        for (std::size_t i = 0; i < values.size(); ++i) {
            const float ty = ry + static_cast<float>(i) * (line + 2.0F * scale);
            char text[16];
            text_centred(dl, ImVec2(a.x, ty), ImVec2(b.x, ty + line), i < 2 ? peak_colour(values[i]) : kText(),
                         db_text(values[i], text, sizeof(text)));
        }
    }
}

} // namespace

void draw_meter_editor(const BaccanMeter& dev, ImVec2 size, const ParamSetter& set_param) {
    const Style style = editor_style(size);
    const float scale = style.scale;
    {
        ControlRow row(style);
        param_slider(row, style, "RMS", BaccanMeter::RmsWindow, dev, set_param);
        param_slider(row, style, "Hold", BaccanMeter::PeakHold, dev, set_param);
        param_slider(row, style, "Fall", BaccanMeter::FallRate, dev, set_param);
        param_slider(row, style, "Range", BaccanMeter::Range, dev, set_param);
        row.next(button_width("Reset"));
        ImGui::BeginGroup();
        if (!style.compact) {
            control_label("HOLDS");
        }
        if (ImGui::Button("Reset")) {
            dev.request_reset(); // the readings only: nothing in the project changes
        }
        tooltip("Clear the held peaks, the maxima and the over counters");
        ImGui::EndGroup();
        if (dev.analyzer().dropped_frames() > 0) {
            row.next(ImGui::CalcTextSize("audio missed").x);
            ImGui::BeginGroup();
            if (!style.compact) {
                control_label(" ");
            }
            ImGui::AlignTextToFramePadding();
            ImGui::PushStyleColor(ImGuiCol_Text, kAmber());
            ImGui::TextUnformatted("audio missed");
            ImGui::PopStyleColor();
            tooltip("The application was blocked for about a second: the maxima may be too low. Reset starts a "
                    "new measurement.");
            ImGui::EndGroup();
        }
    }

    dev.update_analysis();
    const MeterAnalyzer& an = dev.analyzer();
    const float floor_db = BaccanMeter::floor_db_for(dev.get_param_normalized(BaccanMeter::Range));

    const ImVec2 total = plot_size(size, style);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pad = 8.0F * scale;
    const ImVec2 inner_origin(origin.x + pad, origin.y + pad);
    const ImVec2 inner(total.x - 2.0F * pad, total.y - 2.0F * pad);
    if (total.x > total.y * 1.9F) {
        horizontal_meters(dl, inner_origin, inner, an, floor_db, dev, scale);
    } else {
        vertical_meters(dl, inner_origin, inner, an, floor_db, dev, scale);
    }
    // reserve the area (the over lights are items inside it)
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(total);
}

} // namespace baccan::fx
