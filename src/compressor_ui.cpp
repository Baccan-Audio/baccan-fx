// SPDX-License-Identifier: GPL-3.0-or-later
//
// Editor of the Baccan Bus Compressor: what it does, at a glance. A scrolling history of the input
// and output levels with the gain reduction hanging from the top (the compressor's and the soft
// limiter's told apart), the transfer curve with the live operating point and draggable threshold
// and ratio, meters with peak hold and the deepest reduction, and the output's peaks and loudness.
// Cards reflow from three columns to two and one with the width they are given.
#include "analyzer_widgets.hpp"
#include "baccan_fx/fx_suite_dsp.hpp"

#include <array>
#include <cmath>
#include <cstdio>

namespace baccan::fx {

using namespace widgets;
using Comp = BaccanCompressor;

namespace {

constexpr float kHistorySeconds = 5.0F;
constexpr float kLevelTopDb = 6.0F;    ///< history and meters: top of the level scale
constexpr float kLevelFloorDb = -54.0F; ///< bottom of the level scale
constexpr float kCurveMinDb = -60.0F;  ///< transfer curve axes
constexpr float kCurveMaxDb = 6.0F;
constexpr float kReductionRangeDb = 24.0F; ///< reduction meters

ImU32 col_input() { return ink(46); }
ImU32 col_output() { return kAmber(); }
ImU32 col_comp() { return kRed(); }
ImU32 col_limiter() { return hue(IM_COL32(176, 120, 236, 255)); }
ImU32 col_key() { return kTeal(); }

struct Params {
    float thresh_db;
    float ratio;
    float attack_ms;
    float release_ms;
    float makeup_db;
    bool limiter;
    float mix;
};

Params params_of(const Comp& dev) {
    return {Comp::threshold_db_for(dev.get_param_normalized(Comp::ThresholdDb)),
            Comp::ratio_for(dev.get_param_normalized(Comp::Ratio)),
            Comp::attack_ms_for(dev.get_param_normalized(Comp::AttackMs)),
            Comp::release_ms_for(dev.get_param_normalized(Comp::ReleaseMs)),
            Comp::makeup_db_for(dev.get_param_normalized(Comp::MakeupDb)),
            dev.get_param_normalized(Comp::SoftLimiter) >= 0.5F,
            dev.get_param_normalized(Comp::Mix)};
}

float lin_db(float lin) { return lin > 1e-6F ? 20.0F * std::log10(lin) : -120.0F; }

/// A card: a framed region with a small caption; the content goes in [content_min, content_max].
struct Card {
    ImVec2 min;
    ImVec2 max;
    ImVec2 content_min;
    ImVec2 content_max;
};

Card card(ImDrawList* dl, ImVec2 min, ImVec2 size, const char* caption, float scale) {
    Card c{min, ImVec2(min.x + size.x, min.y + size.y), {}, {}};
    dl->AddRectFilled(c.min, c.max, kBg(), 6.0F * scale);
    dl->AddRect(c.min, c.max, ink(22), 6.0F * scale);
    const float pad = 8.0F * scale;
    // caption in small capitals, clipped to the card
    ImGui::PushClipRect(c.min, c.max, true);
    dl->AddText(nullptr, ImGui::GetFontSize() * 0.78F, ImVec2(c.min.x + pad, c.min.y + 5.0F * scale), kLabel(),
                caption);
    ImGui::PopClipRect();
    const float cap_h = ImGui::GetFontSize() * 0.78F + 9.0F * scale;
    c.content_min = ImVec2(c.min.x + pad, c.min.y + cap_h);
    c.content_max = ImVec2(c.max.x - pad, c.max.y - pad);
    return c;
}

/// A small legend swatch and its text, right-aligned on a card's caption row; returns the new right edge.
float legend(ImDrawList* dl, float right, float y, ImU32 col, const char* text, float scale, float left_limit) {
    const float fs = ImGui::GetFontSize() * 0.78F;
    const float tw = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0.0F, text).x;
    const float w = tw + 12.0F * scale;
    if (right - w < left_limit) {
        return right; // no room: leave it out (the tooltip of the card says it)
    }
    const float x = right - w;
    dl->AddRectFilled(ImVec2(x, y + fs * 0.3F), ImVec2(x + 8.0F * scale, y + fs * 0.3F + 6.0F * scale), col,
                      2.0F * scale);
    dl->AddText(nullptr, fs, ImVec2(x + 11.0F * scale, y), kLabel(), text);
    return x - 8.0F * scale;
}

// ---- History ---------------------------------------------------------------------------------

std::array<DynamicsSlice, DynamicsTelemetry::kReadable> g_slices{};

void draw_history(ImDrawList* dl, const Card& c, const Comp& dev, const Params& p, float scale) {
    const ImVec2 a = c.content_min;
    const ImVec2 b = c.content_max;
    const float w = b.x - a.x;
    const float h = b.y - a.y;
    if (w < 20.0F || h < 20.0F) {
        return;
    }
    {
        const float fs = ImGui::GetFontSize() * 0.78F;
        const float cap_w = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0.0F, "HISTORY").x;
        float right = c.max.x - 8.0F * scale;
        const float y = c.min.y + 5.0F * scale;
        const float limit = c.min.x + 16.0F * scale + cap_w;
        right = legend(dl, right, y, col_limiter(), "soft limit", scale, limit);
        right = legend(dl, right, y, col_comp(), "comp GR", scale, limit);
        right = legend(dl, right, y, col_output(), "out", scale, limit);
        right = legend(dl, right, y, col_input(), "in", scale, limit);
        if (dev.telemetry().written() > 0 && dev.analyzer().readings().keyed) {
            (void)legend(dl, right, y, col_key(), "key", scale, limit);
        }
    }
    // Two lanes that never cover each other: the gain reduction on top (its own 0..-24 dB scale,
    // hanging down), the levels under it (input as a grey area, output as an amber line, the
    // sidechain key as a teal line, the threshold dashed). The dB scales sit in a gutter at the right.
    const float fs_small = ImGui::GetFontSize() * 0.78F;
    const float gutter = ImGui::GetFont()->CalcTextSizeA(fs_small, FLT_MAX, 0.0F, "-48").x + 6.0F * scale;
    const float pw = std::max(10.0F, w - gutter);
    const float gr_h = std::clamp(h * 0.3F, 22.0F * scale, 70.0F * scale);
    const float lane_gap = 5.0F * scale;
    const ImVec2 ga = a;                                    // reduction lane
    const ImVec2 gb(a.x + pw, a.y + gr_h);
    const ImVec2 la(a.x, gb.y + lane_gap);                  // level lane
    const ImVec2 lb(a.x + pw, b.y);
    const float lh = std::max(10.0F, lb.y - la.y);
    const auto y_of = [&](float db) {
        return la.y + std::clamp((kLevelTopDb - db) / (kLevelTopDb - kLevelFloorDb), 0.0F, 1.0F) * lh;
    };
    const auto gr_y = [&](float db) { return ga.y + std::clamp(-db / kReductionRangeDb, 0.0F, 1.0F) * gr_h; };
    dl->AddRectFilled(ga, gb, kPanel(), 3.0F * scale);
    dl->AddRectFilled(la, lb, kPanel(), 3.0F * scale);
    const auto scale_label = [&](float y, const char* t, ImU32 col) {
        dl->AddText(nullptr, fs_small, ImVec2(a.x + pw + 4.0F * scale, std::floor(y - fs_small * 0.5F)), col, t);
    };
    for (const float g : {0.0F, -12.0F, -24.0F, -36.0F, -48.0F}) {
        const float y = std::floor(y_of(g)) + 0.5F;
        dl->AddLine(ImVec2(la.x, y), ImVec2(lb.x, y), g == 0.0F ? kGridStrong() : kGrid());
        char t[8];
        std::snprintf(t, sizeof t, "%.0f", static_cast<double>(g));
        scale_label(y, t, kLabel());
    }
    for (const float g : {-6.0F, -12.0F, -24.0F}) {
        const float y = std::floor(gr_y(g)) + 0.5F;
        if (y < gb.y - 2.0F) {
            dl->AddLine(ImVec2(ga.x, y), ImVec2(gb.x, y), kGrid());
        }
        if (g != -6.0F || gr_h > 40.0F * scale) {
            char t[8];
            std::snprintf(t, sizeof t, "%.0f", static_cast<double>(g));
            scale_label(std::min(y, gb.y - fs_small * 0.5F), t, with_alpha(col_comp(), 0.9F));
        }
    }
    scale_label(ga.y + fs_small * 0.5F, "GR", col_comp());

