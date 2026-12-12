# Plan: words (transcription and lyrics)

Status (2026-12-12): planned, nothing built. Branch to make: `words`.

Written so another agent can pick it up. Read `docs/design.md` first (Threads, Session on disk,
Editing, Playlists, Video, Keycast, Saving), and `docs/plan-audio-hub.md` for how plans are kept
here. Works alongside "take cams" (a webcam video recorded with each take, pinned to the clip,
shown during playback in one cam window split into a tile per track), planned separately: see
"Captions on the cams".

**How it's used (decided with the user, 2026-12-12):** a one-off command pointed at the tracks
wanted, run once when the session is ready to screen-record: `words 2 4`. Not every take, never
automatically after recording. Keep it simple.

## Why

The user transcribes takes outside taw today. Wanted inside it:

- A take's words, worked out on this machine (no cloud by default), pinned to the take, so they
  follow every edit, playlist and save without being redone.
- The words for what's playing, lit as they're heard (karaoke), per track.
- In the end, a screen recording of taw showing the session, every track's cam and the words,
  as it plays back.

Spoken word is the easy case. Singing is harder: words held over notes, vibrato, and a mix
behind the voice. Pasting the lyrics and lining them up with the take is often better than
transcribing a sung take at all.

## The name

The command is `words`, as `video`, `cam` and `keycast` are: a plain word, not "transcribe".
Its window is "taw words". A take's file of words is its **words**; lines of lyrics pasted in
are **lyrics** until they're lined up, then they're its words too.

## Engines

All local, all callable from C++, licences that sit with AGPLv3 (and with releases being sold).

| Engine | What | Word timing | Singing | Licence | From C++ |
|---|---|---|---|---|---|
| **whisper.cpp** (ggml-org, v1.8+) | OpenAI's Whisper, any size, 99 languages | token times, plus DTW times (`dtw_token_timestamps`, alignment-head presets for every model incl. large-v3-turbo). Good to ~0.1-0.3 s on speech | the best of these on sung vocals (Whisper heard a lot of music in training), but hallucinates over instrumental gaps and repeats lines | MIT (code), MIT (OpenAI's weights) | C API, `include/whisper.h`; CMake project; CPU, CUDA, Vulkan, Metal |
| **parakeet.cpp** (mudler, v0.5) | NVIDIA Parakeet TDT / CTC (English; v3: 25 European languages) on ggml | per-word times and confidence, tighter than Whisper's on speech | poor: trained on speech | MIT (code); weights CC-BY-4.0 (credit in THIRD_PARTY_NOTICES) | flat C API (`parakeet_capi.h`), Windows CPU / Vulkan / CUDA builds. Young: GPU paths untested in its CI |
| sherpa-onnx | many models (Whisper, Parakeet, SenseVoice) on ONNX Runtime | per token, model-dependent | as the model | Apache-2.0 | C API; brings ONNX Runtime (~10-20 MB) |
| Vosk / Kaldi | small, old-style | per word | poor | Apache-2.0 | C API |

**Recommendation: whisper.cpp**, the only one that does both speech and singing well enough,
with everything (VAD, DTW timing, prompts, GPU) in one dependency that builds with this repo's
CMake. Parakeet (through parakeet.cpp) is the one worth adding later as a second engine for
spoken word, if Whisper's word timing isn't tight enough for the karaoke highlight.

### Whisper models

