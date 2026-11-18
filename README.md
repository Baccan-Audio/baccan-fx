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
4. **Baccan 3-Band EQ & Drive** (`baccan.eq3` / `baccan.eq3.clap`)
   - Low Shelf (100 Hz), parametric Mid Bell (150..6000 Hz), High Shelf (6000 Hz) + soft-clip saturation Drive and Output Trim
   - 4 factory presets: *Flat Clean*, *Warm Analog Console*, *Smile Loudness*, *Mid Presence Boost*
5. **Baccan Bus Compressor & Limiter** (`baccan.compressor` / `baccan.compressor.clap`)
   - Feed-forward stereo-linked dynamics processor with Attack, Release, Threshold, Ratio (1:1..20:1), Makeup Gain, and Parallel Mix
   - 4 factory presets: *Gentle Bus Glue*, *Punchy Drum Smash*, *Parallel New York Comp*, *Brickwall Peak Limiter*

## AI / MCP & CLI Control

All 5 effects in `baccan-fx` conform to the Baccan First-Party AI Control Standard:

- Every parameter is self-describing (`id`, `name`, `group`, `unit`, `default_normalized`, formatted value) and can be mutated by numeric ID or human/slug name via the MCP Server (`plugin_set_param`, `plugin_set_params_batch`) or `tools/baccan_ctl.py`.
- All factory presets are inspectable (`baccan://plugins/catalog`) and loadable (`plugin_load_preset`) with full `CommandBus` Undo/Redo support.

## License

GPL-3.0-or-later — Copyright (c) 2026 Baccan Audio / Daino Selvatico.
