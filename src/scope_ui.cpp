// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Editor of Baccan Scope: waveform and XY views, wheel zoom, and a frozen view that can be panned
// and zoomed with an overview of the whole capture.
#include "analyzer_widgets.hpp"

#include <vector>

namespace baccan::fx {

namespace {

using namespace widgets;

/// Draws the samples [start, start + len) of `s` across [p0, p1]: min / max per pixel column, or a
/// line through the samples (with dots when they are far apart).
void trace(ImDrawList* dl, ImVec2 p0, ImVec2 p1, const std::vector<float>& s, std::size_t start, std::size_t len,
           float gain, ImU32 col, float thickness, float scale) {
    const float cy = 0.5F * (p0.y + p1.y);
    const float half = 0.5F * (p1.y - p0.y);
    const float width = p1.x - p0.x;
    const auto y_of = [&](float v) { return cy - std::clamp(v * gain, -1.1F, 1.1F) * half; };
    const std::size_t end = std::min(start + len, s.size());
    if (end <= start + 1 || width < 2.0F) {
        return;
    }
    static std::vector<ImVec2> pts; // UI thread only
    pts.clear();
    const float per_sample = width / static_cast<float>(end - start - 1);
    if (per_sample >= 1.0F) { // zoomed in: one point per sample
        for (std::size_t i = start; i < end; ++i) {
            pts.emplace_back(p0.x + static_cast<float>(i - start) * per_sample, y_of(s[i]));
        }
        dl->AddPolyline(pts.data(), static_cast<int>(pts.size()), col, thickness, ImDrawFlags_None);
        if (per_sample >= 5.0F * scale) {
            for (const ImVec2& p : pts) {
                dl->AddCircleFilled(p, 2.2F * scale, col);
            }
        }
        return;
    }
    const int cols = static_cast<int>(width);
    const std::size_t count = end - start;
    for (int c = 0; c < cols; ++c) {
        const std::size_t i0 = start + static_cast<std::size_t>(static_cast<double>(c) / cols * static_cast<double>(count));
        const std::size_t i1 = std::max(i0 + 1, start + static_cast<std::size_t>(static_cast<double>(c + 1) / cols *
                                                                              static_cast<double>(count)));
        float mn = 1e9F;
        float mx = -1e9F;
        for (std::size_t i = i0; i < std::min(i1, end); ++i) {
            mn = std::min(mn, s[i]);
            mx = std::max(mx, s[i]);
        }
        if (mn > mx) {
            continue;
        }
        const float x = p0.x + static_cast<float>(c);
        pts.emplace_back(x, y_of(mx));
        if (mx - mn > 1e-4F) {
            pts.emplace_back(x, y_of(mn));
        }
    }
    if (pts.size() > 1) {
        dl->AddPolyline(pts.data(), static_cast<int>(pts.size()), col, thickness, ImDrawFlags_None);
    }
}

/// Peak, RMS and correlation of [start, start + len).
void meter_line(ImDrawList* dl, ImVec2 pos, float width, const std::vector<float>& l, const std::vector<float>& r,
                std::size_t start, std::size_t len) {
    float pk_l = 0.0F;
    float pk_r = 0.0F;
    StereoWindow::Sums s;
    for (std::size_t i = start; i < std::min(start + len, l.size()); ++i) {
        pk_l = std::max(pk_l, std::fabs(l[i]));
        pk_r = std::max(pk_r, std::fabs(r[i]));
        s.ll += static_cast<double>(l[i]) * l[i];
        s.rr += static_cast<double>(r[i]) * r[i];
        s.lr += static_cast<double>(l[i]) * r[i];
        ++s.frames;
    }
    char a[16];
    char b[16];
    char c[16];
    char d[16];
    db_text(amplitude_db(pk_l), a, sizeof(a));
    db_text(amplitude_db(pk_r), b, sizeof(b));
    db_text(power_db(s.mean_square_left()), c, sizeof(c));
    db_text(power_db(s.mean_square_right()), d, sizeof(d));
    char corr[16];
    if (s.correlation_valid()) {
        std::snprintf(corr, sizeof(corr), "%+.2f", static_cast<double>(s.correlation()));
    } else {
        std::snprintf(corr, sizeof(corr), "--");
    }
    char text[192];
    std::snprintf(text, sizeof(text), "Peak  L %s  R %s dBFS      RMS  L %s  R %s dBFS      Correlation  %s", a, b, c,
                  d, corr);
    if (ImGui::CalcTextSize(text).x > width) {
        std::snprintf(text, sizeof(text), "Pk %s / %s   RMS %s / %s   Corr %s", a, b, c, d, corr);
    }
    dl->PushClipRect(pos, ImVec2(pos.x + width, pos.y + ImGui::GetFontSize() * 1.5F), true);
    dl->AddText(pos, kLabel(), text);
    dl->PopClipRect();
}

} // namespace

void draw_scope_editor(const BaccanScope& dev, ImVec2 size, const ParamSetter& set_param) {
    const Style style = editor_style(size);
    const float scale = style.scale;
    const ScopeMode mode = BaccanScope::mode_for(dev.get_param_normalized(BaccanScope::Mode));
    const bool xy = mode == ScopeMode::XY;

    dev.update_capture();
    const ScopeCapture& cap = dev.capture();
    const bool freeze = BaccanScope::freeze_for(dev.get_param_normalized(BaccanScope::Freeze));
    const bool frozen = freeze && cap.valid();

    {
        ControlRow row(style);
        segmented(row, style, "MODE", BaccanScope::Mode, dev, {"Wave", "M / S", "XY"}, set_param);
        if (!xy) {
            segmented(row, style, "TRIGGER", BaccanScope::Trigger, dev, {"Off", "Rise", "Fall"}, set_param);
        }
        // A new freeze starts on the picture that is on screen, wherever the last one was panned to
        // (written first, so that one undo goes back to the live view).
        const ParamSetter freeze_setter = [&](std::uint32_t id, float value) {
            if (BaccanScope::freeze_for(value) && dev.get_param_normalized(BaccanScope::Position) != 1.0F) {
                set_param(BaccanScope::Position, 1.0F);
            }
            set_param(id, value);
        };
        toggle(row, style, "FREEZE", "Freeze", "Frozen", BaccanScope::Freeze, dev, freeze_setter);
        param_slider(row, style, "Time", BaccanScope::Time, dev, set_param);
        if (!xy) {
            param_slider(row, style, "Level", BaccanScope::TriggerLevel, dev, set_param, !frozen);
        }
        param_slider(row, style, "Gain", BaccanScope::Gain, dev, set_param);
        if (xy) {
            param_slider(row, style, "Trail", BaccanScope::Persistence, dev, set_param, !frozen);
        }
    }

    const double sr = frozen ? cap.sample_rate : dev.sample_rate();
    const float time_n = dev.get_param_normalized(BaccanScope::Time);
    const float time_ms = BaccanScope::time_ms_for(time_n);
    const float gain = std::pow(10.0F, BaccanScope::gain_db_for(dev.get_param_normalized(BaccanScope::Gain)) / 20.0F);
    const ScopeTrigger trig = BaccanScope::trigger_for(dev.get_param_normalized(BaccanScope::Trigger));
    const float level = BaccanScope::trigger_level_for(dev.get_param_normalized(BaccanScope::TriggerLevel));
    const float position = dev.get_param_normalized(BaccanScope::Position);
    const std::size_t window = BaccanScope::window_frames(sr, time_n);

    // ---- layout: plot, overview of a frozen capture, meter line ---------------------------------
    const ImVec2 total = plot_size(size, style);
    const float meter_h = ImGui::GetFontSize() + 8.0F * scale;
    const bool overview = frozen && !xy;
    const float overview_h = overview ? std::clamp(total.y * 0.14F, 26.0F * scale, 54.0F * scale) : 0.0F;
    const float gap = overview ? 5.0F * scale : 0.0F;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 plot(total.x, std::max(60.0F * scale, total.y - meter_h - overview_h - gap));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + plot.x, origin.y + plot.y), kBg(), 8.0F * scale);
    ImGui::InvisibleButton("##scope_plot", plot);
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    const ImVec2 p0(origin.x + 10.0F * scale, origin.y + 8.0F * scale);
    const ImVec2 p1(origin.x + plot.x - 10.0F * scale, origin.y + plot.y - 8.0F * scale);

    // ---- mouse: wheel zooms (Ctrl / Shift: vertical), drag pans a frozen view -------------------
    if (hovered) {
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        const float wheel = ImGui::GetIO().MouseWheel;
        if (wheel != 0.0F) {
            if (ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift || xy) {
                set_param(BaccanScope::Gain,
                          std::clamp(dev.get_param_normalized(BaccanScope::Gain) + wheel * 2.0F / 48.0F, 0.0F, 1.0F));
            } else {
                set_param(BaccanScope::Time, BaccanScope::time_normalized_for_ms(time_ms * std::pow(0.8F, wheel)));
            }
        }
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) { // the default view
            for (const BaccanScope::ParamId id : {BaccanScope::Time, BaccanScope::Gain, BaccanScope::Position}) {
                const float wanted = dev.param_info(id).default_normalized;
                if (dev.get_param_normalized(id) != wanted) {
                    set_param(id, wanted);
                }
            }
        }
    }

    // ---- the signal to show ---------------------------------------------------------------------
    std::vector<float> l;
    std::vector<float> r;
    std::size_t start = 0;
    if (frozen) {
        l = cap.left;
        r = cap.right;
        start = BaccanScope::view_start(cap.size(), window, position);
    } else {
        const std::size_t want = xy ? std::size_t{2048} : std::min<std::size_t>(window * 2, SignalTap::kReadable);
        l.resize(want);
        r.resize(want);
        const std::size_t have = dev.tap().read_latest(l.data(), r.data(), want);
        l.resize(have);
        r.resize(have);
        if (have < 64) {
            text_centred(dl, p0, p1, kLabel(), freeze ? "Frozen: waiting for a sound to hold..." : kWaiting);
            ImGui::Dummy(ImVec2(0.0F, meter_h));
            return;
        }
    }
    // L/R of the window, or Mid/Side; the first one is also what the trigger looks at
    std::vector<float> a(l.size());
    std::vector<float> b(l.size());
    for (std::size_t i = 0; i < l.size(); ++i) {
        if (mode == ScopeMode::MidSide) {
            a[i] = 0.5F * (l[i] + r[i]);
            b[i] = 0.5F * (l[i] - r[i]);
        } else {
            a[i] = l[i];
            b[i] = r[i];
        }
    }
    if (!frozen && !xy) {
        const std::size_t have = a.size();
        start = BaccanScope::find_trigger(a.data(), 0, have > window ? have - window : 0, trig,
                                          dev.trigger_threshold());
    }
    const std::size_t len = std::min(window, a.size() - std::min(start, a.size()));

    if (frozen && !xy && active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0F) &&
        ImGui::GetIO().MouseDelta.x != 0.0F) {
        const double per_pixel = static_cast<double>(len) / static_cast<double>(std::max(1.0F, p1.x - p0.x));
        const double moved = static_cast<double>(start) - static_cast<double>(ImGui::GetIO().MouseDelta.x) * per_pixel;
        set_param(BaccanScope::Position, BaccanScope::position_for_start(cap.size(), len, std::round(moved)));
    }

    dl->PushClipRect(p0, p1, true);
    if (xy) {
        // goniometer: M on the vertical axis, S on the horizontal one
        const float cx = 0.5F * (p0.x + p1.x);
        const float cy = 0.5F * (p0.y + p1.y);
        const float half = 0.5F * std::min(p1.x - p0.x, p1.y - p0.y) * 0.92F;
        const float d = half * 0.7071F;
        dl->AddCircle(ImVec2(cx, cy), half, kGridStrong(), 64, 1.0F);
        dl->AddCircle(ImVec2(cx, cy), half * 0.5F, kGrid(), 48, 1.0F);
        dl->AddLine(ImVec2(cx - half, cy), ImVec2(cx + half, cy), kGrid());
        dl->AddLine(ImVec2(cx, cy - half), ImVec2(cx, cy + half), kGrid());
        dl->AddLine(ImVec2(cx - d, cy - d), ImVec2(cx + d, cy + d), kGrid()); // the left channel's axis
        dl->AddLine(ImVec2(cx - d, cy + d), ImVec2(cx + d, cy - d), kGrid()); // the right channel's axis
        dl->AddText(ImVec2(cx - d - 14.0F * scale, cy - d - 14.0F * scale), kLabel(), "L");
        dl->AddText(ImVec2(cx + d + 6.0F * scale, cy - d - 14.0F * scale), kLabel(), "R");
        const std::size_t first = frozen ? start : 0;
        const std::size_t last = frozen ? start + len : l.size();
        std::vector<std::array<float, 2>> pts;
        pts.reserve(last - first);
        for (std::size_t i = first; i < last; ++i) {
            const std::array<float, 2> p = goniometer_point(l[i], r[i]);
            pts.push_back({p[0] * gain, p[1] * gain});
        }
        ScopeTrail& tr = dev.trail();
        int keep = 1;
        if (!frozen) {
            tr.head = (tr.head + 1) % ScopeTrail::kFrames;
            tr.frames[tr.head] = pts;
            keep = 1 + static_cast<int>(dev.get_param_normalized(BaccanScope::Persistence) *
                                        static_cast<float>(ScopeTrail::kFrames - 1));
        }
        for (int age = keep - 1; age >= 0; --age) {
            const auto& f = frozen ? pts
                                   : tr.frames[(tr.head + ScopeTrail::kFrames - static_cast<std::size_t>(age)) %
                                               ScopeTrail::kFrames];
            const float alpha = age == 0 ? 0.85F : 0.45F * (1.0F - static_cast<float>(age) / static_cast<float>(keep));
            const ImU32 col = with_alpha(age == 0 ? kAmberHi() : kAmber(), alpha);
            for (std::size_t i = 1; i < f.size(); ++i) {
                const ImVec2 q0(cx + std::clamp(f[i - 1][0], -1.2F, 1.2F) * half,
                                cy - std::clamp(f[i - 1][1], -1.2F, 1.2F) * half);
                const ImVec2 q1(cx + std::clamp(f[i][0], -1.2F, 1.2F) * half,
                                cy - std::clamp(f[i][1], -1.2F, 1.2F) * half);
                dl->AddLine(q0, q1, col, 1.2F);
            }
        }
    } else {
        const float cy = 0.5F * (p0.y + p1.y);
        const float half = 0.5F * (p1.y - p0.y);
        for (int i = -4; i <= 4; ++i) { // horizontal divisions
            const float y = cy - static_cast<float>(i) / 4.0F * half;
            dl->AddLine(ImVec2(p0.x, y), ImVec2(p1.x, y), i == 0 ? kGridStrong() : kGrid());
        }
        for (int i = 1; i < 10; ++i) { // time divisions
            const float x = p0.x + static_cast<float>(i) / 10.0F * (p1.x - p0.x);
            dl->AddLine(ImVec2(x, p0.y), ImVec2(x, p1.y), kGrid());
        }
        const ImU32 second = mode == ScopeMode::MidSide ? kTeal() : kSea();
        trace(dl, p0, p1, b, start, len, gain, with_alpha(second, 0.85F), 1.3F * scale, scale);
        trace(dl, p0, p1, a, start, len, gain, kAmberHi(), 1.6F * scale, scale);
        if (trig != ScopeTrigger::Off && !frozen) { // trigger level marker
            const float y = cy - std::clamp(level, -1.0F, 1.0F) * half;
            dl->AddTriangleFilled(ImVec2(p0.x, y - 5.0F * scale), ImVec2(p0.x, y + 5.0F * scale),
                                  ImVec2(p0.x + 8.0F * scale, y), with_alpha(kAmber(), 0.9F));
        }
        dl->AddText(ImVec2(p0.x + 12.0F * scale, p0.y + 2.0F), kAmberHi(), mode == ScopeMode::MidSide ? "M" : "L");
        dl->AddText(ImVec2(p0.x + 28.0F * scale, p0.y + 2.0F), second, mode == ScopeMode::MidSide ? "S" : "R");

        const float text_y = p1.y - ImGui::GetFontSize() - 2.0F;
        char t[48];
        if (frozen) { // times relative to the end of the capture
            const double to_ms = 1000.0 / sr;
            std::snprintf(t, sizeof(t), "%.1f ms",
                          -static_cast<double>(cap.size() - start) * to_ms);
            dl->AddText(ImVec2(p0.x + 4.0F, text_y), kLabel(), t);
            std::snprintf(t, sizeof(t), "%.1f ms wide", static_cast<double>(window) * to_ms);
            text_centred(dl, ImVec2(p0.x, text_y), ImVec2(p1.x, p1.y - 2.0F), kLabel(), t);
            const std::size_t after = cap.size() - std::min(cap.size(), start + len);
            std::snprintf(t, sizeof(t), after == 0 ? "end" : "%.1f ms", -static_cast<double>(after) * to_ms);
            text_right(dl, p1.x - 4.0F, text_y, kLabel(), t);
        } else {
            std::snprintf(t, sizeof(t), "%.1f ms", static_cast<double>(time_ms));
            text_right(dl, p1.x - 4.0F, text_y, kLabel(), t);
        }
    }
    dl->PopClipRect();

    if (frozen) {
        const char* badge = "FROZEN";
        const ImVec2 ts = ImGui::CalcTextSize(badge);
        const ImVec2 b1(p1.x - 2.0F, p0.y + ts.y + 8.0F * scale);
        const ImVec2 b0(b1.x - ts.x - 14.0F * scale, p0.y + 2.0F);
        dl->AddRectFilled(b0, b1, with_alpha(kSea(), 0.9F), 4.0F * scale);
        text_centred(dl, b0, b1, themed(IM_COL32(6, 12, 24, 255), text_on(kSea())), badge);
        const ImVec2 m = ImGui::GetIO().MousePos;
        if (hovered && !xy && !active && m.x >= p0.x && m.x <= p1.x && len > 1) {
            const auto i = start + static_cast<std::size_t>((m.x - p0.x) / (p1.x - p0.x) * static_cast<float>(len - 1));
            char text[96];
            std::snprintf(text, sizeof(text), "%.2f ms   %s %+.3f   %s %+.3f",
                          -static_cast<double>(cap.size() - i) * 1000.0 / sr, mode == ScopeMode::MidSide ? "M" : "L",
                          static_cast<double>(a[i]), mode == ScopeMode::MidSide ? "S" : "R", static_cast<double>(b[i]));
            dl->AddLine(ImVec2(m.x, p0.y), ImVec2(m.x, p1.y), ink(50));
            readout(dl, p0, p1, m, text, scale);
        }
    } else if (freeze) {
        text_centred(dl, p0, ImVec2(p1.x, p0.y + 40.0F * scale), kSea(), "Frozen: waiting for a sound to hold...");
    }

    // ---- overview of the whole capture: click or drag to move the view ----------------------------
    if (overview) {
        ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + plot.y + gap));
        const ImVec2 o0 = ImGui::GetCursorScreenPos();
        const ImVec2 o1(o0.x + total.x, o0.y + overview_h);
        dl->AddRectFilled(o0, o1, kBg(), 5.0F * scale);
        ImGui::InvisibleButton("##scope_overview", ImVec2(total.x, overview_h));
        const float x0 = o0.x + 10.0F * scale;
        const float x1 = o1.x - 10.0F * scale;
        trace(dl, ImVec2(x0, o0.y + 2.0F), ImVec2(x1, o1.y - 2.0F), a, 0, a.size(), gain, with_alpha(kAmber(), 0.65F),
              1.0F, scale);
        const auto x_of = [&](std::size_t i) {
            return x0 + static_cast<float>(i) / static_cast<float>(std::max<std::size_t>(1, a.size())) * (x1 - x0);
        };
        const float va = x_of(start);
        const float vb = std::max(va + 3.0F, x_of(start + len));
        dl->AddRectFilled(ImVec2(va, o0.y + 1.0F), ImVec2(vb, o1.y - 1.0F), with_alpha(kSea(), 0.22F), 3.0F);
        dl->AddRect(ImVec2(va, o0.y + 1.0F), ImVec2(vb, o1.y - 1.0F), kSea(), 3.0F);
        if (ImGui::IsItemActive()) {
            const float t = std::clamp((ImGui::GetIO().MousePos.x - x0) / std::max(1.0F, x1 - x0), 0.0F, 1.0F);
            const double wanted = static_cast<double>(t) * static_cast<double>(cap.size()) - 0.5 * static_cast<double>(len);
            const float p = BaccanScope::position_for_start(cap.size(), len, std::round(wanted));
            if (p != position) {
                set_param(BaccanScope::Position, p);
            }
        }
        tooltip("Drag to move through the frozen signal; the mouse wheel over the plot zooms");
    }

    // ---- meters: peak / RMS per channel and phase correlation ----------------------------------
    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + plot.y + gap + overview_h));
    const ImVec2 mpos(origin.x + 6.0F * scale, origin.y + plot.y + gap + overview_h + 5.0F * scale);
    const std::size_t meter_start = frozen || !xy ? start : 0;
    const std::size_t meter_len = frozen || !xy ? len : l.size();
    meter_line(dl, mpos, total.x - 12.0F * scale, l, r, meter_start, meter_len);
    ImGui::Dummy(ImVec2(total.x, meter_h));
}

} // namespace baccan::fx
