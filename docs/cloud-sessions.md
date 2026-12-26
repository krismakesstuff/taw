# Working on music in a cloud session

For an agent (Claude Code on the web, or anything like it) making or mixing music with taw on a
Linux machine with no screen, no audio device and nobody listening.

## Getting taw

Betas from 0.3.0 on have a Linux download, `taw-<version>-linux-x64.tar.gz` on the Releases page. It
needs a few libraries (README.md, "Download") and no building. taw's own plugins come with it.

## Building

For what's on `main` since. On Ubuntu:

```
apt-get install -y clang cmake ninja-build pkg-config xvfb ffmpeg libasound2-dev \
  libjack-jackd2-dev libfreetype-dev libfontconfig1-dev libx11-dev libxcomposite-dev \
  libxcursor-dev libxext-dev libxi-dev libxinerama-dev libxrandr-dev libxrender-dev libxss-dev \
  libgl1-mesa-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
ninja -C build taw taw_plugins taw_presets
```

There's no sample library and there are no third-party plugins there: write with taw's own
plugins (`docs/plan-stock-plugins.md`), which sit beside the binary and need no scan. `sessions/`
is ignored by git and goes when the machine does, so give the user the bounce and the session.

## Making a session

`taw --new <folder>`, then either lines of the command language with `taw --exec <session>
"<command>" ...`, or the structured tools: `taw --serve <session> <seconds>` holds it open, and
`taw --mcp --session <session>` speaks MCP to it over stdio.

- Let `--serve` end by itself. Killed early, it hasn't written the plugins' settings.
- What agents change is unsaved. Run `taw --exec <session> save` once it has ended, before
  bouncing or copying the session: until then its settings aren't all in the session's files.
- `b wav <folder>/ "name"` never overwrites: with a `name.wav` there it writes `name2.wav`. Read the
  path it prints before you measure or send one.

## Hearing it

You can't, so measure it. Do it as you go, not only at the end.

```
taw --exec <session> "analyse"                    # the mix
taw --exec <session> "3 analyse"                  # track 3 by itself
taw --analyse bounce.wav picture.png              # any audio file, no session needed
```

Each prints the loudness (LUFS), then a row for the whole and for each section, marker to marker:
RMS, peak, left/right correlation, brightness, and the level in nine bands. The first two also
draw a spectrogram into the session's `analysis` folder; look at it. Over MCP, `get_analysis` gives
the same numbers with the picture attached.

What to look for:

- **Put markers on the sections first.** Then the rows say whether a release is louder than what
  led to it, and which band the lift comes from.
- **Does a part come through?** Analyse it by itself and compare its bands with the mix's in the
  same section. A track is measured before the mix's volume and effects, so allow for a limiter's
  gain. More than about 10 dB under the mix in all its bands, it's as good as not there.
- **What's in the way?** Two tracks strong in the same band in the same section.
- **Is something wrong?** A mix suddenly quieter, or left and right much more alike than before,
  is more often lost plugin settings than a mix decision. Below 0 correlation cancels in mono.
- **Drums and bass** show their pitch: a kick's line falls and settles, and should settle on
  the bass's note or well away from it.

It says what's there, not whether it's good. Tell the user what was measured, and that nobody has
listened to it yet.
