# The stock plugins

The VST3 plugins that come with taw: EQ, compressor, limiter, reverb, delay, an additive synth,
a wavetable granular synth and a drum machine. Parameters, sources and the reasons are in
[docs/plan-stock-plugins.md](../docs/plan-stock-plugins.md). They work in any VST3 host.

## Typing to them

Each has an ordinary window (knobs, switches, a preset menu) with taw's command line along the
bottom. The same lines work there, in taw's own command line and through its MCP tools, because
all three read them with one parser, [src/ParamLanguage.h](../src/ParamLanguage.h).

| Line | Does |
|---|---|
| `threshold -20`, `freq 2.5k`, `attack 30ms`, `mix 40` | sets it (a sign or none: `-20` is -20, as `2 v -6` is) |
| `thresh`, `low cut f 80` | names can be shortened while only one fits; alone: its value and range |
| `ratio up`, `gain down 3` | a step, or that much |
| `sync off`, `mode ping` | switches and choices |
| `reset`, `reset ratio` | defaults |
| `params`, `params cut` | what there is, and where it's set |
| `presets`, `presets vocal`, `preset warm`, `preset next` | presets |
| `undo`, `redo` | |

Keys, while the window has the keyboard: `←` `→` the control before or after, `Tab` by section,
`↑` `↓` or `]` `[` nudge it (shift: ten steps), `Del` its default, `Page Up` / `Page Down` presets,
`Ctrl+Z` / `Ctrl+Y`, and typing goes to the command line. Space on an empty line is the host's.

## Building

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target taw_plugins taw_presets
```

They land in `taw_artefacts/<config>/plugins`. `-DTAW_ONLY_PLUGINS="eq;delay"` builds just those;
`-DTAW_STOCK_PLUGINS=OFF` leaves them out.

## A plugin's folder

| File | |
|---|---|
| `CMakeLists.txt` | its name and four-character code (the VST3 class ID is made from it: never changed) |
| `Plugin.cpp`, `Dsp.h` | a `StockPlugin` ([common/StockPlugin.h](common/StockPlugin.h)): its parameter list, DSP and display |
| `presets.json` | the presets: `id` (never changed), name, category, and values by parameter id in real units or as typed |
| `presets.descriptions.json` | what each sounds like, by `id`; `"reviewed": true` once a person has checked it (ours only: it isn't published) |
| `factory.openpresets.json` | generated from those two (`taw_presets`), and committed |
| `Tests.cpp` | its own tests, after the shared ones ([common/Check.cpp](common/Check.cpp)) |

Parameter ids never change either: sessions, automation and presets hold them.

## OpenPresets

`factory.openpresets.json` lists the presets as [OpenPresets](https://github.com/krismakesstuff/openpresets)
describes: what each sounds like and how to load it, for any DAW or agent that reads the format.
`taw_presets` writes it with the `.vstpreset` files it names, and the `taw_<plugin>_verify`
targets load every one of those through a VST3 host.
