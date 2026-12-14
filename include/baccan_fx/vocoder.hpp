// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Daino Selvatico
//
// Baccan Vocoder (baccan.vocoder): a classic channel vocoder. A bank of band-pass filters measures
// how loud the voice (the modulator) is in each band; a second bank cuts the same bands out of a
// carrier, and each carrier band is played at the voice's level in that band. The result speaks
// with the voice's words and sings with the carrier's notes.
//
// Where the two signals come from (the Voice and Carrier parameters):
//
//   Voice     Sidechain   the key track chosen for the insert (the voice track), or
//             Track       the audio of the track the vocoder sits on.
//   Carrier   Synth       a built-in 8-voice synth (two detuned saw / pulse oscillators and noise)
//                         played by the notes the track receives: MIDI clips, a live keyboard, or
//                         the notes Baccan Tune sends from a pitch-corrected clip,
//             Track       the audio of the track the vocoder sits on (e.g. its own instrument),
//             Sidechain   the key track's audio (e.g. a pad on another track).
//
// Sound controls: 8 to 32 bands spread logarithmically between Low and High, the bands' Width, a
// Formant shift (the carrier bands move up or down against the voice's, so the voice sounds smaller
// or bigger without changing the notes), the envelope Attack and Release, Consonants (the voice's
// own hiss above 5 kHz mixed back in, so "s" and "t" stay clear), the synth's Wave, Noise, Detune
// and Octave, Stereo (alternate bands spread left and right), the Dry voice and the Output level.
//
// The carrier's spectrum is evened out slowly band by band before it is shaped (a bright saw and a
// dark pad both reach the top bands), but its overall level still passes through, so a note's
// release fades the vocoder out as it should.
//
// Real time: process() never allocates or locks; every buffer is a fixed array. No latency.
#pragma once

#include "audio/devices/device.hpp"
#include "baccan_fx/svf.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numbers>

namespace baccan::fx {

enum class VocoderVoiceSource : std::uint8_t { Sidechain = 0, Track };
enum class VocoderCarrier : std::uint8_t { Synth = 0, Track, Sidechain };

class BaccanVocoder final : public audio::AudioDevice {
public:
    static constexpr std::uint32_t kMaxBands = 32;
    static constexpr std::uint32_t kMaxVoices = 8;
    static constexpr std::array<std::uint32_t, 6> kBandChoices{8, 12, 16, 20, 24, 32};
    static constexpr float kConsonantHz = 5000.0F;

    enum ParamId : std::uint8_t {
        Voice      = 0,
        Carrier    = 1,
        Bands      = 2,
        Low        = 3,
        High       = 4,
        Width      = 5,
        Formant    = 6,
        Attack     = 7,
        Release    = 8,
        Consonants = 9,
        Wave       = 10,
        Noise      = 11,
        Detune     = 12,
        Octave     = 13,
        Stereo     = 14,
        Dry        = 15,
        Output     = 16,
        ParamCount = 17,
    };

    BaccanVocoder() {
        for (std::uint32_t i = 0; i < ParamCount; ++i) {
            params_[i].store(kParams[i].default_normalized, std::memory_order_relaxed);
        }
        activate(48000.0, 1024);
    }

    [[nodiscard]] const char* id() const noexcept override { return "baccan.vocoder"; }
    [[nodiscard]] const char* name() const noexcept override { return "Baccan Vocoder"; }
    [[nodiscard]] audio::DeviceKind kind() const noexcept override { return audio::DeviceKind::AudioEffect; }
    [[nodiscard]] bool supports_sidechain() const noexcept override { return true; }
    [[nodiscard]] bool accepts_notes() const noexcept override { return true; }

    void activate(double sample_rate, std::uint32_t /*max_frames*/) noexcept override {
        sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
        gain_smoother_.set_sample_rate(sample_rate_, 8.0F);
        gain_smoother_.reset(db_to_gain(output_db_for(params_[Output].load(std::memory_order_relaxed))));
        dry_smoother_.set_sample_rate(sample_rate_, 8.0F);
        dry_smoother_.reset(params_[Dry].load(std::memory_order_relaxed));
        layout_key_ = {};
        reset();
    }

    void reset() noexcept override {
        for (Band& b : bands_) {
            b.clear();
        }
        for (SynthVoice& v : voices_) {
            v = SynthVoice{};
        }
        for (SvfState& s : consonant_hp_) {
            s.reset();
        }
        carrier_total_ = 0.0F;
        bend_semitones_ = 0.0F;
        sustain_ = false;
        voice_clock_ = 0;
        rng_ = 0x2545F491U;
    }

