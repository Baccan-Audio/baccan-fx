// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Standalone CLAP 1.2.2 entry point for Baccan FX Suite (baccan-fx.clap)
// Exposes 10 first-party effects:
//   0: baccan.reverb.clap     (Baccan Reverb Pro)
//   1: baccan.delay.clap      (Baccan Delay Pro)
//   2: baccan.chorus.clap     (Baccan Stereo Chorus)
//   3: baccan.eq3.clap        (Baccan Equalizer)
//   4: baccan.compressor.clap (Baccan Bus Compressor, with a soft tanh limiter stage)
//   5: baccan.voice.clap      (Baccan Voice: de-plosive, de-esser and voice chain)
//   6: baccan.limiter.clap    (Baccan Limiter: look-ahead true-peak brickwall limiter)
//   7: baccan.effector.clap   (Baccan Effector: ten creative effects, phaser to stutter)
//   8: baccan.vocoder.clap    (Baccan Vocoder: band vocoder, notes in for its synth carrier)
//   9: baccan.livetune.clap   (Baccan Live Tune: real-time pitch correction)

#include "audio/devices/builtin_delay.hpp"
#include "audio/devices/builtin_reverb.hpp"
#include "baccan_fx/effector.hpp"
#include "baccan_fx/fx_suite_dsp.hpp"
#include "baccan_fx/limiter.hpp"
#include "baccan_fx/livetune.hpp"
#include "baccan_fx/vocoder.hpp"
#include "baccan_fx/voice.hpp"

#include <clap/clap.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