    const double slice_s = dev.telemetry().slice_seconds();
    const auto wanted = std::min<std::size_t>(g_slices.size(),
                                              static_cast<std::size_t>(kHistorySeconds / slice_s));
    const std::size_t n = dev.telemetry().read_latest(g_slices.data(), wanted);
    constexpr int kMaxCols = 4096;
    const int cols = std::clamp(static_cast<int>(pw), 1, kMaxCols);
    const double per_col = static_cast<double>(wanted) / static_cast<double>(cols);
    static std::array<ImVec2, kMaxCols> out_pts;
    static std::array<ImVec2, kMaxCols> key_pts;
    int n_out = 0;
    int n_key = 0;
    bool keyed_any = false;
    ImGui::PushClipRect(a, ImVec2(a.x + pw, b.y), true);
    // Newest at the right; columns before the first slice stay empty. Each column takes the peak of
    // its slices, so a short transient still shows.
    for (int col = 0; col < cols; ++col) {
        const auto from_end_hi = static_cast<std::size_t>(std::floor(static_cast<double>(cols - col) * per_col));
        const auto from_end_lo = static_cast<std::size_t>(std::floor(static_cast<double>(cols - col - 1) * per_col));
        if (from_end_lo >= n) {
            continue;
        }
        const std::size_t first = n - std::min(n, from_end_hi);
        const std::size_t last = n - from_end_lo; // exclusive
        DynamicsSlice m;
        m.gain_db = 0.0F;
        float lim = 0.0F;
        bool keyed = false;
        for (std::size_t i = first; i < std::max(last, first + 1) && i < n; ++i) {
            const DynamicsSlice& sl = g_slices[i];
            m.input_peak = std::max(m.input_peak, sl.input_peak);
            m.output_peak = std::max(m.output_peak, sl.output_peak);
            m.detector_peak = std::max(m.detector_peak, sl.detector_peak);
            m.gain_db = std::min(m.gain_db, sl.gain_db);
            lim = std::min(lim, sl.limiter_db());
            keyed = keyed || (sl.flags & DynamicsSlice::kKeyed) != 0U;
        }
        keyed_any = keyed_any || keyed;
        const float x0 = a.x + static_cast<float>(col);
        const float x1 = x0 + 1.0F;
        dl->AddRectFilled(ImVec2(x0, y_of(lin_db(m.input_peak))), ImVec2(x1, lb.y), col_input());
        out_pts[static_cast<std::size_t>(n_out++)] = ImVec2(x0 + 0.5F, y_of(lin_db(m.output_peak)));
        if (keyed) {
            key_pts[static_cast<std::size_t>(n_key++)] = ImVec2(x0 + 0.5F, y_of(lin_db(m.detector_peak)));
        }
        // the reduction lane: the compressor's from the top, the soft limiter's under it
        const float comp_bottom = gr_y(m.gain_db);
        if (comp_bottom > ga.y + 0.25F) {
            dl->AddRectFilled(ImVec2(x0, ga.y), ImVec2(x1, comp_bottom), with_alpha(col_comp(), 0.85F));
        }
        const float lim_bottom = gr_y(m.gain_db + lim);
        if (lim_bottom > comp_bottom + 0.25F) {
            dl->AddRectFilled(ImVec2(x0, comp_bottom), ImVec2(x1, lim_bottom), with_alpha(col_limiter(), 0.9F));
        }
    }
    // threshold, then the key and the output as continuous lines over the input area
    {
        const float y = std::floor(y_of(p.thresh_db)) + 0.5F;
        for (float x = la.x; x < lb.x; x += 8.0F * scale) {
            dl->AddLine(ImVec2(x, y), ImVec2(std::min(lb.x, x + 4.0F * scale), y), with_alpha(kText(), 0.6F));
        }
    }
    if (n_key > 1) {
        dl->AddPolyline(key_pts.data(), n_key, with_alpha(col_key(), 0.95F), 1.4F * scale, ImDrawFlags_None);
    }
    if (n_out > 1) {
        dl->AddPolyline(out_pts.data(), n_out, col_output(), 1.8F * scale, ImDrawFlags_None);
    }
    if (n == 0) {
        text_centred(dl, la, lb, kLabel(), kWaiting);
    }
    if (dev.analyzer().readings().bypassed) {
        dl->AddRectFilled(a, ImVec2(a.x + pw, b.y), with_alpha(kBg(), 0.7F));
        text_centred(dl, a, ImVec2(a.x + pw, b.y), kText(), "Bypassed: the audio passes untouched");
    }
    ImGui::PopClipRect();
    // the threshold's value beside its line, in the gutter (over the level scale)
    {
        char t[16];
        std::snprintf(t, sizeof t, "%.0f", static_cast<double>(p.thresh_db));
        const float y = y_of(p.thresh_db);
        const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs_small, FLT_MAX, 0.0F, t);
        const ImVec2 at(a.x + pw + 2.0F * scale, std::floor(y - ts.y * 0.5F));
        dl->AddRectFilled(ImVec2(at.x, at.y - 1.0F), ImVec2(b.x, at.y + ts.y + 1.0F), kText(), 2.0F * scale);
        dl->AddText(nullptr, fs_small, ImVec2(at.x + 2.0F * scale, at.y), kBg(), t);
    }
    ImGui::SetCursorScreenPos(a);
    ImGui::InvisibleButton("##history", ImVec2(w, h));
    tooltip(keyed_any ? "The last five seconds, newest at the right. Top lane: gain reduction (red: the compressor, "
                        "violet: the soft limiter). Bottom lane: input level (grey area), output level (amber line), "
                        "the sidechain key the detector follows (teal line) and the threshold (dashed, its value "
                        "highlighted at the right)."
                      : "The last five seconds, newest at the right. Top lane: gain reduction (red: the compressor, "
                        "violet: the soft limiter). Bottom lane: input level (grey area), output level (amber line) "
                        "and the threshold (dashed, its value highlighted at the right).");
}