    [[nodiscard]] std::uint32_t param_count() const noexcept override { return ParamCount; }
    [[nodiscard]] audio::ParamInfo param_info(std::uint32_t index) const noexcept override {
        return index < ParamCount ? kParams[index] : audio::ParamInfo{};
    }
    [[nodiscard]] float get_param_normalized(std::uint32_t param_id) const noexcept override {
        return param_id < ParamCount ? params_[param_id].load(std::memory_order_acquire) : 0.0F;
    }
    void set_param_normalized(std::uint32_t param_id, float value) noexcept override {
        if (param_id < ParamCount) {
            params_[param_id].store(std::clamp(value, 0.0F, 1.0F), std::memory_order_release);
        }
    }

    // ---- parameter mapping (public so tests, the host and editors share it) --------------------
    static std::uint32_t step_of(float n, std::uint32_t steps) noexcept {
        return static_cast<std::uint32_t>(std::lround(std::clamp(n, 0.0F, 1.0F) * static_cast<float>(steps - 1U)));
    }
    static float step_normalized(std::uint32_t step, std::uint32_t steps) noexcept {
        return static_cast<float>(std::min(step, steps - 1U)) / static_cast<float>(steps - 1U);
    }
    static VocoderVoiceSource voice_for(float n) noexcept { return static_cast<VocoderVoiceSource>(step_of(n, 2)); }
    static VocoderCarrier carrier_for(float n) noexcept { return static_cast<VocoderCarrier>(step_of(n, 3)); }
    static float voice_normalized(VocoderVoiceSource v) noexcept {
        return step_normalized(static_cast<std::uint32_t>(v), 2);
    }
    static float carrier_normalized(VocoderCarrier c) noexcept {
        return step_normalized(static_cast<std::uint32_t>(c), 3);
    }
    static std::uint32_t bands_for(float n) noexcept {
        return kBandChoices[step_of(n, static_cast<std::uint32_t>(kBandChoices.size()))];
    }
    static float bands_normalized(std::uint32_t count) noexcept {
        std::uint32_t best = 0;
        for (std::uint32_t i = 0; i < kBandChoices.size(); ++i) {
            if (kBandChoices[i] <= count) {
                best = i;
            }
        }
        return step_normalized(best, static_cast<std::uint32_t>(kBandChoices.size()));
    }
    static float low_hz_for(float n) noexcept { return 50.0F * std::pow(16.0F, std::clamp(n, 0.0F, 1.0F)); }    // 50..800 Hz
    static float high_hz_for(float n) noexcept { return 2000.0F * std::pow(8.0F, std::clamp(n, 0.0F, 1.0F)); }  // 2..16 kHz
    static float width_for(float n) noexcept { return 0.5F * std::pow(6.0F, std::clamp(n, 0.0F, 1.0F)); }      // 0.5..3 bands
    static float formant_semitones_for(float n) noexcept { return -12.0F + 24.0F * std::clamp(n, 0.0F, 1.0F); }
    static float attack_ms_for(float n) noexcept { return 0.5F * std::pow(100.0F, std::clamp(n, 0.0F, 1.0F)); } // 0.5..50 ms
    static float release_ms_for(float n) noexcept { return 5.0F * std::pow(100.0F, std::clamp(n, 0.0F, 1.0F)); } // 5..500 ms
    static float detune_cents_for(float n) noexcept { return 50.0F * std::clamp(n, 0.0F, 1.0F); }
    static int octave_for(float n) noexcept { return static_cast<int>(step_of(n, 5)) - 2; }
    static float octave_normalized(int octave) noexcept {
        return step_normalized(static_cast<std::uint32_t>(std::clamp(octave, -2, 2) + 2), 5);
    }
    static float output_db_for(float n) noexcept { return -12.0F + 24.0F * std::clamp(n, 0.0F, 1.0F); }
    static const char* voice_name(VocoderVoiceSource v) noexcept {
        return v == VocoderVoiceSource::Track ? "Track" : "Sidechain";
    }
    static const char* carrier_name(VocoderCarrier c) noexcept {
        switch (c) {
        case VocoderCarrier::Synth: return "Synth (notes)";
        case VocoderCarrier::Track: return "Track";
        case VocoderCarrier::Sidechain: return "Sidechain";
        }
        return "";
    }

