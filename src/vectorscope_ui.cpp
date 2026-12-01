// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Editor of Baccan Vectorscope: goniometer / polar picture, correlation meter with its history,
// balance and width. Wide windows put the meters beside the picture, narrow ones below it.
#include "analyzer_widgets.hpp"

#include <vector>

namespace baccan::fx {

namespace {

using namespace widgets;

ImU32 good_colour() { return hue(IM_COL32(70, 200, 150, 255)); }

/// Red below zero (mono cancels), amber for wide material, green for mostly mono-safe.
ImU32 correlation_colour(float v) {
    if (v < 0.0F) {
        return kRed();
    }
    return v < 0.4F ? kAmberHi() : good_colour();
}

void draw_picture(ImDrawList* dl, ImVec2 a, ImVec2 b, const BaccanVectorscope& dev, float scale) {
    const bool polar = BaccanVectorscope::view_for(dev.get_param_normalized(BaccanVectorscope::View)) ==
                       VectorscopeView::Polar;
    const bool dots = polar || BaccanVectorscope::dots_for(dev.get_param_normalized(BaccanVectorscope::Style));
    const bool auto_gain = BaccanVectorscope::auto_gain_for(dev.get_param_normalized(BaccanVectorscope::AutoGain));
    const float label_h = ImGui::GetFontSize();
    dl->AddRectFilled(a, b, kBg(), 8.0F * scale);

    float cx = 0.5F * (a.x + b.x);
    float cy = 0.5F * (a.y + b.y);
    float radius = 0.5F * std::min(b.x - a.x, b.y - a.y) - label_h - 6.0F * scale;
    if (polar) { // upper half disc standing on the bottom edge
        radius = std::min(0.5F * (b.x - a.x) - label_h - 10.0F * scale, b.y - a.y - 2.0F * label_h - 12.0F * scale);
        cy = 0.5F * (a.y + b.y) + 0.5F * radius;
    }
    radius = std::max(radius, 20.0F);
    const float d = radius * 0.7071F;
    if (polar) {
        for (const float db : {0.0F, -6.0F, -12.0F}) {
            const float rr = radius * std::pow(10.0F, db / 20.0F);
            dl->PathArcTo(ImVec2(cx, cy), rr, std::numbers::pi_v<float>, 2.0F * std::numbers::pi_v<float>, 64);
            dl->PathStroke(db == 0.0F ? kGridStrong() : kGrid());
        }
        dl->AddLine(ImVec2(cx - radius, cy), ImVec2(cx + radius, cy), kGridStrong());
        dl->AddLine(ImVec2(cx, cy), ImVec2(cx, cy - radius), kGrid());
        dl->AddLine(ImVec2(cx, cy), ImVec2(cx - d, cy - d), kGrid());
        dl->AddLine(ImVec2(cx, cy), ImVec2(cx + d, cy - d), kGrid());
        text_centred(dl, ImVec2(cx - d - 20.0F * scale, cy - d - label_h), ImVec2(cx - d, cy - d), kLabel(), "L");
        text_centred(dl, ImVec2(cx + d, cy - d - label_h), ImVec2(cx + d + 20.0F * scale, cy - d), kLabel(), "R");
        text_centred(dl, ImVec2(cx - 20.0F, cy - radius - label_h - 2.0F), ImVec2(cx + 20.0F, cy - radius - 2.0F),
                     kLabel(), "M");
        dl->AddText(ImVec2(cx - radius, cy + 3.0F), kLabel(), "anti-phase"); // folded: the ends meet
        text_right(dl, cx + radius, cy + 3.0F, kLabel(), "anti-phase");
    } else {
        dl->AddCircle(ImVec2(cx, cy), radius, kGridStrong(), 96, 1.0F);
        dl->AddCircle(ImVec2(cx, cy), radius * 0.5F, kGrid(), 64, 1.0F);
        dl->AddLine(ImVec2(cx - radius, cy), ImVec2(cx + radius, cy), kGrid());
        dl->AddLine(ImVec2(cx, cy - radius), ImVec2(cx, cy + radius), kGrid());
        dl->AddLine(ImVec2(cx - d, cy - d), ImVec2(cx + d, cy + d), kGrid()); // the left channel's axis
        dl->AddLine(ImVec2(cx - d, cy + d), ImVec2(cx + d, cy - d), kGrid()); // the right channel's axis
        text_centred(dl, ImVec2(cx - d - 24.0F * scale, cy - d - label_h), ImVec2(cx - d, cy - d), kLabel(), "L");
        text_centred(dl, ImVec2(cx + d, cy - d - label_h), ImVec2(cx + d + 24.0F * scale, cy - d), kLabel(), "R");
        text_centred(dl, ImVec2(cx - 20.0F, cy - radius - label_h - 2.0F), ImVec2(cx + 20.0F, cy - radius - 2.0F),
                     kLabel(), "M");
        dl->AddText(ImVec2(cx - radius - label_h - 2.0F, cy - 0.5F * label_h), kLabel(), "S");
    }

    // the newest ~40 ms of signal
    const auto want = static_cast<std::size_t>(std::clamp(dev.sample_rate() * 0.04, 256.0, 4096.0));
    static std::vector<float> l; // UI thread only
    static std::vector<float> r;
    l.resize(want);
    r.resize(want);
    const std::size_t have = dev.tap().read_latest(l.data(), r.data(), want);
    if (have < 16) {
        text_centred(dl, a, b, kLabel(), kWaiting);
        return;
    }
    std::vector<std::array<float, 2>> pts(have);
    float peak = 0.0F;
    for (std::size_t i = 0; i < have; ++i) {
        pts[i] = polar ? polar_point(l[i], r[i]) : goniometer_point(l[i], r[i]);
        peak = std::max(peak, std::hypot(pts[i][0], pts[i][1]));
    }
    const float manual_db = BaccanVectorscope::gain_db_for(dev.get_param_normalized(BaccanVectorscope::Gain));
    const float gain = auto_gain ? dev.analyzer().auto_gain(peak, frame_dt()) : std::pow(10.0F, manual_db / 20.0F);
    for (auto& p : pts) {
        p = {p[0] * gain, p[1] * gain};
        const float len = std::hypot(p[0], p[1]);
        if (len > 1.08F) { // overload stays on the rim
            p = {p[0] / len * 1.08F, p[1] / len * 1.08F};
        }
    }
    ScopeTrail& trail = dev.trail();
    trail.head = (trail.head + 1) % ScopeTrail::kFrames;
    trail.frames[trail.head] = std::move(pts);
    const int keep = 1 + static_cast<int>(dev.get_param_normalized(BaccanVectorscope::Persistence) *
                                          static_cast<float>(ScopeTrail::kFrames - 1));
    dl->PushClipRect(a, b, true);
    for (int age = keep - 1; age >= 0; --age) {
        const auto& f = trail.frames[(trail.head + ScopeTrail::kFrames - static_cast<std::size_t>(age)) %
                                     ScopeTrail::kFrames];
        const float fade = 1.0F - static_cast<float>(age) / static_cast<float>(keep);
        const ImU32 col = with_alpha(age == 0 ? kAmberHi() : kAmber(), age == 0 ? (dots ? 0.8F : 0.7F) : 0.4F * fade);
        const auto at = [&](const std::array<float, 2>& p) {
            return ImVec2(cx + p[0] * radius, cy - p[1] * radius);
        };
        if (dots) {
            const float s = 0.9F * scale;
            for (const auto& p : f) {
                const ImVec2 q = at(p);
                dl->AddRectFilled(ImVec2(q.x - s, q.y - s), ImVec2(q.x + s, q.y + s), col);
            }
        } else {
            for (std::size_t i = 1; i < f.size(); ++i) {
                dl->AddLine(at(f[i - 1]), at(f[i]), col, 1.0F);
            }
        }
    }
    dl->PopClipRect();
    char text[32];
    std::snprintf(text, sizeof(text), "%s%+.0f dB", auto_gain ? "auto " : "",
                  static_cast<double>(20.0F * std::log10(std::max(gain, 1e-6F))));
    dl->AddText(ImVec2(a.x + 8.0F * scale, a.y + 4.0F * scale), kLabel(), text);
}

/// The -1 .. +1 correlation bar with its needle and the lowest value of the history.
void draw_correlation(ImDrawList* dl, ImVec2 a, ImVec2 b, const StereoAnalyzer& an, float scale) {
    const float line = ImGui::GetFontSize();
    dl->AddText(a, kLabel(), "CORRELATION");
    char value[16];
    if (an.correlation_valid()) {
        std::snprintf(value, sizeof(value), "%+.2f", static_cast<double>(an.correlation()));
    } else {
        std::snprintf(value, sizeof(value), "--");
    }
    text_right(dl, b.x, a.y, an.correlation_valid() ? correlation_colour(an.correlation()) : kLabel(), value);

    const ImVec2 c0(a.x, a.y + line + 4.0F * scale);
    const ImVec2 c1(b.x, std::max(c0.y + 10.0F * scale, b.y - line - 2.0F * scale));
    const auto x_of = [&](float v) { return c0.x + (v + 1.0F) * 0.5F * (c1.x - c0.x); };
    dl->AddRectFilled(c0, c1, kPanel(), 4.0F * scale);
    dl->AddRectFilled(c0, ImVec2(x_of(0.0F), c1.y), with_alpha(kRed(), 0.16F), 4.0F * scale,
                      ImDrawFlags_RoundCornersLeft);
    if (an.correlation_valid()) { // fill from the centre to the value
        const float v = an.correlation();
        const float xv = x_of(v);
        dl->AddRectFilled(ImVec2(std::min(x_of(0.0F), xv), c0.y + 2.0F), ImVec2(std::max(x_of(0.0F), xv), c1.y - 2.0F),
                          with_alpha(correlation_colour(v), 0.55F));
        dl->AddRectFilled(ImVec2(xv - 2.0F * scale, c0.y), ImVec2(xv + 2.0F * scale, c1.y), kText(), 1.0F);
    }
    if (an.history_size() > 0 && an.lowest_correlation() < 1.0F) {
        const float x = x_of(an.lowest_correlation());
        dl->AddTriangleFilled(ImVec2(x - 4.0F * scale, c1.y), ImVec2(x + 4.0F * scale, c1.y),
                              ImVec2(x, c1.y - 6.0F * scale), with_alpha(kPeak(), 0.9F));
    }
    dl->AddLine(ImVec2(x_of(0.0F), c0.y), ImVec2(x_of(0.0F), c1.y), kGridStrong());
    const float ty = c1.y + 2.0F * scale;
    dl->AddText(ImVec2(c0.x, ty), kLabel(), "-1");
    text_centred(dl, ImVec2(x_of(0.0F) - 10.0F, ty), ImVec2(x_of(0.0F) + 10.0F, ty + line), kLabel(), "0");
    text_right(dl, c1.x, ty, kLabel(), "+1");
}

void draw_history(ImDrawList* dl, ImVec2 a, ImVec2 b, const StereoAnalyzer& an, float scale) {
    const float line = ImGui::GetFontSize();
    dl->AddText(a, kLabel(), "LAST 20 s");
    if (an.history_size() > 0 && an.lowest_correlation() < 1.0F) {
        char text[24];
        std::snprintf(text, sizeof(text), "lowest %+.2f", static_cast<double>(an.lowest_correlation()));
        text_right(dl, b.x, a.y, correlation_colour(an.lowest_correlation()), text);
    }
    const ImVec2 c0(a.x, a.y + line + 4.0F * scale);
    const ImVec2 c1(b.x, b.y);
    dl->AddRectFilled(c0, c1, kBg(), 4.0F * scale);
    const auto y_of = [&](float v) { return c0.y + 3.0F + (1.0F - v) * 0.5F * (c1.y - c0.y - 6.0F); };
    dl->AddRectFilled(ImVec2(c0.x, y_of(0.0F)), c1, with_alpha(kRed(), 0.08F), 4.0F * scale,
                      ImDrawFlags_RoundCornersBottom);
    dl->AddLine(ImVec2(c0.x, y_of(0.0F)), ImVec2(c1.x, y_of(0.0F)), kGridStrong());
    for (const float v : {0.5F, -0.5F}) {
        dl->AddLine(ImVec2(c0.x, y_of(v)), ImVec2(c1.x, y_of(v)), kGrid());
    }
    const float step = (c1.x - c0.x) / static_cast<float>(StereoAnalyzer::kHistory - 1);
    for (std::size_t age = 0; age + 1 < an.history_size(); ++age) {
        const float v0 = an.history(age);
        const float v1 = an.history(age + 1);
        if (v0 >= StereoAnalyzer::kNoCorrelation || v1 >= StereoAnalyzer::kNoCorrelation) {
            continue;
        }
        const ImVec2 p0(c1.x - static_cast<float>(age) * step, y_of(v0));
        const ImVec2 p1(c1.x - static_cast<float>(age + 1) * step, y_of(v1));
        dl->AddLine(p0, p1, correlation_colour(std::min(v0, v1)), 1.6F * scale);
    }
}

/// A bar around its centre (balance) or from the left (width).
void draw_value_bar(ImDrawList* dl, ImVec2 a, ImVec2 b, const char* title, const char* value, float amount,
                    bool centred, ImU32 colour, float scale) {
    const float line = ImGui::GetFontSize();
    dl->AddText(a, kLabel(), title);
    text_right(dl, b.x, a.y, kText(), value);
    const ImVec2 c0(a.x, a.y + line + 3.0F * scale);
    const ImVec2 c1(b.x, c0.y + 9.0F * scale);
    dl->AddRectFilled(c0, c1, kPanel(), 3.0F * scale);
    const float from = centred ? 0.5F * (c0.x + c1.x) : c0.x;
    const float half = centred ? 0.5F * (c1.x - c0.x) : c1.x - c0.x;
    const float to = from + std::clamp(amount, -1.0F, 1.0F) * half;
    dl->AddRectFilled(ImVec2(std::min(from, to), c0.y), ImVec2(std::max(from, to) + 1.0F, c1.y),
                      with_alpha(colour, 0.85F), 2.0F * scale);
    if (centred) {
        dl->AddLine(ImVec2(from, c0.y - 2.0F), ImVec2(from, c1.y + 2.0F), kGridStrong());
    }
}

} // namespace

void draw_vectorscope_editor(const BaccanVectorscope& dev, ImVec2 size, const ParamSetter& set_param) {
    const Style style = editor_style(size);
    const float scale = style.scale;
    const bool polar = BaccanVectorscope::view_for(dev.get_param_normalized(BaccanVectorscope::View)) ==
                       VectorscopeView::Polar;
    const bool auto_gain = BaccanVectorscope::auto_gain_for(dev.get_param_normalized(BaccanVectorscope::AutoGain));
    {
        ControlRow row(style);
        segmented(row, style, "VIEW", BaccanVectorscope::View, dev, {"Goniometer", "Polar"}, set_param);
        if (!polar) {
            segmented(row, style, "STYLE", BaccanVectorscope::Style, dev, {"Lines", "Dots"}, set_param);
        }
        toggle(row, style, "ZOOM", "Auto gain", "Auto gain", BaccanVectorscope::AutoGain, dev, set_param);
        param_slider(row, style, "Gain", BaccanVectorscope::Gain, dev, set_param, !auto_gain);
        param_slider(row, style, "Trail", BaccanVectorscope::Persistence, dev, set_param);
        param_slider(row, style, "Window", BaccanVectorscope::Window, dev, set_param);
    }

    dev.update_analysis();
    const StereoAnalyzer& an = dev.analyzer();

    const ImVec2 total = plot_size(size, style);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##vectorscope", total);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float line = ImGui::GetFontSize();
    const float pad = 10.0F * scale;
    const bool beside = total.x > total.y * 1.25F && total.x > 300.0F * scale;

    char balance[24];
    const float bal = an.balance_db();
    std::snprintf(balance, sizeof(balance), "%s %.1f dB", std::fabs(bal) < 0.05F ? "C" : (bal > 0.0F ? "R" : "L"),
                  static_cast<double>(std::fabs(bal)));
    char width[16];
    std::snprintf(width, sizeof(width), "%.0f %%", static_cast<double>(an.sums().width() * 100.0F));

    if (beside) {
        const float square = std::min(total.y, total.x * 0.56F);
        const ImVec2 pa = origin;
        const ImVec2 pb(origin.x + square, origin.y + total.y);
        draw_picture(dl, pa, pb, dev, scale);
        const ImVec2 m0(pb.x + pad, origin.y);
        const ImVec2 m1(origin.x + total.x, origin.y + total.y);
        const float corr_h = 2.0F * line + std::clamp(total.y * 0.09F, 16.0F * scale, 40.0F * scale) + 6.0F * scale;
        draw_correlation(dl, m0, ImVec2(m1.x, m0.y + corr_h), an, scale);
        const float bar_h = line + 16.0F * scale;
        const bool two_columns = m1.x - m0.x > 360.0F * scale;
        const float bars_h = two_columns ? bar_h : 2.0F * bar_h;
        const ImVec2 h0(m0.x, m0.y + corr_h + pad);
        const ImVec2 h1(m1.x, m1.y - bars_h - pad);
        if (h1.y - h0.y > 2.5F * line) {
            draw_history(dl, h0, h1, an, scale);
        }
        const float top = m1.y - bars_h;
        const float mid = 0.5F * (m0.x + m1.x);
        draw_value_bar(dl, ImVec2(m0.x, top), ImVec2(two_columns ? mid - pad : m1.x, top + bar_h), "BALANCE", balance,
                       bal / 12.0F, true, kSea(), scale);
        const ImVec2 w0(two_columns ? mid + pad : m0.x, two_columns ? top : top + bar_h);
        draw_value_bar(dl, w0, ImVec2(m1.x, w0.y + bar_h), "WIDTH (SIDE)", width, an.sums().width(), false, kTeal(),
                       scale);
    } else {
        const float corr_h = 2.0F * line + 18.0F * scale + 6.0F * scale;
        const float bar_h = line + 14.0F * scale;
        const float below = corr_h + bar_h + 2.0F * pad;
        const bool bars = total.y - below >= 80.0F * scale; // very short: the correlation only
        const float picture_h = std::max(60.0F * scale, total.y - below + (bars ? 0.0F : bar_h + pad));
        draw_picture(dl, origin, ImVec2(origin.x + total.x, origin.y + picture_h), dev, scale);
        const float y = origin.y + picture_h + pad;
        draw_correlation(dl, ImVec2(origin.x + 4.0F, y), ImVec2(origin.x + total.x - 4.0F, y + corr_h), an, scale);
        if (!bars) {
            return;
        }
        const float by = y + corr_h + pad;
        const float mid = origin.x + 0.5F * total.x;
        draw_value_bar(dl, ImVec2(origin.x + 4.0F, by), ImVec2(mid - pad, by + bar_h), "BALANCE", balance,
                       bal / 12.0F, true, kSea(), scale);
        draw_value_bar(dl, ImVec2(mid + pad, by), ImVec2(origin.x + total.x - 4.0F, by + bar_h), "WIDTH", width,
                       an.sums().width(), false, kTeal(), scale);
    }
}

} // namespace baccan::fx
