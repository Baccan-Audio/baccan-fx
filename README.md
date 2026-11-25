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
5. **Baccan Bus Compressor & Limiter** (`baccan.compressor` / `baccan.compressor.clap`)
   - Feed-forward stereo-linked dynamics processor with Attack, Release, Threshold, Ratio (1:1..20:1), Makeup Gain, and Parallel Mix
   - 4 factory presets: *Gentle Bus Glue*, *Punchy Drum Smash*, *Parallel New York Comp*, *Brickwall Peak Limiter*

6. **Baccan Spectrum** (`baccan.spectrum`)
   - Pass-through FFT analyzer (1k..16k points, Hann window), logarithmic 20 Hz..20 kHz axis, L+R / Mid / Side / Left / Right, release smoothing, peak hold, display slope (0..6 dB/oct) and range; hover shows frequency, note and level
   - Views: curve, scrolling spectrogram (2..20 s of history, 256 logarithmic bands) or both over one frequency axis
   - 6 factory presets: *Mix Check (4.5 dB/oct)*, *Fast Transients*, *Bass Detail (16384)*, *Stereo Side Check*, *Spectrogram (8 s)*, *Curve + Spectrogram*
7. **Baccan Scope** (`baccan.scope`)
   - Pass-through oscilloscope: waveform (L/R), Mid / Side or XY goniometer with phosphor-style persistence, rising / falling trigger with level, 1..200 ms time base (mouse wheel zoom), gain, peak / RMS / correlation read-out
   - Freeze: holds about a second of signal at 48 kHz, panned by dragging or from an overview strip (`Position` 100 % = the newest signal; the editor's button starts there)
   - 4 factory presets: *Waveform (14 ms)*, *Kick Detail (4 ms)*, *Stereo Field (XY)*, *Mid / Side Check*
8. **Baccan Vectorscope** (`baccan.vectorscope`)
   - Goniometer (lines or dots) or polar picture, manual or automatic gain, phosphor trail
   - Phase correlation over 50 ms..3 s with the history and lowest value of the last 20 s, channel balance and stereo width
   - 4 factory presets: *Mix Bus (300 ms)*, *Mono Check (1 s)*, *Quiet Material (Auto Gain)*, *Polar (Fast)*
9. **Baccan Meter** (`baccan.meter`)
   - Peak and RMS bars (horizontal or vertical by window shape), held peak (off..infinite) with adjustable fall rate, maximum sample peak and 4x true peak since reset, over counter
   - Measures every sample, also with its editor closed; the `Reset` parameter clears holds and maxima each time it crosses the middle of its range
   - 4 factory presets: *Mix Bus (300 ms RMS)*, *Mastering (Infinite Hold)*, *Fast Peaks*, *Slow RMS (1 s)*

10. **Baccan Voice** (`baccan.voice` / `baccan.voice.clap`)
    - High-pass, dynamic de-plosive (5 ms look-ahead, reported as latency), gate, compressor, tone EQ and dynamic de-esser, *Listen* to what a cleaner removes
    - Editor: spectrum with the live filter curve, handles, gain-reduction meters and history
    - 10 factory presets for spoken and sung voice and the cleaners alone

Each analyzer has its own Dear ImGui editor (Device Rack → *Open editor*) and a bit-exact audio path: the audio thread only copies the block into a wait-free ring (`SignalTap`), everything else runs on the UI thread. They are built into the application only (their editors are drawn by the host's ImGui, see D-018); they are not part of the `baccan-fx.clap` bundle. The true-peak interpolator is the host's `core/true_peak.hpp`.

## AI / MCP & CLI Control

All 10 devices in `baccan-fx` conform to the Baccan First-Party AI Control Standard:

- Every parameter is self-describing (`id`, `name`, `group`, `unit`, `default_normalized`, formatted value) and can be mutated by numeric ID or human/slug name via the MCP Server (`plugin_set_param`, `plugin_set_params_batch`) or `tools/baccan_ctl.py`.
- All factory presets are inspectable (`baccan://plugins/catalog`) and loadable (`plugin_load_preset`) with full `CommandBus` Undo/Redo support.

## License

GPL-3.0-or-later — Copyright (c) 2026 Baccan Audio / Daino Selvatico.