    /// Centre of band `index` of `count` between `low_hz` and `high_hz` (logarithmic spacing).
    static float band_centre_hz(std::uint32_t index, std::uint32_t count, float low_hz, float high_hz) noexcept {
        if (count < 2) {
            return low_hz;
        }
        const float t = static_cast<float>(index) / static_cast<float>(count - 1U);
        return low_hz * std::pow(high_hz / low_hz, t);
    }

    void format_param(std::uint32_t param_id, float normalized, char* buf,
                      std::size_t buf_size) const noexcept override {
        if (buf == nullptr || buf_size == 0) {
            return;
        }
        const float n = std::clamp(normalized, 0.0F, 1.0F);
        const auto d = [](float v) { return static_cast<double>(v); };
        switch (param_id) {
        case Voice: std::snprintf(buf, buf_size, "%s", voice_name(voice_for(n))); break;
        case Carrier: std::snprintf(buf, buf_size, "%s", carrier_name(carrier_for(n))); break;
        case Bands: std::snprintf(buf, buf_size, "%u", bands_for(n)); break;
        case Low: std::snprintf(buf, buf_size, "%.0f Hz", d(low_hz_for(n))); break;
        case High: std::snprintf(buf, buf_size, "%.2f kHz", d(high_hz_for(n) * 0.001F)); break;
        case Width: std::snprintf(buf, buf_size, "%.2f x", d(width_for(n))); break;
        case Formant: std::snprintf(buf, buf_size, "%+.1f st", d(formant_semitones_for(n))); break;
        case Attack: std::snprintf(buf, buf_size, "%.1f ms", d(attack_ms_for(n))); break;
        case Release: std::snprintf(buf, buf_size, "%.0f ms", d(release_ms_for(n))); break;
        case Wave:
            if (n < 0.005F) {
                std::snprintf(buf, buf_size, "Saw");
            } else if (n > 0.995F) {
                std::snprintf(buf, buf_size, "Pulse");
            } else {
                std::snprintf(buf, buf_size, "%.0f %% pulse", d(n * 100.0F));
            }
            break;
        case Detune: std::snprintf(buf, buf_size, "%.1f ct", d(detune_cents_for(n))); break;
        case Octave: std::snprintf(buf, buf_size, "%+d oct", octave_for(n)); break;
        case Output: std::snprintf(buf, buf_size, "%+.1f dB", d(output_db_for(n))); break;
        default: std::snprintf(buf, buf_size, "%.0f %%", d(n * 100.0F)); break;
        }
    }

    [[nodiscard]] std::uint32_t preset_count() const noexcept override {
        return static_cast<std::uint32_t>(kPresets.size());
    }
    [[nodiscard]] const char* preset_name(std::uint32_t index) const noexcept override {
        return index < kPresets.size() ? kPresets[index].name : "";
    }
    bool load_preset(std::uint32_t index) noexcept override {
        if (index >= kPresets.size()) {
            return false;
        }
        const Preset& p = kPresets[index];
        set_param_normalized(Voice, voice_normalized(p.voice));
        set_param_normalized(Carrier, carrier_normalized(p.carrier));
        for (std::uint32_t i = 2; i < ParamCount; ++i) {
            set_param_normalized(i, p.values[i - 2U]);
        }
        return true;
    }

    /// Notes the synth is holding (keys down or sustained), for tests and the editor.
    [[nodiscard]] std::uint32_t sounding_voices() const noexcept {
        std::uint32_t n = 0;
        for (const SynthVoice& v : voices_) {
            n += v.active ? 1U : 0U;
        }
        return n;
    }

    void process(const audio::ProcessContext& ctx) noexcept override {
        if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0) {
            return;
        }
        const double sr_d = ctx.sample_rate > 1000.0 ? ctx.sample_rate : sample_rate_;
        if (sr_d != sample_rate_) {
            sample_rate_ = sr_d;
            layout_key_ = {};
        }
        const auto sr = static_cast<float>(sample_rate_);
        update_layout();

