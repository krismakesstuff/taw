# Plan: words (transcription and lyrics)

Status (2026-12-12): planned, nothing built; on hold while take cams are built. Branch to make: `words`.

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

## The engine: FFmpeg's whisper filter (decided, 2026-12-12)

The FFmpeg taw already bundles (Gyan's 9.0.2 full shared build, downloaded by CMake for video)
has the **`whisper` audio filter**: whisper.cpp built into `avfilter-12.dll`. So the engine is
already in the download; nothing new is vendored or built. `ffmpeg -h filter=whisper` lists:

| Option | Default | taw sets |
|---|---|---|
| `model` | | the model file's path |
| `language` | auto | `wordsLanguage`, else auto (en with a `.en` model) |
| `use_gpu`, `gpu_device` | true, 0 | true: the GPU when there is one, the CPU when not |
| `queue` | 3 s | about 20-30 s: the audio is all there, and longer windows hear better (step 0 picks it) |
| `max_len` | 0 | small (a few words a segment), for timing: see below |
| `format`, `destination` | text, none | json, a temporary file the worker reads (or the frames' metadata; step 0 picks) |
| `vad_model`, `vad_threshold`, `vad_min_speech_duration`, `vad_min_silence_duration` | | the Silero VAD model, so silences and instrumental stretches aren't heard as words |
| `translate` | false | false |

**CPU is the baseline.** It has to work on a laptop with no GPU: base.en on a few cores is
faster than real time. The GPU is used when it's there (`use_gpu`); which GPU backend Gyan's
build has whisper on (Vulkan, CUDA, or none) is checked in step 0. If none, it's the CPU
everywhere, which is still fine for base.en and small.en.

**Known limits of the filter:**
- **Segment times, not word times.** Whisper's token and DTW times aren't exposed. So
  `max_len` is kept small (short segments of a few words), and within a segment the karaoke
  wipe sweeps through its words in proportion to their letters (syllables later). Good enough
  for speech; looser on sung takes, where one word is held over a long note.
- **No initial prompt**, so lyrics can't be given to whisper to steer it (see "Lyrics lined up").

**Later, only if singing or lyrics need it:** whisper.cpp itself, through its C API (MIT, a
FetchContent build), for word times (`dtw_token_timestamps`) and `initial_prompt`. Other
engines compared, for then:

| Engine | Word timing | Singing | Licence | Notes |
|---|---|---|---|---|
| whisper.cpp, direct | token and DTW times, ~0.1-0.3 s on speech | the best of these, but hallucinates over instrumental gaps | MIT, weights MIT | C API; CPU, CUDA, Vulkan, Metal |
| parakeet.cpp (NVIDIA Parakeet on ggml) | per word, tighter on speech | poor | MIT, weights CC-BY-4.0 | C API; English (v3: 25 European languages); young |
| sherpa-onnx | per token | as the model | Apache-2.0 | brings ONNX Runtime |

### Models: downloaded on first use

No model ships with taw. They live in `%APPDATA%\taw\models\` (macOS:
`~/Library/Application Support/taw/models/`), shared by every session.

| Model | File | Use |
|---|---|---|
| **base.en** | 142 MB | **the default**: fast on any CPU, fine for spoken word |
| small.en | 466 MB | better on mumbles and singing; still fine on a CPU |
| medium.en, large-v3-turbo, large-v3 | 1.5 GB, ~1.6 GB, 2.9 GB | with a GPU; turbo is the one for singing |
| Silero VAD | ~1 MB | always, downloaded with the first model |

The first `words` with no model says what it's fetching ("words: getting base.en, 142 MB, from
Hugging Face"), downloads it and the VAD model in the background (from the whisper.cpp model
repository, checked against SHA-256s kept in the source), then carries on with the job.
`words model small.en` picks another (fetched the same way the first time it's used; kept in
settings.json); `words models` lists what's there. A `ggml-*.bin` put in the folder by hand
works too. That download is the only network use; transcribing never goes on the network.

### Building it in (CMake)

Nothing new to fetch: `avfilter-12` joins `TAW_FFMPEG_DLLS` in `CMakeLists.txt`, so it gets an
import library made from its `.def` (as the others do), `/DELAYLOAD:avfilter-12.dll`, and the
post-build copy beside taw.exe. Its own dependencies (avformat, avcodec, avutil, swscale,
swresample) are already there. The release zip grows by that one DLL.

- `wordsAvailable (juce::String& why)` beside `videoAvailable`: the DLL loads and
  `avfilter_get_by_name ("whisper")` finds the filter. Without it taw runs, and `words` says
  why.
- **macOS:** Homebrew's FFmpeg may not be built with whisper; then `words` says so. Linking
  avfilter there is weak, as the others are.
- **Locked DLLs:** the user keeps Release taw.exe open; `copy_if_different` leaves an
  unchanged DLL alone, so only the first build that adds avfilter needs the Release taw closed
  (build Debug meanwhile).

## Spoken word and singing

| | Spoken word | Sung, isolated vocal take | Sung, over a mix (bleed, an imported song) |
|---|---|---|---|
| What to run | the filter, base.en, VAD on | the filter, small.en or bigger, VAD on | vocal isolation first, then as an isolated take |
| Better: | | paste the lyrics and line them up | the same |
| Word timing (the filter) | swept within short segments: good enough | fair: a held word throws the sweep off | fair to poor |

Most of taw's sung takes are already isolated: a vocal is recorded on its own track, at most
with some headphone bleed. So isolation is for imported songs and bounces, not the first need.

**For singing**, the filter gives VAD (so instrumental stretches aren't heard as words) and a
bigger model; that's all it has. Whisper.cpp direct (a later step) would add `no_context` (a
repeated chorus isn't copied forward), an `initial_prompt` with the lyrics, and DTW word times.

**Lyrics lined up (alignment).** The user has the words; only their times are wanted.

1. **Transcribe and match (step 3):** the filter transcribes the take (no prompt: it has
   none). The lyrics' words are matched to the heard words by edit distance (lowercased,
   punctuation off, a Needleman-Wunsch over words). Matched words take the heard times;
   unmatched ones are spread between their matched neighbours by syllable count. The lyrics
   keep their lines and spelling; the times come from the audio. Pure C++, no new dependency.
   Without a prompt, badly heard sung words match less, so if this isn't good enough, step 5
   moves to whisper.cpp direct (lyrics as its prompt, DTW word times) first.
2. **Forced alignment (step 5, only if 1 isn't tight enough even then):** a CTC acoustic model gives,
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

Start with demucs.cpp's vocals model: a small MIT C++ dependency, no GPU needed, and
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
  "engine": "ffmpeg whisper filter 9.0.2", "model": "base.en", "language": "en", "timing": "segment",
  "lines": [
    { "s": 88200, "e": 110250, "words": [ { "w": "Hold", "s": 88200, "e": 101430 }, { "w": "on", "s": 101430, "e": 110250 } ] }
  ]
}
```

- Times `s`, `e` are samples in the file. Lines are the filter's segments, or the lyrics' own
  lines. `timing` says where word times came from: `segment` (swept through the segment by
  letters, the filter), `word` (whisper.cpp direct, later; with a `p`, how sure it was), or
  `lined` (lyrics lined up). The display doesn't care which.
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
| `words models`, `words model small.en` | models: list; pick (fetched the first time it's used; settings.json) |
| `words stop` | stops what's running |

Each file is heard whole (VAD skips the silences), not just the part a clip shows, so moving
or trimming a clip afterwards still has words for it. Not while recording ("words waits for
the recording to stop"). Typed only: a one-off doesn't need a key.

Pasting: taw's own paste puts text on the command line as one line, so lyrics with their line
breaks come from the clipboard read directly (`juce::SystemClipboard`), or a file.

**The worker** (`Words.cpp`): a `juce::Thread` "taw words" at low priority, as the video
decoder is, with a queue of files. Per job:
1. First, if the model (or the VAD model) isn't in the models folder, download it (progress on
   the status line), then go on.
2. Read the file (`AudioFormatReader`), mix to mono, and push it in blocks through a filter
   graph: `abuffer` → `aresample=16000` / `aformat=flt:mono` (if the filter doesn't convert
   itself; step 0 checks) → `whisper=model=...:vad_model=...:max_len=...:queue=...:format=json:destination=<temp>`
   → `abuffersink`, the same libavfilter calls in any FFmpeg example (`avfilter_graph_parse_ptr`).
   How far it's pushed is the progress the status line shows ("words: 03-Vox-2 40%"); the stop
   flag (stop, close, quit) is checked between blocks.
3. Read the segments back (the temp JSON, or each frame's `lavfi.whisper.*` metadata), cut each
   into words, and give each word a share of its segment's time by its letters.
4. Written to `words\<name>.json`, then handed to the message thread through a small
   locked list, which App's frame tick picks up (as `phoneJob` is), rebuilding the index and
   saying "words: 03-Vox-2, 212 words".

**Never near the audio thread.** The audio thread doesn't know words exist; the graph doesn't
change. It's refused while recording; playing during it is fine. Checked with the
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
| `src/Words.h/.cpp` (new) | `wordsAvailable`, the worker (`WordsJobs`), the model download, the filter graph, segments into words, the `words\` JSON, `WordsIndex`, `Caption`, lyrics matching (step 3) |
| `src/WordsView.h/.cpp` (new) | `CaptionStyle`, `paintCaption`, `WordsWindow` |
| `src/App.h/.cpp` | `words` command and its parts, `syncWords()` beside `syncVideo()` / `syncCam()` in the frame tick, picking up finished jobs, settings (`words` in settings.json: model, look, window) |
| `src/Ui.cpp` | words on clips; the status line's progress |
| `src/Editing.cpp` | `consolidate` writes the new file's words |
| `src/Ids.h` | `wordsShown`, `wordsTracks`, `wordsWindow`, `wordsLanguage` |
| `src/Commands.cpp` | `words` in the help (`?`) |
| `src/main.cpp` | `--wordstest`, `--wordsmaptest` |
| `CMakeLists.txt` | `avfilter-12` added to `TAW_FFMPEG_DLLS` (import library, delay-load, copy); macOS: avfilter weak-linked |
| `THIRD_PARTY_NOTICES.md`, `docs/design.md` (a Words section), `README.md`, `CHANGELOG.md` | |
| `src/Cam.cpp` / the take cams window | the caption on each tile (with the take cams work) |

## Steps

| Step | What | Done when |
|---|---|---|
| 0 | **Spike.** avfilter in CMake, `taw --wordstest <wav> [model]` runs the filter and prints the segments with times and how long it took. Settles: which GPU backend (if any) Gyan's build has, whether the filter converts to 16 kHz mono itself, temp JSON or frame metadata, `queue` and `max_len`. Try a spoken take and a sung take from `D:\Projects` with base.en and small.en, CPU only and with the GPU | speeds and timing known, on this machine and on CPU alone |
| 1 | **Spoken word, `words <tracks>`.** The command on the tracks given, the model downloaded on first use, the worker, `words\`, `WordsIndex`, words on clips in the timeline, the words window with the karaoke sweep, `words models/model/stop` | a spoken take shows its words, lit as it plays, through a trim, a move, a separate, a playlist switch, consolidate, undo and reopening |
| 2 | **Display for the screen recording.** Every shown track in the window, `paintCaption` styles, captions on each tile of the take cams window (with that plan) and on `Cam`, `words export` (srt, lrc, txt) | a screen recording shows the session, the cam tiles with captions, the words window |
| 3 | **Singing and lyrics.** Singing settings, `words lyrics` (clipboard or file) lined up by matching, corrections by the same path | a sung isolated take with pasted lyrics lights each line on time and most words near it |
| 4 | **Vocals out of a mix.** demucs.cpp's vocals model before transcribing imported songs and bleed-heavy takes (`words vocals`) | an imported song gets its lyrics lined |
| 5 | **Only if singing or lyrics need it:** whisper.cpp direct (FetchContent, its C API: DTW word times, the lyrics as `initial_prompt`, `no_context`), writing `timing: word`; then, if still not tight enough, CTC forced alignment; Parakeet for speech | words land within ~50 ms on sung takes |

Checks:
- `--wordstest <wav> [model]`: words, times, speed. With a short spoken WAV made by a TTS or
  recorded once and kept in `tests\` (licence-free), checked for a known sentence.
- `--wordsmaptest`: no engine; a session with a made-up words file, then trim, move, separate,
  overlapping clips (later wins), a muted clip, playlists and consolidate, each checked for
  where the words land. Runs in CI with the other self-tests.
- Lyrics matching (step 3): unit cases in `--wordsmaptest` (extra words, missing words,
  repeated choruses).

## Open questions for the user

Answered (2026-12-12): the engine is FFmpeg's whisper filter; the model is downloaded on
first use (base.en by default); it must work on the CPU alone, the GPU used when there;
`words <tracks>` is a one-off before a screen recording, never automatic.

1. **What did you use outside taw**, and what was wrong with it? (Tells us the bar: Whisper
   through some app, a website, Premiere's?)
2. **Languages:** English only (the smaller, faster `.en` models), or others too?
3. **Lyrics:** do you usually have them written before you record? If so, step 3 (lining
   up) may matter more than step 1's transcription for sung takes.
4. **Fixing words:** is "export, fix the text, line it up again" enough, or do you want to
   type over a word in taw (the audio editor)?
5. **The words window:** one band per track, or one shared line for whoever's singing
   (a duet as a lyric video shows it)?
6. **Captions on the cam tiles:** over the picture or in a strip under each tile? Always on, or a setting? Burned into `bv` bounces too?
7. **Isolated vocals** (step 4): keep the separated vocal as a clip you can use, or only for
    the words?
8. **Agents:** may they run `words` and read a take's words (to name clips, find takes by what
    was said, line up lyrics they're given)?
