# Plan: stock plugins

Status (2026-12-25): built, on branch `claude/awesome-goldberg-rmn9kt`. Still to do: listening to the
presets and marking their descriptions reviewed. The compressor's external sidechain works in taw:
`2 ins a key 1`, then `2 set a sidechain external`.

Eight VST3 plugins that come with taw: EQ, compressor, limiter, reverb, delay, an additive synth,
a wavetable granular synth and a drum machine. They are also the worked examples for
[OpenPresets](https://github.com/krismakesstuff/openpresets) 0.1: real plugins whose presets any
agent can search and load.

They speak taw's language. The same typed lines ("threshold -20", "b1 freq 2k", "preset warm") work
in a plugin's own window, on taw's command line and through its MCP tools, read by one parser
(`src/ParamLanguage.h`). Each has a traditional window too, and every control in it can be reached
by keyboard. See [plugins/README.md](../plugins/README.md).

Switches are named without "On" ("Low Cut", "Band 1"), so they read as typed: "low cut on".

Parameter IDs (the `id` columns) are permanent once released: sessions, automation and presets
refer to them.

## Sources

| Source | Licence | Used for |
|---|---|---|
| JUCE 9 (already in taw) | AGPLv3 | plugin wrapper, parameters, windows, FFT, the compressor's detector filter |
| [Signalsmith DSP](https://github.com/Signalsmith-Audio/dsp) | MIT | the limiter's gain smoothing, the reverb's delays and mixing |
| [Signalsmith Basics](https://github.com/Signalsmith-Audio/basics) | MIT | the reverb's structure, adapted from its `reverb.h` |
| [AKWF-FREE](https://github.com/KristofferKarlAxelEkstrand/AKWF-FREE) | CC0 | single-cycle waves, for the granular synth's wavetables |

The rest is written here, from published designs credited in each plugin's `Dsp.h`, the two synth
engines included: no permissively licensed library found fits either. Each dependency is pinned and goes in
`THIRD_PARTY_NOTICES.md`.

## 1. EQ (`taw EQ`)

Low cut, high cut and four bands. State-variable filters, with the responses of JUCE's IIR designs (shelves
take Q up to 2). No added latency.

| id | Name | Range | Default |
|---|---|---|---|
| `lc_on`, `hc_on` | Low Cut, High Cut | off, on | off |
| `lc_freq` | Low Cut Freq | 20 Hz to 1 kHz | 80 Hz |
| `hc_freq` | High Cut Freq | 1 to 20 kHz | 12 kHz |
| `lc_slope`, `hc_slope` | Low Cut Slope, High Cut Slope | 12, 24, 48 dB/oct | 24 |
| `b1_on` to `b4_on` | Band 1 to Band 4 | off, on | on |
| `b1_type` to `b4_type` | Band Type | bell, low shelf, high shelf, notch | low shelf, bell, bell, high shelf |
| `b1_freq` to `b4_freq` | Band Freq | 20 Hz to 20 kHz | 100, 400, 2k, 8k Hz |
| `b1_gain` to `b4_gain` | Band Gain | -18 to +18 dB | 0 |
| `b1_q` to `b4_q` | Band Q | 0.1 to 18 | 0.71 |
| `output` | Output | -18 to +18 dB | 0 |

## 2. Compressor (`taw Compressor`)

| id | Name | Range | Default |
|---|---|---|---|
| `threshold` | Threshold | -60 to 0 dB | -20 |
| `ratio` | Ratio | 1:1 to 20:1 | 4:1 |
| `knee` | Knee | 0 to 24 dB | 6 |
| `attack` | Attack | 0.1 to 200 ms | 10 |
| `release` | Release | 5 ms to 2 s | 120 ms |
| `sc_hpf` | Detector Low Cut | off, 20 to 500 Hz | off |
| `makeup` | Makeup | -12 to +24 dB | 0 |
| `auto_makeup` | Auto Makeup | off, on | off |
| `mix` | Mix | 0 to 100% | 100 |
| `sidechain` | Sidechain | internal, external | internal |

A gain reduction meter in the window. External: the detector hears the plugin's second input,
"Sidechain", off until the host turns it on. In taw, `2 ins a key 1` keys insert A from track 1.

## 3. Limiter (`taw Limiter`)

| id | Name | Range | Default |
|---|---|---|---|
| `gain` | Input Gain | -12 to +24 dB | 0 |
| `ceiling` | Ceiling | -24 to 0 dB | -1 |
| `lookahead` | Lookahead | 1, 2, 5, 10 ms | 5 |
| `release` | Release | 1 ms to 1 s | 100 ms |
| `link` | Stereo Link | 0 to 100% | 100 |
| `true_peak` | True Peak | off, on (4x oversampled) | on |

Lookahead and true peak add latency, which is reported to the host. Lookahead is stepped and not
automatable, because changing it changes the latency.

## 4. Reverb (`taw Reverb`)

| id | Name | Range | Default |
|---|---|---|---|
| `predelay` | Pre-delay | 0 to 250 ms | 10 |
| `size` | Size | 10 to 200 ms | 80 |
| `decay` | Decay | 0.1 to 30 s | 2 s |
| `early` | Early Reflections | 0 to 100% | 50 |
| `mod` | Modulation | 0 to 100% | 20 |
| `low_cut` | Low Cut | 10 to 500 Hz | 80 |
| `high_cut` | High Cut | 1 to 20 kHz | 12 kHz |
| `low_damp` | Low Damping | 1x to 10x | 1.5x |
| `high_damp` | High Damping | 1x to 10x | 2.5x |
| `width` | Width | 0 to 100% | 100 |
| `mix` | Mix | 0 to 100% | 25 |

## 5. Delay (`taw Delay`)

| id | Name | Range | Default |
|---|---|---|---|
| `sync` | Sync | off, on | on |
| `time_l`, `time_r` | Time Left, Time Right | 1 ms to 2 s | 375 ms |
| `div_l`, `div_r` | Division Left, Division Right | 1/32 to 1/1, each straight, dotted, triplet | 1/8 dotted |
| `link` | Link Left and Right | off, on | on |
| `feedback` | Feedback | 0 to 110% | 35 |
| `mode` | Mode | stereo, ping-pong | stereo |
| `low_cut` | Low Cut | 20 Hz to 2 kHz | 100 Hz |
| `high_cut` | High Cut | 500 Hz to 20 kHz | 8 kHz |
| `drive` | Drive | 0 to 100% | 0 |
| `mod_rate` | Mod Rate | 0.05 to 10 Hz | 0.5 |
| `mod_depth` | Mod Depth | 0 to 100% | 0 |
| `width` | Width | 0 to 100% | 100 |
| `mix` | Mix | 0 to 100% | 30 |

The filters and drive are inside the feedback loop, so repeats darken; a soft clip there keeps
feedback over 100% bounded.

## 6. Additive synth (`taw Additive`)

Polyphonic. Two oscillators, each a sum of up to 64 sines. The wave picks the recipe of partials;
the other controls reshape it.

| id | Name | Range | Default |
|---|---|---|---|
| `a_wave`, `b_wave` | Wave | sine, triangle, saw, square, pulse 25%, organ, bell, vocal | saw, sine |
| `a_partials`, `b_partials` | Partials | 1 to 64 | 32 |
| `a_tilt`, `b_tilt` | Tilt | -12 to +12 dB/oct | 0 |
| `a_oddeven`, `b_oddeven` | Odd/Even | -100 (odd only) to +100 (even only) | 0 |
| `a_stretch`, `b_stretch` | Stretch (inharmonic) | -100 to +100% | 0 |
| `a_coarse`, `b_coarse` | Coarse | -36 to +36 semitones | 0 |
| `a_fine`, `b_fine` | Fine | -100 to +100 cents | 0 |
| `a_level`, `b_level` | Level | off, -60 to 0 dB | -6, off |
| `brightness` | Brightness | 0 to 100% | 100 |
| `bright_env` | Brightness Env Amount | -100 to +100% | 0 |
| `amp_a`, `amp_d`, `amp_s`, `amp_r` | Amp Attack, Decay, Sustain, Release | 0 to 10 s; sustain 0 to 100% | 5 ms, 300 ms, 80%, 200 ms |
| `br_a`, `br_d`, `br_s`, `br_r` | Brightness Attack, Decay, Sustain, Release | as amp | 5 ms, 500 ms, 50%, 200 ms |
| `lfo_rate` | LFO Rate | 0.05 to 20 Hz | 5 |
| `lfo_depth` | LFO Depth | 0 to 100% | 0 |
| `lfo_dest` | LFO Destination | pitch, brightness, level | pitch |
| `unison` | Unison | 1 to 4 | 1 |
| `detune` | Unison Detune | 0 to 100 cents | 12 |
| `spread` | Unison Spread | 0 to 100% | 50 |
| `voices` | Voices | 1 to 16 | 8 |
| `glide` | Glide | 0 to 2 s | 0 |
| `vel` | Velocity Amount | 0 to 100% | 70 |
| `output` | Output | -24 to +12 dB | 0 |

Brightness fades out partials from the top, in place of a filter.

## 7. Wavetable granular synth (`taw Grain`)

Polyphonic. Each note plays a cloud of short grains read from a wavetable, scattered around a
position in it.

| id | Name | Range | Default |
|---|---|---|---|
| `table` | Wavetable | about 12 built-in tables | first |
| `position` | Position | 0 to 100% | 0 |
| `pos_spread` | Position Spread | 0 to 100% | 10 |
| `size` | Grain Size | 5 to 500 ms | 80 |
| `density` | Density | 1 to 100 grains/s per voice | 25 |
| `jitter` | Timing Jitter | 0 to 100% | 30 |
| `shape` | Grain Shape | 0 (smooth) to 100% (hard) | 20 |
| `pitch_spread` | Pitch Spread | 0 to 12 semitones | 0.1 |
| `octaves` | Octave Scatter | 0 to 100% | 0 |
| `reverse` | Reverse Chance | 0 to 100% | 0 |
| `pan_spread` | Pan Spread | 0 to 100% | 50 |
| `coarse`, `fine` | Coarse, Fine | -36 to +36 st, -100 to +100 cents | 0 |
| `flt_type` | Filter Type | off, low-pass, band-pass, high-pass | low-pass |
| `cutoff` | Cutoff | 20 Hz to 20 kHz | 20 kHz |
| `reso` | Resonance | 0 to 100% | 10 |
| `amp_a`, `amp_d`, `amp_s`, `amp_r` | Amp Attack, Decay, Sustain, Release | 0 to 10 s; sustain 0 to 100% | 50 ms, 500 ms, 80%, 500 ms |
| `mod_a`, `mod_d`, `mod_s`, `mod_r` | Mod Attack, Decay, Sustain, Release | as amp | 5 ms, 500 ms, 0%, 200 ms |
| `env_pos`, `env_cut` | Mod Env to Position, to Cutoff | -100 to +100% | 0 |
| `lfo_rate` | LFO Rate | 0.01 to 20 Hz | 0.2 |
| `lfo_pos`, `lfo_cut` | LFO to Position, to Cutoff | 0 to 100% | 0 |
| `voices` | Voices | 1 to 16 | 8 |
| `vel` | Velocity Amount | 0 to 100% | 70 |
| `output` | Output | -24 to +12 dB | 0 |

Loading the user's own wavetable or sample is not in the first version.

## 8. Drum machine (`taw Drums`)

A whole kit on one track, played by MIDI and made from oscillators and noise: no samples. So a session
has drums where there's no sample library, as in the cloud. Seven of its drums have two models, "808"
(ringing sines, metal from six square waves) and "909" (driven sines that fall further; more noise). The
909's hats and cymbals were recordings; here they're made too, in that manner.

Decided with the user (2026-12-26): the whole kit is one instrument on one track, not a plugin a drum.
Spreading it over a taw kit's pads, each with its own inserts and fader, comes later: it needs pads that
play an instrument, or a plugin's extra outputs, and taw has neither yet.

Keys are General MIDI's: kick 36 (35), rim 37, snare 38 (40), clap 39, low, mid and high tom 41, 45, 48
(43, 47, 50), closed hat 42 (44 shorter), open hat 46, crash 49 (52, 55, 57), ride 51 (53 its bell, 59),
cowbell 56, high, mid and low conga 62, 63, 64, maracas 70, clave 75. The rest are silent. Every hit
plays out, whatever the note's length; a hat of either kind stops the other. A hit keeps the settings it
started with: only levels, width, drive and output move while it sounds.

| id | Name | Range | Default |
|---|---|---|---|
| `kick_model`, `snare_model`, `rim_model`, `clap_model`, `tom_model`, `hat_model`, `cym_model` | Kick Model... | 808, 909 | 808 |
| `kick_tune` | Kick Tune | 30 to 100 Hz | 50 |
| `kick_sweep`, `kick_click`, `kick_drive` | Kick Sweep, Click, Drive | 0 to 100% | 50, 40, 10 |
| `snare_tune`, `rim_tune`, `tom_tune`, `hat_tune`, `conga_tune`, `cow_tune`, `cym_tune` | Snare Tune... | -12 to +12 st | 0 |
| `snare_tone`, `clap_tone`, `hat_tone`, `tom_tone` | Snare Tone... | 0 to 100% | 50, 50, 50, 30 |
| `snare_snappy` | Snare Snappy (its noise) | 0 to 100% | 50 |
| `clap_spread` | Clap Spread (between the hands) | 4 to 30 ms | 10 |
| `kick_decay` | Kick Decay | 80 ms to 6 s | 900 ms |
| `snare_decay`, `clap_decay`, `tom_decay`, `conga_decay` | Snare Decay... | 50 (tom 80) ms to 2, 3, 3, 2 s | 300, 350, 500, 350 ms |
| `ch_decay`, `oh_decay` | Closed Hat Decay, Open Hat Decay | 15 to 500 ms, 100 ms to 4 s | 90, 700 ms |
| `crash_decay`, `ride_decay` | Crash Decay, Ride Decay | 200 ms to 10 s, to 6 s | 2.5, 1.5 s |
| `kick_level`, `snare_level`, `rim_level`, `clave_level`, `clap_level`, `tom_level`, `ch_level`, `oh_level`, `conga_level`, `crash_level`, `ride_level`, `cow_level`, `mar_level` | Kick Level... | off, -40 to +6 dB | 0 |
| `vel` | Velocity Amount | 0 to 100% | 70 |
| `width` | Width | 0 to 100% | 30 |
| `drive` | Drive (the whole kit) | 0 to 100% | 0 |
| `output` | Output | -24 to +12 dB | 0 |

A decay is the time to fall 60 dB. "808" and "909" name the choices in the window; the plugin's and
presets' names leave them out, as the numbers are Roland's. The saved value is the choice's place in the
list, so the labels can change without touching sessions.

## Presets and OpenPresets

Per plugin, following OpenPresets' `prompts/generate.md`:

- Each preset is a parameter file in the source tree, with a permanent `id`. Descriptions sit in
  `presets.descriptions.json`, `"reviewed": false` until a person has checked them.
- A build step writes the `.vstpreset` files and `factory.openpresets.json`, checked with
  OpenPresets' `tools/validate.py` in CI.
- Load methods: `file` (standard folder), then `manual` (the plugin's own preset menu).
  `parameter` is left out unless there's a reason to add it: it needs fixed slots that can never move.

taw can load the files: JUCE's VST3 host has `setPreset`, which takes a `.vstpreset`.

Gaps in the OpenPresets draft that these plugins run into:

- **Effects have no tag vocabulary.** "Start with the type of sound (`bass`, `pad`...)" doesn't
  fit an EQ or a limiter. Suggest the source or job first (`vocal`, `drums`, `mix-bus`), then character.
- **No Linux row** in the standard preset folders, though Linux has OpenPresets folders.

## Steps

1. Confirm the parameters.
2. Build setup and the EQ, end to end: DSP, window, presets, manifest, found by taw, tests.
3. Compressor, limiter, reverb, delay.
4. Additive, then Grain.
5. Shipping: the release zips, taw's scan looking beside itself, installing presets and manifests.
6. Copy the finished manifests to OpenPresets as its examples.
7. Possible follow-up: taw's MCP server gets `search_presets`, `get_preset` and `load_preset`.