        const VocoderVoiceSource voice_src = voice_for(params_[Voice].load(std::memory_order_relaxed));
        const VocoderCarrier carrier_src = carrier_for(params_[Carrier].load(std::memory_order_relaxed));
        const float attack_c = coeff_for_ms(attack_ms_for(params_[Attack].load(std::memory_order_relaxed)), sr);
        const float release_c = coeff_for_ms(release_ms_for(params_[Release].load(std::memory_order_relaxed)), sr);
        const float consonants = params_[Consonants].load(std::memory_order_relaxed);
        const float wave = params_[Wave].load(std::memory_order_relaxed);
        const float noise = params_[Noise].load(std::memory_order_relaxed);
        const float detune = detune_cents_for(params_[Detune].load(std::memory_order_relaxed));
        const int octave = octave_for(params_[Octave].load(std::memory_order_relaxed));
        gain_smoother_.set_target(db_to_gain(output_db_for(params_[Output].load(std::memory_order_relaxed))));
        dry_smoother_.set_target(params_[Dry].load(std::memory_order_relaxed));
        const float slow_c = coeff_for_ms(120.0F, sr);
        const float amp_attack = 1.0F / (0.003F * sr);
        const float amp_release = coeff_for_ms(50.0F, sr);

        const float* voice_l = voice_src == VocoderVoiceSource::Track ? ctx.in_l : ctx.sidechain_l;
        const float* voice_r = voice_src == VocoderVoiceSource::Track ? ctx.in_r : ctx.sidechain_r;
        const float* car_l = nullptr;
        const float* car_r = nullptr;
        if (carrier_src == VocoderCarrier::Track) {
            car_l = ctx.in_l;
            car_r = ctx.in_r;
        } else if (carrier_src == VocoderCarrier::Sidechain) {
            car_l = ctx.sidechain_l;
            car_r = ctx.sidechain_r;
        }
        const bool synth = carrier_src == VocoderCarrier::Synth;

        // Synth oscillator increments are refreshed per block (pitch bend and detune move slowly).
        if (synth) {
            refresh_voice_pitch(octave, detune, sr);
        }

        std::uint32_t next_event = 0;
        bool finite = true;
        const std::uint32_t n_bands = band_count_;
        for (std::uint32_t i = 0; i < ctx.nframes; ++i) {
            while (next_event < ctx.note_event_count && ctx.note_events != nullptr &&
                   ctx.note_events[next_event].sample_offset <= i) {
                if (synth) {
                    handle_event(ctx.note_events[next_event]);
                    refresh_voice_pitch(octave, detune, sr);
                }
                ++next_event;
            }
            const float vl = voice_l != nullptr ? voice_l[i] : 0.0F;
            const float vr = voice_r != nullptr ? (voice_r[i]) : vl;
            const float modulator = 0.5F * (vl + vr);

            float carrier = 0.0F;
            if (synth) {
                carrier = synth_sample(wave, noise, amp_attack, amp_release);
            } else if (car_l != nullptr) {
                carrier = 0.5F * (car_l[i] + (car_r != nullptr ? car_r[i] : car_l[i]));
            }

            float out_l = 0.0F;
            float out_r = 0.0F;
            float band_power = 0.0F;
            for (std::uint32_t b = 0; b < n_bands; ++b) {
                Band& band = bands_[b];
                const float m = band.mod2.tick(mod_coeffs_[b], band.mod1.tick(mod_coeffs_[b], modulator));
                const float c = band.car2.tick(car_coeffs_[b], band.car1.tick(car_coeffs_[b], carrier));
                const float rect = std::fabs(m);
                band.env += (rect > band.env ? attack_c : release_c) * (rect - band.env);
                const float c2 = c * c;
                band.car_power += slow_c * (c2 - band.car_power);
                band_power += band.car_power;
                const float y = c * band.env * band.flatten;
                out_l += y * pan_l_[b];
                out_r += y * pan_r_[b];
            }
            carrier_total_ = band_power;

            const float hiss = consonant_hp_[1].tick(consonant_coeffs_, consonant_hp_[0].tick(consonant_coeffs_, modulator));
            const float dry = dry_smoother_.next();
            const float gain = gain_smoother_.next();
            const float wet_l = makeup_ * out_l + consonants * hiss;
            const float wet_r = makeup_ * out_r + consonants * hiss;
            const float yl = gain * (wet_l + dry * vl);
            const float yr = gain * (wet_r + dry * vr);
            finite = finite && std::isfinite(yl) && std::isfinite(yr);
            ctx.out_l[i] = yl;
            ctx.out_r[i] = yr;
        }
        // The rest of the events (stamped past the block) still count.
        while (synth && next_event < ctx.note_event_count && ctx.note_events != nullptr) {
            handle_event(ctx.note_events[next_event++]);
        }
        update_flatten();
        for (Band& b : bands_) {
            b.flush();
        }
        for (SvfState& s : consonant_hp_) {
            s.flush();
        }
        if (!finite) { // never expected: silence the block and start over
            std::fill_n(ctx.out_l, ctx.nframes, 0.0F);
            std::fill_n(ctx.out_r, ctx.nframes, 0.0F);
            reset();
        }
    }

private:
    struct Preset {
        const char*           name;
        VocoderVoiceSource    voice;
        VocoderCarrier        carrier;
        std::array<float, 15> values; ///< Bands .. Output
    };