// ---- Transfer curve --------------------------------------------------------------------------

struct CurveDrag {
    ImGuiID id = 0;
    int what = 0; ///< 1 threshold, 2 ratio
};
CurveDrag g_drag;

void draw_transfer(ImDrawList* dl, const Card& c, const Params& p,
                   const DynamicsAnalyzer::Readings& r, const ParamSetter& set_param, float scale) {
    const ImVec2 area_a = c.content_min;
    const ImVec2 area_b = c.content_max;
    const float side = std::min(area_b.x - area_a.x, area_b.y - area_a.y);
    if (side < 40.0F) {
        return;
    }
    const ImVec2 a(area_a.x + std::floor((area_b.x - area_a.x - side) * 0.5F), area_a.y);
    const ImVec2 b(a.x + side, a.y + side);
    const auto x_of = [&](float db) { return a.x + (db - kCurveMinDb) / (kCurveMaxDb - kCurveMinDb) * side; };
    const auto y_of = [&](float db) {
        return b.y - std::clamp((db - kCurveMinDb) / (kCurveMaxDb - kCurveMinDb), -0.05F, 1.05F) * side;
    };
    const auto db_of_x = [&](float x) { return kCurveMinDb + (x - a.x) / side * (kCurveMaxDb - kCurveMinDb); };
    const auto db_of_y = [&](float y) { return kCurveMinDb + (b.y - y) / side * (kCurveMaxDb - kCurveMinDb); };

    ImGui::PushClipRect(a, b, true);
    dl->AddRectFilled(a, b, kPanel(), 4.0F * scale);
    for (const float g : {-48.0F, -36.0F, -24.0F, -12.0F, 0.0F}) {
        const float x = std::floor(x_of(g)) + 0.5F;
        const float y = std::floor(y_of(g)) + 0.5F;
        const ImU32 gc = g == 0.0F ? kGridStrong() : kGrid();
        dl->AddLine(ImVec2(x, a.y), ImVec2(x, b.y), gc);
        dl->AddLine(ImVec2(a.x, y), ImVec2(b.x, y), gc);
    }
    dl->AddLine(ImVec2(x_of(kCurveMinDb), y_of(kCurveMinDb)), ImVec2(x_of(kCurveMaxDb), y_of(kCurveMaxDb)), ink(40));

    // the compressor alone (no makeup, no limiter, no mix): dashed
    constexpr int kSteps = 96;
    std::array<ImVec2, kSteps + 1> pts{};
    for (int i = 0; i <= kSteps; ++i) {
        const float in = kCurveMinDb + (kCurveMaxDb - kCurveMinDb) * static_cast<float>(i) / kSteps;
        pts[static_cast<std::size_t>(i)] =
            ImVec2(x_of(in), y_of(Comp::wet_level_db(in, p.thresh_db, p.ratio, 0.0F, false)));
    }
    for (int i = 0; i < kSteps; i += 2) {
        dl->AddLine(pts[static_cast<std::size_t>(i)], pts[static_cast<std::size_t>(i + 1)], ink(110), 1.2F * scale);
    }
    // what leaves the processor: makeup, soft limiter and parallel mix included
    for (int i = 0; i <= kSteps; ++i) {
        const float in = kCurveMinDb + (kCurveMaxDb - kCurveMinDb) * static_cast<float>(i) / kSteps;
        pts[static_cast<std::size_t>(i)] =
            ImVec2(x_of(in), y_of(Comp::output_level_db(in, p.thresh_db, p.ratio, p.makeup_db, p.limiter, p.mix)));
    }
    dl->AddPolyline(pts.data(), kSteps + 1, col_output(), 2.2F * scale, ImDrawFlags_None);

    // live operating point: the detector's envelope (the key's, with a sidechain)
    const bool live = r.slices > 0 && r.envelope_db > kCurveMinDb;
    if (live) {
        const float env = std::min(r.envelope_db, kCurveMaxDb);
        const ImVec2 pt(x_of(env), y_of(Comp::output_level_db(env, p.thresh_db, p.ratio, p.makeup_db, p.limiter,
                                                               p.mix)));
        const ImU32 dot = r.keyed ? col_key() : kText();
        dl->AddLine(ImVec2(pt.x, b.y), ImVec2(pt.x, pt.y), with_alpha(dot, 0.35F), 1.0F);
        dl->AddCircleFilled(pt, 5.5F * scale, with_alpha(dot, 0.25F));
        dl->AddCircleFilled(pt, 3.5F * scale, dot);
    }
    ImGui::PopClipRect();

    // threshold handle on the knee, ratio handle on the line above it
    const ImVec2 knee(x_of(p.thresh_db), y_of(Comp::wet_level_db(p.thresh_db, p.thresh_db, p.ratio, 0.0F, false)));
    const float ratio_x_db = std::min(kCurveMaxDb, p.thresh_db + std::max(6.0F, (kCurveMaxDb - p.thresh_db) * 0.6F));
    const ImVec2 rh(x_of(ratio_x_db), y_of(Comp::wet_level_db(ratio_x_db, p.thresh_db, p.ratio, 0.0F, false)));
    ImGui::SetCursorScreenPos(a);
    ImGui::InvisibleButton("##transfer", ImVec2(side, side));
    const ImGuiID id = ImGui::GetItemID();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const float grab = 9.0F * scale;
    const auto near = [&](ImVec2 q) { return std::hypot(mouse.x - q.x, mouse.y - q.y) <= grab; };
    if (ImGui::IsItemActivated()) {
        g_drag.id = id;
        g_drag.what = near(rh) ? 2 : (near(knee) ? 1 : 0);
    }
    if (ImGui::IsItemActive() && g_drag.id == id) {
        if (g_drag.what == 0) {
            // a press away from the handles changes nothing
        } else if (g_drag.what == 1) {
            const float db = std::clamp(db_of_x(mouse.x), -48.0F, 0.0F);
            set_param(Comp::ThresholdDb, Comp::threshold_normalized(db));
        } else {
            const float in = std::max(db_of_x(mouse.x), p.thresh_db + 1.0F);
            const float out = std::min(db_of_y(mouse.y), in);
            const float slope = std::clamp((out - p.thresh_db) / (in - p.thresh_db), 1.0F / 20.0F, 1.0F);
            set_param(Comp::Ratio, Comp::ratio_normalized(1.0F / slope));
        }
    } else if (g_drag.id == id && !ImGui::IsItemActive()) {
        g_drag = {};
    }
    const bool hot_knee = ImGui::IsItemHovered() && near(knee);
    const bool hot_ratio = ImGui::IsItemHovered() && near(rh);
    const bool drag_knee = ImGui::IsItemActive() && g_drag.what == 1;
    const bool drag_ratio = ImGui::IsItemActive() && g_drag.what == 2;
    dl->AddCircleFilled(knee, (hot_knee || drag_knee ? 6.5F : 5.0F) * scale, kAmberHi());
    dl->AddCircle(knee, (hot_knee || drag_knee ? 6.5F : 5.0F) * scale, kBg(), 0, 1.5F * scale);
    dl->AddCircleFilled(rh, (hot_ratio || drag_ratio ? 6.0F : 4.5F) * scale, kPanel());
    dl->AddCircle(rh, (hot_ratio || drag_ratio ? 6.0F : 4.5F) * scale, kAmberHi(), 0, 2.0F * scale);
    {
        // threshold and ratio in the top-left corner: the curve runs from the bottom left to the top
        // right, so that corner stays clear of it
        char t[64];
        std::snprintf(t, sizeof t, "%.1f dB  %.1f:1", static_cast<double>(p.thresh_db), static_cast<double>(p.ratio));
        const ImVec2 ts = ImGui::CalcTextSize(t);
        const ImVec2 at(a.x + 5.0F * scale, a.y + 4.0F * scale);
        dl->AddRectFilled(ImVec2(at.x - 3.0F * scale, at.y - 1.0F), ImVec2(at.x + ts.x + 3.0F * scale, at.y + ts.y + 1.0F),
                          with_alpha(kBg(), 0.85F), 3.0F * scale);
        dl->AddText(at, kText(), t);
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
        char t[96];
        if (hot_knee || drag_knee) {
            std::snprintf(t, sizeof t, "Threshold %.1f dB: drag left / right", static_cast<double>(p.thresh_db));
        } else if (hot_ratio || drag_ratio) {
            std::snprintf(t, sizeof t, "Ratio %.1f:1: drag up / down", static_cast<double>(p.ratio));
        } else {
            const float in = db_of_x(mouse.x);
            std::snprintf(t, sizeof t, "in %.1f dB -> out %.1f dB", static_cast<double>(in),
                          static_cast<double>(Comp::output_level_db(in, p.thresh_db, p.ratio, p.makeup_db, p.limiter,
                                                                    p.mix)));
        }
        readout(dl, a, b, mouse, t, scale);
    }
    tooltip("Transfer curve: input level (across) against output level (up), in dBFS. Amber: what leaves the "
            "compressor, makeup, soft limiter and parallel mix included. Dashed: the compressor alone. The dot "
            "is the detector's level now (teal when it follows a sidechain key). Drag the knee for the threshold, "
            "the ring above it for the ratio.");
}