Kept in `%APPDATA%\taw\models\` (macOS: `~/Library/Application Support/taw/models/`), shared by
every session, never in the repo or the release zip.

| Model | File (ggml) | Memory | Use |
|---|---|---|---|
| tiny.en / base.en | 75 / 142 MB | ~0.3-0.4 GB | tests only |
| small.en | 466 MB | ~0.9 GB | spoken word on CPU |
| medium.en | 1.5 GB | ~2.1 GB | |
| large-v3-turbo (q5_0) | ~550 MB (1.6 GB f16) | ~1-2 GB | **default with a GPU**; the one for singing |
| large-v3 | 2.9 GB | ~3.9 GB | the most careful; slow on CPU |
| silero VAD (ggml) | ~1 MB | | skips silence and long instrumental stretches; always used |

Speed on this machine (RTX 2070 Super 8 GB, i9-9900K): to be measured in step 0. Roughly,
from published figures: large-v3-turbo on the GPU should do a 3-minute take in a few seconds;
on the 8 CPU cores, small.en several times faster than real time and turbo about real time.
The GPU matters most for singing (it wants the big model).

### Building it in (CMake)

As FFmpeg is brought in (pinned, downloaded by CMake, DLLs beside taw.exe, delay-loaded so
taw starts and runs without them), but built from source, because it's small and builds with
MSVC:

```cmake
# whisper.cpp (MIT): words for takes (docs/plan-transcription.md).
option(TAW_WITH_WORDS "Build words (whisper.cpp)" ON)
set(TAW_WORDS_GPU "" CACHE STRING "GPU for words: empty (CPU), vulkan, cuda (Windows), metal on macOS is automatic")
FetchContent_Declare(whisper
    GIT_REPOSITORY https://github.com/ggml-org/whisper.cpp.git
    GIT_TAG        v1.x.y   # pinned
    GIT_SHALLOW    TRUE)