    struct Band {
        SvfState mod1;
        SvfState mod2;
        SvfState car1;
        SvfState car2;
        float env = 0.0F;
        float car_power = 0.0F;
        float flatten = 1.0F;

        void clear() noexcept {
            mod1.reset();
            mod2.reset();
            car1.reset();
            car2.reset();
            env = 0.0F;
            car_power = 0.0F;
            flatten = 1.0F;
        }
        void flush() noexcept {
            mod1.flush();
            mod2.flush();
            car1.flush();
            car2.flush();
            if (!(env > 1e-20F)) {
                env = 0.0F;
            }
            if (!(car_power > 1e-24F)) {
                car_power = 0.0F;
            }
        }
    };

    struct SynthVoice {
        bool active = false;
        bool held = false; ///< key still down (else only sustained or releasing)
        bool releasing = false;
        std::uint8_t key = 60;
        float velocity = 0.8F;
        float tuning = 0.0F; ///< semitones from the key (glide notes), reset by the next note-on
        float amp = 0.0F;
        float phase1 = 0.0F;
        float phase2 = 0.37F;
        float inc1 = 0.0F;
        float inc2 = 0.0F;
        std::uint32_t age = 0;
    };

    /// What the band layout was computed for; a change recomputes the filters.
    struct LayoutKey {
        float bands = -1.0F;
        float low = -1.0F;
        float high = -1.0F;
        float width = -1.0F;
        float formant = -1.0F;
        float stereo = -1.0F;
        bool operator==(const LayoutKey&) const = default;
    };

    static float db_to_gain(float db) noexcept { return std::pow(10.0F, db / 20.0F); }
    static float coeff_for_ms(float ms, float sr) noexcept {
        return 1.0F - std::exp(-1.0F / std::max(1.0F, 0.001F * ms * sr));
    }
    static SvfCoeffs band_pass(float hz, float q, float sr) noexcept {
        SvfCoeffs c = svf_make(SvfShape::LowPass, svf_prewarp(hz, sr), q);
        c.m0 = 0.0F;
        c.m1 = c.k; // unity gain at the centre
        c.m2 = 0.0F;
        return c;
    }

    void update_layout() noexcept {
        const LayoutKey key{params_[Bands].load(std::memory_order_relaxed), params_[Low].load(std::memory_order_relaxed),
                            params_[High].load(std::memory_order_relaxed), params_[Width].load(std::memory_order_relaxed),
                            params_[Formant].load(std::memory_order_relaxed),
                            params_[Stereo].load(std::memory_order_relaxed)};
        if (key == layout_key_) {
            return;
        }
        const bool count_changed = layout_key_.bands != key.bands;
        layout_key_ = key;
        const auto sr = static_cast<float>(sample_rate_);
        const std::uint32_t count = bands_for(key.bands);
        const float low = low_hz_for(key.low);
        const float high = std::max(low * 2.0F, std::min(high_hz_for(key.high), 0.45F * sr));
        const float ratio = std::pow(high / low, 1.0F / static_cast<float>(count - 1U));
        // Bandwidth in octaves: the spacing between neighbours times Width; Q of one of the two
        // cascaded sections (a cascade narrows the band, so each section is a little wider).
        const float octaves = std::log2(ratio) * width_for(key.width);
        const float q_full = 1.0F / (2.0F * std::sinh(0.5F * std::numbers::ln2_v<float> * octaves));
        const float q = q_full * 0.64F;
        const float shift = std::exp2(formant_semitones_for(key.formant) / 12.0F);
        const float stereo = key.stereo;
        for (std::uint32_t b = 0; b < count; ++b) {
            const float f = band_centre_hz(b, count, low, high);
            mod_coeffs_[b] = band_pass(f, q, sr);
            car_coeffs_[b] = band_pass(std::clamp(f * shift, 20.0F, 0.45F * sr), q, sr);
            // Alternate bands lean left and right; Stereo 0 keeps them all in the middle.
            const float side = ((b & 1U) == 0U ? -1.0F : 1.0F) * stereo;
            const float angle = (side + 1.0F) * 0.25F * std::numbers::pi_v<float>;
            pan_l_[b] = std::cos(angle) * std::numbers::sqrt2_v<float>;
            pan_r_[b] = std::sin(angle) * std::numbers::sqrt2_v<float>;
        }
        if (count_changed) {
            for (Band& b : bands_) {
                b.clear();
            }
        }
        band_count_ = count;
        // Narrow or many bands pass less of each signal: bring the level back to that of the
        // voice for a bright carrier (measured with the default settings, see the tests).
        makeup_ = 14.0F * std::sqrt(static_cast<float>(count) / 16.0F) / std::sqrt(std::max(0.25F, width_for(key.width)));
        consonant_coeffs_ = svf_make(SvfShape::HighPass, svf_prewarp(kConsonantHz, sr), 0.707F);
    }