namespace {

constexpr const char* const kFeaturesReverb[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT,
    CLAP_PLUGIN_FEATURE_REVERB,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr,
};
constexpr const char* const kFeaturesDelay[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT,
    CLAP_PLUGIN_FEATURE_DELAY,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr,
};
constexpr const char* const kFeaturesChorus[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT,
    CLAP_PLUGIN_FEATURE_CHORUS,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr,
};
constexpr const char* const kFeaturesEq[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT,
    CLAP_PLUGIN_FEATURE_EQUALIZER,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr,
};
constexpr const char* const kFeaturesVoice[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT,
    CLAP_PLUGIN_FEATURE_DEESSER,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr,
};
constexpr const char* const kFeaturesComp[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT,
    CLAP_PLUGIN_FEATURE_COMPRESSOR,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr,
};
constexpr const char* const kFeaturesLimiter[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT,
    CLAP_PLUGIN_FEATURE_LIMITER,
    CLAP_PLUGIN_FEATURE_MASTERING,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr,
};

constexpr const char* const kFeaturesEffector[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT,
    CLAP_PLUGIN_FEATURE_MULTI_EFFECTS,
    CLAP_PLUGIN_FEATURE_PHASER,
    CLAP_PLUGIN_FEATURE_FLANGER,
    CLAP_PLUGIN_FEATURE_DISTORTION,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr,
};

constexpr const char* const kFeaturesVocoder[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT,
    "vocoder",
    CLAP_PLUGIN_FEATURE_FILTER,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr,
};

constexpr const char* const kFeaturesLiveTune[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT,
    CLAP_PLUGIN_FEATURE_PITCH_CORRECTION,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr,
};

constexpr std::array<clap_plugin_descriptor_t, 10> kDescriptors = {{
    {
        .clap_version = CLAP_VERSION,
        .id           = "baccan.reverb.clap",
        .name         = "Baccan Reverb Pro",
        .vendor       = "Baccan Audio",
        .url          = "https://github.com/baccan-audio/baccan-fx",
        .manual_url   = "https://github.com/baccan-audio/baccan-fx",
        .support_url  = "https://github.com/baccan-audio/baccan-fx/issues",
        .version      = "0.1.0",
        .description  = "Freeverb stereo reverb with pre-delay and Low/High-cut filters",
        .features     = kFeaturesReverb,
    },
    {
        .clap_version = CLAP_VERSION,
        .id           = "baccan.delay.clap",
        .name         = "Baccan Delay Pro",
        .vendor       = "Baccan Audio",
        .url          = "https://github.com/baccan-audio/baccan-fx",
        .manual_url   = "https://github.com/baccan-audio/baccan-fx",
        .support_url  = "https://github.com/baccan-audio/baccan-fx/issues",
        .version      = "0.1.0",
        .description  = "Ping-Pong & Tape modulated stereo delay with dual filter feedback",
        .features     = kFeaturesDelay,
    },
    {
        .clap_version = CLAP_VERSION,
        .id           = "baccan.chorus.clap",
        .name         = "Baccan Stereo Chorus",
        .vendor       = "Baccan Audio",
        .url          = "https://github.com/baccan-audio/baccan-fx",
        .manual_url   = "https://github.com/baccan-audio/baccan-fx",
        .support_url  = "https://github.com/baccan-audio/baccan-fx/issues",
        .version      = "0.1.0",
        .description  = "Quadrature LFO stereo chorus & ensemble dimension expander",
        .features     = kFeaturesChorus,
    },
    {
        .clap_version = CLAP_VERSION,
        .id           = "baccan.eq3.clap",
        .name         = "Baccan Equalizer",
        .vendor       = "Baccan Audio",
        .url          = "https://github.com/baccan-audio/baccan-fx",
        .manual_url   = "https://github.com/baccan-audio/baccan-fx",
        .support_url  = "https://github.com/baccan-audio/baccan-fx/issues",
        .version      = "0.1.0",
        .description  = "3-band tone section, six parametric bands and soft-clip saturation",
        .features     = kFeaturesEq,
    },
    {
        .clap_version = CLAP_VERSION,
        .id           = "baccan.compressor.clap",
        .name         = "Baccan Bus Compressor",
        .vendor       = "Baccan Audio",
        .url          = "https://github.com/baccan-audio/baccan-fx",
        .manual_url   = "https://github.com/baccan-audio/baccan-fx",
        .support_url  = "https://github.com/baccan-audio/baccan-fx/issues",
        .version      = "0.1.0",
        .description  = "RMS/Peak dynamics processor with parallel mix",
        .features     = kFeaturesComp,
    },
    {
        .clap_version = CLAP_VERSION,
        .id           = "baccan.voice.clap",
        .name         = "Baccan Voice",
        .vendor       = "Baccan Audio",
        .url          = "https://github.com/baccan-audio/baccan-fx",
        .manual_url   = "https://github.com/baccan-audio/baccan-fx",
        .support_url  = "https://github.com/baccan-audio/baccan-fx/issues",
        .version      = "0.1.0",
        .description  = "Voice chain with dynamic de-plosive and de-esser, gate, compressor and tone",
        .features     = kFeaturesVoice,
    },
    {
        .clap_version = CLAP_VERSION,
        .id           = "baccan.limiter.clap",
        .name         = "Baccan Limiter",
        .vendor       = "Baccan Audio",
        .url          = "https://github.com/baccan-audio/baccan-fx",
        .manual_url   = "https://github.com/baccan-audio/baccan-fx",
        .support_url  = "https://github.com/baccan-audio/baccan-fx/issues",
        .version      = "0.1.0",
        .description  = "Look-ahead true-peak brickwall limiter with a ceiling in dBTP and program-dependent release",
        .features     = kFeaturesLimiter,
    },
    {
        .clap_version = CLAP_VERSION,
        .id           = "baccan.effector.clap",
        .name         = "Baccan Effector",
        .vendor       = "Baccan Audio",
        .url          = "https://github.com/baccan-audio/baccan-fx",
        .manual_url   = "https://github.com/baccan-audio/baccan-fx",
        .support_url  = "https://github.com/baccan-audio/baccan-fx/issues",
        .version      = "0.1.0",
        .description  = "Creative multi-effect: phaser, flanger, bitcrusher, ring mod, tremolo, wavefolder, frequency shifter, vowel, stutter, resonator",
        .features     = kFeaturesEffector,
    },
    {
        .clap_version = CLAP_VERSION,
        .id           = "baccan.vocoder.clap",
        .name         = "Baccan Vocoder",
        .vendor       = "Baccan Audio",
        .url          = "https://github.com/baccan-audio/baccan-fx",
        .manual_url   = "https://github.com/baccan-audio/baccan-fx",
        .support_url  = "https://github.com/baccan-audio/baccan-fx/issues",
        .version      = "0.1.0",
        .description  = "Channel vocoder (8..32 bands, formant shift); carrier from its own synth played by notes, the track or the sidechain",
        .features     = kFeaturesVocoder,
    },
    {
        .clap_version = CLAP_VERSION,
        .id           = "baccan.livetune.clap",
        .name         = "Baccan Live Tune",
        .vendor       = "Baccan Audio",
        .url          = "https://github.com/baccan-audio/baccan-fx",
        .manual_url   = "https://github.com/baccan-audio/baccan-fx",
        .support_url  = "https://github.com/baccan-audio/baccan-fx/issues",
        .version      = "0.1.0",
        .description  = "Real-time pitch correction to a key and scale: retune speed, humanize, amount, transpose",
        .features     = kFeaturesLiveTune,
    },
}};

/// Notes kept for one block (effects that listen to notes: the vocoder's synth carrier).
constexpr std::uint32_t kMaxBlockNotes = 256;

struct BaccanFxClap {
    clap_plugin_t                                 plugin{};
    std::array<baccan::audio::NoteEvent, kMaxBlockNotes> notes{};
    const clap_host_t*                            host{nullptr};
    std::unique_ptr<baccan::audio::AudioDevice>   dsp;
    double                                        sample_rate{48000.0};
    std::uint32_t                                 reported_latency{0}; ///< what the host read at activation
    std::atomic<bool>                             restart_requested{false};
};

std::uint32_t params_count(const clap_plugin_t* plug) noexcept {
    const auto* self = static_cast<const BaccanFxClap*>(plug->plugin_data);
    return (self != nullptr && self->dsp != nullptr) ? self->dsp->param_count() : 0U;
}

bool params_get_info(
    const clap_plugin_t* plug,
    std::uint32_t        param_index,
    clap_param_info_t*   param_info) noexcept {
    const auto* self = static_cast<const BaccanFxClap*>(plug->plugin_data);
    if (self == nullptr || self->dsp == nullptr ||
        param_index >= self->dsp->param_count() || param_info == nullptr) {
        return false;
    }
    const auto info = self->dsp->param_info(param_index);
    *param_info = {};
    param_info->id            = info.id;
    param_info->flags         = CLAP_PARAM_IS_AUTOMATABLE;
    param_info->min_value     = 0.0;
    param_info->max_value     = 1.0;
    param_info->default_value = static_cast<double>(info.default_normalized);
    std::snprintf(param_info->name, sizeof(param_info->name), "%s", info.name);
    std::snprintf(param_info->module, sizeof(param_info->module), "%s", info.group);
    return true;
}

bool params_get_value(
    const clap_plugin_t* plug,
    clap_id              param_id,
    double*              out_value) noexcept {
    const auto* self = static_cast<const BaccanFxClap*>(plug->plugin_data);
    if (self == nullptr || self->dsp == nullptr ||
        param_id >= self->dsp->param_count() || out_value == nullptr) {
        return false;
    }
    *out_value = static_cast<double>(self->dsp->get_param_normalized(param_id));
    return true;
}

bool params_value_to_text(
    const clap_plugin_t* plug,
    clap_id              param_id,
    double               value,
    char*                out_buffer,
    std::uint32_t        out_buffer_capacity) noexcept {
    const auto* self = static_cast<const BaccanFxClap*>(plug->plugin_data);
    if (self == nullptr || self->dsp == nullptr ||
        param_id >= self->dsp->param_count() || out_buffer == nullptr ||
        out_buffer_capacity == 0U) {
        return false;
    }
    self->dsp->format_param(param_id, static_cast<float>(value), out_buffer, out_buffer_capacity);
    return true;
}

bool params_text_to_value(
    const clap_plugin_t* /*plug*/,
    clap_id              /*param_id*/,
    const char*          param_value_text,
    double*              out_value) noexcept {
    if (param_value_text == nullptr || out_value == nullptr) {
        return false;
    }
    char* end = nullptr; // NOLINT(misc-const-correctness)
    const double v = std::strtod(param_value_text, &end);
    if (end == param_value_text) {
        return false;
    }
    *out_value = std::clamp(v, 0.0, 1.0);
    return true;
}

void params_flush(
    const clap_plugin_t*        plug,
    const clap_input_events_t*  in,
    const clap_output_events_t* /*out*/) noexcept {
    auto* self = static_cast<BaccanFxClap*>(plug->plugin_data);
    if (self == nullptr || self->dsp == nullptr || in == nullptr ||
        in->size == nullptr || in->get == nullptr) {
        return;
    }
    const std::uint32_t n = in->size(in);
    for (std::uint32_t i = 0; i < n; ++i) {
        const clap_event_header_t* hdr = in->get(in, i);
        if (hdr != nullptr && hdr->space_id == CLAP_CORE_EVENT_SPACE_ID &&
            hdr->type == CLAP_EVENT_PARAM_VALUE) {
            const auto* pe = reinterpret_cast<const clap_event_param_value_t*>(hdr);
            self->dsp->set_param_normalized(pe->param_id, static_cast<float>(pe->value));
        }
    }
}

constexpr clap_plugin_params_t kParamsExt = {
    .count         = params_count,
    .get_info      = params_get_info,
    .get_value     = params_get_value,
    .value_to_text = params_value_to_text,
    .text_to_value = params_text_to_value,
    .flush         = params_flush,
};

// Effects that listen to a sidechain key (baccan.compressor, baccan.vocoder) declare a second, non-main input port.
bool has_sidechain_port(const clap_plugin_t* plug) noexcept {
    const auto* self = static_cast<const BaccanFxClap*>(plug->plugin_data);
    return self != nullptr && self->dsp != nullptr && self->dsp->supports_sidechain();
}

std::uint32_t audio_ports_count(const clap_plugin_t* plug, bool is_input) noexcept {
    return (is_input && has_sidechain_port(plug)) ? 2U : 1U;
}

bool audio_ports_get(
    const clap_plugin_t*    plug,
    std::uint32_t           index,
    bool                    is_input,
    clap_audio_port_info_t* info) noexcept {
    if (info == nullptr) {
        return false;
    }
    if (index == 1U && is_input && has_sidechain_port(plug)) {
        *info = {};
        info->id            = 2U;
        std::snprintf(info->name, sizeof(info->name), "%s", "Sidechain");
        info->flags         = 0U; // not a main port
        info->channel_count = 2U;
        info->port_type     = CLAP_PORT_STEREO;
        info->in_place_pair = CLAP_INVALID_ID;
        return true;
    }
    if (index != 0U) {
        return false;
    }
    *info = {};
    info->id            = is_input ? 0U : 1U;
    std::snprintf(info->name, sizeof(info->name), "%s", is_input ? "Stereo In" : "Stereo Out");
    info->flags         = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2U;
    info->port_type     = CLAP_PORT_STEREO;
    info->in_place_pair = is_input ? 1U : 0U;
    return true;
}

constexpr clap_plugin_audio_ports_t kAudioPortsExt = {
    .count = audio_ports_count,
    .get   = audio_ports_get,
};

// Effects that listen to notes (the vocoder) declare one note input; the others none.
std::uint32_t note_ports_count(const clap_plugin_t* plug, bool is_input) noexcept {
    const auto* self = static_cast<const BaccanFxClap*>(plug->plugin_data);
    return (is_input && self != nullptr && self->dsp != nullptr && self->dsp->accepts_notes()) ? 1U : 0U;
}

bool note_ports_get(const clap_plugin_t* plug, std::uint32_t index, bool is_input,
                    clap_note_port_info_t* info) noexcept {
    if (info == nullptr || index != 0U || note_ports_count(plug, is_input) == 0U) {
        return false;
    }
    *info = {};
    info->id                 = 0U;
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
    info->preferred_dialect  = CLAP_NOTE_DIALECT_CLAP;
    std::snprintf(info->name, sizeof(info->name), "%s", "Notes");
    return true;
}

constexpr clap_plugin_note_ports_t kNotePortsExt = {
    .count = note_ports_count,
    .get   = note_ports_get,
};

bool plug_init(const clap_plugin_t* /*plug*/) noexcept { return true; }

void plug_destroy(const clap_plugin_t* plug) noexcept {
    const auto* self = static_cast<BaccanFxClap*>(plug->plugin_data);
    delete self;
}

bool plug_activate(
    const clap_plugin_t* plug,
    double               sample_rate,
    std::uint32_t        /*min_frames*/,
    std::uint32_t        max_frames) noexcept {
    auto* self = static_cast<BaccanFxClap*>(plug->plugin_data);
    if (self == nullptr || self->dsp == nullptr) {
        return false;
    }
    self->sample_rate = sample_rate;
    self->dsp->activate(sample_rate, max_frames);
    self->reported_latency = self->dsp->latency_samples();
    self->restart_requested.store(false, std::memory_order_relaxed);
    return true;
}

void plug_deactivate(const clap_plugin_t* /*plug*/) noexcept {}
bool plug_start_processing(const clap_plugin_t* /*plug*/) noexcept { return true; }
void plug_stop_processing(const clap_plugin_t* /*plug*/) noexcept {}

void plug_reset(const clap_plugin_t* plug) noexcept {
    auto* self = static_cast<BaccanFxClap*>(plug->plugin_data);
    if (self != nullptr && self->dsp != nullptr) {
        self->dsp->reset();
    }
}

/// CLAP note and MIDI events of a block in the engine's form (note on / off, choke, pitch bend,
/// sustain pedal); the rest is left out.
std::uint32_t collect_notes(const clap_input_events_t* in, std::uint32_t frames,
                            std::array<baccan::audio::NoteEvent, kMaxBlockNotes>& out) noexcept {
    if (in == nullptr || in->size == nullptr || in->get == nullptr || frames == 0U) {
        return 0U;
    }
    using baccan::audio::NoteEvent;
    using baccan::audio::NoteEventType;
    std::uint32_t count = 0;
    const auto push = [&](NoteEventType type, std::uint32_t time, int key, float value) {
        if (count >= out.size() || key < 0 || key > 127) {
            return;
        }
        NoteEvent ev;
        ev.type          = type;
        ev.key           = static_cast<std::uint8_t>(key);
        ev.velocity      = value;
        ev.sample_offset = std::min(time, frames - 1U);
        out[count++]     = ev;
    };
    const std::uint32_t n = in->size(in);
    for (std::uint32_t i = 0; i < n; ++i) {
        const clap_event_header_t* hdr = in->get(in, i);
        if (hdr == nullptr || hdr->space_id != CLAP_CORE_EVENT_SPACE_ID) {
            continue;
        }
        switch (hdr->type) {
        case CLAP_EVENT_NOTE_ON:
        case CLAP_EVENT_NOTE_OFF:
        case CLAP_EVENT_NOTE_CHOKE: {
            const auto* ne = reinterpret_cast<const clap_event_note_t*>(hdr);
            const bool on = hdr->type == CLAP_EVENT_NOTE_ON;
            push(on ? NoteEventType::NoteOn : NoteEventType::NoteOff, hdr->time, ne->key,
                 on ? static_cast<float>(ne->velocity) : 0.0F);
            break;
        }
        case CLAP_EVENT_MIDI: {
            const auto* me = reinterpret_cast<const clap_event_midi_t*>(hdr);
            const int status = me->data[0] & 0xF0;
            const int d1 = me->data[1] & 0x7F;
            const int d2 = me->data[2] & 0x7F;
            if (status == 0x90 && d2 > 0) {
                push(NoteEventType::NoteOn, hdr->time, d1, static_cast<float>(d2) / 127.0F);
            } else if (status == 0x80 || status == 0x90) {
                push(NoteEventType::NoteOff, hdr->time, d1, 0.0F);
            } else if (status == 0xE0) {
                push(NoteEventType::PitchBend, hdr->time, 0, static_cast<float>(((d2 << 7) | d1) - 8192) / 8192.0F);
            } else if (status == 0xB0) {
                push(NoteEventType::ControlChange, hdr->time, d1, static_cast<float>(d2) / 127.0F);
            }
            break;
        }
        default: break;
        }
    }
    return count;
}

clap_process_status plug_process(
    const clap_plugin_t*  plug,
    const clap_process_t* process) noexcept {
    auto* self = static_cast<BaccanFxClap*>(plug->plugin_data);
    if (self == nullptr || self->dsp == nullptr || process == nullptr) {
        return CLAP_PROCESS_ERROR;
    }
    params_flush(plug, process->in_events, process->out_events);

    const std::uint32_t frames = process->frames_count;
    if (frames == 0U || process->audio_outputs_count == 0U ||
        process->audio_outputs[0].data32 == nullptr ||
        process->audio_outputs[0].channel_count == 0U) {
        return CLAP_PROCESS_CONTINUE;
    }

    float* out_l = process->audio_outputs[0].data32[0];
    float* out_r = (process->audio_outputs[0].channel_count > 1U &&
                    process->audio_outputs[0].data32[1] != nullptr)
                       ? process->audio_outputs[0].data32[1]
                       : out_l;

    const float* in_l = out_l;
    const float* in_r = out_r;
    if (process->audio_inputs_count > 0U &&
        process->audio_inputs[0].data32 != nullptr &&
        process->audio_inputs[0].channel_count > 0U) {
        in_l = process->audio_inputs[0].data32[0];
        in_r = (process->audio_inputs[0].channel_count > 1U &&
                process->audio_inputs[0].data32[1] != nullptr)
                   ? process->audio_inputs[0].data32[1]
                   : in_l;
    }

    baccan::audio::ProcessContext ctx{};
    ctx.out_l       = out_l;
    ctx.out_r       = out_r;
    ctx.in_l        = in_l;
    ctx.in_r        = in_r;
    ctx.nframes     = frames;
    ctx.sample_rate = self->sample_rate;
    // Second input port = sidechain key (M24)
    if (self->dsp->supports_sidechain() && process->audio_inputs_count > 1U &&
        process->audio_inputs[1].data32 != nullptr && process->audio_inputs[1].channel_count > 0U) {
        ctx.sidechain_l = process->audio_inputs[1].data32[0];
        ctx.sidechain_r = (process->audio_inputs[1].channel_count > 1U &&
                           process->audio_inputs[1].data32[1] != nullptr)
                              ? process->audio_inputs[1].data32[1]
                              : ctx.sidechain_l;
    }
    if (self->dsp->accepts_notes()) {
        const std::uint32_t count = collect_notes(process->in_events, frames, self->notes);
        ctx.note_events      = self->notes.data();
        ctx.note_event_count = count;
    }
    self->dsp->process(ctx);
    // A latency may only change while deactivated (the limiter's look-ahead): ask the host for a
    // restart, which reads the new value at the next activation.
    if (self->dsp->latency_samples() != self->reported_latency && self->host != nullptr &&
        self->host->request_restart != nullptr && !self->restart_requested.exchange(true, std::memory_order_relaxed)) {
        self->host->request_restart(self->host);
    }
    return CLAP_PROCESS_CONTINUE;
}

// The voice processor, the limiter and Live Tune delay their output, so the host has to compensate.
std::uint32_t latency_get(const clap_plugin_t* plug) noexcept {
    const auto* self = static_cast<const BaccanFxClap*>(plug->plugin_data);
    return (self != nullptr && self->dsp != nullptr) ? self->dsp->latency_samples() : 0U;
}

constexpr clap_plugin_latency_t kLatencyExt = {
    .get = latency_get,
};

const void* plug_get_extension(const clap_plugin_t* /*plug*/, const char* id) noexcept {
    if (id == nullptr) {
        return nullptr;
    }
    if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) {
        return &kLatencyExt;
    }
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) {
        return &kParamsExt;
    }
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) {
        return &kAudioPortsExt;
    }
    if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) {
        return &kNotePortsExt;
    }
    return nullptr;
}

