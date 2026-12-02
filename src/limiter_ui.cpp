// SPDX-License-Identifier: GPL-3.0-or-later
//
// Editor of the Baccan Limiter: what it does and how, at a glance.
//
//   History   the last five seconds: the input (after the Input Gain) as a grey area, the output as
//             an amber line that stays under the ceiling (a blue line, dragged to set it), and the
//             gain reduction hanging from the top in a lane of its own.
//   Close-up  the last peak the limiter caught, sample by sample: the input wave, the output wave,
//             the ceiling either side, the part of the wave the limiter removed shaded red, and the
//             gain above it coming down before the peak (that is the look-ahead). Live while
//             playing, held on the last peak when the audio stops.
//   Meters    input and output true peak with holds (the ceiling marked on the output), the gain
//             reduction with its deepest value, and an over lamp that stays dark while the
//             guarantee holds.
//
// Cards reflow from three columns to two and one with the width they are given, as the Bus
// Compressor's do (compressor_ui.cpp).
#include "analyzer_widgets.hpp"
#include "baccan_fx/limiter.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <vector>

namespace baccan::fx {

using namespace widgets;
using Lim = BaccanLimiter;

namespace {

constexpr float kHistorySeconds = 5.0F;
constexpr float kLevelTopDb = 12.0F;    ///< history and meters: top of the level scale
constexpr float kLevelFloorDb = -36.0F; ///< bottom of the level scale
constexpr float kReductionRangeDb = 18.0F;
constexpr double kSearchSeconds = 0.08; ///< the close-up looks for the deepest reduction this far back
constexpr double kCloseUpRefresh = 0.12; ///< seconds between two pictures (readable, not flickering)
constexpr double kKeepPeakSeconds = 2.0; ///< a peak stays this long while nothing is being removed

ImU32 col_input() { return ink(46); }
ImU32 col_input_line() { return ink(150); }
ImU32 col_output() { return kAmber(); }
ImU32 col_gr() { return kRed(); }
ImU32 col_ceiling() { return kSea(); }

float lin_db(float lin) { return lin > 1e-6F ? 20.0F * std::log10(lin) : -120.0F; }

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
    ImGui::PushClipRect(c.min, c.max, true);
    dl->AddText(nullptr, ImGui::GetFontSize() * 0.78F, ImVec2(c.min.x + pad, c.min.y + 5.0F * scale), kLabel(),
                caption);
    ImGui::PopClipRect();
    const float cap_h = ImGui::GetFontSize() * 0.78F + 9.0F * scale;
    c.content_min = ImVec2(c.min.x + pad, c.min.y + cap_h);
    c.content_max = ImVec2(c.max.x - pad, c.max.y - pad);
    return c;
}

/// A legend swatch and its text, right-aligned on a card's caption row; returns the new right edge.
float legend(ImDrawList* dl, float right, float y, ImU32 col, const char* text, float scale, float left_limit) {
    const float fs = ImGui::GetFontSize() * 0.78F;
    const float tw = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0.0F, text).x;
    const float w = tw + 12.0F * scale;
    if (right - w < left_limit) {
        return right;
    }
    const float x = right - w;
    dl->AddRectFilled(ImVec2(x, y + fs * 0.3F), ImVec2(x + 8.0F * scale, y + fs * 0.3F + 6.0F * scale), col,
                      2.0F * scale);
    dl->AddText(nullptr, fs, ImVec2(x + 11.0F * scale, y), kLabel(), text);
    return x - 8.0F * scale;
}

float caption_width(const char* caption) {
    return ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize() * 0.78F, FLT_MAX, 0.0F, caption).x;
}

// ---- History ---------------------------------------------------------------------------------

std::array<LimiterSlice, LimiterTelemetry::kReadable> g_slices{};

struct CeilingDrag {
    ImGuiID id = 0;
    bool active = false;
};
CeilingDrag g_ceiling_drag;

