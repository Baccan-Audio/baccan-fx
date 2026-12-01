// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Editor of Baccan Spectrum: the FFT curve, the scrolling spectrogram (time left to right) and
// both over one frequency axis (curve above, history flowing down below it).
#include "analyzer_widgets.hpp"

#include <array>
#include <vector>

namespace baccan::fx {

namespace {

using namespace widgets;

constexpr float kFmin = SpectrogramAnalyzer::kFmin;
constexpr float kFmax = SpectrogramAnalyzer::kFmax;
constexpr float kCurveTopDb = 6.0F;
constexpr float kMapTopDb = 0.0F;

struct Rect {
    ImVec2 a;
    ImVec2 b;
    [[nodiscard]] float w() const { return b.x - a.x; }
    [[nodiscard]] float h() const { return b.y - a.y; }
    [[nodiscard]] bool contains(ImVec2 p) const { return p.x >= a.x && p.x <= b.x && p.y >= a.y && p.y <= b.y; }
};

struct FrequencyLabel {
    float hz;
    const char* text;
};
constexpr std::array<FrequencyLabel, 10> kFrequencyLabels{{{20.0F, "20"},
                                                           {50.0F, "50"},
                                                           {100.0F, "100"},
                                                           {200.0F, "200"},
                                                           {500.0F, "500"},
                                                           {1000.0F, "1k"},
                                                           {2000.0F, "2k"},
                                                           {5000.0F, "5k"},
                                                           {10000.0F, "10k"},
                                                           {20000.0F, "20k"}}};

/// 0..1 along the logarithmic frequency axis.
float frequency_position(float hz) {
    return std::log(std::max(hz, kFmin) / kFmin) / std::log(kFmax / kFmin);
}
float frequency_at(float position) { return kFmin * std::pow(kFmax / kFmin, position); }

const char* note_name(float freq, char* buf, std::size_t n) {
    static constexpr const char* kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (freq < 8.0F) {
        buf[0] = '\0';
        return buf;
    }
    const int midi = static_cast<int>(std::lround(69.0 + 12.0 * std::log2(static_cast<double>(freq) / 440.0)));
    std::snprintf(buf, n, "%s%d", kNames[((midi % 12) + 12) % 12], midi / 12 - 1);
    return buf;
}

void frequency_text(float f, char* buf, std::size_t n) {
    if (f >= 1000.0F) {
        std::snprintf(buf, n, "%.2f kHz", static_cast<double>(f / 1000.0F));
    } else {
        std::snprintf(buf, n, "%.0f Hz", static_cast<double>(f));
    }
}

void vertical_frequency_grid(ImDrawList* dl, const Rect& r, ImU32 minor, ImU32 major) {
    for (float decade = 10.0F; decade < kFmax; decade *= 10.0F) {
        for (int m = 1; m <= 9; ++m) {
            const float f = decade * static_cast<float>(m);
            if (f < kFmin || f > kFmax) {
                continue;
            }
            const float x = r.a.x + frequency_position(f) * r.w();
            dl->AddLine(ImVec2(x, r.a.y), ImVec2(x, r.b.y), m == 1 ? major : minor);
        }
    }
}

/// Frequency labels under `r`, skipping those that would touch the previous one.
void frequency_labels_below(ImDrawList* dl, const Rect& r, float scale) {
    float used = -1e9F;
    for (const FrequencyLabel& l : kFrequencyLabels) {
        const float tw = ImGui::CalcTextSize(l.text).x;
        const float x = std::clamp(r.a.x + frequency_position(l.hz) * r.w() - tw * 0.5F, r.a.x, r.b.x - tw);
        if (x < used + 6.0F * scale) {
            continue;
        }
        used = x + tw;
        dl->AddText(ImVec2(x, r.b.y + 2.0F * scale), kLabel(), l.text);
    }
}

// ---- curve ----------------------------------------------------------------------------------
void draw_curve(ImDrawList* dl, const Rect& r, const SpectrumAnalyzer& an, double sr, float floor_db,
                bool show_hold, bool have, bool hovered, float scale) {
    const auto db_y = [&](float db) {
        return r.a.y + (kCurveTopDb - std::clamp(db, floor_db, kCurveTopDb)) / (kCurveTopDb - floor_db) * r.h();
    };
    vertical_frequency_grid(dl, r, kGrid(), kGridStrong());
    const float line_h = ImGui::GetFontSize() * 1.25F;
    float step = 10.0F;
    while (step / (kCurveTopDb - floor_db) * r.h() < line_h && step < 60.0F) {
        step += 10.0F;
    }
    for (float db = 0.0F; db >= floor_db; db -= step) {
        dl->AddLine(ImVec2(r.a.x, db_y(db)), ImVec2(r.b.x, db_y(db)), db == 0.0F ? kGridStrong() : kGrid());
        char t[16];
        std::snprintf(t, sizeof(t), "%.0f", static_cast<double>(db));
        const float y = std::min(db_y(db) - ImGui::GetFontSize() * 0.5F, r.b.y - ImGui::GetFontSize());
        text_right(dl, r.a.x - 6.0F * scale, y, kLabel(), t);
    }
    if (!have) {
        text_centred(dl, r.a, r.b, kLabel(), kWaiting);
        return;
    }

    // columns: one value per ~2 px, the maximum of the bins under the column
    const std::vector<float>& sm = an.smoothed();
    const std::vector<float>& pk = an.peaks();
    const std::size_t bins = an.bins();
    const float bin_hz = static_cast<float>(sr) / static_cast<float>(an.fft_size());
    const int cols = std::max(8, static_cast<int>(r.w() / (2.0F * scale)));
    std::vector<ImVec2> line;
    std::vector<ImVec2> peak_line;
    line.reserve(static_cast<std::size_t>(cols) + 1U);
    peak_line.reserve(static_cast<std::size_t>(cols) + 1U);
    for (int c = 0; c <= cols; ++c) {
        const float t0 = static_cast<float>(c) / static_cast<float>(cols);
        const float t1 = static_cast<float>(c + 1) / static_cast<float>(cols);
        const float b0 = frequency_at(t0) / bin_hz;
        const float b1 = frequency_at(t1) / bin_hz;
        float v = -200.0F;
        float p = -200.0F;
        if (b1 - b0 < 1.0F) { // narrower than a bin: interpolate between the neighbours
            const float bc = 0.5F * (b0 + b1);
            const auto i0 = static_cast<std::size_t>(std::clamp(bc, 0.0F, static_cast<float>(bins - 2)));
            const float fr = std::clamp(bc - static_cast<float>(i0), 0.0F, 1.0F);
            v = sm[i0] + (sm[i0 + 1] - sm[i0]) * fr;
            p = pk[i0] + (pk[i0 + 1] - pk[i0]) * fr;
        } else {
            const auto i0 = static_cast<std::size_t>(std::clamp(b0, 0.0F, static_cast<float>(bins - 1)));
            const auto i1 = static_cast<std::size_t>(std::clamp(b1, 0.0F, static_cast<float>(bins - 1)));
            for (std::size_t i = i0; i <= i1; ++i) {
                v = std::max(v, sm[i]);
                p = std::max(p, pk[i]);
            }
        }
        const float x = r.a.x + r.w() * t0;
        line.emplace_back(x, db_y(v));
        peak_line.emplace_back(x, db_y(p));
    }

    dl->PushClipRect(r.a, ImVec2(r.b.x, r.b.y + 1.0F), true);
    for (std::size_t i = 0; i + 1 < line.size(); ++i) { // vertical gradient under the curve
        const float top = std::min(line[i].y, line[i + 1].y);
        dl->AddRectFilledMultiColor(ImVec2(line[i].x, top), ImVec2(line[i + 1].x, r.b.y),
                                    with_alpha(kAmber(), 0.46F), with_alpha(kAmber(), 0.46F),
                                    with_alpha(kAmber(), 0.02F), with_alpha(kAmber(), 0.02F));
    }
    if (show_hold) {
        dl->AddPolyline(peak_line.data(), static_cast<int>(peak_line.size()), kPeak(), 1.0F, ImDrawFlags_None);
    }
    dl->AddPolyline(line.data(), static_cast<int>(line.size()), kAmberHi(), 1.6F * scale, ImDrawFlags_None);
    dl->PopClipRect();

    const ImVec2 m = ImGui::GetIO().MousePos;
    if (hovered && r.contains(m)) {
        const float f = frequency_at((m.x - r.a.x) / r.w());
        const auto bi = static_cast<std::size_t>(std::clamp(f / bin_hz + 0.5F, 0.0F, static_cast<float>(bins - 1)));
        const float db = sm[bi];
        dl->AddLine(ImVec2(m.x, r.a.y), ImVec2(m.x, r.b.y), ink(60));
        dl->AddCircleFilled(ImVec2(m.x, db_y(db)), 3.5F * scale, kAmberHi());
        char freq[24];
        char note[16];
        char level[16];
        char text[96];
        frequency_text(f, freq, sizeof(freq));
        std::snprintf(text, sizeof(text), "%s   %s   %s dB", freq, note_name(f, note, sizeof(note)),
                      db_text(db, level, sizeof(level)));
        readout(dl, r.a, r.b, m, text, scale);
    }
}

// ---- spectrogram ----------------------------------------------------------------------------
constexpr int kColours = 64;

/// Dark to bright, ending in the editor's amber: the colour of level `i` of `kColours`.
const std::array<ImU32, kColours>& colour_map() {
    static const std::array<ImU32, kColours> map = [] {
        struct Stop {
            float at;
            float r, g, b;
        };
        constexpr std::array<Stop, 7> stops{{{0.00F, 12, 13, 16},
                                             {0.20F, 34, 18, 72},
                                             {0.42F, 104, 26, 104},
                                             {0.60F, 186, 52, 78},
                                             {0.76F, 232, 112, 38},
                                             {0.90F, 249, 188, 62},
                                             {1.00F, 255, 246, 205}}};
        std::array<ImU32, kColours> out{};
        for (int i = 0; i < kColours; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kColours - 1);
            std::size_t s = 0;
            while (s + 2 < stops.size() && t > stops[s + 1].at) {
                ++s;
            }
            const float f = std::clamp((t - stops[s].at) / (stops[s + 1].at - stops[s].at), 0.0F, 1.0F);
            const auto mix = [&](float a, float b) { return static_cast<int>(a + (b - a) * f + 0.5F); };
            out[static_cast<std::size_t>(i)] =
                IM_COL32(mix(stops[s].r, stops[s + 1].r), mix(stops[s].g, stops[s + 1].g),
                         mix(stops[s].b, stops[s + 1].b), 255);
        }
        return out;
    }();
    return map;
}

/// The colour map is dark in both themes, so the lines and text drawn over it stay light.
ImU32 on_map(int alpha) { return IM_COL32(255, 255, 255, alpha); }
constexpr ImU32 kMapLabel = IM_COL32(138, 144, 156, 255);

int colour_index(float db, float floor_db) {
    const float t = (db - floor_db) / (kMapTopDb - floor_db);
    return static_cast<int>(std::clamp(t, 0.0F, 1.0F) * static_cast<float>(kColours - 1));
}

/// Fills `r` with an `nx` x `ny` grid; `level(ix, iy)` (iy 0 at the top) is a colour index. Equal
/// neighbours of a column become one rectangle and the floor colour is the background, so silence
/// costs nothing.
template <typename Level> void draw_cells(ImDrawList* dl, const Rect& r, int nx, int ny, const Level& level) {
    const auto& map = colour_map();
    dl->AddRectFilled(r.a, r.b, map[0]);
    static std::vector<int> column; // UI thread only
    column.resize(static_cast<std::size_t>(ny));
    const float cw = r.w() / static_cast<float>(nx);
    const float ch = r.h() / static_cast<float>(ny);
    for (int ix = 0; ix < nx; ++ix) {
        int runs = 0;
        for (int iy = 0; iy < ny; ++iy) {
            const int v = level(ix, iy);
            column[static_cast<std::size_t>(iy)] = v;
            if (v > 0 && (iy == 0 || column[static_cast<std::size_t>(iy - 1)] != v)) {
                ++runs;
            }
        }
        if (runs == 0) {
            continue;
        }
        const float x0 = std::floor(r.a.x + cw * static_cast<float>(ix));
        const float x1 = std::floor(r.a.x + cw * static_cast<float>(ix + 1));
        dl->PrimReserve(runs * 6, runs * 4);
        int from = 0;
        for (int iy = 1; iy <= ny; ++iy) {
            const int v = column[static_cast<std::size_t>(from)];
            if (iy < ny && column[static_cast<std::size_t>(iy)] == v) {
                continue;
            }
            if (v > 0) {
                dl->PrimRect(ImVec2(x0, std::floor(r.a.y + ch * static_cast<float>(from))),
                             ImVec2(x1, std::floor(r.a.y + ch * static_cast<float>(iy))),
                             map[static_cast<std::size_t>(v)]);
            }
            from = iy;
        }
    }
}

/// Source index range [first, end) of display cell `i` of `n` over `total` source cells.
std::pair<std::size_t, std::size_t> source_range(int i, int n, std::size_t total) {
    const std::size_t first = static_cast<std::size_t>(i) * total / static_cast<std::size_t>(n);
    const std::size_t end = static_cast<std::size_t>(i + 1) * total / static_cast<std::size_t>(n);
    return {first, std::max(end, first + 1)};
}

/// The loudest level of the source cells in the ranges, tilt applied; -200 where there is none.
float cell_level(const SpectrogramAnalyzer& sg, std::pair<std::size_t, std::size_t> ages,
                 std::pair<std::size_t, std::size_t> rows, const std::array<float, SpectrogramAnalyzer::kRows>& tilt) {
    float v = -200.0F;
    for (std::size_t age = ages.first; age < ages.second && age < sg.columns(); ++age) {
        const float* column = sg.column(age);
        for (std::size_t row = rows.first; row < rows.second; ++row) {
            v = std::max(v, column[row] + tilt[row]);
        }
    }
    return v;
}

std::array<float, SpectrogramAnalyzer::kRows> row_tilt(float db_per_octave) {
    std::array<float, SpectrogramAnalyzer::kRows> t{};
    for (std::size_t row = 0; row < t.size(); ++row) {
        t[row] = db_per_octave * std::log2(SpectrogramAnalyzer::row_centre_hz(row) / 1000.0F);
    }
    return t;
}

void spectrogram_readout(ImDrawList* dl, const Rect& r, const SpectrogramAnalyzer& sg, float hz, float age_columns,
                         float tilt_db_per_octave, float scale) {
    const ImVec2 m = ImGui::GetIO().MousePos;
    const auto age = static_cast<std::size_t>(std::max(0.0F, age_columns));
    char freq[24];
    char note[16];
    char level[16];
    char text[112];
    frequency_text(hz, freq, sizeof(freq));
    const std::size_t row = SpectrogramAnalyzer::row_for_hz(hz);
    const float db = age < sg.columns()
                         ? sg.column(age)[row] + tilt_db_per_octave * std::log2(hz / 1000.0F)
                         : -200.0F;
    std::snprintf(text, sizeof(text), "%s   %s   -%.2f s   %s dB", freq, note_name(hz, note, sizeof(note)),
                  static_cast<double>(age) * sg.column_seconds(),
                  db_text(db <= -190.0F ? -200.0F : db, level, sizeof(level)));
    dl->AddLine(ImVec2(m.x, r.a.y), ImVec2(m.x, r.b.y), on_map(50));
    dl->AddLine(ImVec2(r.a.x, m.y), ImVec2(r.b.x, m.y), on_map(50));
    readout(dl, r.a, r.b, m, text, scale);
}

/// Time to the right (newest at the right edge), frequency upwards.
void draw_scrolling(ImDrawList* dl, const Rect& r, const SpectrogramAnalyzer& sg, float floor_db,
                    float tilt_db_per_octave, bool hovered, float scale) {
    const auto tilt = row_tilt(tilt_db_per_octave);
    const float px = 2.0F * scale;
    const int nx = std::clamp(static_cast<int>(r.w() / px), 1, static_cast<int>(SpectrogramAnalyzer::kColumns));
    const int ny = std::clamp(static_cast<int>(r.h() / px), 1, static_cast<int>(SpectrogramAnalyzer::kRows));
    draw_cells(dl, r, nx, ny, [&](int ix, int iy) {
        const auto ages = source_range(nx - 1 - ix, nx, SpectrogramAnalyzer::kColumns);
        const auto rows = source_range(ny - 1 - iy, ny, SpectrogramAnalyzer::kRows);
        return colour_index(cell_level(sg, ages, rows, tilt), floor_db);
    });
    // frequency axis on the left
    float used = 1e9F;
    for (const FrequencyLabel& l : kFrequencyLabels) {
        const float y = r.b.y - frequency_position(l.hz) * r.h();
        const float ty = std::clamp(y - ImGui::GetFontSize() * 0.5F, r.a.y, r.b.y - ImGui::GetFontSize());
        if (ty + ImGui::GetFontSize() > used) {
            continue;
        }
        used = ty;
        text_right(dl, r.a.x - 6.0F * scale, ty, kLabel(), l.text);
        dl->AddLine(ImVec2(r.a.x, y), ImVec2(r.b.x, y), on_map(18));
    }
    // time axis below
    const float history = sg.history_seconds();
    const int ticks = r.w() > 600.0F * scale ? 8 : 4;
    for (int i = 0; i <= ticks; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(ticks);
        char text[16];
        if (i == ticks) {
            std::snprintf(text, sizeof(text), "now");
        } else {
            std::snprintf(text, sizeof(text), "-%.1f s", static_cast<double>(history * (1.0F - t)));
        }
        const float tw = ImGui::CalcTextSize(text).x;
        const float x = r.a.x + t * r.w();
        dl->AddText(ImVec2(std::clamp(x - tw * 0.5F, r.a.x, r.b.x - tw), r.b.y + 2.0F * scale), kLabel(), text);
    }
    const ImVec2 m = ImGui::GetIO().MousePos;
    if (sg.columns() == 0) {
        text_centred(dl, r.a, r.b, kMapLabel, kWaiting);
    } else if (hovered && r.contains(m)) {
        const float hz = frequency_at((r.b.y - m.y) / r.h());
        const float age = (r.b.x - m.x) / r.w() * static_cast<float>(SpectrogramAnalyzer::kColumns);
        spectrogram_readout(dl, r, sg, hz, age, tilt_db_per_octave, scale);
    }
}

/// Frequency to the right (the same axis as the curve above), time downwards (newest on top).
void draw_waterfall(ImDrawList* dl, const Rect& r, const SpectrogramAnalyzer& sg, float floor_db,
                    float tilt_db_per_octave, bool hovered, float scale) {
    const auto tilt = row_tilt(tilt_db_per_octave);
    const float px = 2.0F * scale;
    const int nx = std::clamp(static_cast<int>(r.w() / px), 1, static_cast<int>(SpectrogramAnalyzer::kRows));
    const int ny = std::clamp(static_cast<int>(r.h() / px), 1, static_cast<int>(SpectrogramAnalyzer::kColumns));
    draw_cells(dl, r, nx, ny, [&](int ix, int iy) {
        const auto rows = source_range(ix, nx, SpectrogramAnalyzer::kRows);
        const auto ages = source_range(iy, ny, SpectrogramAnalyzer::kColumns);
        return colour_index(cell_level(sg, ages, rows, tilt), floor_db);
    });
    vertical_frequency_grid(dl, r, IM_COL32(255, 255, 255, 0), on_map(22));
    const float history = sg.history_seconds();
    for (const float t : {0.0F, 0.5F, 1.0F}) {
        char text[16];
        if (t == 0.0F) {
            std::snprintf(text, sizeof(text), "now");
        } else {
            std::snprintf(text, sizeof(text), "-%.0f s", static_cast<double>(history * t));
        }
        const float y = std::clamp(r.a.y + t * r.h() - ImGui::GetFontSize() * 0.5F, r.a.y,
                                   r.b.y - ImGui::GetFontSize());
        text_right(dl, r.a.x - 6.0F * scale, y, kLabel(), text);
    }
    const ImVec2 m = ImGui::GetIO().MousePos;
    if (sg.columns() == 0) {
        text_centred(dl, r.a, r.b, kMapLabel, kWaiting);
    } else if (hovered && r.contains(m)) {
        const float hz = frequency_at((m.x - r.a.x) / r.w());
        const float age = (m.y - r.a.y) / r.h() * static_cast<float>(SpectrogramAnalyzer::kColumns);
        spectrogram_readout(dl, r, sg, hz, age, tilt_db_per_octave, scale);
    }
}

/// The level legend of the spectrogram, in the strip `r`.
void draw_colour_bar(ImDrawList* dl, const Rect& r, float floor_db, float scale) {
    const Rect bar{r.a, ImVec2(r.a.x + 8.0F * scale, r.b.y)};
    draw_cells(dl, bar, 1, kColours, [](int, int iy) { return kColours - 1 - iy; });
    for (int i = 0; i <= 4; ++i) {
        const float t = static_cast<float>(i) / 4.0F;
        char text[16];
        std::snprintf(text, sizeof(text), "%.0f", static_cast<double>(kMapTopDb + (floor_db - kMapTopDb) * t));
        const float y = std::clamp(bar.a.y + t * bar.h() - ImGui::GetFontSize() * 0.5F, bar.a.y,
                                   bar.b.y - ImGui::GetFontSize());
        dl->AddText(ImVec2(bar.b.x + 4.0F * scale, y), kLabel(), text);
    }
}

} // namespace