void plug_on_main_thread(const clap_plugin_t* /*plug*/) noexcept {}

std::uint32_t factory_get_plugin_count(const clap_plugin_factory_t* /*factory*/) noexcept {
    return static_cast<std::uint32_t>(kDescriptors.size());
}

const clap_plugin_descriptor_t* factory_get_plugin_descriptor(
    const clap_plugin_factory_t* /*factory*/,
    std::uint32_t                index) noexcept {
    if (index >= kDescriptors.size()) {
        return nullptr;
    }
    return &kDescriptors[index];
}

const clap_plugin_t* factory_create_plugin(
    const clap_plugin_factory_t* /*factory*/,
    const clap_host_t*           host,
    const char*                  plugin_id) noexcept {
    if (host == nullptr || plugin_id == nullptr) {
        return nullptr;
    }
    const clap_plugin_descriptor_t* desc = nullptr;
    baccan::audio::AudioDevice* raw_dsp = nullptr;
    if (std::strcmp(plugin_id, "baccan.reverb.clap") == 0) {
        desc = &kDescriptors[0];
        raw_dsp = new (std::nothrow) baccan::audio::BuiltinReverb("baccan.reverb", "Baccan Reverb Pro");
    } else if (std::strcmp(plugin_id, "baccan.delay.clap") == 0) {
        desc = &kDescriptors[1];
        raw_dsp = new (std::nothrow) baccan::audio::BuiltinDelay("baccan.delay", "Baccan Delay Pro");
    } else if (std::strcmp(plugin_id, "baccan.chorus.clap") == 0) {
        desc = &kDescriptors[2];
        raw_dsp = new (std::nothrow) baccan::fx::BaccanChorus();
    } else if (std::strcmp(plugin_id, "baccan.eq3.clap") == 0) {
        desc = &kDescriptors[3];
        raw_dsp = new (std::nothrow) baccan::fx::BaccanEq3();
    } else if (std::strcmp(plugin_id, "baccan.compressor.clap") == 0) {
        desc = &kDescriptors[4];
        raw_dsp = new (std::nothrow) baccan::fx::BaccanCompressor();
    } else if (std::strcmp(plugin_id, "baccan.voice.clap") == 0) {
        desc = &kDescriptors[5];
        raw_dsp = new (std::nothrow) baccan::fx::BaccanVoice();
    } else if (std::strcmp(plugin_id, "baccan.limiter.clap") == 0) {
        desc = &kDescriptors[6];
        raw_dsp = new (std::nothrow) baccan::fx::BaccanLimiter();
    } else if (std::strcmp(plugin_id, "baccan.effector.clap") == 0) {
        desc = &kDescriptors[7];
        raw_dsp = new (std::nothrow) baccan::fx::BaccanEffector();
    } else if (std::strcmp(plugin_id, "baccan.vocoder.clap") == 0) {
        desc = &kDescriptors[8];
        raw_dsp = new (std::nothrow) baccan::fx::BaccanVocoder();
    } else if (std::strcmp(plugin_id, "baccan.livetune.clap") == 0) {
        desc = &kDescriptors[9];
        raw_dsp = new (std::nothrow) baccan::fx::BaccanLiveTune();
    } else {
        return nullptr;
    }
    if (raw_dsp == nullptr) {
        return nullptr;
    }

    auto* inst = new (std::nothrow) BaccanFxClap();
    if (inst == nullptr) {
        delete raw_dsp;
        return nullptr;
    }
    inst->host                   = host;
    inst->dsp.reset(raw_dsp);
    inst->plugin.desc            = desc;
    inst->plugin.plugin_data     = inst;
    inst->plugin.init            = plug_init;
    inst->plugin.destroy         = plug_destroy;
    inst->plugin.activate        = plug_activate;
    inst->plugin.deactivate      = plug_deactivate;
    inst->plugin.start_processing = plug_start_processing;
    inst->plugin.stop_processing = plug_stop_processing;
    inst->plugin.reset           = plug_reset;
    inst->plugin.process         = plug_process;
    inst->plugin.get_extension   = plug_get_extension;
    inst->plugin.on_main_thread  = plug_on_main_thread;
    return &inst->plugin;
}

constexpr clap_plugin_factory_t kFactory = {
    .get_plugin_count      = factory_get_plugin_count,
    .get_plugin_descriptor = factory_get_plugin_descriptor,
    .create_plugin         = factory_create_plugin,
};

bool entry_init(const char* /*path*/) noexcept { return true; }
void entry_deinit() noexcept {}
const void* entry_get_factory(const char* factory_id) noexcept {
    if (factory_id != nullptr && std::strcmp(factory_id, CLAP_PLUGIN_FACTORY_ID) == 0) {
        return &kFactory;
    }
    return nullptr;
}

} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = {
    .clap_version = CLAP_VERSION,
    .init         = entry_init,
    .deinit       = entry_deinit,
    .get_factory  = entry_get_factory,
};
