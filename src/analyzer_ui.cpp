// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Dispatch from a device to its editor (the editors are in the *_ui.cpp files).
#include "baccan_fx/analyzer_ui.hpp"

#include <string_view>

namespace baccan::fx {

bool draw_analyzer_editor(const audio::AudioDevice& device, ImVec2 size, const ParamSetter& set_param,
                          const ParamBatchSetter& set_many) {
    const std::string_view id = device.id();
    const ParamBatchSetter grouped =
        set_many ? set_many
                 : ParamBatchSetter([&set_param](std::span<const std::pair<std::uint32_t, float>> params,
                                                 const char* /*label*/, bool /*gesture*/) {
                       for (const auto& [param, value] : params) {
                           set_param(param, value);
                       }
                   });
    if (id == "baccan.eq3") {
        draw_eq_editor(static_cast<const BaccanEq3&>(device), size, set_param, grouped);
    } else if (id == "baccan.voice") {
        draw_voice_editor(static_cast<const BaccanVoice&>(device), size, set_param, grouped);
    } else if (id == "baccan.compressor") {
        draw_compressor_editor(static_cast<const BaccanCompressor&>(device), size, set_param);
    } else if (id == "baccan.limiter") {
        draw_limiter_editor(static_cast<const BaccanLimiter&>(device), size, set_param);
    } else if (id == "baccan.spectrum") {
        draw_spectrum_editor(static_cast<const BaccanSpectrum&>(device), size, set_param);
    } else if (id == "baccan.scope") {
        draw_scope_editor(static_cast<const BaccanScope&>(device), size, set_param);
    } else if (id == "baccan.vectorscope") {
        draw_vectorscope_editor(static_cast<const BaccanVectorscope&>(device), size, set_param);
    } else if (id == "baccan.meter") {
        draw_meter_editor(static_cast<const BaccanMeter&>(device), size, set_param);
    } else if (id == "baccan.visualizer") {
        draw_visualizer_editor(static_cast<const BaccanVisualizer&>(device), size, set_param);
    } else {
        return false;
    }
    return true;
}

ImVec2 analyzer_editor_default_size(const audio::AudioDevice& device) {
    const std::string_view id = device.id();
    if (id == "baccan.eq3") {
        return {1040.0F, 600.0F};
    }
    if (id == "baccan.voice") {
        return {1080.0F, 700.0F};
    }
    if (id == "baccan.compressor") {
        return {980.0F, 560.0F};
    }
    if (id == "baccan.limiter") {
        return {1040.0F, 560.0F};
    }
    if (id == "baccan.meter") {
        return {520.0F, 400.0F};
    }
    if (id == "baccan.visualizer") {
        return {960.0F, 640.0F};
    }
    if (id == "baccan.vectorscope") {
        return {820.0F, 500.0F};
    }
    return {960.0F, 480.0F};
}

} // namespace baccan::fx