```

- **Shared libraries for whisper only.** `BUILD_SHARED_LIBS` is set ON around its
  `FetchContent_MakeAvailable` and back OFF after, or mbedtls would turn shared too. Out come
  `whisper.dll`, `ggml.dll`, `ggml-base.dll` and the backends; a post-build step copies them
  beside taw.exe (`copy_if_different`, like FFmpeg's) with whisper's LICENSE as
  `WHISPER-LICENSE.txt`.
- **Delay-loaded** (`/DELAYLOAD:whisper.dll`, `ggml.dll`, `ggml-base.dll`): built by MSVC,
  their import libraries are real ones, so none of FFmpeg's `.def` work is needed.
  `wordsAvailable (juce::String& why)` mirrors `videoAvailable`; without the DLLs taw runs and
  `words` says what's missing. `TAW_WORDS=1` is defined when it's built in.
- **Backends loaded at run time:** `GGML_BACKEND_DL=ON` and `GGML_CPU_ALL_VARIANTS=ON`, so one
  release has the CPU code for any x64 machine (`ggml-cpu-haswell.dll`, `...-skylakex.dll` and
  so on, picked at run time), and a GPU backend DLL is used only if it's there and loads.
- **GPU on Windows:**
  - **Vulkan for releases** (`TAW_WORDS_GPU=vulkan`): needs the Vulkan SDK on the build
    machine (its `glslc` compiles the shaders; not installed here yet), only the graphics
    driver on the user's. `ggml-vulkan.dll` is a few MB.
  - **CUDA for the user's own build** (`TAW_WORDS_GPU=cuda`): CUDA 12.5 is installed here. A
    little faster than Vulkan on NVIDIA, but `ggml-cuda.dll` needs cuBLAS and the CUDA runtime
    (hundreds of MB), so it isn't shipped. Building ggml's CUDA kernels takes a long while
    (limit `CMAKE_CUDA_ARCHITECTURES` to 75, the 2070's).
- **macOS:** the same, Metal on by default; the dylibs go beside the binary.
- **Locked DLLs:** the user keeps Release taw.exe open, which holds `whisper.dll`. Build Debug
  meanwhile (memory: build while running); the copy step skips unchanged DLLs, so only a new
  whisper pin needs the Release taw closed.
- **Warnings:** whisper's headers are included as SYSTEM (`target_include_directories ...
  SYSTEM`), its sources aren't taw's, so the strict warning set in CMakeLists doesn't reach them.

### Getting models (the one network use)

No model ships with taw. `words models` lists what's in the models folder and what can be
fetched. `words get turbo` (`small.en`, `large-v3`...) downloads one from the whisper.cpp
model repository on Hugging Face, checks its SHA-256 against a table in the source, and says
how far it's got; nothing is fetched unless asked. The user can also put a `ggml-*.bin` there
by hand. Transcribing never goes on the network.

## Spoken word and singing

| | Spoken word | Sung, isolated vocal take | Sung, over a mix (bleed, an imported song) |
|---|---|---|---|
| What to run | whisper, any model, VAD on | whisper large-v3-turbo, VAD on, the lyrics as a prompt if there are any | vocal isolation first, then as an isolated take |
| Better: | | paste the lyrics and line them up | the same |
| Word timing | good | fair: words stretch over notes, DTW helps | fair to poor |

Most of taw's sung takes are already isolated: a vocal is recorded on its own track, at most
with some headphone bleed. So isolation is for imported songs and bounces, not the first need.

**Whisper settings for singing** (`whisper_full_params`): VAD on (`vad`, `vad_model_path`) so
instrumental stretches aren't hallucinated into; `no_context` (a repeated chorus isn't copied
forward); `suppress_nst`; temperature fallback kept; `initial_prompt` set to the lyrics, or to
the track's name and the session's earlier words for the same track, which helps spelling;
DTW timing with the model's alignment-head preset.

**Lyrics lined up (alignment).** The user has the words; only their times are wanted.

1. **Transcribe and match (step 3):** whisper transcribes the take with the lyrics as its
   prompt. The lyrics' words are matched to the heard words by edit distance (lowercased,
   punctuation off, a Needleman-Wunsch over words). Matched words take the heard times;
   unmatched ones are spread between their matched neighbours by syllable count. The lyrics
   keep their lines and spelling; the times come from the audio. Pure C++, no new dependency.
2. **Forced alignment (step 5, only if 1 isn't tight enough):** a CTC acoustic model gives,
   for every 20 ms, how likely each letter is; a Viterbi pass fits the known text through it
   (about 150 lines). Candidates: Parakeet CTC through parakeet.cpp if its C API exposes the
   frame probabilities, or ONNX Runtime (MIT) with an English wav2vec2 CTC model under
   Apache-2.0. **Not MMS** (torchaudio's `MMS_FA`): its weights are CC-BY-NC, and taw is sold.

Correcting a transcript is the same thing: export the words as text, fix them, and line the
fixed text up again (`words lyrics`), rather than an editor for words in the terminal.

**Vocal isolation (step 4):**

| Option | Quality (vocals) | Speed | Licence | Notes |
|---|---|---|---|---|
| demucs.cpp (sevagh), htdemucs_ft vocals model | good (SDR ~9) | CPU only (Eigen + OpenMP), slower than real time likely: to measure | MIT, weights MIT | C++17, no Python; pre-converted ggml weights |
| ONNX Runtime + MDX-Net / Mel-Band RoFormer vocal models | best | GPU (DirectML / CUDA) | ORT MIT; model licences vary, check each | UVR's models; heavier dependency |

Start with demucs.cpp's vocals model: same kind of dependency as whisper, no GPU needed, and
only run when asked. The separated vocal is written to `audio\<take>-vox.wav`, used for the
words, and could also be offered as a clip (open question).

## Where it lives in taw's model

### Words belong to the take file, not the clip

A CLIP is a window onto a file (`file`, `offset`, `length`, all in samples at the session's
rate; imports are resampled to it). Takes are never written over. So the words are worked out
once per **file**, in the file's own time, and every clip shows the words inside its window:

```
timeline time = clip.start + (word time in the file - clip.offset), for words in [offset, offset + length)
```

That makes them follow everything with no code in the edits:

- **Trim, move, drag, separate, copy, paste, dup, cut, delete:** clips are windows; the words
  in the window show, where the window is.
- **Playlists:** they're clips too; a lane shows its own clips' words; a soloed lane's words
  are what plays.
- **Loop recording:** one file through every pass, a clip per pass: each pass shows its words.
- **Undo, save as, opening an old session:** nothing to do.
- **Later wins:** a word shows only where its clip is the one playing, worked out with the
  same rule as `renderClips` (a later clip covers what's under it). A muted clip covers, and
  its words are drawn dim (it's silence).
- **Consolidate** (`cons`, `Editing.cpp`): the one edit that makes a new file. Its words are
  made there and then from the words that showed in the range (already timed, so no
  re-transcribing). `consolidate` gains a few lines.
- **Fades, clip gain:** nothing.

### On disk: `words\` beside `audio\`

```
my-song/
  audio/03-Vox-2.wav
  words/03-Vox-2.json