void draw_spectrum_editor(const BaccanSpectrum& dev, ImVec2 size, const ParamSetter& set_param) {
    const Style style = editor_style(size);
    const float scale = style.scale;
    const SpectrumView view = BaccanSpectrum::view_for(dev.get_param_normalized(BaccanSpectrum::View));
    const bool curve = view != SpectrumView::Spectrogram;
    const bool map = view != SpectrumView::Curve;

    // ---- controls ---------------------------------------------------------------------------
    {
        ControlRow row(style);
        segmented(row, style, "VIEW", BaccanSpectrum::View, dev,
                  {"Curve", "Spectrogram", "Both"}, set_param);
        segmented(row, style, "FFT", BaccanSpectrum::FftSize, dev, {"1k", "2k", "4k", "8k", "16k"}, set_param);
        segmented(row, style, "CHANNEL", BaccanSpectrum::Channel, dev, {"L+R", "Mid", "Side", "L", "R"}, set_param);
        if (curve) {
            param_slider(row, style, "Smooth", BaccanSpectrum::Smoothing, dev, set_param);
            param_slider(row, style, "Hold", BaccanSpectrum::PeakHold, dev, set_param);
        }
        if (map) {
            param_slider(row, style, "History", BaccanSpectrum::History, dev, set_param);
        }
        param_slider(row, style, "Range", BaccanSpectrum::Range, dev, set_param);
        param_slider(row, style, "Slope", BaccanSpectrum::Slope, dev, set_param);
    }

    // ---- plot rectangle ---------------------------------------------------------------------
    const ImVec2 total = plot_size(size, style);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + total.x, origin.y + total.y), kBg(), 8.0F * scale);
    ImGui::InvisibleButton("##spectrum_plot", total);
    const bool hovered = ImGui::IsItemHovered();

    const bool legend = view == SpectrumView::Spectrogram && total.x > 620.0F * scale;
    const float left_pad = map ? 46.0F * scale : 38.0F * scale;
    const float right_pad = legend ? 52.0F * scale : 10.0F * scale;
    const float bottom_pad = ImGui::GetFontSize() + 4.0F * scale;
    const Rect inner{ImVec2(origin.x + left_pad, origin.y + 8.0F * scale),
                     ImVec2(origin.x + total.x - right_pad, origin.y + total.y - bottom_pad)};

    const double sr = dev.sample_rate();
    const float floor_db = BaccanSpectrum::floor_db_for(dev.get_param_normalized(BaccanSpectrum::Range));
    const SpectrumAnalyzer::Settings st = dev.analyzer_settings();

    Rect curve_rect = inner;
    Rect map_rect = inner;
    if (view == SpectrumView::Both) {
        const float split = std::floor(inner.a.y + inner.h() * 0.5F);
        curve_rect.b.y = split - 3.0F * scale;
        map_rect.a.y = split + 3.0F * scale;
    }
    if (curve) {
        SpectrumAnalyzer& an = dev.analyzer();
        const bool have = an.update(dev.tap(), sr, st, frame_dt());
        draw_curve(dl, curve_rect, an, sr, floor_db, st.hold_seconds > 0.0F, have, hovered, scale);
        if (!map) {
            frequency_labels_below(dl, curve_rect, scale);
        }
    }
    if (map) {
        dev.update_spectrogram();
        const SpectrogramAnalyzer& sg = dev.spectrogram();
        if (view == SpectrumView::Both) {
            draw_waterfall(dl, map_rect, sg, floor_db, st.tilt_db_per_octave, hovered, scale);
            frequency_labels_below(dl, map_rect, scale);
        } else {
            draw_scrolling(dl, map_rect, sg, floor_db, st.tilt_db_per_octave, hovered, scale);
            if (legend) {
                draw_colour_bar(dl,
                                Rect{ImVec2(map_rect.b.x + 8.0F * scale, map_rect.a.y),
                                     ImVec2(origin.x + total.x - 4.0F * scale, map_rect.b.y)},
                                floor_db, scale);
            }
        }
    }
}

} // namespace baccan::fx