void draw_history(ImDrawList* dl, const Card& c, const Lim& dev, float ceiling_db, const ParamSetter& set_param,
                  float scale) {
    const ImVec2 a = c.content_min;
    const ImVec2 b = c.content_max;
    const float w = b.x - a.x;
    const float h = b.y - a.y;
    if (w < 20.0F || h < 20.0F) {
        return;
    }
    {
        const float y = c.min.y + 5.0F * scale;
        const float limit = c.min.x + 16.0F * scale + caption_width("HISTORY");
        float right = c.max.x - 8.0F * scale;
        right = legend(dl, right, y, col_gr(), "GR", scale, limit);
        right = legend(dl, right, y, col_ceiling(), "ceiling", scale, limit);
        right = legend(dl, right, y, col_output(), "out", scale, limit);
        (void)legend(dl, right, y, col_input(), "in", scale, limit);
    }
    const float fs_small = ImGui::GetFontSize() * 0.78F;
    const float gutter = ImGui::GetFont()->CalcTextSizeA(fs_small, FLT_MAX, 0.0F, "-12.0").x + 8.0F * scale;
    const float pw = std::max(10.0F, w - gutter);
    const float gr_h = std::clamp(h * 0.28F, 20.0F * scale, 64.0F * scale);
    const float lane_gap = 5.0F * scale;
    const ImVec2 ga = a;
    const ImVec2 gb(a.x + pw, a.y + gr_h);
    const ImVec2 la(a.x, gb.y + lane_gap);
    const ImVec2 lb(a.x + pw, b.y);
    const float lh = std::max(10.0F, lb.y - la.y);
    const auto y_of = [&](float db) {
        return la.y + std::clamp((kLevelTopDb - db) / (kLevelTopDb - kLevelFloorDb), 0.0F, 1.0F) * lh;
    };
    const auto db_of_y = [&](float y) { return kLevelTopDb - (y - la.y) / lh * (kLevelTopDb - kLevelFloorDb); };
    const auto gr_y = [&](float db) { return ga.y + std::clamp(-db / kReductionRangeDb, 0.0F, 1.0F) * gr_h; };
    dl->AddRectFilled(ga, gb, kPanel(), 3.0F * scale);
    dl->AddRectFilled(la, lb, kPanel(), 3.0F * scale);
    const auto scale_label = [&](float y, const char* t, ImU32 col) {
        dl->AddText(nullptr, fs_small, ImVec2(a.x + pw + 4.0F * scale, std::floor(y - fs_small * 0.5F)), col, t);
    };
    for (const float g : {6.0F, 0.0F, -12.0F, -24.0F}) {
        const float y = std::floor(y_of(g)) + 0.5F;
        dl->AddLine(ImVec2(la.x, y), ImVec2(lb.x, y), g == 0.0F ? kGridStrong() : kGrid());
        if ((lh > 60.0F * scale || g == 0.0F || g == -24.0F) && std::fabs(y - y_of(ceiling_db)) > 1.1F * fs_small) {
            char t[8];
            std::snprintf(t, sizeof t, g > 0.0F ? "+%.0f" : "%.0f", static_cast<double>(g));
            scale_label(y, t, kLabel());
        }
    }
    for (const float g : {-6.0F, -12.0F}) {
        const float y = std::floor(gr_y(g)) + 0.5F;
        dl->AddLine(ImVec2(ga.x, y), ImVec2(gb.x, y), kGrid());
        if (y - ga.y > 1.6F * fs_small) { // clear of the "GR" caption above it
            char t[8];
            std::snprintf(t, sizeof t, "%.0f", static_cast<double>(g));
            scale_label(y, t, with_alpha(col_gr(), 0.9F));
        }
    }
    scale_label(ga.y + fs_small * 0.5F, "GR", col_gr());

    const double slice_s = dev.telemetry().slice_seconds();
    const auto wanted =
        std::min<std::size_t>(g_slices.size(), static_cast<std::size_t>(kHistorySeconds / slice_s));
    const std::size_t n = dev.telemetry().read_latest(g_slices.data(), wanted);
    constexpr int kMaxCols = 4096;
    const int cols = std::clamp(static_cast<int>(pw), 1, kMaxCols);
    const double per_col = static_cast<double>(wanted) / static_cast<double>(cols);
    // The whole card is one item (its tooltip); a press on the ceiling line drags it.
    ImGui::SetCursorScreenPos(a);
    ImGui::InvisibleButton("##history", ImVec2(w, h));
    const ImGuiID id = ImGui::GetItemID();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const float cy = y_of(ceiling_db);
    const bool near_line = std::fabs(mouse.y - cy) <= 6.0F * scale && mouse.x >= la.x && mouse.x <= lb.x;
    if (ImGui::IsItemActivated()) {
        g_ceiling_drag = {id, near_line};
    }
    const bool dragging = ImGui::IsItemActive() && g_ceiling_drag.id == id && g_ceiling_drag.active;
    if (dragging) {
        const float db = std::clamp(db_of_y(mouse.y), -12.0F, 0.0F);
        set_param(Lim::Ceiling, Lim::ceiling_normalized(std::round(db * 10.0F) / 10.0F));
    } else if (g_ceiling_drag.id == id && !ImGui::IsItemActive()) {
        g_ceiling_drag = {};
    }
    const bool hot = dragging || (ImGui::IsItemHovered() && near_line);
    tooltip("The last five seconds, newest at the right. Top lane: gain reduction. Bottom lane: the input after "
            "the Input Gain (grey area, true peak), the output (amber line, true peak) and the ceiling (blue line, "
            "its value at the right; drag it to change the ceiling). The output stays on or under the ceiling.");
    static std::array<ImVec2, kMaxCols> out_pts;
    int n_out = 0;
    ImGui::PushClipRect(a, ImVec2(a.x + pw, b.y), true);
    for (int col = 0; col < cols; ++col) {
        const auto from_end_hi = static_cast<std::size_t>(std::floor(static_cast<double>(cols - col) * per_col));
        const auto from_end_lo = static_cast<std::size_t>(std::floor(static_cast<double>(cols - col - 1) * per_col));
        if (from_end_lo >= n) {
            continue;
        }
        const std::size_t first = n - std::min(n, from_end_hi);
        const std::size_t last = n - from_end_lo;
        float in_tp = 0.0F;
        float out_tp = 0.0F;
        float gain = 0.0F;
        float over_ceiling = -120.0F;
        for (std::size_t i = first; i < std::max(last, first + 1) && i < n; ++i) {
            const LimiterSlice& sl = g_slices[i];
            in_tp = std::max(in_tp, sl.input_true_peak);
            out_tp = std::max(out_tp, sl.output_true_peak);
            gain = std::min(gain, sl.gain_db);
            over_ceiling = std::max(over_ceiling, lin_db(sl.output_true_peak) - sl.ceiling_db);
        }
        const float x0 = a.x + static_cast<float>(col);
        const float x1 = x0 + 1.0F;
        dl->AddRectFilled(ImVec2(x0, y_of(lin_db(in_tp))), ImVec2(x1, lb.y), col_input());
        out_pts[static_cast<std::size_t>(n_out++)] = ImVec2(x0 + 0.5F, y_of(lin_db(out_tp)));
        const float gr_bottom = gr_y(gain);
        if (gr_bottom > ga.y + 0.25F) {
            dl->AddRectFilled(ImVec2(x0, ga.y), ImVec2(x1, gr_bottom), with_alpha(col_gr(), 0.85F));
        }
        if (over_ceiling > LimiterAnalyzer::kOverToleranceDb) { // never expected: shown loudly if it happens
            dl->AddRectFilled(ImVec2(x0 - 1.0F, la.y), ImVec2(x1 + 1.0F, la.y + 4.0F * scale), kRed());
        }
    }
    if (n_out > 1) {
        dl->AddPolyline(out_pts.data(), n_out, col_output(), 1.8F * scale, ImDrawFlags_None);
    }
    // the ceiling: a solid line across the level lane, thicker while hovered or dragged
    {
        const float y = std::floor(cy) + 0.5F;
        dl->AddLine(ImVec2(la.x, y), ImVec2(lb.x, y), col_ceiling(), (hot ? 2.6F : 1.6F) * scale);
    }
    if (n == 0) {
        text_centred(dl, la, lb, kLabel(), kWaiting);
    }
    if (dev.analyzer().readings().bypassed) {
        dl->AddRectFilled(a, ImVec2(a.x + pw, b.y), with_alpha(kBg(), 0.7F));
        text_centred(dl, a, ImVec2(a.x + pw, b.y), kText(), "Bypassed: the audio passes untouched");
    }
    ImGui::PopClipRect();
    // the ceiling's value in the gutter, highlighted in its colour
    {
        char t[16];
        std::snprintf(t, sizeof t, "%.1f", static_cast<double>(ceiling_db));
        const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs_small, FLT_MAX, 0.0F, t);
        const ImVec2 at(a.x + pw + 2.0F * scale, std::floor(cy - ts.y * 0.5F));
        dl->AddRectFilled(ImVec2(at.x, at.y - 1.0F), ImVec2(b.x, at.y + ts.y + 1.0F), col_ceiling(), 2.0F * scale);
        dl->AddText(nullptr, fs_small, ImVec2(at.x + 2.0F * scale, at.y), text_on(col_ceiling()), t);
    }
    if (hot) {
        char t[64];
        std::snprintf(t, sizeof t, "Ceiling %.1f dBTP: drag up / down", static_cast<double>(ceiling_db));
        readout(dl, la, lb, mouse, t, scale);
    }
}