// ---- Meters ----------------------------------------------------------------------------------

void level_bar(ImDrawList* dl, ImVec2 a, ImVec2 b, const DynamicsAnalyzer::Bar& bar, ImU32 col, float scale) {
    dl->AddRectFilled(a, b, kPanel(), 2.0F * scale);
    const float h = b.y - a.y;
    const auto y_of = [&](float db) {
        return a.y + std::clamp((kLevelTopDb - db) / (kLevelTopDb - kLevelFloorDb), 0.0F, 1.0F) * h;
    };
    const float y = y_of(bar.db);
    if (y < b.y) {
        dl->AddRectFilled(ImVec2(a.x, y), b, col, 2.0F * scale);
    }
    if (bar.db > 0.0F) {
        dl->AddRectFilled(a, ImVec2(b.x, y_of(0.0F)), kRed(), 2.0F * scale);
    }
    if (bar.hold_db > kLevelFloorDb) {
        const float hy = std::floor(y_of(bar.hold_db));
        dl->AddRectFilled(ImVec2(a.x, hy), ImVec2(b.x, hy + 2.0F * scale), bar.hold_db > 0.0F ? kRed() : kPeak());
    }
    const float zy = std::floor(y_of(0.0F)) + 0.5F;
    dl->AddLine(ImVec2(a.x - 2.0F * scale, zy), ImVec2(b.x + 2.0F * scale, zy), kGridStrong());
}

