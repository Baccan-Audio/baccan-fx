# Baccan FX Suite (`baccan-fx`)

First-party audio effects suite for **Baccan Studio** (and standalone **CLAP 1.2.2** multi-plugin bundle `baccan-fx.clap`).

## Included Effects

1. **Baccan Reverb Pro** (`baccan.reverb` / `baccan.reverb.clap`)
   - 8 parallel damped comb filters + 4 series all-pass filters per channel with stereo spread
   - Up to 250 ms **Pre-Delay**, **Low-Cut** (20..1000 Hz) and **High-Cut** (1..20 kHz) tone shaping
   - 5 factory presets: *Studio Room*, *Concert Hall*, *Bright Plate*, *Cathedral Shimmer*, *Tight Ambience*
2. **Baccan Delay Pro** (`baccan.delay` / `baccan.delay.clap`)
   - Stereo delay up to 2000 ms with **Ping-Pong** cross-feedback and sinusoidal **Tape Wow/Flutter Modulation**
   - Dual **Low-Cut** and **High-Cut** filters inside the feedback loop
   - 5 factory presets: *Classic Echo*, *Wide Ping-Pong*, *Analog Tape Dub*, *Rockabilly Slapback*, *Lush Ambient Throw*
3. **Baccan Stereo Chorus** (`baccan.chorus` / `baccan.chorus.clap`)
   - Quadrature LFO stereo modulated delay line (0.1..5 Hz Rate, Depth, Feedback, Stereo Width, Mix)
   - 4 factory presets: *Subtle Widener*, *80s Juno Ensemble*, *Lush Shimmer Chorus*, *Vibrato Warble*
4. **Baccan Equalizer** (`baccan.eq3` / `baccan.eq3.clap`, formerly 3-Band EQ & Drive)
   - High-pass and Low / Mid / High tone section (parameters 0..6, unchanged), six parametric bands (bell, shelves, 12 / 24 dB/oct cuts, notch; off by default), soft-clip Drive and Output Trim
   - Editor: response curve over the live spectrum, draggable nodes
   - 10 factory presets: *Flat Reference*, *Warm Bass & Air*, *Synth Lead Presence*, *Lo-Fi Telephone Filter*, *Voice - Clarity*, *Voice - Rumble and Mud*, *Voice - Tame Sibilance*, *Mains Hum 50 Hz*, *De-Harsh*, *Master - Gentle Smile*
5. **Baccan Bus Compressor** (`baccan.compressor` / `baccan.compressor.clap`)
   - Feed-forward stereo-linked peak compressor (hard knee) with Attack, Release, Threshold, Ratio (1:1..20:1), Makeup Gain and Parallel Mix, then an optional **soft limiter**: a tanh saturation that rounds peaks off. It is **not** a look-ahead brickwall limiter: it has no ceiling, no look-ahead and no latency, and it acts at every level (about -0.7 dB at -6 dBFS)
   - External sidechain: the detector can follow another track (the key)
   - Editor: a five-second history of input and output level with the gain reduction hanging from the top (the compressor's in red, the soft limiter's in violet), the transfer curve with the live operating point and draggable threshold (the knee) and ratio (the ring), meters with peak hold for input, compressor reduction, limiter reduction and output, the deepest reductions since a reset, and the output's peak, true peak and loudness (momentary, short-term). The readings are also `analyzer_read` over MCP and `baccan_ctl.py readings`
   - Telemetry: the audio thread sums 2.5 ms slices into a wait-free ring and publishes its output on a `SignalTap`; the output is bit-identical to the processor before the editor (`tests/audio/test_compressor_telemetry.cpp`)
   - 4 factory presets: *Gentle Master Bus Glue*, *Punchy Synth & Drum*, *NY Parallel Crush*, *Soft Safety Limiter* (called *Brickwall Safety Limiter* until 2026-12-02: it is the compressor at 20:1 with the soft limiter, not a brickwall, so it was renamed; the old name still loads it; use the Baccan Limiter for a ceiling)