// ---- Close-up --------------------------------------------------------------------------------

/// What the close-up shows: a picture of the last peak, kept per limiter until a newer one comes.
struct CloseUp {
    std::vector<LimiterCloseUpTap::Frame> frames; ///< the picture, oldest first
    std::vector<LimiterCloseUpTap::Frame> search; ///< scratch
    std::uint64_t seen = 0;        ///< the tap's written() at the last look
    double taken_at = -1.0;        ///< ImGui time of the picture
    double updated_at = -1.0;      ///< ImGui time new audio last arrived
    std::size_t trigger = 0;       ///< index of the peak in `frames`
    int channel = 0;               ///< 0 left, 1 right
    double rate = 48000.0;
    bool reducing = false;         ///< the picture shows a reduction (not just the newest audio)
    float removed = 0.0F;          ///< the most the picture's peak lost (linear)
};

CloseUp& closeup_of(const Lim& dev) {
    static std::map<const Lim*, CloseUp> states;
    if (states.size() > 64) {
        states.clear(); // devices come and go; a picture is cheap to take again
    }
    CloseUp& s = states[&dev];
    if (s.seen > dev.closeup().written()) {
        s = CloseUp{}; // a new device at the same address
    }
    return s;
}

/// Takes a new picture when new audio arrived and the last one is old enough.
void refresh_closeup(CloseUp& s, const Lim& dev, std::size_t window) {
    const std::uint64_t written = dev.closeup().written();
    const double now = ImGui::GetTime();
    const bool new_audio = written != s.seen;
    if (!new_audio || (s.taken_at >= 0.0 && now - s.taken_at < kCloseUpRefresh && s.frames.size() == window)) {
        s.seen = written;
        return;
    }
    s.seen = written;
    s.rate = dev.sample_rate();
    const std::size_t want = std::max(window * 2, static_cast<std::size_t>(s.rate * kSearchSeconds));
    s.search.resize(std::min(want, LimiterCloseUpTap::kReadable));
    const std::size_t got = dev.closeup().read_ending_at(written, s.search.data(), s.search.size());
    if (got < window) {
        return;
    }
    const LimiterCloseUpTap::Frame* f = s.search.data() + (s.search.size() - got);
    float loudest = 0.0F;
    for (std::size_t i = 0; i < got; ++i) {
        loudest = std::max({loudest, std::fabs(f[i].in[0]), std::fabs(f[i].in[1])});
    }
    if (loudest < 1e-4F) {
        return; // silence (stopped): keep the last picture
    }
    s.updated_at = now;
    // where the limiter removed the most (the peak it shaved), else the loudest input sample; the
    // window fits around it with the peak at 35 % from the left
    const std::size_t before = window * 35 / 100;
    const std::size_t after = window - before;
    std::size_t best = got - after;
    float best_removed = 0.0F;
    float best_level = -1.0F;
    float best_gain = 1.0F;
    for (std::size_t i = before; i + after <= got; ++i) {
        float removed = 0.0F;
        float lvl = 0.0F;
        for (std::size_t c = 0; c < 2; ++c) {
            removed = std::max(removed, std::fabs(f[i].in[c]) - std::fabs(f[i].out[c]));
            lvl = std::max(lvl, std::fabs(f[i].in[c]));
        }
        if (removed > best_removed + 1e-6F || (best_removed <= 1e-6F && lvl > best_level)) {
            best_removed = std::max(best_removed, removed);
            best_level = lvl;
            best = i;
            best_gain = std::min(f[i].gain[0], f[i].gain[1]);
        }
    }
    if (best_removed < 0.5F * s.removed && s.frames.size() == window && now - s.taken_at < kKeepPeakSeconds) {
        return; // a smaller peak (or none): the last big one it caught says more, for a while
    }
    s.removed = best_removed;
    s.frames.assign(f + (best - before), f + (best - before) + window);
    s.trigger = before;
    s.reducing = best_removed > 1e-6F || best_gain < 0.9999F;
    float peak_l = 0.0F;
    float peak_r = 0.0F;
    for (const auto& fr : s.frames) {
        peak_l = std::max(peak_l, std::fabs(fr.in[0]));
        peak_r = std::max(peak_r, std::fabs(fr.in[1]));
    }
    s.channel = peak_r > peak_l ? 1 : 0;
    s.taken_at = now;
}