```

```json
{
  "file": "03-Vox-2.wav", "size": 21168044, "modified": "2026-12-12T14:03:11Z",
  "kind": "heard",            // heard (transcribed), lined (lyrics lined up)
  "engine": "whisper.cpp 1.x.y", "model": "large-v3-turbo-q5_0", "language": "en",
  "lines": [
    { "words": [ { "w": "Hold", "s": 88200, "e": 101430, "p": 0.94 }, { "w": "on", "s": 101430, "e": 110250, "p": 0.97 } ] }
  ]
}
```

- Times `s`, `e` are samples in the file. `p` is how sure the engine was (drawn dimmer when
  low). Lines are whisper's segments, or the lyrics' own lines.
- **Not in `session.json` and not an undo step.** Words are worked out from a file that never
  changes, like the sample library's index: written when ready, straight into `words\` (not
  `unsaved\`), kept whether or not the session is saved. `size` and `modified` say whether the
  file is still the one that was heard. Save as copies `words\` with the rest. Old taw ignores
  the folder.
- What is in the session tree (saved, undoable): which tracks the words window shows
  (`wordsShown`, `wordsTracks`), its place (`wordsWindow`), the language (`wordsLanguage`,
  absent = found from the take). New ids in `Ids.h`.

### Running it

| Key / command | Does |
|---|---|
| `words 2 4` (`words 2-5`, `words vox`) | **the main flow.** The words for what those tracks play now: every file under the clips of what plays on each (the main playlist, or a soloed lane), files that already have words skipped. One queue, one progress line, then the words window opens on those tracks |
| `words` | the selected tracks, else the focused one |
| `words 2 again` | again over what's there (another model, a language set) |
| `words show` / `words off` | the words window; `words show 2 4` those tracks only |
| `words lyrics` | the clipboard's text (several lines) as the lyrics of the clip under the cursor, lined up with it (step 3); `words lyrics song.txt` from a file |
| `words export` | `.srt`, `.lrc` and `.txt` per track for the selection (else the session) into `bounces\` |
| `words models`, `words get turbo`, `words model small.en` | models: list, fetch, pick (settings.json) |
| `words stop` | stops what's running |

Each file is heard whole (VAD skips the silences), not just the part a clip shows, so moving
or trimming a clip afterwards still has words for it. Not while recording ("words waits for
the recording to stop"). Typed only: a one-off doesn't need a key.

Pasting: taw's own paste puts text on the command line as one line, so lyrics with their line
breaks come from the clipboard read directly (`juce::SystemClipboard`), or a file.

**The worker** (`Words.cpp`): a `juce::Thread` "taw words" at low priority, as the video
decoder is, with a queue of files. Per job:
1. Read the file (`AudioFormatReader`), mix to mono, resample to 16 kHz
   (`juce::WindowedSincInterpolator`).
2. `whisper_full` with VAD; `progress_callback` sets an atomic the status line shows
   ("words: 03-Vox-2 40%"); `abort_callback` reads the stop flag (stop, close, quit).
3. Words from the tokens (`whisper_full_get_token_data`: `t_dtw` / `t0`, `t1`, `p`), joined
   into whole words (Whisper's tokens are pieces of words; a leading space starts a word).
4. Written to `words\<name>.json`, then handed to the message thread through a small
   locked list, which App's frame tick picks up (as `phoneJob` is), rebuilding the index and
   saying "words: 03-Vox-2, 212 words".

The model stays loaded between jobs and is let go after a minute idle, to give back the GPU's
memory.

**Never near the audio thread.** The audio thread doesn't know words exist; the graph doesn't
change. On the CPU, whisper gets fewer threads than the machine has, less the `RenderPool`
workers and two. It's refused while recording; playing during it is fine. Checked with the
late-block count (`Many cores, and late blocks`) while a long take is transcribed and the
session plays.

**Agents:** `words` is a verb agents may run (it only adds a derived file); `get_track` could
give a clip's words (later). Headless `--exec "words 2"` waits for the job before exiting.

## Showing the words

One painter, three places. The time is the video's clock: `heardPlayhead()` while rolling (the
playhead less the mix's delay compensation and the output latency: what's heard), the cursor
stopped. Looked up on the message thread each frame; it's a binary search per track, no thread.

**`WordsIndex`** (`Words.h`): per track, the words placed on the timeline from its main
playlist's clips (or a soloed lane's), later-wins applied, in time order, with their lines.
Rebuilt when the tree changes (the same place `rebuildGraph` is triggered) or a job finishes.
`at (track uid, sample)` gives a **`Caption`**: the line, which word is lit and how far
through it (0..1), and the next line. "What plays on a track, and where in its file" is the
same question the take cams plan answers: build it once as its **`TrackTimeline`**
(`docs/plan-take-cams.md`), with `WordsIndex` and its `CamMap` both on top of it.

**`paintCaption`** (`WordsView.h/.cpp`): draws a `Caption` in a rectangle in a `CaptionStyle`
(font, size, colours, outline for over a picture): the line, the words already heard in the
lit colour, the current word filling left to right with its progress (the karaoke wipe), the
rest dim, the next line smaller under it.

1. **The words window** ("taw words", `WordsWindow` in `WordsView.cpp`): a view only, like the
   video and keycast windows (normal title bar, always on top, `WS_EX_NOACTIVATE`, ignores keys,
   close hides it until `words show`, place saved). A band per shown track: its number and
   name small, its caption. Tracks with nothing to say at the moment stay, empty, so bands
   don't jump. Repainted only when a caption changes. Look set as the keycast's is (`words
   font`, `size`, `color`, `bg`), kept in settings.json.
2. **On the timeline** (`Ui.cpp`, the clip `drawContent` lambda): on an audio clip with words,
   when the track is two rows or more (`trackHeight`), its bottom row has the words, each at
   its start column and cut at the next one's; zoomed too far out to read, a dotted line
   where words are. The word under the playhead lit. Every character intentional: nothing
   is drawn on one-row tracks.
3. **On the cams:** below.

Later: the audio editor (words under the waveform, dragged to fix a time), and `bv` burning
the captions into a bounce with picture.

### Captions on the cams

The take cams plan owns the cam window: **one** resizable window, split into a grid of tiles,
a tile per track. This plan gives each tile its captions without either knowing the other's
insides. The contract to agree:

- A tile shows one track's clip video and is known by that track's uid. The window gets
  **`setCaption (const juce::String& trackUid, const Caption&)`** (an empty `Caption`: none)
  from App each frame, and each tile paints its own with `paintCaption`: over the bottom of
  its picture with an outlined style, or in a strip under it (the tile gives up a line or two
  of height), whichever the cam plan's layout prefers; a setting either way. Captions on the
  cams: `cam words on|off` (saved).
- App does the pairing: each frame, for each tile's track, `wordsIndex.at (uid, clock)`. The
  cam code never reads words, files or the tree; the words code never knows the grid.
- Tiles for tracks without words just have no caption, so the grid doesn't change shape.
- The clock is the same one for both, so picture and words can't drift apart.
- Today's `Cam` (`Cam.cpp`, the live camera, `View::paint`) can take the same overlay: one
  `std::optional<Caption>` and a `paintCaption` call after the picture.

For the screen recording: the terminal, the cam window (every track's tile with its captions),
and the words window if wanted, all on the desktop together; the recorder captures them, taw
records nothing. With captions on the tiles, the words window is optional.

## Files

| File | What |
|---|---|
| `src/Words.h/.cpp` (new) | `wordsAvailable`, the worker (`WordsJobs`), whisper calls, words from tokens, the `words\` JSON, `WordsIndex`, `Caption`, lyrics matching (step 3) |
| `src/WordsView.h/.cpp` (new) | `CaptionStyle`, `paintCaption`, `WordsWindow` |
| `src/App.h/.cpp` | `words` command and its parts, `syncWords()` beside `syncVideo()` / `syncCam()` in the frame tick, picking up finished jobs, settings (`words` in settings.json: model, look, window) |
| `src/Ui.cpp` | words on clips; the status line's progress |
| `src/Editing.cpp` | `consolidate` writes the new file's words |
| `src/Ids.h` | `wordsShown`, `wordsTracks`, `wordsWindow`, `wordsLanguage` |
| `src/Commands.cpp` | `words` in the help (`?`) |
| `src/main.cpp` | `--wordstest`, `--wordsmaptest` |
| `CMakeLists.txt` | whisper.cpp, its DLLs, delay-loading, `TAW_WITH_WORDS`, `TAW_WORDS_GPU` |
| `THIRD_PARTY_NOTICES.md`, `docs/design.md` (a Words section), `README.md`, `CHANGELOG.md` | |
| `src/Cam.cpp` / the take cams window | the caption on each tile (with the take cams work) |

## Steps

| Step | What | Done when |
|---|---|---|
| 0 | **Spike.** whisper.cpp in CMake (CPU first, then CUDA here), `taw --wordstest <wav> [model]` prints the words with times and how long it took. Try a spoken take and a sung take from `D:\Projects` with small.en and turbo, CPU and GPU | speeds and timing quality known; default model and GPU route picked with the user |
| 1 | **Spoken word, `words <tracks>`.** The command on the tracks given, the worker, `words\`, `WordsIndex`, words on clips in the timeline, the words window for the focused track with the karaoke wipe, `words models/get/model/stop` | a spoken take shows its words, lit as it plays, through a trim, a move, a separate, a playlist switch, consolidate, undo and reopening |
| 2 | **Display for the screen recording.** Every shown track in the window, `paintCaption` styles, captions on each tile of the take cams window (with that plan) and on `Cam`, `words export` (srt, lrc, txt) | a screen recording shows the session, the cam tiles with captions, the words window |
| 3 | **Singing and lyrics.** Singing settings, `words lyrics` (clipboard or file) lined up by matching, corrections by the same path | a sung isolated take with pasted lyrics lights each line on time and most words near it |
| 4 | **Vocals out of a mix.** demucs.cpp's vocals model before transcribing imported songs and bleed-heavy takes (`words vocals`) | an imported song gets its lyrics lined |
| 5 | **Tighter timing** if 3 isn't enough: CTC forced alignment; Parakeet as the spoken-word engine | words land within ~50 ms on sung takes |

Checks:
- `--wordstest <wav> [model]`: words, times, speed. With a short spoken WAV made by a TTS or
  recorded once and kept in `tests\` (licence-free), checked for a known sentence.
- `--wordsmaptest`: no engine; a session with a made-up words file, then trim, move, separate,
  overlapping clips (later wins), a muted clip, playlists and consolidate, each checked for
  where the words land. Runs in CI with the other self-tests.
- Lyrics matching (step 3): unit cases in `--wordsmaptest` (extra words, missing words,
  repeated choruses).

## Open questions for the user

1. **What did you use outside taw**, and what was wrong with it? (Tells us the bar: Whisper
   through some app, a website, Premiere's?)
2. **GPU:** fine to build your taw with CUDA (long first build, big DLLs, not shipped), with
   releases on Vulkan? Or Vulkan everywhere (needs the Vulkan SDK installed here)?
3. **Model download:** is `words get` fetching from Hugging Face on request OK, or only models
   you put in the folder yourself?
4. **Languages:** English only (the smaller, faster `.en` models), or others too?
5. **Lyrics:** do you usually have them written before you record? If so, step 3 (lining
   up) may matter more than step 1's transcription for sung takes.
6. **Fixing words:** is "export, fix the text, line it up again" enough, or do you want to
   type over a word in taw (the audio editor)?
7. **The words window:** one band per track, or one shared line for whoever's singing
   (a duet as a lyric video shows it)?
8. **Captions on the cam tiles:** over the picture or in a strip under each tile? Always on, or a setting? Burned into `bv` bounces too?
9. **Isolated vocals** (step 4): keep the separated vocal as a clip you can use, or only for
    the words?
10. **Agents:** may they run `words` and read a take's words (to name clips, find takes by what
    was said, line up lyrics they're given)?