void reduction_bar(ImDrawList* dl, ImVec2 a, ImVec2 b, const DynamicsAnalyzer::ReductionBar& bar, ImU32 col,
                   float scale) {
    dl->AddRectFilled(a, b, kPanel(), 2.0F * scale);
    const float h = b.y - a.y;
    const auto y_of = [&](float db) { return a.y + std::clamp(-db / kReductionRangeDb, 0.0F, 1.0F) * h; };
    const float y = y_of(bar.db);
    if (y > a.y + 0.5F) {
        dl->AddRectFilled(a, ImVec2(b.x, y), col, 2.0F * scale);
    }
    if (bar.hold_db < -0.05F) {
        const float hy = std::floor(y_of(bar.hold_db));
        dl->AddRectFilled(ImVec2(a.x, hy - 2.0F * scale), ImVec2(b.x, hy), kPeak());
    }
}

/// A number in a slot of fixed width (live values never move their neighbours).
void slot_text(ImDrawList* dl, ImVec2 pos, float width, ImU32 col, const char* text) {
    const float tw = ImGui::CalcTextSize(text).x;
    ImGui::PushClipRect(pos, ImVec2(pos.x + width, pos.y + ImGui::GetFontSize() + 2.0F), true);
    dl->AddText(ImVec2(std::floor(pos.x + (width - tw) * 0.5F), pos.y), col, text);
    ImGui::PopClipRect();
}