void draw_closeup(ImDrawList* dl, const Card& c, const Lim& dev, float ceiling_db, float lookahead_ms, float scale) {
    const ImVec2 a = c.content_min;
    const ImVec2 b = c.content_max;
    const float w = b.x - a.x;
    const float h = b.y - a.y;
    const double rate = dev.sample_rate() > 0.0 ? dev.sample_rate() : 48000.0;
    const float window_ms = std::clamp(lookahead_ms * 5.0F, 10.0F, 24.0F);
    const auto window = static_cast<std::size_t>(std::lround(window_ms * 0.001 * rate));
    CloseUp& s = closeup_of(dev);
    refresh_closeup(s, dev, window);
    const bool bypassed = dev.analyzer().readings().bypassed;
    {
        const float y = c.min.y + 5.0F * scale;
        const float limit = c.min.x + 16.0F * scale + caption_width("CLOSE-UP 00 ms");
        float right = c.max.x - 8.0F * scale;
        right = legend(dl, right, y, with_alpha(col_gr(), 0.55F), "removed", scale, limit);
        right = legend(dl, right, y, col_output(), "out", scale, limit);
        (void)legend(dl, right, y, col_input_line(), "in", scale, limit);
    }
    if (w < 40.0F || h < 40.0F) {
        return;
    }
    const float fs_small = ImGui::GetFontSize() * 0.78F;
    const float gr_h = std::clamp(h * 0.22F, 16.0F * scale, 48.0F * scale);
    const ImVec2 ga = a;                              // gain lane
    const ImVec2 gb(b.x, a.y + gr_h);
    const ImVec2 wa(a.x, gb.y + 4.0F * scale);        // wave lane
    const ImVec2 wb(b.x, b.y - fs_small - 2.0F * scale);
    const float wh = std::max(10.0F, wb.y - wa.y);
    dl->AddRectFilled(ga, gb, kPanel(), 3.0F * scale);
    dl->AddRectFilled(wa, wb, kPanel(), 3.0F * scale);
    const float ceiling = Lim::gain_for_db(ceiling_db);
    const std::size_t n = s.frames.size();
    float top = ceiling * 1.25F;
    float deepest = 0.0F;
    for (const auto& fr : s.frames) {
        top = std::max(top, std::fabs(fr.in[s.channel]) * 1.05F);
        deepest = std::min(deepest, lin_db(fr.gain[s.channel]));
    }
    const float mid = 0.5F * (wa.y + wb.y);
    const auto y_amp = [&](float v) { return mid - std::clamp(v / top, -1.0F, 1.0F) * (0.5F * wh); };
    const float gr_range = std::max(6.0F, std::ceil(-deepest / 6.0F) * 6.0F);
    const auto y_gr = [&](float g) {
        return ga.y + std::clamp(-lin_db(g) / gr_range, 0.0F, 1.0F) * gr_h;
    };
    const auto x_of = [&](std::size_t i) {
        return a.x + (n > 1 ? static_cast<float>(i) / static_cast<float>(n - 1) : 0.0F) * w;
    };
    // the time axis: milliseconds from the peak
    {
        const float ms_per_px = window_ms / w;
        const float step = ms_per_px * 70.0F * scale > 2.0F ? 5.0F : (ms_per_px * 70.0F * scale > 1.0F ? 2.0F : 1.0F);
        const float t0 = -static_cast<float>(s.trigger) / static_cast<float>(rate) * 1000.0F;
        for (float t = std::ceil(t0 / step) * step; t <= t0 + window_ms; t += step) {
            const float x = std::floor(a.x + (t - t0) / window_ms * w) + 0.5F;
            dl->AddLine(ImVec2(x, wa.y), ImVec2(x, wb.y), t == 0.0F ? kGridStrong() : kGrid());
            char tt[16];
            const float shown = std::fabs(t) < 1e-3F ? 0.0F : t; // never "-0"
            std::snprintf(tt, sizeof tt, shown > 0.0F ? "+%.0f" : "%.0f", static_cast<double>(shown));
            const float tw = ImGui::GetFont()->CalcTextSizeA(fs_small, FLT_MAX, 0.0F, tt).x;
            const float unit_x = b.x - ImGui::GetFont()->CalcTextSizeA(fs_small, FLT_MAX, 0.0F, "ms").x - 4.0F * scale;
            if (x - tw * 0.5F >= a.x && x + tw * 0.5F <= unit_x) {
                dl->AddText(nullptr, fs_small, ImVec2(std::floor(x - tw * 0.5F), wb.y + 1.0F * scale), kLabel(), tt);
            }
        }
        const char* unit = "ms";
        dl->AddText(nullptr, fs_small,
                    ImVec2(b.x - ImGui::GetFont()->CalcTextSizeA(fs_small, FLT_MAX, 0.0F, unit).x, wb.y + 1.0F * scale),
                    kLabel(), unit);
    }
    // zero and the ceiling either side
    dl->AddLine(ImVec2(wa.x, std::floor(mid) + 0.5F), ImVec2(wb.x, std::floor(mid) + 0.5F), kGrid());
    for (const float sign : {1.0F, -1.0F}) {
        const float y = std::floor(y_amp(sign * ceiling)) + 0.5F;
        dl->AddLine(ImVec2(wa.x, y), ImVec2(wb.x, y), col_ceiling(), 1.4F * scale);
    }
    ImGui::PushClipRect(a, b, true);
    if (n > 1) {
        // what the limiter removed: between the input and the output, column by column
        const int cols = std::max(1, static_cast<int>(w));
        for (int col = 0; col < cols; ++col) {
            const auto i0 = static_cast<std::size_t>(static_cast<double>(col) / cols * static_cast<double>(n - 1));
            const auto i1 = std::max(i0 + 1, static_cast<std::size_t>(static_cast<double>(col + 1) / cols *
                                                                      static_cast<double>(n - 1)));
            float hi_in = 0.0F;
            float lo_in = 0.0F;
            float hi_out = 0.0F;
            float lo_out = 0.0F;
            for (std::size_t i = i0; i <= std::min(i1, n - 1); ++i) {
                hi_in = std::max(hi_in, s.frames[i].in[s.channel]);
                lo_in = std::min(lo_in, s.frames[i].in[s.channel]);
                hi_out = std::max(hi_out, s.frames[i].out[s.channel]);
                lo_out = std::min(lo_out, s.frames[i].out[s.channel]);
            }
            const float x0 = a.x + static_cast<float>(col);
            if (hi_in > hi_out + 1e-6F) {
                dl->AddRectFilled(ImVec2(x0, y_amp(hi_in)), ImVec2(x0 + 1.0F, y_amp(hi_out)), with_alpha(col_gr(), 0.45F));
            }
            if (lo_in < lo_out - 1e-6F) {
                dl->AddRectFilled(ImVec2(x0, y_amp(lo_out)), ImVec2(x0 + 1.0F, y_amp(lo_in)), with_alpha(col_gr(), 0.45F));
            }
        }
        // the waves: one point per sample, or per pixel when there are more samples than pixels
        static std::vector<ImVec2> pts;
        const std::size_t stride = std::max<std::size_t>(1, n / std::max<std::size_t>(1, static_cast<std::size_t>(w)));
        const auto wave = [&](bool output, ImU32 col, float thickness) {
            pts.clear();
            for (std::size_t i = 0; i < n; i += stride) {
                const auto& fr = s.frames[i];
                pts.emplace_back(x_of(i), y_amp(output ? fr.out[s.channel] : fr.in[s.channel]));
            }
            dl->AddPolyline(pts.data(), static_cast<int>(pts.size()), col, thickness, ImDrawFlags_None);
        };
        wave(false, col_input_line(), 1.2F * scale);
        wave(true, col_output(), 1.8F * scale);
        // the gain lane: the reduction from the top, one column per pixel (the deepest of its samples)
        for (int col = 0; col < cols; ++col) {
            const auto i0 = static_cast<std::size_t>(static_cast<double>(col) / cols * static_cast<double>(n - 1));
            const auto i1 = std::max(i0 + 1, static_cast<std::size_t>(static_cast<double>(col + 1) / cols *
                                                                      static_cast<double>(n - 1)));
            float g = 1.0F;
            for (std::size_t i = i0; i <= std::min(i1, n - 1); ++i) {
                g = std::min(g, s.frames[i].gain[s.channel]);
            }
            const float y = y_gr(g);
            if (y > ga.y + 0.25F) {
                const float x0 = a.x + static_cast<float>(col);
                dl->AddRectFilled(ImVec2(x0, ga.y), ImVec2(x0 + 1.0F, y), with_alpha(col_gr(), 0.85F));
            }
        }
        const float tx = std::floor(x_of(s.trigger)) + 0.5F;
        dl->AddLine(ImVec2(tx, ga.y), ImVec2(tx, wb.y), with_alpha(kText(), 0.35F), 1.0F);
        // the look-ahead: the span before the peak in which the gain comes down
        const float la_px = lookahead_ms / window_ms * w;
        dl->AddRectFilled(ImVec2(tx - la_px, gb.y - 3.0F * scale), ImVec2(tx, gb.y), with_alpha(col_ceiling(), 0.8F));
    }
    // scale labels: the reduction range and the ceiling value
    {
        char t[24];
        std::snprintf(t, sizeof t, "-%.0f dB", static_cast<double>(gr_range));
        dl->AddText(nullptr, fs_small, ImVec2(a.x + 3.0F * scale, gb.y - fs_small - 1.0F * scale),
                    with_alpha(col_gr(), 0.95F), t);
        std::snprintf(t, sizeof t, "%.1f dBTP", static_cast<double>(ceiling_db));
        const float tw = ImGui::GetFont()->CalcTextSizeA(fs_small, FLT_MAX, 0.0F, t).x;
        const float y = y_amp(ceiling) - fs_small - 1.0F * scale;
        if (y > wa.y) {
            dl->AddText(nullptr, fs_small, ImVec2(wb.x - tw - 3.0F * scale, y), col_ceiling(), t);
        }
    }
    const bool live = s.updated_at >= 0.0 && ImGui::GetTime() - s.updated_at < 0.5;
    if (n == 0) {
        text_centred(dl, wa, wb, kLabel(), kWaiting);
    } else {
        const char* state = !live ? "held: the last peak" : (s.reducing ? "live: the last peak" : "live: no reduction");
        const float tw = ImGui::GetFont()->CalcTextSizeA(fs_small, FLT_MAX, 0.0F, state).x;
        dl->AddText(nullptr, fs_small, ImVec2(wa.x + 3.0F * scale, wb.y - fs_small - 2.0F * scale), kLabel(), state);
        (void)tw;
    }
    if (bypassed) {
        dl->AddRectFilled(a, b, with_alpha(kBg(), 0.7F));
        text_centred(dl, a, b, kText(), "Bypassed");
    }
    ImGui::PopClipRect();
    {
        char cap[32];
        std::snprintf(cap, sizeof cap, "CLOSE-UP %.0f ms", static_cast<double>(window_ms));
        ImGui::PushClipRect(c.min, c.max, true);
        dl->AddRectFilled(ImVec2(c.min.x + 6.0F * scale, c.min.y + 3.0F * scale),
                          ImVec2(c.min.x + 10.0F * scale + caption_width(cap), c.min.y + 5.0F * scale + fs_small),
                          kBg());
        dl->AddText(nullptr, fs_small, ImVec2(c.min.x + 8.0F * scale, c.min.y + 5.0F * scale), kLabel(), cap);
        ImGui::PopClipRect();
    }
    ImGui::SetCursorScreenPos(a);
    ImGui::InvisibleButton("##closeup", ImVec2(std::max(1.0F, w), std::max(1.0F, h)));
    if (ImGui::IsItemHovered() && n > 1) {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const auto i = static_cast<std::size_t>(std::clamp((mouse.x - a.x) / w, 0.0F, 1.0F) * static_cast<float>(n - 1));
        const auto& fr = s.frames[i];
        const float t_ms = (static_cast<float>(i) - static_cast<float>(s.trigger)) / static_cast<float>(s.rate) * 1000.0F;
        char t[96];
        std::snprintf(t, sizeof t, "%+.2f ms  in %.1f dB  out %.1f dB  gain %.1f dB", static_cast<double>(t_ms),
                      static_cast<double>(lin_db(std::fabs(fr.in[s.channel]))),
                      static_cast<double>(lin_db(std::fabs(fr.out[s.channel]))),
                      static_cast<double>(lin_db(fr.gain[s.channel])));
        readout(dl, a, b, mouse, t, scale);
    }
    tooltip(s.channel == 0
                ? "The last peak the limiter caught, sample by sample (left channel, the louder one here). Grey: the "
                  "input after the Input Gain; amber: the output; blue: the ceiling either side; red: what the limiter "
                  "removed. The top lane is the gain: it comes down during the look-ahead (the blue bar) so it is "
                  "already down when the peak arrives. Held on the last peak when the audio stops."
                : "The last peak the limiter caught, sample by sample (right channel, the louder one here). Grey: the "
                  "input after the Input Gain; amber: the output; blue: the ceiling either side; red: what the limiter "
                  "removed. The top lane is the gain: it comes down during the look-ahead (the blue bar) so it is "
                  "already down when the peak arrives. Held on the last peak when the audio stops.");
}

