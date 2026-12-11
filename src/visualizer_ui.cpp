// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Editor of Baccan Visualizer: the controls above a 16:9 preview of the picture File > Export
// Video renders. The preview draws the same `VisualScene` as the export, with ImGui primitives.
#include "analyzer_widgets.hpp"

#include "baccan_fx/visualizer.hpp"

namespace baccan::fx {

namespace {

using namespace widgets;

ImU32 to_u32(const VisColor& c) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, c.a));
}

/// A quad with its gradient from the base to the far edge.
void add_quad(ImDrawList* dl, ImVec2 o, const VisQuad& q) {
    const ImU32 base = to_u32(q.base);
    const ImU32 tip = to_u32(q.tip);
    if (((base | tip) & IM_COL32_A_MASK) == 0) {
        return;
    }
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    dl->PrimReserve(6, 4);
    const auto idx = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
    dl->PrimWriteIdx(idx);
    dl->PrimWriteIdx(static_cast<ImDrawIdx>(idx + 1));
    dl->PrimWriteIdx(static_cast<ImDrawIdx>(idx + 2));
    dl->PrimWriteIdx(idx);
    dl->PrimWriteIdx(static_cast<ImDrawIdx>(idx + 2));
    dl->PrimWriteIdx(static_cast<ImDrawIdx>(idx + 3));
    for (std::size_t i = 0; i < 4; ++i) {
        dl->PrimWriteVtx(ImVec2(o.x + q.p[i][0], o.y + q.p[i][1]), uv, i < 2 ? base : tip);
    }
}

void draw_scene(ImDrawList* dl, ImVec2 o, const VisualScene& scene) {
    const ImVec2 end(o.x + scene.width, o.y + scene.height);
    dl->AddRectFilledMultiColor(o, end, to_u32(scene.bg_top), to_u32(scene.bg_top), to_u32(scene.bg_bottom),
                                to_u32(scene.bg_bottom));
    for (const VisDisc& d : scene.discs) {
        const ImVec2 c(o.x + d.x, o.y + d.y);
        if (d.softness > 0.0F) { // a few rings fading outwards
            for (int ring = 3; ring >= 1; --ring) {
                const float k = static_cast<float>(ring) / 3.0F;
                dl->AddCircleFilled(c, d.radius * k, to_u32(vis_alpha(d.color, d.color.a / 3.0F)));
            }
        } else {
            dl->AddCircleFilled(c, d.radius, to_u32(d.color));
        }
    }
    for (const VisQuad& q : scene.quads) {
        add_quad(dl, o, q);
    }
    static std::vector<ImVec2> points; // UI thread only
    for (const VisLine& l : scene.lines) {
        points.clear();
        for (const auto& p : l.points) {
            points.emplace_back(o.x + p[0], o.y + p[1]);
        }
        dl->AddPolyline(points.data(), static_cast<int>(points.size()), to_u32(l.color), l.width);
    }
}

} // namespace

void draw_visualizer_editor(const BaccanVisualizer& dev, ImVec2 size, const ParamSetter& set_param) {
    using V = BaccanVisualizer;
    const Style style = editor_style(size);
    ControlRow row(style);
    segmented(row, style, "Style", V::Style, dev, {"Bars", "Mirror", "Radial", "Wave"}, set_param);
    segmented(row, style, "Palette", V::Palette, dev, {"Neon", "Sunset", "Ocean", "Fire", "Aurora", "Mono"}, set_param);
    segmented(row, style, "Background", V::Background, dev, {"Black", "Gradient", "Pulse", "Stars"}, set_param);
    param_slider(row, style, "Bands", V::Bands, dev, set_param, V::style_for(dev.get_param_normalized(V::Style)) != VisualStyle::Wave);
    param_slider(row, style, "Sensitivity", V::Sensitivity, dev, set_param);
    param_slider(row, style, "Smoothing", V::Smoothing, dev, set_param);
    param_slider(row, style, "Glow", V::Glow, dev, set_param);
    param_slider(row, style, "Beat Pulse", V::Pulse, dev, set_param);

    const ImVec2 area = plot_size(size, style);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(area);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(at, ImVec2(at.x + area.x, at.y + area.y), kBg(), 6.0F * style.scale);

    // 16:9, as the exported video.
    const float hint_h = ImGui::GetFontSize() + 6.0F * style.scale;
    float w = area.x;
    float h = w * 9.0F / 16.0F;
    if (h > area.y - hint_h) {
        h = std::max(40.0F, area.y - hint_h);
        w = h * 16.0F / 9.0F;
    }
    const ImVec2 o(std::floor(at.x + 0.5F * (area.x - w)), std::floor(at.y + 0.5F * (area.y - hint_h - h)));

    dev.update_live(frame_dt());
    static VisualScene scene; // UI thread only
    build_visual_scene(dev.live_analyzer(), dev.settings(), w, h, scene);
    dl->PushClipRect(o, ImVec2(o.x + w, o.y + h), true);
    draw_scene(dl, o, scene);
    dl->PopClipRect();
    text_centred(dl, ImVec2(at.x, o.y + h), ImVec2(at.x + area.x, at.y + area.y), kLabel(),
                 "File > Export Video... renders this picture with the song into an MP4");
}

} // namespace baccan::fx