void draw_meters(ImDrawList* dl, const Card& c, const Comp& dev, const DynamicsAnalyzer::Readings& r, float scale) {
    const ImVec2 a = c.content_min;
    const ImVec2 b = c.content_max;
    const float line = ImGui::GetFontSize() + 2.0F * scale;
    // four bars with a label above and the value under each
    const float rows_below = 3.0F * line + 6.0F * scale; // value under each bar + two max-GR rows
    const float bars_h = std::max(30.0F * scale, b.y - a.y - line - rows_below);
    const float col_w = (b.x - a.x) / 4.0F;
    const float bar_w = std::clamp(col_w * 0.45F, 8.0F * scale, 22.0F * scale);
    struct Col {
        const char* label;
        const char* tip;
    };
    const std::array<Col, 4> cols{{{"IN", "Input level (sample peak), with a held peak"},
                                   {"GR", "Gain reduction of the compressor (from the top), with a held peak"},
                                   {"LIM", "What the soft (tanh) limiter takes off the peaks; 0 when it is off"},
                                   {"OUT", "Output level after makeup, soft limiter and mix (sample peak)"}}};
    char v[24];
    for (std::size_t i = 0; i < 4; ++i) {
        const float cx = a.x + col_w * (static_cast<float>(i) + 0.5F);
        const ImVec2 la(a.x + col_w * static_cast<float>(i), a.y);
        slot_text(dl, la, col_w, kLabel(), cols[i].label);
        const ImVec2 ba(std::floor(cx - bar_w * 0.5F), a.y + line);
        const ImVec2 bb(ba.x + bar_w, ba.y + bars_h);
        float value = 0.0F;
        switch (i) {
        case 0: level_bar(dl, ba, bb, r.input, with_alpha(kText(), 0.5F), scale); value = r.input.hold_db; break;
        case 1: reduction_bar(dl, ba, bb, r.compressor, col_comp(), scale); value = r.compressor.hold_db; break;
        case 2:
            reduction_bar(dl, ba, bb, r.limiter, col_limiter(), scale);
            value = r.limiter.hold_db;
            break;
        default: level_bar(dl, ba, bb, r.output, col_output(), scale); value = r.output.hold_db; break;
        }
        if (i == 2 && !r.limiter_on) {
            std::snprintf(v, sizeof v, "off");
        } else {
            (void)db_text(value, v, sizeof v);
        }
        slot_text(dl, ImVec2(la.x, bb.y + 3.0F * scale), col_w, kText(), v);
        ImGui::SetCursorScreenPos(ImVec2(la.x, ba.y));
        ImGui::PushID(static_cast<int>(i));
        ImGui::InvisibleButton("##meter", ImVec2(col_w, bars_h));
        ImGui::PopID();
        tooltip(cols[i].tip);
    }
    // the deepest reductions since the last reset
    const float y = a.y + line + bars_h + line + 6.0F * scale;
    char t[64];
    ImGui::PushClipRect(ImVec2(a.x, y), ImVec2(b.x, y + 2.0F * line), true);
    // label left, value right-aligned in a slot of its own
    const float num_w = ImGui::CalcTextSize("-00.0 dB").x;
    std::snprintf(t, sizeof t, "%.1f dB", static_cast<double>(r.max_compressor_db > -0.05F ? 0.0F : r.max_compressor_db));
    dl->AddText(ImVec2(a.x, y), kLabel(), "Max comp");
    text_right(dl, std::max(b.x, a.x + num_w), y, col_comp(), t);
    std::snprintf(t, sizeof t, "%.1f dB", static_cast<double>(r.max_limiter_db > -0.05F ? 0.0F : r.max_limiter_db));
    dl->AddText(ImVec2(a.x, y + line), kLabel(), "Max limit");
    text_right(dl, std::max(b.x, a.x + num_w), y + line, col_limiter(), t);
    ImGui::PopClipRect();
    ImGui::SetCursorScreenPos(ImVec2(a.x, y));
    ImGui::InvisibleButton("##maxgr", ImVec2(std::max(1.0F, b.x - a.x), 2.0F * line));
    tooltip("The deepest gain reduction of the compressor and of the soft limiter since the last reset (Reset max)");
    (void)dev;
}