// ---- Meters ----------------------------------------------------------------------------------

float level_y(ImVec2 a, ImVec2 b, float db) {
    return a.y + std::clamp((kLevelTopDb - db) / (kLevelTopDb - kLevelFloorDb), 0.0F, 1.0F) * (b.y - a.y);
}

void level_bar(ImDrawList* dl, ImVec2 a, ImVec2 b, const LimiterAnalyzer::Bar& bar, ImU32 col, float scale) {
    dl->AddRectFilled(a, b, kPanel(), 2.0F * scale);
    const float y = level_y(a, b, bar.db);
    if (y < b.y) {
        dl->AddRectFilled(ImVec2(a.x, y), b, col, 2.0F * scale);
    }
    if (bar.hold_db > kLevelFloorDb) {
        const float hy = std::floor(level_y(a, b, bar.hold_db));
        dl->AddRectFilled(ImVec2(a.x, hy), ImVec2(b.x, hy + 2.0F * scale), kPeak());
    }
    const float zy = std::floor(level_y(a, b, 0.0F)) + 0.5F;
    dl->AddLine(ImVec2(a.x - 2.0F * scale, zy), ImVec2(b.x + 2.0F * scale, zy), kGridStrong());
}

void reduction_bar(ImDrawList* dl, ImVec2 a, ImVec2 b, const LimiterAnalyzer::ReductionBar& bar, float max_db,
                   float scale) {
    dl->AddRectFilled(a, b, kPanel(), 2.0F * scale);
    const float h = b.y - a.y;
    const auto y_of = [&](float db) { return a.y + std::clamp(-db / kReductionRangeDb, 0.0F, 1.0F) * h; };
    const float y = y_of(bar.db);
    if (y > a.y + 0.5F) {
        dl->AddRectFilled(a, ImVec2(b.x, y), col_gr(), 2.0F * scale);
    }
    if (bar.hold_db < -0.05F) {
        const float hy = std::floor(y_of(bar.hold_db));
        dl->AddRectFilled(ImVec2(a.x, hy - 2.0F * scale), ImVec2(b.x, hy), kPeak());
    }
    if (max_db < -0.05F) { // the deepest since the reset: a thin red tick beside the bar
        const float my = std::floor(y_of(max_db));
        dl->AddRectFilled(ImVec2(b.x + 1.0F * scale, my - 1.0F * scale), ImVec2(b.x + 5.0F * scale, my + 1.0F * scale),
                          col_gr());
    }
}

