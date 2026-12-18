// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Dear ImGui editors of the first-party effects: the analyzers (M26), the equalizer and the voice
// processor. Compiled into the application (the editor windows live in the host's ImGui context);
// the DSP side is `analyzers.hpp`, `equalizer.hpp` and `voice.hpp`. Every editor adapts to the size
// it is given, from a Device Rack sized window to a full screen one.
#pragma once

#include "baccan_fx/analyzers.hpp"
#include "baccan_fx/equalizer.hpp"
#include "baccan_fx/fx_suite_dsp.hpp"
#include "baccan_fx/limiter.hpp"
#include "baccan_fx/voice.hpp"

#include <imgui.h>

#include <functional>
#include <span>
#include <utility>

namespace baccan::fx {

/// Applies a parameter change made in an editor (the host routes it through the undoable
/// CommandBus path and the engine).
using ParamSetter = std::function<void(std::uint32_t param_id, float normalized)>;

/// Applies several parameters at once as one undo step, named `label`. With `gesture`, further calls
/// for the same parameters belong to the same step until the mouse button is released (a drag).
using ParamBatchSetter = std::function<void(std::span<const std::pair<std::uint32_t, float>> params,
                                            const char* label, bool gesture)>;

/// Draw a whole editor (controls + display) into the current ImGui window, filling `size`
/// (0 components: the remaining content region).
void draw_spectrum_editor(const BaccanSpectrum& dev, ImVec2 size, const ParamSetter& set_param);
void draw_scope_editor(const BaccanScope& dev, ImVec2 size, const ParamSetter& set_param);
void draw_vectorscope_editor(const BaccanVectorscope& dev, ImVec2 size, const ParamSetter& set_param);
void draw_meter_editor(const BaccanMeter& dev, ImVec2 size, const ParamSetter& set_param);
/// Baccan Visualizer: the controls and a 16:9 preview of the exported picture (visualizer_ui.cpp).
void draw_visualizer_editor(const BaccanVisualizer& dev, ImVec2 size, const ParamSetter& set_param);

void draw_eq_editor(const BaccanEq3& dev, ImVec2 size, const ParamSetter& set_param, const ParamBatchSetter& set_many);
/// The Baccan Bus Compressor: history, transfer curve with draggable threshold and ratio, meters
/// and output readings (compressor_ui.cpp).
void draw_compressor_editor(const BaccanCompressor& dev, ImVec2 size, const ParamSetter& set_param);
/// The Baccan Limiter: history with the ceiling (draggable), the close-up of the last peak, meters
/// with the over lamp, and the latency and output readings (limiter_ui.cpp).
void draw_limiter_editor(const BaccanLimiter& dev, ImVec2 size, const ParamSetter& set_param);

void draw_voice_editor(const BaccanVoice& dev, ImVec2 size, const ParamSetter& set_param,
                       const ParamBatchSetter& set_many);

/// Draws the editor of whichever first-party effect `device` is; false when it has none. Without
/// `set_many`, grouped changes go through `set_param` one by one.
bool draw_analyzer_editor(const audio::AudioDevice& device, ImVec2 size, const ParamSetter& set_param,
                          const ParamBatchSetter& set_many = {});

/// Size (at scale 1) an editor window of this device opens with.
[[nodiscard]] ImVec2 analyzer_editor_default_size(const audio::AudioDevice& device);

} // namespace baccan::fx