// ---- Readings line ---------------------------------------------------------------------------

void lufs_text(double lufs, char* buf, std::size_t n) {
    if (!std::isfinite(lufs) || lufs < -99.0) {
        std::snprintf(buf, n, "--");
    } else {
        std::snprintf(buf, n, "%.1f", lufs);
    }
}

} // namespace

void draw_compressor_editor(const BaccanCompressor& dev, ImVec2 size, const ParamSetter& set_param) {
    const Style style = editor_style(size);
    const float scale = style.scale;
    dev.update_analysis();
    const DynamicsAnalyzer::Readings& r = dev.analyzer().readings();
    const Params p = params_of(dev);

    const auto controls = [&]() {
        ControlRow row(style);
        param_slider(row, style, "Threshold", Comp::ThresholdDb, dev, set_param);
        param_slider(row, style, "Ratio", Comp::Ratio, dev, set_param);
        param_slider(row, style, "Attack", Comp::AttackMs, dev, set_param);
        param_slider(row, style, "Release", Comp::ReleaseMs, dev, set_param);
        param_slider(row, style, "Makeup", Comp::MakeupDb, dev, set_param);
        param_slider(row, style, "Mix", Comp::Mix, dev, set_param);
        toggle(row, style, "Soft limiter", "Soft limit off", "Soft limit on", Comp::SoftLimiter, dev, set_param);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("A tanh saturation after the compressor: it rounds peaks off smoothly (about -0.7 dB "
                              "at -6 dBFS, more as they get louder). It is not a brickwall: it has no ceiling and "
                              "no look-ahead, and adds no latency.");
        }
        // detector source: a clear mark while a sidechain key drives it
        const char* det = r.keyed ? "Detector: sidechain key" : "Detector: own input";
        row.next(button_width(det));
        ImGui::BeginGroup();
        if (!style.compact) {
            control_label("SIDECHAIN");
        }
        push_button_colours(r.keyed, with_alpha(col_key(), 0.9F), col_key());
        ImGui::Button(det);
        ImGui::PopStyleColor(3);
        tooltip(r.keyed ? "The detector listens to another track (the sidechain key): its level, not this "
                          "track's, decides the gain reduction. Choose the key in the Inspector."
                        : "The detector listens to this track's own input. A sidechain key is chosen in the "
                          "Inspector.");
        ImGui::EndGroup();
        row.next(button_width("Reset max"));
        ImGui::BeginGroup();
        if (!style.compact) {
            control_label("READINGS");
        }
        if (ImGui::Button("Reset max")) {
            dev.request_reset(); // readings only: nothing in the project changes
        }
        tooltip("Clear the deepest reduction, the output maxima and the integrated loudness");
        ImGui::EndGroup();
    };

    // ---- readings line: output peak and loudness, each in its own slot ----
    const auto readings = [&]() {
        ImGui::Dummy(ImVec2(0.0F, 2.0F * scale));
        char a[24];
        char b[24];
        char m[24];
        char s[24];
        (void)db_text(r.max_output_peak_db, a, sizeof a);
        (void)db_text(r.max_output_true_peak_db, b, sizeof b);
        lufs_text(r.momentary_lufs, m, sizeof m);
        lufs_text(r.short_term_lufs, s, sizeof s);
        const std::array<std::pair<const char*, const char*>, 4> items{{{"Peak", a}, {"True peak", b},
                                                                       {"Momentary", m}, {"Short-term", s}}};
        const std::array<const char*, 4> units{{"dBFS", "dBTP", "LUFS", "LUFS"}};
        const std::array<const char*, 4> tips{{"Highest output sample since the last reset",
                                               "Highest output true peak (4x oversampled) since the last reset",
                                               "Output loudness over the last 400 ms (EBU R128)",
                                               "Output loudness over the last 3 s (EBU R128)"}};
        ControlRow row(style);
        const float num_w = ImGui::CalcTextSize("-000.0").x;
        for (std::size_t i = 0; i < items.size(); ++i) {
            const float w = ImGui::CalcTextSize(items[i].first).x + num_w + ImGui::CalcTextSize(units[i]).x +
                            12.0F * scale;
            row.next(w);
            ImGui::BeginGroup();
            ImGui::AlignTextToFramePadding();
            ImGui::PushStyleColor(ImGuiCol_Text, kLabel());
            ImGui::TextUnformatted(items[i].first);
            ImGui::PopStyleColor();
            ImGui::SameLine(0.0F, 4.0F * scale);
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            const float tw = ImGui::CalcTextSize(items[i].second).x;
            ImGui::SetCursorScreenPos(ImVec2(pos.x + num_w - tw, pos.y));
            ImGui::TextUnformatted(items[i].second);
            ImGui::SameLine(0.0F, 0.0F);
            ImGui::SetCursorScreenPos(ImVec2(pos.x + num_w + 4.0F * scale, pos.y));
            ImGui::PushStyleColor(ImGuiCol_Text, kLabel());
            ImGui::TextUnformatted(units[i]);
            ImGui::PopStyleColor();
            ImGui::EndGroup();
            tooltip(tips[i]);
        }
    };

    // ---- cards: history, transfer curve, meters; 3 -> 2 -> 1 columns ----
    // A window gives its height (the cards fill what the controls leave); the Inspector gives only a
    // width: the cards come first there, sized from it, and the list scrolls to the controls.
    const bool window = size.y > 220.0F * scale;
    if (window) {
        controls();
        readings();
    }
    ImGui::Dummy(ImVec2(0.0F, 4.0F * scale));
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float w = std::max(120.0F, size.x > 0.0F ? std::min(size.x, avail.x) : avail.x);
    const float gap = 8.0F * scale;
    const int columns = w >= 860.0F * scale ? 3 : (w >= 460.0F * scale ? 2 : 1);
    const float meter_w = std::clamp(w * 0.22F, 170.0F * scale, 240.0F * scale);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float room = avail.y;
    const bool fill = window && room > 220.0F * scale;
    float total_h = 0.0F;
    ImVec2 hist_pos;
    ImVec2 hist_size;
    ImVec2 curve_pos;
    ImVec2 curve_size;
    ImVec2 meter_pos;
    ImVec2 meter_size;
    if (columns == 3) {
        const float h = fill ? std::max(220.0F * scale, room) : std::clamp(w * 0.32F, 220.0F * scale, 360.0F * scale);
        const float curve_w = std::min(h, (w - meter_w - 2.0F * gap) * 0.45F);
        const float hist_w = w - meter_w - curve_w - 2.0F * gap;
        hist_pos = origin;
        hist_size = ImVec2(hist_w, h);
        curve_pos = ImVec2(origin.x + hist_w + gap, origin.y);
        curve_size = ImVec2(curve_w, h);
        meter_pos = ImVec2(curve_pos.x + curve_w + gap, origin.y);
        meter_size = ImVec2(meter_w, h);
        total_h = h;
    } else if (columns == 2) {
        const float left_w = w - meter_w - gap;
        const float row2 = std::clamp(left_w, 200.0F * scale, 300.0F * scale);
        const float hist_h = fill ? std::max(130.0F * scale, room - row2 - gap)
                                  : std::clamp(w * 0.34F, 140.0F * scale, 240.0F * scale);
        hist_pos = origin;
        hist_size = ImVec2(w, hist_h);
        curve_pos = ImVec2(origin.x, origin.y + hist_h + gap);
        curve_size = ImVec2(left_w, row2);
        meter_pos = ImVec2(origin.x + left_w + gap, curve_pos.y);
        meter_size = ImVec2(meter_w, row2);
        total_h = hist_h + gap + row2;
    } else if (w >= 300.0F * scale) {
        // history on top, the curve and the meters side by side under it
        const float hist_h = std::clamp(w * 0.45F, 110.0F * scale, 190.0F * scale);
        const float side_meter_w = std::clamp(w * 0.42F, 140.0F * scale, 190.0F * scale);
        const float curve_w = w - side_meter_w - gap;
        const float row2 = std::max(curve_w, 210.0F * scale);
        hist_pos = origin;
        hist_size = ImVec2(w, hist_h);
        curve_pos = ImVec2(origin.x, origin.y + hist_h + gap);
        curve_size = ImVec2(curve_w, row2);
        meter_pos = ImVec2(origin.x + curve_w + gap, curve_pos.y);
        meter_size = ImVec2(side_meter_w, row2);
        total_h = hist_h + gap + row2;
    } else {
        const float hist_h = std::clamp(w * 0.5F, 110.0F * scale, 200.0F * scale);
        const float curve_h = std::clamp(w, 140.0F * scale, 300.0F * scale);
        const float meter_h = 210.0F * scale;
        hist_pos = origin;
        hist_size = ImVec2(w, hist_h);
        curve_pos = ImVec2(origin.x, origin.y + hist_h + gap);
        curve_size = ImVec2(w, curve_h);
        meter_pos = ImVec2(origin.x, curve_pos.y + curve_h + gap);
        meter_size = ImVec2(w, meter_h);
        total_h = hist_h + curve_h + meter_h + 2.0F * gap;
    }
    const Card hist = card(dl, hist_pos, hist_size, "HISTORY", scale);
    draw_history(dl, hist, dev, p, scale);
    const Card curve = card(dl, curve_pos, curve_size, r.keyed ? "TRANSFER (KEY)" : "TRANSFER", scale);
    draw_transfer(dl, curve, p, r, set_param, scale);
    const Card meters = card(dl, meter_pos, meter_size, "METERS", scale);
    draw_meters(dl, meters, dev, r, scale);
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(ImVec2(w, total_h));
    if (!window) {
        ImGui::Dummy(ImVec2(0.0F, 2.0F * scale));
        controls();
        readings();
    }
}

} // namespace baccan::fx