void slot_text(ImDrawList* dl, ImVec2 pos, float width, ImU32 col, const char* text) {
    const float tw = ImGui::CalcTextSize(text).x;
    ImGui::PushClipRect(pos, ImVec2(pos.x + width, pos.y + ImGui::GetFontSize() + 2.0F), true);
    dl->AddText(ImVec2(std::floor(pos.x + (width - tw) * 0.5F), pos.y), col, text);
    ImGui::PopClipRect();
}

void draw_meters(ImDrawList* dl, const Card& c, const LimiterAnalyzer::Readings& r, float ceiling_db, float scale) {
    const ImVec2 a = c.content_min;
    const ImVec2 b = c.content_max;
    const float line = ImGui::GetFontSize() + 2.0F * scale;
    const float lamp_h = ImGui::GetFrameHeight();
    const float rows_below = line + 3.0F * scale + line + 6.0F * scale + lamp_h; // values, max GR, lamp
    const float bars_h = std::max(30.0F * scale, b.y - a.y - line - rows_below);
    const float col_w = (b.x - a.x) / 3.0F;
    const float bar_w = std::clamp(col_w * 0.42F, 8.0F * scale, 22.0F * scale);
    struct Col {
        const char* label;
        const char* tip;
    };
    const std::array<Col, 3> cols{{
        {"IN", "Input true peak after the Input Gain, with a held peak"},
        {"GR", "Gain reduction (from the top), with a held peak; the red tick beside it is the deepest since the "
               "last reset"},
        {"OUT", "Output true peak (4x oversampled) with a held peak; the blue mark is the ceiling it never passes"},
    }};
    char v[24];
    for (std::size_t i = 0; i < cols.size(); ++i) {
        const float cx = a.x + col_w * (static_cast<float>(i) + 0.5F);
        const ImVec2 la(a.x + col_w * static_cast<float>(i), a.y);
        slot_text(dl, la, col_w, kLabel(), cols[i].label);
        const ImVec2 ba(std::floor(cx - bar_w * 0.5F), a.y + line);
        const ImVec2 bb(ba.x + bar_w, ba.y + bars_h);
        float value = 0.0F;
        if (i == 0) {
            level_bar(dl, ba, bb, r.input, with_alpha(kText(), 0.5F), scale);
            value = r.input.hold_db;
        } else if (i == 1) {
            reduction_bar(dl, ba, bb, r.reduction, r.max_reduction_db, scale);
            value = r.reduction.hold_db;
        } else {
            level_bar(dl, ba, bb, r.output, col_output(), scale);
            const float cy = std::floor(level_y(ba, bb, ceiling_db)) + 0.5F;
            dl->AddLine(ImVec2(ba.x - 4.0F * scale, cy), ImVec2(bb.x + 4.0F * scale, cy), col_ceiling(), 2.0F * scale);
            value = r.output.hold_db;
        }
        (void)db_text(value, v, sizeof v);
        slot_text(dl, ImVec2(la.x, bb.y + 3.0F * scale), col_w, kText(), v);
        ImGui::SetCursorScreenPos(ImVec2(la.x, ba.y));
        ImGui::PushID(static_cast<int>(i));
        ImGui::InvisibleButton("##meter", ImVec2(col_w, bars_h));
        ImGui::PopID();
        tooltip(cols[i].tip);
    }
    // the deepest reduction since the last reset
    float y = a.y + line + bars_h + line + 6.0F * scale;
    {
        char t[32];
        std::snprintf(t, sizeof t, "%.1f dB", static_cast<double>(r.max_reduction_db > -0.05F ? 0.0F : r.max_reduction_db));
        ImGui::PushClipRect(ImVec2(a.x, y), ImVec2(b.x, y + line), true);
        dl->AddText(ImVec2(a.x, y), kLabel(), "Max GR");
        text_right(dl, std::max(b.x, a.x + ImGui::CalcTextSize("Max GR -00.0 dB").x), y, col_gr(), t);
        ImGui::PopClipRect();
        ImGui::SetCursorScreenPos(ImVec2(a.x, y));
        ImGui::InvisibleButton("##maxgr", ImVec2(std::max(1.0F, b.x - a.x), line));
        tooltip("The deepest gain reduction since the last reset (Reset max)");
    }
    // the over lamp: dark while the output stays within the guarantee
    y += line;
    {
        const bool lit = r.over_lamp > 0.0F && !r.bypassed;
        const ImVec2 la(a.x, y);
        const ImVec2 lb(b.x, std::min(b.y, y + lamp_h));
        dl->AddRectFilled(la, lb, lit ? kRed() : kPanel(), 4.0F * scale);
        dl->AddRect(la, lb, lit ? kRed() : ink(30), 4.0F * scale);
        char t[48];
        if (lit) {
            std::snprintf(t, sizeof t, "OVER");
        } else {
            std::snprintf(t, sizeof t, "%s", r.overs > 0 ? "over (since reset)" : "no over");
        }
        ImGui::PushClipRect(la, lb, true);
        text_centred(dl, la, lb, lit ? text_on(kRed()) : (r.overs > 0 ? kRed() : kLabel()), t);
        ImGui::PopClipRect();
        ImGui::SetCursorScreenPos(la);
        ImGui::InvisibleButton("##over", ImVec2(std::max(1.0F, lb.x - la.x), std::max(1.0F, lb.y - la.y)));
        char tip[200];
        std::snprintf(tip, sizeof tip,
                      "Lights when the output's true peak passes the ceiling by more than %.1f dB (it should never). "
                      "Overs since the reset: %llu; samples the safety stage clipped: %llu",
                      static_cast<double>(LimiterAnalyzer::kOverToleranceDb),
                      static_cast<unsigned long long>(r.overs), static_cast<unsigned long long>(r.safety_clips));
        tooltip(tip);
    }
}