    /// Evens out the carrier's spectrum: each band is brought towards the mean band level (at most
    /// 18 dB up or 12 dB down). Level-independent, so the carrier's own dynamics stay.
    void update_flatten() noexcept {
        const std::uint32_t count = band_count_;
        const float mean = carrier_total_ / static_cast<float>(count);
        for (std::uint32_t b = 0; b < count; ++b) {
            Band& band = bands_[b];
            if (mean <= 1e-12F) {
                continue; // keep the last shape through silence
            }
            const float target = std::sqrt(mean / std::max(band.car_power, mean * 1e-4F));
            band.flatten = std::clamp(target, 0.25F, 8.0F);
        }
    }

    // ---- built-in synth ------------------------------------------------------------------------
    void handle_event(const audio::NoteEvent& ev) noexcept {
        switch (ev.type) {
        case audio::NoteEventType::NoteOn:
            if (ev.velocity <= 0.0F) {
                note_off(ev.key);
            } else {
                note_on(ev.key, ev.velocity);
            }
            break;
        case audio::NoteEventType::NoteOff: note_off(ev.key); break;
        case audio::NoteEventType::AllNotesOff:
            for (SynthVoice& v : voices_) {
                if (v.active) {
                    v.held = false;
                    v.releasing = true;
                }
            }
            sustain_ = false;
            break;
        case audio::NoteEventType::NoteTuning: // glide notes: the offset of every voice on that key
            for (SynthVoice& v : voices_) {
                if (v.active && v.key == ev.key) {
                    v.tuning = std::clamp(ev.velocity, -48.0F, 48.0F);
                }
            }
            break;
        case audio::NoteEventType::PitchBend: bend_semitones_ = 2.0F * std::clamp(ev.velocity, -1.0F, 1.0F); break;
        case audio::NoteEventType::ControlChange:
            if (ev.key == 64) {
                sustain_ = ev.velocity >= 0.5F;
                if (!sustain_) {
                    for (SynthVoice& v : voices_) {
                        if (v.active && !v.held) {
                            v.releasing = true;
                        }
                    }
                }
            }
            break;
        default: break;
        }
    }

    void note_on(std::uint8_t key, float velocity) noexcept {
        SynthVoice* slot = nullptr;
        for (SynthVoice& v : voices_) { // the same key again: retrigger it
            if (v.active && v.key == key) {
                slot = &v;
                break;
            }
        }
        if (slot == nullptr) {
            for (SynthVoice& v : voices_) {
                if (!v.active) {
                    slot = &v;
                    break;
                }
            }
        }
        if (slot == nullptr) { // steal the oldest, releasing voices first
            for (SynthVoice& v : voices_) {
                const bool better = slot == nullptr || (v.releasing && !slot->releasing) ||
                                    (v.releasing == slot->releasing && v.age < slot->age);
                if (better) {
                    slot = &v;
                }
            }
        }
        const bool fresh = !slot->active;
        slot->active = true;
        slot->held = true;
        slot->releasing = false;
        slot->key = key;
        slot->velocity = std::clamp(velocity, 0.0F, 1.0F);
        slot->tuning = 0.0F;
        slot->age = ++voice_clock_;
        if (fresh) {
            slot->amp = 0.0F;
            slot->phase1 = 0.0F;
            slot->phase2 = 0.37F;
        }
    }

    void note_off(std::uint8_t key) noexcept {
        for (SynthVoice& v : voices_) {
            if (v.active && v.held && v.key == key) {
                v.held = false;
                if (!sustain_) {
                    v.releasing = true;
                }
            }
        }
    }