6. **Baccan Limiter** (`baccan.limiter` / `baccan.limiter.clap`)
   - Look-ahead **true-peak brickwall limiter**: Input Gain (0..+24 dB), Ceiling (-12..0 dBTP), Release (1..1000 ms) with **Auto** (program-dependent: single peaks return about six times faster than sustained reduction) and a hold of half the release (at most 10 ms), Look-ahead (1..5 ms), Stereo Link (0..100 %)
   - Detection with the 4x oversampled true-peak interpolator (`core/true_peak.hpp`); a sliding minimum over the look-ahead window (monotonic queue, O(1) per sample), the release envelope, then a moving average over the attack span (the look-ahead minus the detector's delay), applied to the delayed audio, and a final safety stage. **Guarantee:** the output's sample peak never exceeds the ceiling; its true peak (4x, ITU-R BS.1770) stays within 0.1 dB of it (a finer 32x reconstruction reads up to about 0.4 dB higher on square waves, 0.7 dB on 15 kHz bursts and 2.2 dB on +12 dB white noise, of which 0.4, 0.7 and 1.3 dB are already in the input: the 4x meter itself reads that much low) (`tests/audio/test_limiter.cpp`: square waves, sine bursts, fs/4 at 45 degrees, +12 dB noise, mono and stereo, 44.1 to 192 kHz, several block sizes)
   - The look-ahead is the latency, reported through `latency_samples()` (and a CLAP restart request when it changes) so the host's delay compensation keeps the tracks aligned; below the ceiling the output is the delayed input bit for bit; the block size changes nothing
   - Editor: a five-second history (input area, output line, the ceiling as a draggable line, gain reduction in its own lane), a **close-up** of the last peak caught (input and output waves, the ceiling either side, the removed part shaded, the gain coming down during the look-ahead; live while playing, held when stopped), meters (input and output true peak with holds, the ceiling marked, gain reduction with its deepest value) and an **over lamp** that stays dark while the guarantee holds, the latency in ms and samples, the output's true peak and loudness. Readings over MCP (`analyzer_read`) and `baccan_ctl.py readings`
   - Fixed-size buffers for 5 ms at up to 384 kHz: `process()` never allocates or locks
   - 5 factory presets: *Transparent Master*, *Streaming (-1 dBTP)*, *Loud Master*, *Drum Catch*, *Vocal Safety*

7. **Baccan Spectrum** (`baccan.spectrum`)
   - Pass-through FFT analyzer (1k..16k points, Hann window), logarithmic 20 Hz..20 kHz axis, L+R / Mid / Side / Left / Right, release smoothing, peak hold, display slope (0..6 dB/oct) and range; hover shows frequency, note and level
   - Views: curve, scrolling spectrogram (2..20 s of history, 256 logarithmic bands) or both over one frequency axis
   - 6 factory presets: *Mix Check (4.5 dB/oct)*, *Fast Transients*, *Bass Detail (16384)*, *Stereo Side Check*, *Spectrogram (8 s)*, *Curve + Spectrogram*
8. **Baccan Scope** (`baccan.scope`)
   - Pass-through oscilloscope: waveform (L/R), Mid / Side or XY goniometer with phosphor-style persistence, rising / falling trigger with level, 1..200 ms time base (mouse wheel zoom), gain, peak / RMS / correlation read-out
   - Freeze: holds about a second of signal at 48 kHz, panned by dragging or from an overview strip (`Position` 100 % = the newest signal; the editor's button starts there)
   - 4 factory presets: *Waveform (14 ms)*, *Kick Detail (4 ms)*, *Stereo Field (XY)*, *Mid / Side Check*
9. **Baccan Vectorscope** (`baccan.vectorscope`)
   - Goniometer (lines or dots) or polar picture, manual or automatic gain, phosphor trail
   - Phase correlation over 50 ms..3 s with the history and lowest value of the last 20 s, channel balance and stereo width
   - 4 factory presets: *Mix Bus (300 ms)*, *Mono Check (1 s)*, *Quiet Material (Auto Gain)*, *Polar (Fast)*
10. **Baccan Meter** (`baccan.meter`)
   - Peak and RMS bars (horizontal or vertical by window shape), held peak (off..infinite) with adjustable fall rate, maximum sample peak and 4x true peak since reset, over counter
   - Measures every sample, also with its editor closed; the `Reset` parameter clears holds and maxima each time it crosses the middle of its range
   - 4 factory presets: *Mix Bus (300 ms RMS)*, *Mastering (Infinite Hold)*, *Fast Peaks*, *Slow RMS (1 s)*

11. **Baccan Voice** (`baccan.voice` / `baccan.voice.clap`)
    - High-pass, dynamic de-plosive (5 ms look-ahead, reported as latency), gate, compressor, tone EQ and dynamic de-esser, *Listen* to what a cleaner removes
    - Editor: spectrum with the live filter curve, handles, gain-reduction meters and history
    - 10 factory presets for spoken and sung voice and the cleaners alone

12. **Baccan Effector** (`baccan.effector` / `baccan.effector.clap`)
    - One creative multi-effect with ten algorithms picked by the **Effect** parameter, all driven by the same knobs (Rate, Depth, Color, Feedback, Stereo, Mix, Output); each knob's displayed value says what it does in the chosen effect
    - **Phaser** (6-stage all-pass sweep with resonance), **Flanger** (0.5..10 ms, positive or negative feedback), **Bitcrusher** (16..2 bits, sample-rate reduction down to 1/128, drive into a hard clip: 8-bit console grit), **Ring Mod** (20 Hz..5 kHz carrier, sine to square, vibrato), **Tremolo** (sine to square, Stereo 100 % = auto-pan), **Wavefolder** (sine folding with asymmetry and tone), **Freq Shifter** (Hilbert / Bode shifter, +-1 kHz, barber-pole feedback, opposite shift on the right), **Vowel** (three-formant A-E-I-O-U talking filter swept by the LFO), **Stutter** (repeats the slice just played with a probability, fading repeats), **Resonator** (tuned comb, metallic drones, the right side up to a fifth higher)
    - Switching effect while playing fades the new one in over 10 ms; `process()` never allocates or locks
    - 18 factory presets, at least one per effect

13. **Baccan Vocoder** (`baccan.vocoder` / `baccan.vocoder.clap`, 0.2)
    - Classic channel vocoder: 8, 12, 16, 20, 24 or 32 band-pass bands (two cascaded SVF sections each) spread logarithmically between *Low* (50..800 Hz) and *High* (2..16 kHz), *Width* 0.5..3 times the band spacing; envelope followers with *Attack* (0.5..50 ms) and *Release* (5..500 ms)
    - **Voice** (the modulator): the sidechain key or the track. **Carrier**: a built-in 8-voice synth played by the notes the track receives (two detuned PolyBLEP oscillators per voice, saw to pulse, noise, octave, pitch bend, sustain pedal, glide-note tuning), the track's own sound (e.g. its instrument) or the sidechain
    - *Formant* +-12 semitones (the carrier bands move against the voice's: bigger or smaller voice, same notes), *Consonants* (the voice above 5 kHz mixed back in), *Stereo* (alternate bands left and right), *Dry Voice*, *Output*
    - The carrier's spectrum is evened out slowly band by band (a dark pad still reaches the top bands); its overall level passes through, so releases fade naturally
    - Declares `accepts_notes()`: the host passes the track's notes to it as to an instrument; in the CLAP bundle it has a note input port (CLAP and MIDI dialects) and the sidechain input
    - `process()` never allocates or locks; no latency
    - 10 factory presets: *Classic Robot*, *Choir Pad*, *Bright Speech (32 bands)*, *Retro 8-Band*, *Giant (Formant Down)*, *Tiny (Formant Up)*, *Whisper (Noise Carrier)*, *Voice + Vocoder Blend*, *Carrier From This Track*, *Voice Here, Carrier Sidechain*
    - Baccan Tune (the host's pitch editor) can send a clip's corrected notes to it: *Vocoder... > Send notes to vocoder*

14. **Baccan Live Tune** (`baccan.livetune` / `baccan.livetune.clap`, 0.2)
    - Real-time pitch correction for live singing: snaps the voice to the nearest note of a *Key* and *Scale* (Chromatic, Major, Minor, Harmonic Minor, Major and Minor Pentatonic, Blues, Dorian, Mixolydian)
    - *Speed* (0 = instant, the robot effect, up to 400 ms), *Humanize* (a held note is corrected more slowly the longer it lasts, so vibrato and expression survive), *Amount* (how far toward the note), *Transpose* +-12 semitones, *Mix*, *Output*
    - Detection: YIN on a 12 kHz copy every 5 ms; correction: pitch-synchronous overlap-add (TD-PSOLA) with marks one period apart, so the formants stay where they are and an in-tune voice passes through unchanged
    - *Range* (Bass 60-500 Hz, Low 80-700, Mid 110-1000, High 160-1400) sets the latency, about two periods of the lowest pitch (Mid: 937 samples at 48 kHz, ~20 ms), reported to the host for delay compensation
    - `process()` never allocates or locks; `detected_midi()` / `target_midi()` readouts for the editor
    - 6 factory presets: *Natural*, *Tight Pop*, *Hard Tune (Robot)*, *Gentle Guide*, *Live Safety Net*, *Doubled (Half Wet)*
    - For corrections drawn note by note on a recording use Baccan Tune, the host's pitch editor

15. **Baccan Visualizer** (`baccan.visualizer`, 0.2)
    - The classic music visualizer: *Bars* (with peak caps and a floor reflection), *Mirror* (lows in the middle, up and down), *Radial* (a ring around a pulsing core) and *Wave* (a glowing waveform over a dim spectrum)
    - Six palettes (Neon, Sunset, Ocean, Fire, Aurora, Mono), backgrounds Black / Gradient / Pulse / Stars, 16..128 bands, sensitivity, smoothing, glow and a *Beat Pulse* that follows the kick
    - Editor: the controls over a 16:9 live preview; the host's *File > Export Video* renders the same picture offline, frame by frame, into an MP4 with the song (`visualizer.hpp`: analysis, scene and a CPU rasterizer shared by the preview and the export)
    - 6 factory presets: *Neon Bars*, *Sunset Mirror*, *Ocean Ring*, *Fire Scope*, *Aurora Night*, *Minimal Mono*

Each analyzer has its own Dear ImGui editor (Device Rack → *Open editor*) and a bit-exact audio path: the audio thread only copies the block into a wait-free ring (`SignalTap`), everything else runs on the UI thread. They are built into the application only (their editors are drawn by the host's ImGui, see D-018); they are not part of the `baccan-fx.clap` bundle. The true-peak interpolator is the host's `core/true_peak.hpp`.

## AI / MCP & CLI Control

All the devices in `baccan-fx` conform to the Baccan First-Party AI Control Standard:

- Every parameter is self-describing (`id`, `name`, `group`, `unit`, `default_normalized`, formatted value) and can be mutated by numeric ID or human/slug name via the MCP Server (`plugin_set_param`, `plugin_set_params_batch`) or `tools/baccan_ctl.py`.
- All factory presets are inspectable (`baccan://plugins/catalog`) and loadable (`plugin_load_preset`) with full `CommandBus` Undo/Redo support.

## License

GPL-3.0-or-later — Copyright (c) 2026 Baccan Audio / Daino Selvatico.