void lufs_text(double lufs, char* buf, std::size_t n) {
    if (!std::isfinite(lufs) || lufs < -99.0) {
        std::snprintf(buf, n, "--");
    } else {
        std::snprintf(buf, n, "%.1f", lufs);
    }
}

} // namespace

void draw_limiter_editor(const BaccanLimiter& dev, ImVec2 size, const ParamSetter& set_param) {
    const Style style = editor_style(size);
    const float scale = style.scale;
    dev.update_analysis();
    const LimiterAnalyzer::Readings& r = dev.analyzer().readings();
    const float ceiling_db = Lim::ceiling_db_for(dev.get_param_normalized(Lim::Ceiling));
    const float lookahead_ms = Lim::lookahead_ms_for(dev.get_param_normalized(Lim::Lookahead));
    const std::uint32_t latency = dev.latency_samples();
    const double rate = dev.sample_rate() > 0.0 ? dev.sample_rate() : 48000.0;

    const auto controls = [&]() {
        ControlRow row(style);
        param_slider(row, style, "Input Gain", Lim::InputGain, dev, set_param);
        tooltip("Pushes the signal into the limiter: more gain, more reduction, a louder result at the same "
                "ceiling");
        param_slider(row, style, "Ceiling", Lim::Ceiling, dev, set_param);
        tooltip("The output level the limiter never passes, as a true peak (dBTP). -1 dBTP suits streaming");
        param_slider(row, style, "Release", Lim::Release, dev, set_param);
        tooltip("How fast the gain returns after a peak (after a short hold). With Auto it is the release of "
                "sustained reduction; single peaks return faster");
        toggle(row, style, "Auto release", "Auto off", "Auto on", Lim::AutoRelease, dev, set_param);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Program-dependent release: short peaks recover quickly, sustained loud passages "
                              "at the release time, so the limiter neither pumps nor distorts");
        }
        param_slider(row, style, "Look-ahead", Lim::Lookahead, dev, set_param);
        {
            char t[160];
            std::snprintf(t, sizeof t,
                          "How long before a peak the gain starts to come down. It delays the audio by %.2f ms "
                          "(%u samples); the mixer compensates for it on the other tracks",
                          static_cast<double>(latency) / rate * 1000.0, latency);
            tooltip(t);
        }
        param_slider(row, style, "Stereo Link", Lim::StereoLink, dev, set_param);
        tooltip("100 %: both channels get the same reduction (the image stays put). Lower: each channel is "
                "limited more on its own");
        row.next(button_width("Reset max"));
        ImGui::BeginGroup();
        if (!style.compact) {
            control_label("READINGS");
        }
        if (ImGui::Button("Reset max")) {
            dev.request_reset(); // readings only: nothing in the project changes
        }
        tooltip("Clear the deepest reduction, the output maxima, the overs and the integrated loudness");
        ImGui::EndGroup();
    };

    // ---- readings line: each number in its own slot ----
    const auto readings = [&]() {
        ImGui::Dummy(ImVec2(0.0F, 2.0F * scale));
        char gr[24];
        char gr_max[24];
        char lat[40];
        char tp[24];
        char m[24];
        char st[24];
        std::snprintf(gr, sizeof gr, "%.1f", static_cast<double>(r.reduction.db > -0.05F ? 0.0F : r.reduction.db));
        std::snprintf(gr_max, sizeof gr_max, "%.1f",
                      static_cast<double>(r.max_reduction_db > -0.05F ? 0.0F : r.max_reduction_db));
        std::snprintf(lat, sizeof lat, "%.2f ms  %u smp", static_cast<double>(latency) / rate * 1000.0, latency);
        (void)db_text(r.max_output_true_peak_db, tp, sizeof tp);
        lufs_text(r.momentary_lufs, m, sizeof m);
        lufs_text(r.short_term_lufs, st, sizeof st);
        struct Item {
            const char* label;
            const char* value;
            const char* unit;
            const char* tip;
            const char* widest;
        };
        const std::array<Item, 6> items{{
            {"GR", gr, "dB", "Gain reduction now", "-00.0"},
            {"Max", gr_max, "dB", "The deepest gain reduction since the last reset", "-00.0"},
            {"Latency", lat, "", "The delay the look-ahead adds (the mixer compensates for it)", "0.00 ms  0000 smp"},
            {"True peak", tp, "dBTP", "Highest output true peak (4x oversampled) since the last reset", "-000.0"},
            {"Momentary", m, "LUFS", "Output loudness over the last 400 ms (EBU R128)", "-000.0"},
            {"Short-term", st, "LUFS", "Output loudness over the last 3 s (EBU R128)", "-000.0"},
        }};
        ControlRow row(style);
        for (const Item& it : items) {
            const float num_w = ImGui::CalcTextSize(it.widest).x;
            const float w = ImGui::CalcTextSize(it.label).x + num_w + ImGui::CalcTextSize(it.unit).x + 12.0F * scale;
            row.next(w);
            ImGui::BeginGroup();
            ImGui::AlignTextToFramePadding();
            ImGui::PushStyleColor(ImGuiCol_Text, kLabel());
            ImGui::TextUnformatted(it.label);
            ImGui::PopStyleColor();
            ImGui::SameLine(0.0F, 4.0F * scale);
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            const float tw = ImGui::CalcTextSize(it.value).x;
            ImGui::SetCursorScreenPos(ImVec2(pos.x + num_w - tw, pos.y));
            ImGui::TextUnformatted(it.value);
            ImGui::SameLine(0.0F, 0.0F);
            ImGui::SetCursorScreenPos(ImVec2(pos.x + num_w + 4.0F * scale, pos.y));
            ImGui::PushStyleColor(ImGuiCol_Text, kLabel());
            ImGui::TextUnformatted(it.unit);
            ImGui::PopStyleColor();
            ImGui::EndGroup();
            tooltip(it.tip);
        }
    };

    // ---- cards: history, close-up, meters; 3 -> 2 -> 1 columns ----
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
    const float meter_w = std::clamp(w * 0.2F, 160.0F * scale, 220.0F * scale);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float room = avail.y;
    const bool fill = window && room > 220.0F * scale;
    float total_h = 0.0F;
    ImVec2 hist_pos;
    ImVec2 hist_size;
    ImVec2 close_pos;
    ImVec2 close_size;
    ImVec2 meter_pos;
    ImVec2 meter_size;
    if (columns == 3) {
        const float h = fill ? std::max(220.0F * scale, room) : std::clamp(w * 0.3F, 220.0F * scale, 340.0F * scale);
        const float rest = w - meter_w - 2.0F * gap;
        const float close_w = std::floor(rest * 0.42F);
        const float hist_w = rest - close_w;
        hist_pos = origin;
        hist_size = ImVec2(hist_w, h);
        close_pos = ImVec2(origin.x + hist_w + gap, origin.y);
        close_size = ImVec2(close_w, h);
        meter_pos = ImVec2(close_pos.x + close_w + gap, origin.y);
        meter_size = ImVec2(meter_w, h);
        total_h = h;
    } else if (columns == 2) {
        const float left_w = w - meter_w - gap;
        const float row2 = std::clamp(left_w * 0.6F, 210.0F * scale, 280.0F * scale);
        const float hist_h = fill ? std::max(130.0F * scale, room - row2 - gap)
                                  : std::clamp(w * 0.32F, 140.0F * scale, 230.0F * scale);
        hist_pos = origin;
        hist_size = ImVec2(w, hist_h);
        close_pos = ImVec2(origin.x, origin.y + hist_h + gap);
        close_size = ImVec2(left_w, row2);
        meter_pos = ImVec2(origin.x + left_w + gap, close_pos.y);
        meter_size = ImVec2(meter_w, row2);
        total_h = hist_h + gap + row2;
    } else {
        // narrow: history, close-up and meters stacked, each as wide as the panel
        const float hist_h = std::clamp(w * 0.5F, 120.0F * scale, 200.0F * scale);
        const float close_h = std::clamp(w * 0.6F, 150.0F * scale, 240.0F * scale);
        const float meter_h = 230.0F * scale;
        hist_pos = origin;
        hist_size = ImVec2(w, hist_h);
        close_pos = ImVec2(origin.x, origin.y + hist_h + gap);
        close_size = ImVec2(w, close_h);
        meter_pos = ImVec2(origin.x, close_pos.y + close_h + gap);
        meter_size = ImVec2(w, meter_h);
        total_h = hist_h + close_h + meter_h + 2.0F * gap;
    }
    const Card hist = card(dl, hist_pos, hist_size, "HISTORY", scale);
    draw_history(dl, hist, dev, ceiling_db, set_param, scale);
    const Card close = card(dl, close_pos, close_size, "", scale);
    draw_closeup(dl, close, dev, ceiling_db, lookahead_ms, scale);
    const Card meters = card(dl, meter_pos, meter_size, "METERS", scale);
    draw_meters(dl, meters, r, ceiling_db, scale);
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(ImVec2(w, total_h));
    if (!window) {
        ImGui::Dummy(ImVec2(0.0F, 2.0F * scale));
        controls();
        readings();
    }
}

} // namespace baccan::fx