    void refresh_voice_pitch(int octave, float detune_cents, float sr) noexcept {
        const float half = 0.5F * detune_cents / 1200.0F;
        for (SynthVoice& v : voices_) {
            if (!v.active) {
                continue;
            }
            const float semis = static_cast<float>(v.key) - 69.0F + 12.0F * static_cast<float>(octave) + bend_semitones_ + v.tuning;
            const float hz = 440.0F * std::exp2(semis / 12.0F);
            v.inc1 = std::min(0.45F, hz * std::exp2(-half) / sr);
            v.inc2 = std::min(0.45F, hz * std::exp2(half) / sr);
        }
    }

    static float poly_blep(float t, float dt) noexcept {
        if (t < dt) {
            const float x = t / dt;
            return x + x - x * x - 1.0F;
        }
        if (t > 1.0F - dt) {
            const float x = (t - 1.0F) / dt;
            return x * x + x + x + 1.0F;
        }
        return 0.0F;
    }
    static float saw(float phase, float inc) noexcept { return 2.0F * phase - 1.0F - poly_blep(phase, inc); }
    static float osc(float phase, float inc, float pulse) noexcept {
        const float s = saw(phase, inc);
        if (pulse <= 0.0F) {
            return s;
        }
        float shifted = phase + 0.5F;
        if (shifted >= 1.0F) {
            shifted -= 1.0F;
        }
        const float square = 0.5F * (s - saw(shifted, inc)); // a square from two saws
        return s + pulse * (square - s);
    }

    float synth_sample(float wave, float noise, float amp_attack, float amp_release) noexcept {
        float sum = 0.0F;
        for (SynthVoice& v : voices_) {
            if (!v.active) {
                continue;
            }
            if (v.releasing) {
                v.amp -= amp_release * v.amp;
                if (v.amp < 3e-4F) { // -70 dB
                    v.active = false;
                    continue;
                }
            } else if (v.amp < 1.0F) {
                v.amp = std::min(1.0F, v.amp + amp_attack);
            }
            float tone = osc(v.phase1, v.inc1, wave) + osc(v.phase2, v.inc2, wave);
            v.phase1 += v.inc1;
            if (v.phase1 >= 1.0F) {
                v.phase1 -= 1.0F;
            }
            v.phase2 += v.inc2;
            if (v.phase2 >= 1.0F) {
                v.phase2 -= 1.0F;
            }
            rng_ ^= rng_ << 13U;
            rng_ ^= rng_ >> 17U;
            rng_ ^= rng_ << 5U;
            const float white = static_cast<float>(rng_) * (2.0F / 4294967296.0F) - 1.0F;
            tone = 0.5F * tone * (1.0F - noise) + white * noise;
            sum += tone * v.amp * (0.5F + 0.5F * v.velocity);
        }
        return 0.5F * sum;
    }

    static constexpr std::array<audio::ParamInfo, ParamCount> kParams{{
        {Voice,      "Voice",      "",   0.0F,   "ROUTING"},
        {Carrier,    "Carrier",    "",   0.0F,   "ROUTING"},
        {Bands,      "Bands",      "",   0.4F,   "BANDS"},   // 16
        {Low,        "Low",        "Hz", 0.25F,  "BANDS"},   // 100 Hz
        {High,       "High",       "Hz", 0.75F,  "BANDS"},   // 9.5 kHz
        {Width,      "Width",      "",   0.387F, "BANDS"},   // 1.0 x
        {Formant,    "Formant",    "st", 0.5F,   "BANDS"},
        {Attack,     "Attack",     "ms", 0.35F,  "ENVELOPE"},  // 2.5 ms
        {Release,    "Release",    "ms", 0.40F,  "ENVELOPE"},  // 32 ms
        {Consonants, "Consonants", "%",  0.3F,   "ENVELOPE"},
        {Wave,       "Wave",       "",   0.0F,   "SYNTH"},
        {Noise,      "Noise",      "%",  0.05F,  "SYNTH"},
        {Detune,     "Detune",     "ct", 0.3F,   "SYNTH"},
        {Octave,     "Octave",     "",   0.5F,   "SYNTH"},
        {Stereo,     "Stereo",     "%",  0.4F,   "OUTPUT"},
        {Dry,        "Dry Voice",  "%",  0.0F,   "OUTPUT"},
        {Output,     "Output",     "dB", 0.5F,   "OUTPUT"},
    }};

    using VS = VocoderVoiceSource;
    using VC = VocoderCarrier;
    //                                                         Bands  Low    High   Width  Formnt Attack Releas Conson Wave   Noise  Detune Octave Stereo Dry    Output
    static constexpr std::array<Preset, 10> kPresets{{
        {"Classic Robot",                VS::Sidechain, VC::Synth,     {0.4F,  0.25F, 0.75F, 0.387F, 0.5F,  0.35F, 0.40F, 0.30F, 0.0F,  0.05F, 0.10F, 0.5F,  0.0F,  0.0F,  0.5F}},
        {"Choir Pad",                    VS::Sidechain, VC::Synth,     {1.0F,  0.25F, 0.80F, 0.50F,  0.5F,  0.45F, 0.60F, 0.25F, 0.0F,  0.03F, 0.60F, 0.5F,  0.80F, 0.0F,  0.5F}},
        {"Bright Speech (32 bands)",     VS::Sidechain, VC::Synth,     {1.0F,  0.20F, 0.90F, 0.387F, 0.5F,  0.25F, 0.35F, 0.50F, 0.0F,  0.08F, 0.25F, 0.5F,  0.40F, 0.0F,  0.5F}},
        {"Retro 8-Band",                 VS::Sidechain, VC::Synth,     {0.0F,  0.30F, 0.55F, 0.55F,  0.5F,  0.40F, 0.45F, 0.10F, 1.0F,  0.0F,  0.0F,  0.5F,  0.20F, 0.0F,  0.5F}},
        {"Giant (Formant Down)",         VS::Sidechain, VC::Synth,     {0.6F,  0.20F, 0.70F, 0.387F, 0.25F, 0.35F, 0.45F, 0.20F, 0.3F,  0.05F, 0.30F, 0.25F, 0.30F, 0.0F,  0.5F}},
        {"Tiny (Formant Up)",            VS::Sidechain, VC::Synth,     {0.6F,  0.30F, 0.80F, 0.387F, 0.75F, 0.30F, 0.35F, 0.35F, 0.0F,  0.05F, 0.20F, 0.75F, 0.30F, 0.0F,  0.5F}},
        {"Whisper (Noise Carrier)",      VS::Sidechain, VC::Synth,     {1.0F,  0.25F, 0.85F, 0.50F,  0.5F,  0.30F, 0.40F, 0.40F, 0.0F,  1.0F,  0.0F,  0.5F,  0.50F, 0.0F,  0.5F}},
        {"Voice + Vocoder Blend",        VS::Sidechain, VC::Synth,     {0.6F,  0.25F, 0.75F, 0.387F, 0.5F,  0.35F, 0.40F, 0.20F, 0.0F,  0.05F, 0.40F, 0.5F,  0.50F, 0.35F, 0.45F}},
        {"Carrier From This Track",      VS::Sidechain, VC::Track,     {0.6F,  0.25F, 0.75F, 0.387F, 0.5F,  0.35F, 0.40F, 0.30F, 0.0F,  0.05F, 0.30F, 0.5F,  0.40F, 0.0F,  0.5F}},
        {"Voice Here, Carrier Sidechain", VS::Track,    VC::Sidechain, {0.6F,  0.25F, 0.75F, 0.387F, 0.5F,  0.35F, 0.40F, 0.30F, 0.0F,  0.05F, 0.30F, 0.5F,  0.40F, 0.0F,  0.5F}},
    }};

    double                                     sample_rate_{48000.0};
    std::array<std::atomic<float>, ParamCount> params_{};
    audio::OnePoleSmoother                     gain_smoother_;
    audio::OnePoleSmoother                     dry_smoother_;

    LayoutKey                              layout_key_{};
    std::uint32_t                          band_count_{16};
    float                                  makeup_{1.0F};
    std::array<SvfCoeffs, kMaxBands>       mod_coeffs_{};
    std::array<SvfCoeffs, kMaxBands>       car_coeffs_{};
    std::array<float, kMaxBands>           pan_l_{};
    std::array<float, kMaxBands>           pan_r_{};
    std::array<Band, kMaxBands>            bands_{};
    SvfCoeffs                              consonant_coeffs_{};
    std::array<SvfState, 2>                consonant_hp_{};
    float                                  carrier_total_{0.0F};

    std::array<SynthVoice, kMaxVoices> voices_{};
    float                              bend_semitones_{0.0F};
    bool                               sustain_{false};
    std::uint32_t                      voice_clock_{0};
    std::uint32_t                      rng_{0x2545F491U};
};

} // namespace baccan::fx
