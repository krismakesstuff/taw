# Plan: take cams

Status (2026-12-13): phases 0 to 3 built on branch `take-cams` (see "Built" under Phases for
the numbers and what differs from this plan). 3b, 4, 5 and 6 are still to do.

Written so another agent can pick it up. Read `docs/design.md` first (Threads, Session on disk,
Recording, Editing, Playlists, Video, Keycast, Saving), `docs/plan-audio-hub.md` for how plans
are kept here, and `docs/plan-transcription.md` (words), planned alongside this. Words are a
one-off: `words <tracks>` is run on the tracks wanted before a screen recording, not on every
take. The cams only show the captions they're handed (see "Captions").

Revised 2026-12-12 with the user's answer: **one** cams window that splits into a grid, not a
window per track.

## Why

The user wants a screen recording of taw that shows the session, every track's performer and
the words, as it plays back. So:

- A webcam video recorded with every take, from the PC's camera, on tracks that ask for it.
- On playback, one cams window splits into a grid: a tile for each track playing a take with a
  cam, in step with the audio, its name on it and room for its words under it. With a band
  recorded together, the window fills with cams; make it big (or put it on a screen of its
  own) for the recording.
- The video stays with its take through trims, moves, separates, copies, playlists and loop
  passes: switch the playlist and the picture switches with it.
- On or off per track, for recording and for showing.
- Phone link takes (recorded on the phone) get the PC camera's video too.
- Many windows decoding at once, so memory and CPU are planned, not found out.

## The commands (answered 2026-12-12)

`cam` already exists: the live camera window for screen recordings (`Cam.h`), the user's own
face while they work. Take cams use **the same window**, in other modes:

| Command | Does |
|---|---|
| `cam` | the cam on and off: the live window (the camera, one picture), as today |
| `cam capture`, or just `capture` | toggles cam capture on the selected tracks (the focused one with no track selection; `2 capture`, `1-3 capture` name them): they record the camera with their takes. The track flag `camCapture` |
| `cam playback` | the window plays back the cam takes of the selected track (several selected: those, as a grid) |
| `cam playback all` | the one grid window: every track's cam takes, rendered as they play |

- The window's mode (live, playback, playback all) and which tracks `cam playback` named are
  kept in settings.json and the session respectively. The window only appears when one of
  these is typed: never by itself.
- Settings that apply in every mode: `cam max 9` (tiles at most), `cam words on|off` (the
  caption area), `cam size 360|720|1080`, and the existing `cam mirror`, `cam fill|fit`,
  `cam 2` (which camera).
- Taken out of the earlier draft: `2 cam`, `cam live`, `cam takes`, `cam rec off`,
  `cam show off`, and the `camShow` flag: playback shows every track with cam takes
  (`playback all`) or the ones asked for (`playback`), so a per-track show flag isn't needed.

The window is "taw cam" (live) or "taw cams" (playback). A take's video is its **cam**.

## How capture works today

- **`Cam` (`src/Cam.h/.cpp`)** opens one camera with `juce::CameraDevice::openDevice (index,
  320, 240, 1920, 1080)` and shows it live in an always-on-top, never-activated window
  (`WS_EX_NOACTIVATE`, `windowIgnoresKeyPresses`). On Windows it's a `CameraDevice::Listener`:
  `imageReceived` gets every frame on the camera's thread as an RGB `juce::Image` (JUCE's
  DirectShow graph: a SampleGrabber asking for RGB24), keeps the latest under a lock, and
  `tick()` (once a frame, from `App::syncCam`) repaints. On macOS it uses JUCE's viewer (the
  system's preview layer), because frames one at a time are slow there. Nothing is recorded:
  "the recorder captures the desktop; taw records nothing of it". Settings: `camDevice`,
  `camMirror`, `camFill`, its window place, in settings.json. Not in `docs/design.md` yet.
- **JUCE's own recording** (`CameraDevice::startRecordingToFile`) exists but doesn't fit:
  on Windows it's a DirectShow ASF writer making `.wmv` (WMV3 at a fixed ~0.9 Mbit/s, 10/15/30
  fps from a "quality" number), and its `getTimeOfFirstRecordedFrame()` is the wall clock less
  a guessed 100 ms. No per-frame times, no codec choice. On macOS it writes `.mov` through
  AVFoundation, which is better, and is the fallback there.
- **Video playback (`src/Video.h/.cpp`)**: `VideoDecoder` (FFmpeg: exact frame for a time,
  decodes on when moving forward, seeks to the keyframe before otherwise; `thread_count = 2`)
  and `VideoPlayer` (one window, one decoder thread at low priority that polls a `clock()`
  every 3 ms, scales to the window's physical pixels so painting is a copy). `VideoMuxer`
  already encodes H.264 with libx264 and muxes with libavformat, so encoding needs no new
  dependency. The clock (`App::videoSeconds`) is the playhead less `lateBy` (delay compensation
  plus output latency) while rolling, the cursor when stopped.
- **Recording (`App::record`, `startRecorders`, `collectFinishedTakes`, `placeTake`)**: an
  armed audio track gets a `Recorder` writing `audio/NN-Name-<stamp>.wav`; the audio thread sets
  `Recorder::startSample` (the playhead at the first sample written). `placeTake` puts the clip
  at `startSample - latencyCompensation()` (input + output latency + `mixLatency`). A take
  file is one pass of the transport: punching in makes a new file, loop recording keeps one file
  and cuts a clip per pass (`placeLoopTake`, `Playlists.cpp`). `recording.json` (the take
  journal) lets a crash recover the take.
- **Phone link (`src/Phone.cpp`, `PhoneTakes.cpp`)**: the phone's page records (with a count-in
  to the phone's own click, its own AudioContext clock) and uploads a WAV when it stops. taw
  learns nothing until the upload: the page posts `/up` with the file and its timing (`at`, the
  lead before beat one; `bpm`). `pollPhone` queues it; `stepPhoneJob` imports it at the cursor
  on a new track (and, for drums or notes, builds a part beside it, the recording muted).
  The page's "Record now" (the phone's own recorder, a file input) has no timing at all.

## The design

### A cam belongs to the take file, not the clip

As words do (`plan-transcription.md`): a CLIP is a window onto a file (`file`, `offset`,
`length`, samples). Takes are never written over. So a cam is pinned to the **audio file** with
one number, where the video is at the file's first sample, and every clip showing part of that
file shows the matching picture:

```
video seconds = cam.at + (clip.offset + (heard - clip.start)) / sampleRate + cam.nudge
```

`heard` is the video clock taw already has (`videoSeconds`' playhead less `lateBy`). That makes
everything follow with no code in the edits:

- **Trim, move, drag, separate, copy, paste, dup, cut:** clips are windows, the picture is
  where the window is.
- **Playlists:** a playlist's clips point into their own takes. Switching the main switches the
  files that play, so it switches the picture. A soloed lane (`shift+S`) shows its own.
- **Loop recording:** one audio file through every pass, a clip per pass: one video through
  every pass, each clip shows its pass.
- **Undo, save as, reopening:** nothing to do (save as stays in the same folder; see Disk).
- **Later wins:** the picture is the clip that plays at that moment, by the same rule as
  `renderClips`.
- **Muted** (answered 2026-12-12): a muted track or a muted clip shows no cam on playback. A
  muted clip still covers what's under it (as in the audio), so over its stretch the track has
  no take playing (no tile), not the take underneath. Mute automation counts as it plays. So the muted recordings phone drum and
  note takes leave beside their parts show nothing.
- **Consolidate** (answered 2026-12-12: the video follows the audio) makes a new audio file, so
  it makes a cam for it too, kept simple (editing here is meant to be light):
  - **The range is one take's video throughout** (the usual case: a trim or a few pieces of
    one pass): no new video. The new file's sidecar points at the same video with `at` worked
    out for where the new file starts (`at + (clip.offset - (rangeStart - clip.start)) / sr`
    of the piece at the range's start). Nothing is cut or encoded.
  - **Pieces of several videos, or gaps:** the picture that played over the range is rendered
    to a new `cams/<new file>.mkv` (black where no cam played), the way `bv` renders frames from
    the clock, in the background like a bounce, then the sidecar points at it. No re-cutting
    by keyframes: a plain re-encode at the take's size.
  - The old videos stay, as the old audio files do.

The user's rule (2026-12-12): when audio with a linked video is edited, the video follows. The
file-pinned mapping does that for every edit but consolidate without cutting any file.

### On disk: `cams\` beside `audio\`

```
my-song/
  audio/03-Vox-20261212-140311.wav
  audio/04-Gtr-20261212-140311.wav
  cams/20261212-140311.mkv          one video per record pass (all tracks recorded together share it)
  cams/03-Vox-20261212-140311.json  one per take file: which video, and where
  cams/04-Gtr-20261212-140311.json
```

```json
{
  "audio": "03-Vox-20261212-140311.wav",
  "video": "20261212-140311.mkv",
  "at": 1.734,          // video seconds at the audio file's first sample
  "nudge": 0.0,         // the user's fix, seconds (cam nudge)
  "camera": "Logitech BRIO",
  "late": 0.1           // the camera latency allowed for when "at" was worked out
}
```

- **Not in `session.json`, not an undo step.** Like the take's audio, a cam is recorded data:
  written straight into `cams\` (not `unsaved\`), kept whether or not the session is saved.
  `nudge` is written there too, at once. Old taw ignores the folder.
- **One video per pass, a sidecar per take file** (answered 2026-12-12: one camera only).
  The take is captured once for all the record-enabled tracks with capture on: three tracks
  recorded at once cost one video, and each of their take files gets a sidecar naming it.
  There's no camera per track and no second camera.
- **Matroska (`.mkv`)**, not MP4: an MP4's index is written last, so a crash loses the whole
  file. An MKV that was never finished still plays up to where it stopped, like the WAV with
  its header repaired (`safety::repairWavHeader`).
- **In the tree** (saved, undoable): the track flag `camCapture` (`capture` turns it on and
  off), and on the session `camPlayback` (the track uids `cam playback` named). New ids in
  `Ids.h`. The window's place and mode stay in settings.json, as the live `cam`
  window's do: it's one window for every session.

### Capture

**`CamSource`** (split out of `Cam.cpp`): owns the one `juce::CameraDevice`. A webcam opens
once (DirectShow devices are exclusive), so the live `cam` window, the armed tracks' previews
and the recorder all listen to the same source. It stamps each frame as it arrives
(`juce::Time::getHighResolutionTicks()`, QPC on Windows) and hands it on.

- **Open while armed.** Webcams take 0.5 to 2 s to open and longer to settle their exposure,
  so the camera opens when a track with capture on is armed (auto input's twin: an armed track
  monitors its input; its tile shows the camera live) and closes when none is armed and the
  window isn't showing it live.
- **Capture size** (answered 2026-12-12): `cam size 720` (1280x720 at 30 fps) by default,
  `cam size 360` (640x360) lower, `cam size 1080` (1920x1080) higher, for a solo performance
  filling a big window. Asked for with `openDevice (index, w, h, w, h)` at that size. 1080p
  costs about twice 720p in disk and decoding (see the budget); it's the user's choice per
  session look, kept in settings.json.
- **A 360p proxy (phase 3, if phase 0's memory numbers ask for it):** the recorder encodes a
  second, 640x360 stream into the same MKV (~4% of a core, ~30% more disk). A tile under
  640 pixels wide decodes the proxy, whose decoder state is a quarter the size. See the budget.
- **The rate the camera gives** is recorded as it is: webcams drop to 15 fps in poor light, so
  every frame keeps its own time (variable frame rate, timebase 1/1000), never "frame n is
  n/30 s". `VideoDecoder` already works from timestamps.

**`CamRecorder`** (new, `CamTakes.cpp`): one per record pass.

- **Codec: H.264** (libx264, already in the FFmpeg build for `bv`), `yuv420p`, preset
  `veryfast` (`ultrafast` if the spike shows CPU trouble), CRF 23 with `maxrate 3M`,
  **no B-frames**, **a keyframe every second** (`g = fps`), `threads 2`. No B-frames and a short
  GOP make decoding cheap and seeking quick: a jump decodes at most a second of frames.
  Considered: MJPEG (every frame a keyframe, trivial seeks, but 30-60 Mbit/s at 720p:
  a GB every few minutes); hardware encoders (NVENC, QSV, Media Foundation): later, and
  NVENC has a session limit OBS also uses while screen recording.
- **Threads:** the camera's thread converts each frame to YUV (`sws_scale`, ~1-2 ms at 720p)
  into a ring of preallocated frames and returns; an encoder thread ("taw cam rec", low
  priority) encodes and writes. If the ring fills (the encoder can't keep up) frames are
  dropped and counted, and the take's message says so, as with `droppedBlocks`. Never near the
  audio thread.
- **Starts at `record()`**, before the count-in (the camera's frames before the take are a
  little extra; `at` takes care of it), and at a punch in. Stops with the recorders.

### Sync

Three clocks meet: the audio device, the camera, and (for phone takes) the phone. All are put
on QPC.

- **The audio:** the audio thread stores `Recorder::startTicks`, QPC at the callback where
  `startSample` is set (one `getHighResolutionTicks` call, real-time safe). The file's first
  sample was captured about the device's input latency before that callback:
  `audio0 = startTicks - inputLatency`.
- **The camera:** a frame arriving at QPC `t` was exposed `late` earlier (USB webcams: 50 to
  200 ms, per camera, unknown to the driver). Video time 0 is the first encoded frame:
  `video0 = firstArrival - late`.
- **So** `at = audio0 - video0`, written in the sidecar once the audio thread has set
  `startSample` (where `drainLiveOverviews` notices it today and writes the take journal).
- **The camera's latency:** `cam late 120` (ms, per camera name, settings.json), default
  100 ms. A calibration later: a clap in front of the camera, `cam sync` on that take finds the
  clap in the audio and lets the arrows step the picture until the hands meet, and keeps the
  difference as that camera's `late`.
- **Per take:** `cam nudge +2f` / `-1f` / `+30ms` on the clip under the cursor writes `nudge`
  in its sidecar (every clip of that take moves with it).
- **Latency compensation** is already in the clip's place (`placeTake` subtracts input +
  output + mix latency), and the picture is drawn at `heard`, so audio and picture of a take
  meet with nothing more.
- **Loop record passes:** one file, one video, `at` once: each pass's clip has its offset into
  the file, so it shows its pass. A pass cut short and dropped keeps its video, as its audio.
- **Phone takes:** below.

### Playback

**`CamMap`**: for each track that has cam takes, what plays on it with a cam, in time order:
`{from, to, audio file, file sample at from, video, at + nudge, muted}`. Built on the message
thread where the graph is rebuilt (`treeDirty` → `rebuildGraph`), from the main playlist or
the soloed lane, later-wins applied, sidecars read once and cached by file. Handed to the
decoders as an immutable `shared_ptr` (swapped atomically, as `Graph`s are), so the decode
threads never touch the tree.

This "what plays on a track at a time, and where in its file" is what the words need too, to
light the right word of a take at `heard`. Build it once: **`TrackTimeline`** (`Session.h` or
its own file), `at (track uid, sample) -> {clip, file, file sample, muted}`, with `CamMap` and
the words' lookup both using it. The first of the two features to land writes it.

**Which tracks get a tile** (answered 2026-12-12): only the tracks with a take playing now,
so the grid re-lays itself as takes start and stop. With `cam playback all`, every unmuted
track with a cam take under `heard`; with `cam playback`, the ones it named, by the same rule.
In the session's track order (answered: no order of its own), at most `cam max` (default 9;
the lowest tracks go first, and the message line says which were left out). Stopped, it's the
tracks with a cam take at the cursor. A muted track, or a muted clip, has no take playing, so
no tile.

**Smooth changes, no flicker.** `CamMap` says in advance when each take starts and ends, so:

- **Ahead of a tile coming in**, about a second before, its decoder is opened, seeked and its
  first frame decoded at the size the tile will have in the next layout. It appears with a
  picture, never black.
- **The re-layout is one paint:** the old and new grids are worked out on the message thread,
  and the frame they change on draws every tile at its new place, the ones staying scaled from
  their last picture until their decoders deliver at the new size (a frame or two later). No
  blank frame, no window resize.
- **Short gaps don't blink:** a track whose next take starts within half a second of the last
  one ending keeps its tile through the gap (showing the last frame), and so does a separate
  or a crossfade between two clips.
- **Changes are batched:** takes starting or stopping within the same 100 ms (a band's punch,
  a loop's wrap) make one re-layout, not several.
- Optionally (phase 2, if it looks better), tiles slide to their new places over ~150 ms.

**Decoding, sized to the tiles:**

- **One `VideoDecoder` per tile**, never per take. A tile keeps its decoder open while
  consecutive clips are from the same video (passes, separated pieces) and seeks. A tile that
  goes away closes its decoder.
- **Scaled to the tile, not the source.** Each frame goes through `sws_scale` straight to its
  tile's picture rectangle in physical pixels (BGRA), so the window's pictures together are
  never bigger than the window, whatever the number of cams: a 1920x1080 window holds at most
  ~8 MB of pictures, twice that while the next ones are drawn. A resize recomputes the grid
  and the decode threads pick up the new sizes on their next frame (`VideoPlayer` does this
  with `wantW` / `wantH` already).
- **A shared pool of decode threads** ("taw cams", low priority), two by default (a setting),
  not a thread per tile. Each turn the pool takes the tile most behind, decodes it up to the
  clock, scales it and hands it over under a lock. `thread_count = 1` inside each decoder:
  FFmpeg's frame threads copy the decoder's state per thread, and nine tiles times eight
  threads is the memory this plan is trying not to spend.
- **The proxy** (phase 3): a tile under 640 pixels wide decodes the 360p stream, if the take
  has one. The decoder's own state (reference frames at the source's size) is the part scaling
  can't shrink; the proxy does.
- **Ahead of a change of video:** when the next segment on a track is another video within a
  second of the playhead, a second decoder opens it and seeks to its first frame early (opening
  a file costs 10-50 ms; a seek up to a second of decoding). It takes over at the boundary, so
  the change is on time.
- **The clock** is the video's: the same `heard`. Late never means out of step: a tile always
  shows the frame for now, so a pool that can't keep up shows fewer frames, not late ones. If
  tiles fall behind for a while the pool halves their rate (15 fps), then says so.
- **No frame cache** beyond the decoder's own reference frames, the frame showing and the one
  being drawn, plus one poster frame per tile at tile size (what shows at a loop's start, so a
  wrap doesn't flash black while the keyframe decodes).
- **Hardware decode:** not at first. D3D11VA / NVDEC would take the decoding off the CPU, but
  each decoder then holds its own pool of GPU surfaces at the source's size, every frame is
  copied back to draw it with JUCE, and the screen recorder is using the same GPU. Phase 5, if
  the spike's CPU numbers ask for it.
- **Stopped:** the tiles show the frame at the cursor, as the video window does, so the grid
  can be set up for a recording before pressing play.

### The cams window

One window: today's `Cam` window, grown playback modes. Still a view only (never activated,
ignores keys, `WS_EX_NOACTIVATE`; its close button hides it until `cam`, a close from outside
such as taskkill quits taw), resizable by
dragging, always on top as now, its place and size in settings.json. Make it as big as wanted
for the recording, or maximise it on a second screen.

- **Live** (`cam`): what `cam` is today, one picture of the camera, mirrored and filled as
  set. `cam` again turns it off.
- **Playback** (`cam playback`): the selected tracks' cam takes; one track is a single tile
  filling the window. **Playback all** (`cam playback all`): the grid of every track's. Title
  "taw cams". `cam` from either goes back to live (or off, if live was already showing).
- **Both at once:** one camera, so **one live tile** (answered 2026-12-12). In playback,
  while any track with capture on is armed, the grid has a single live tile showing the camera
  (red-edged while it records), named for the armed tracks ("Vox, Gtr"), so arming shows
  you're in shot; those tracks' own take tiles carry on playing beside it during a punch.
  With nothing armed and no cam takes, playback shows the camera live in that one tile, as
  live would, so the window is never empty for no reason.

**The grid** (`CamGrid`, plain layout code, tested without a window):

- For n tiles in a w x h window, try every column count c from 1 to n (rows r = ceil (n / c)),
  each cell w / c by h / r; take the one whose **picture** (the cell less the caption area,
  fitted at the video's aspect, 16:9 for a webcam) is biggest. Ties: fewer empty cells. Three
  tiles in a wide window come out 3x1, four 2x2, five 3x2 with the last row centred.
- **A tile:** the picture (fill or fit, as `cam fill|fit`), the track's name small in its
  top-left corner over the picture (number and name, as the track row shows it), and, with
  `cam words on`, a caption area under the picture (about a fifth of the tile's height, at
  least two lines of text) that's blank when there's nothing to say.
- **One component, one paint.** The window's content draws every tile from the pictures the
  decode threads left; no child component or native window per tile. A tile whose picture
  hasn't changed isn't redrawn (repaint by tile rectangle).
- Gaps of a few pixels between tiles, black; no borders. Nothing else is drawn: every pixel
  is for the recording.

Gone from the first version of this plan: a window per track, `cams tile`, `cams top`, the
per-window clean mode and the per-track `camWindow`. One window does all of it.

For the screen recording: the terminal, the cams window (each tile with its words), maybe the
keycast; the recorder captures the desktop, taw records nothing of it.

### Captions (the words hook)

Words are made once, before a recording, with `words <tracks>` (`plan-transcription.md`). How
they're stored is the words plan's business; the cams only show captions they're handed.

- `CamWindow::setCaption (const juce::String& trackUid, const std::optional<Caption>&)`, called
  by App each frame for each tile; the tile paints it in its caption area with `paintCaption`
  (the karaoke wipe), or over the bottom of the picture in an outlined style if the caption area
  is off and `cam words over` is set.
- App pairs them: for each tile, the words for its track at `heard`. The cam code never reads
  words, files or the tree; the words code never knows about tiles.
- One clock for both (`heard`), so picture and words can't drift apart.
- The caption area is laid out by the grid from the start (phase 2), so adding words later
  doesn't move anything. Until words exist, nothing calls `setCaption` and `cam words` is off.
- Live can take the same caption (the focused track's), for a screen recording of you
  talking over the session.

### Phone link takes

The phone records the sound; the PC's camera records the picture. Today taw hears nothing until
the upload, so the page has to say when it starts:

1. **Clock sync.** When the page loads and before each take, it sends a few `GET /clock`
   requests: taw answers with its QPC in ms; the page keeps the answer with the shortest round
   trip, `offset = taw - (sent + received) / 2` (`performance.now()` times). On a LAN that's
   within a few ms.
2. **`POST /take {state: "start"}`** at `begin()` (before the count-in): taw starts a
   `CamRecorder`. Phone-link takes capture the PC cam **by default** (answered 2026-12-12);
   `phone cam off` turns it off. With the phone panel up and `phone cam` on, the camera is
   kept open (as if armed), so it's ready by beat one.
3. **The upload** carries `firstPerf`: when, in `performance.now()` time, the file's first
   sample was heard (the page has it: `t.one + t.late - lead`, from its AudioContext's
   `getOutputTimestamp()` mapping to performance time). taw puts it on QPC with the offset, and
   `at` follows as for any take.
4. **`{state: "cancel"}`** (the page's cancel) deletes the video. A take that never arrives
   leaves its video in `cams\` unlinked (`cam disk` counts it).
5. **Placement:** `stepPhoneJob` imports the file to a new track; once the import is in, the
   sidecar is written for the imported file (seconds, so a resample on import changes nothing),
   so the take shows in `cam playback all` (the phone link's `phone cam` stands in for
   capture). `place` moving the clip to the grid changes nothing: the
   picture is pinned to the file.

The phone's mic latency is a guess (`t.late`), so a phone cam may be a frame or two out; `cam
nudge` fixes it. "Record now" (the phone's own recorder) sends no times: no cam for those.

### Disk

| | per minute | per hour |
|---|---|---|
| cam, 720p30 H.264, CRF 23, maxrate 3 Mbit/s | 11-22 MB | 0.7-1.3 GB |
| cam, 360p30 | 4-6 MB | 0.25-0.35 GB |
| cam, 1080p30, maxrate 6 Mbit/s | 25-45 MB | 1.5-2.7 GB |
| for comparison: a mono take, 32-bit float, 44.1 kHz | 10.6 MB | 0.64 GB |

- A cam is per pass, not per track: a 4-track pass with a cam costs one video.
- Before recording, if the drive has less than 2 GB free, taw says so (it records anyway).
- **Save as: a new session file in the same folder** (answered 2026-12-12), as Pro Tools does.
  `save as Song 2` writes `Song 2.json` (or similar) beside `session.json` and carries on in
  it; both share the folder's `audio\` and `cams\`. No new folder, nothing linked or copied, so
  save as is instant whatever the cams weigh. Takes never change once written, so sharing is
  safe.
- **This changes an existing feature.** Today's save as (`App::saveSessionAs`, `src/App.cpp`
  around lines 337-440; `Session::moveTo`) makes a new folder and copies everything but the
  lock, `unsaved\`, `backups\` and bounces into it. Moving to several session files per folder
  touches:
  - **Finding sessions:** `Session::existsIn` and `load` look for `session.json`; the session
    screen's list, `recent.json` (`rememberSession`), `Session::summarise`, `list_sessions`
    for agents and `taw <name>` on the command line all name a folder. They'd name a file, and
    the session screen would list each session file in a folder.
  - **`unsaved\`:** one work state per folder today; it'd become one per session file
    (`unsaved\<name>\`), or two open files would trample each other's edits.
  - **The lock:** `.taw-lock` is per folder; per session file instead, so two taws can open two
    files of one folder (they only share takes, which never change).
  - **Plugin states** (`plugins\`), **credits and `history.log`**, **`backups\`**, the
    **last-saved bounce** name: each kept per session file.
  - **Undo history** carries over as today.
  A small separate piece of work, before or beside take cams; take cams need nothing from it
  (the sidecars and videos are the folder's, whichever session file is open).
- **Copy session** (a separate new feature, answered 2026-12-12): the only thing that makes a
  whole new folder, with real copies of the session's audio and video, for handing a session
  on or archiving it. Shares nothing with the original. Its own command, `copy session <name>` (answered 2026-12-12), in the background with a progress bar like a bounce, since it can be
  gigabytes. Most of today's save-as code (the folder copy and its exclusions) moves here.
- `cam disk` reports the folder's size and the videos no take file names (from dropped or
  cancelled takes). Deleting them is a command the user runs, never automatic: `cam clean up` (answered
  2026-12-12) deletes the videos (and sidecars) that no session file in the folder uses, after
  asking, with the list of what goes and how much space it frees. It reads every session file
  in the folder (and its `unsaved\` work), not just the open one, since save as shares `cams\`.

## Memory and CPU budget

Numbers to confirm in phase 0 (measured on the user's machine: i9-9900K, RTX 2070 Super).

**Recording** (one camera):

| | 720p | 360p | 1080p | 720p + 360p proxy |
|---|---|---|---|---|
| frame ring, 30 YUV frames (1 s of slack) | 41 MB | 10 MB | 93 MB | 51 MB |
| x264 veryfast, 2 threads, no lookahead | 20-30 MB | 6-8 MB | 45-65 MB | 26-38 MB |
| CPU: RGB24 to YUV + x264 | ~10-15% of a core | ~4% | ~25-35% | ~15-20% |

At 1080p a tile's decoder holds ~16-20 MB (against 7-9 MB at 720p) and decodes at ~5-6 ms a
frame; fine for a few tiles, which is what 1080p is for.

**Playback.** With one window the cost splits in two: what each tile's decoder holds, which
grows with the number of tiles and the source's size, and the pictures, which are bounded by
the window's size whatever the number of tiles.

| Per tile | 720p source | 360p (or the proxy) |
|---|---|---|
| decoder state and its reference frames (~5 frames, at the source's size) | 7-9 MB | 2 MB |
| file and packet buffers | <1 MB | <1 MB |
| a second decoder opening ahead of a video change (for a moment) | +8 MB | +2 MB |
| CPU at 30 fps: decode | ~2-3 ms a frame, ~6-9% of a core | ~0.7 ms, ~2% |

| For the window (all tiles together) | 1920x1080 window | 3840x2160 (a 4K screen, maximised) |
|---|---|---|
| pictures at tile size, BGRA, shown and being drawn | ~17 MB | ~66 MB |
| poster frames at tile size | ~8 MB | ~33 MB |
| CPU: scaling to tile size (output pixels are bounded by the window) | ~3-5 ms per frame of the whole window, ~10-15% of a core | ~4x that |

**Totals, 1920x1080 window:**

| Tiles | grid | tile width | memory, 720p decoders | memory, with the proxy | CPU, 720p | CPU, proxy |
|---|---|---|---|---|---|---|
| 1 | 1x1 | 1920 | ~35 MB | (no proxy: tile is wide) | ~0.2 core | |
| 4 | 2x2 | 960 | ~60 MB | (no proxy: tiles are wide) | ~0.4 core | |
| 9 (default max) | 3x3 | 640 | ~105 MB | ~45 MB | ~0.9 core | ~0.35 core |
| 16 | 4x4 | 480 | ~170 MB | ~60 MB | ~1.5 cores | ~0.5 core |

- One window saves the per-window costs of the first version (a native window, its own
  backing image and repaints per track), and scaling to the tile keeps the pictures at the
  window's size: at 16 tiles that's ~25 MB instead of ~45 MB of pictures in 16 windows.
- What scaling can't save is the decoder's own frames at the source's size; that's what the
  proxy is for. Without it, 720p is fine up to 9 tiles; past that, the proxy or 360p capture.
- **Painting** is on the message thread, which also draws the terminal: tiles are drawn as
  unscaled copies (already the tile's size), only the tiles that changed, so a full 1080p
  window is ~8 MB of copying per frame at most. Phase 2 measures it; if it's slow, frames are
  drawn at 30 fps at most and the terminal's frame comes first.
- The decode pool's two threads cap what cams can take from the audio, whatever the tile
  count: if they can't keep up, frames thin out.

## Files

| File | What |
|---|---|
| `src/Cam.h/.cpp` | split: `CamSource` (the one camera, frames with QPC times, several listeners); the window gains the playback modes: `CamGrid` (layout), tiles (picture, name, caption area), `setCaption`, the live mode as today |
| `src/CamTakes.h/.cpp` (new) | `CamRecorder` (ring, encoder thread, MKV, the proxy stream), sidecars (read, write, cache), `CamMap`, the decode pool (a decoder per tile, scaling to tile size, decoders opened ahead) |
| `src/Video.h/.cpp` | `VideoDecoder` takes a thread count (1 for cams, 2 for the video) and a stream choice (the proxy); `render` into a part of an image, not only a whole one |
| `src/AudioEngine.h/.cpp` | `Recorder::startTicks`, set beside `startSample` |
| `src/App.h/.cpp` | `cam`, `cam capture` / `capture`, `cam playback [all]`, `cam max/words/size/late/nudge/sync/disk/clean up`; the camera opened on arm; `startRecorders` / `stopRecorders` start and stop the `CamRecorder`; sidecars written when `startSample` arrives; `CamMap` rebuilt with the graph; the tiles that play now, from `CamMap`, with the next changes looked up ahead; `syncCam()` feeds tiles and captions; settings (mode, `camSize`, camera latencies, `camMax`, `camWords`, decode threads); the take journal names the video, so `recoverTakes` keeps the cam |
| `src/PhoneTakes.cpp`, `src/Phone.cpp/.h` | the page's `/clock`, `/take` start and cancel, `firstPerf` in the upload; `Take` gains it; `phone cam`; the sidecar after the import |
| `src/Ids.h` | `camCapture` on TRACK, `camPlayback` on SESSION |
| `src/Ui.cpp` | a `C` flag after R I S M (lit: capture on, red while recording one; only shown, no key or click: typed commands only); a mark on clips that have a cam (where the clip's top row has room); help entries |
| `src/Commands.cpp` | parsing and `?` help |
| `src/Editing.cpp` | `consolidate`: the new file's sidecar (same video, `at` moved) or a rendered cam for it, in the background |
| `src/App.cpp` (`saveSessionAs`), `src/Session.cpp`, `src/SessionScreen.cpp` | separate from take cams: save as writes a new session file in the same folder (session files listed per folder, `unsaved\`, lock, plugin states, credits, backups per file); copy session, a new command, takes today's folder copy |
| `src/main.cpp` | `--camtakestest`, `--camgridtest`, `--camtest` (below) |
| `docs/design.md` | a "Cam" section (today's live window isn't documented) covering live and playback; README Video section; CHANGELOG |

CMake: nothing new on Windows (libavformat, libavcodec with libx264, libswscale are there for
`bv`). macOS: JUCE's per-frame path is slow there (see `Cam.cpp`); record with
`startRecordingToFile` (`.mov`, AVFoundation) and its first-frame time, or AVFoundation
directly. Windows first.

## Phases

| Phase | What | Done when |
|---|---|---|
| 0 | **Spike** (`taw --camtest`, needs a camera, user present): open the camera at 720p and 360p through JUCE, report the frame rate it really gives, arrival jitter, CPU; encode 10 s to MKV with x264; decode 16 copies of it at once at 30 fps, scaled into a 4x4 grid in one 1920x1080 image, for 10 s, reporting CPU and memory (`SystemStats`). Record a clap with a take and step frames to measure the camera's latency | the defaults (size, preset, decode threads, `late`, whether the proxy is needed) picked from numbers; known whether JUCE's DirectShow path gives 30 fps at 720p (if not: Media Foundation capture, phase 5, moves up) |
| 1 | **One track, record and play back, pinned.** `CamSource`; `capture` (`cam capture`); the camera opens on arm; `CamRecorder` from `record()` and punch; `startTicks`; the sidecar; `cam playback` puts the window in playback for that track, a single tile (the grid's layout code from the start, with one tile), its name on it, decoded through one `VideoDecoder` on one thread, as `VideoPlayer` does, with a clock that maps `heard` through the track's clips (the message thread reopens the decoder when the clip under the playhead changes video: a short stall, accepted here) | a take on one track plays back with its picture in step, and stays in step through a trim, a move, a separate, a copy, `ctrl+p` and switching back, a loop record of three passes, undo, closing and reopening, and a crash mid-take |
| 2 | **The grid.** `CamMap` / `TrackTimeline`, tiles coming and going with the takes (decoders opened ahead, no flicker), the grid for any count, resizing, the decode pool, scaling to tiles, the decoder opened ahead of a change, `cam max`, poster frames, the (empty) caption area and `cam words`, the live tile for armed tracks, `cam playback` for selected tracks and `cam playback all`, muted tracks and clips without tiles, the `C` flag (shown, not a key) | 8 tracks recorded together (one camera, one video) play back as 8 tiles in one window, resized freely, CPU and memory within the tables above |
| 3 | **Sync, disk, the proxy.** `cam late`, `cam nudge`, `cam sync`; `cam disk`; `cam clean up`; free-space warning; consolidate's cam; `cam size 1080`; the 360p proxy if phase 0 or 2 asks | a clap lands on the frame; a consolidated clip shows its picture |
| 3b | **Save as in the same folder, and copy session** (built 2026-12-14, with zips; see Built below. their own piece of work, any time; take cams don't wait for it): save as writes a new session file beside the old one, sharing `audio\` and `cams\`; the session screen, `recent.json`, `unsaved\`, the lock, plugin states, credits and backups go per session file; copy session makes a new folder with real copies, in the background with a progress bar | save as is instant and both files open with every take and cam; a copied session shares no file with the original |
| 4 | **Phone takes.** `/clock`, `/take`, `firstPerf`, `phone cam`, the sidecar after the import | a phone take with a count-in plays back with the PC camera's picture within a frame or two |
| 5 | **Captions and performance**, with the words plan: `setCaption` from the words made by `words <tracks>`, painted in each tile's caption area. Then, if phase 0 or 2 asks: Media Foundation capture on Windows (the camera's own timestamps, MJPEG or NV12 without JUCE's RGB24 conversion), hardware decode, NVENC | the screen recording: the session, the cams window with a tile per track and its words, as it plays |
| 6 | **Bounce the cams** (later; answered 2026-12-12): `bounce cams` (a typed command, like the rest) renders the cams grid, its tiles, names and word captions, with the mix as an MP4, through `Bounce` and `VideoMuxer` (x264, AAC; it reads its picture from a file today, so it gains a way to be fed painted frames), over the selection or the session. What it needs: the grid painted offline at a fixed size and frame rate (say 1920x1080 at 30 fps, set on the command), not the window's; each output frame n drawn at range start + n frames from the same `CamMap` / `TrackTimeline` mapping and `CamGrid` layout the window uses, decoding each tile's frame exactly (`VideoDecoder::seek`, as `bv` does for the scoring video), never the live decode pool's thinned frames; tiles coming and going as in playback; captions from the words at each frame's time; muted tracks and clips as in playback; its own decoders, so it can run beside playback | an MP4 whose every frame matches what the window shows at that time, frame for frame, with the mix |

### Built (2026-12-13)

**Phase 0, the spike** (`taw --camtest`, Debug build, the Creative Live! Cam Sync V3 on the
user's i9-9900K; CPU is taw's whole process, so Debug JUCE's own overhead is in it and Release
will be lower; memory is the whole process, ~200 MB of it Debug taw before any cam):

| | 360p | 720p | 1080p |
|---|---|---|---|
| the camera gave | 1280x720 (it has no 640x360; the recorder scales down) | 1280x720 | 1920x1080 |
| frame rate, frames apart | 30.0 fps, 33.2 ms | 30.0 fps, 33.3 ms | 30.0 fps, 33.2 ms |
| arrival jitter (worst gap) | 4.4 ms (48 ms) | 4.7 ms (48 ms) | 4.4 ms (48 ms) |
| opening the camera | 2.9 s (the first open) | 1.1 s | 1.1 s |
| capture only, CPU | 21% of a core | 22% | 44% |
| recording 10 s: frames, dropped | 305, 0 | 305, 0 | 304, 0 |
| disk | 4 MB a minute | 24 MB a minute | 49 MB a minute |
| capture + encode, CPU | 32% of a core | 50% | 118% |

| Decoding a 720p cam, 1920x1080 grid | pictures a second per tile (of 30) | CPU | memory (process) |
|---|---|---|---|
| 4 tiles, 2 threads | 29.5 | 35% of a core | 218 MB |
| 9 tiles, 2 threads | 26.7 | 119% | 247 MB |
| 9 tiles, 3 threads | 27.3 | 125% | 248 MB |
| 16 tiles, 2 threads | 20.7 | 148% | 286 MB |
| 16 tiles, 4 threads | 23.5 | 155% | 287 MB |

What they decided:
- **JUCE's DirectShow path is enough:** a steady 30 fps at 720p and 1080p, ~4.5 ms jitter. Media
  Foundation capture stays in phase 5.
- **Defaults kept:** `cam size 720`, x264 `veryfast`, two decode threads (a third or fourth adds
  little), `cam late` 100 ms until the clap calibration is done with the user at the camera.
- **No proxy:** a decoder costs ~5-6 MB a tile (the plan guessed 7-9), so 9 or 16 tiles of 720p
  fit; the 360p proxy isn't built.
- 720p takes a little more disk than guessed (24 MB a minute against 11-22: the scene decides);
  1080p capture and encode is over a core in Debug, so it's for a solo or a few tiles, as
  planned.
- Still needs the user: the camera's latency (a clap with a take, `cam sync`, `cam nudge`, `cam
  sync keep`).

**Phases 1 to 3** are in, as designed, with these differences (the simplest option each time):
- **The decode pool from the start:** phase 1's single-decoder tile was skipped; one tile is
  the pool with one tile.
- **The pool takes the tiles in turn**, not "the one most behind", and doesn't halve the frame
  rate when it falls behind (the spike shows 9 tiles keep up). Frames thin out instead.
- **No poster frames:** a tile keeps its last picture until the new one is decoded, so a loop's
  wrap or a seek shows the last picture for a moment, never black. No slide animation.
- **The take journal doesn't name the video:** the sidecar is written as soon as the take's
  first sample and the camera's first frame are in, so a crash mid-take finds it beside the
  recovered take file.
- **Consolidate:** "one take's video throughout" is "one video with one mapping over every piece
  with a cam"; the range's quiet ends (no clip) then show that take's camera too, not black.
  Anything else renders a 30 fps video of what played, black where no cam did, on a thread
  ("taw cam render"); quitting before it's done drops it (the clip then has no cam).
- **`cam clean up`** asks by listing; `cam clean up yes` deletes, to the recycle bin. It reads
  the open session and every session file in the folder with its `unsaved\` (3b, below).
- **No mark on clips that have a cam** yet (only the track's C flag).

Checks:
- `--camtakestest` (no camera, runs with the other self-tests): frames made up with known
  times (a frame number drawn in each) encoded through `CamRecorder` to an MKV; a session with
  takes and sidecars; then trim, move, separate, copy, playlists (main and soloed lane), a loop
  take of three passes, overlapping clips (later wins), a muted clip; each checked for which
  video and which frame shows at chosen times. Also an MKV cut off mid-write still opens.
- `--camgridtest` (no window): the layout for 1 to 16 tiles in wide, square and tall windows,
  with and without the caption area: the biggest picture wins, no tile overlaps, every tile
  inside the window.
- `--camtest` (a real camera): phase 0's numbers. It needs the user at the machine: per the
  focus-tests note, ask before reading a failure as a bug while they game.
- The late-block count (design: "Many cores, and late blocks") while 9 tiles play and 8 tracks
  record: no more than without cams.
- Close test processes with taskkill without /F. Never touch the user's running taw; build and
  test Debug while the Release taw.exe is open.

### Built: 3b (2026-12-14)

**Save as, copy session and zip.** As in docs/design.md (Saving): a folder holds
`session.json` and any `<name>.session.json` files beside it, sharing its media; each file's
own things (lock, `unsaved\`, `plugins\`, credits, `history.log`, `backups\`, the take
journal) live in its own folder, the session folder itself for `session.json` (so existing
sessions are unchanged) and `<name>.session\` for the others. A session is named by its
location (the folder, or the named file). `save as` writes a named file beside the old one;
`copy session <name>` copies into a new folder in the background (`SessionCopyJob`,
`src/SessionCopy.cpp`) and moves in when done; `copy session zip` writes a self-contained
zip (externals gathered, paths relative, forward slashes) and stays; opening a zip unpacks it
(zip-slip refused, absolute paths from the other machine found by their tail).

- Save as takes a plain name only; a path is refused with a pointer to `copy session`.
- Bounces, backups, the lock and other session files never go into a copy or a zip.
- `sampleFrom` (where a sample was taken from, shown by the browser) is left as it is: nothing
  plays from it.
- JUCE's zip writer has no zip64 (under 4 GB, refused above) and holds each entry in memory
  while writing it. Unpacking runs on the message thread (a wait screen, UNPACKING).
- The macOS side of zips (unpacking a Windows-made zip there, and the other way) is checked
  only by the simulated Windows paths in `--ziptest`, not on a Mac.

Checks: `--saveastest` (several files per folder: refusals, own folders, locks and unsaved per
file, two open at once, `taw <name>`), `--copysessiontest` (real copies, a take added while it
copies, exclusions, a cancel, a named file's copy), `--ziptest` (externals gathered, relative
paths, a fresh unpack opens with audio, cams and samples intact and a missing plugin listed, a
hand-made Windows zip, zip-slip refused), and `--camtakestest`'s clean up with two session
files.

## Open questions for the user

### Answered (2026-12-12)

- **The window:** one cams window that splits into a grid, resizable, put in that mode by the
  user; not a window per track.
- **Cameras:** one camera only. While recording there's one live tile, and the take is
  captured once for all the record-enabled tracks (one video per pass, shared by them). No
  second camera.
- **Size:** 720p by default, 360p lower, 1080p higher (`cam size 360|720|1080`).
- **Agents:** they may toggle capture on tracks (`capture`, `cam capture`) and switch the
  window's modes (`cam`, `cam playback`, `cam playback all`), through `run_command` like any
  verb. Recording stays the user's: agents can't start one (as today), and the camera's other
  settings (`cam late`, `nudge`, `size`, `clean up`) are left to the user.
- **Edits:** the video follows the audio. The file-pinned mapping does it for every edit
  without cutting files; consolidate gets a cam for its new file (pointed at the same video
  when it's one take's, rendered when it spans several). Kept simple: editing is meant to be
  light.
- **Save as:** a new session file in the same folder, sharing its `audio\` and `cams\`: no new
  folder, no links, no copies (a change to today's save as; see Disk). Only **copy session**,
  a separate new feature, makes a whole new folder with real copies of the audio and video.
- **Muted:** muted tracks and muted clips show no cam on playback.
- **Bounce:** screen recording stays a separate app, and a bounce of the cams grid with the mix
  is wanted too: phase 6.
- **Commands:** `cam` (the live cam on and off), `cam capture` or `capture` (toggles capture
  on the tracks), `cam playback` (the selected track's cam takes), `cam playback all` (the one
  grid window with every cam take).

- **Keys:** none. These are typed commands only. Copy session is `copy session <name>`.
- **Which tiles:** only tracks with a take playing; the grid re-lays itself as takes start and
  stop, smoothly, with decoders opened ahead.
- **Tile order:** track order.
- **Phone cam:** phone-link takes capture the PC cam by default.
- **Clearing out:** `cam clean up` deletes videos no session file in the folder uses, after
  asking, listing what goes.

### Still open

None. Everything asked has been answered (2026-12-12). What's left to settle comes from
measuring: phase 0's numbers (capture frame rate through JUCE, decode CPU and memory, the
camera's latency, whether the proxy is needed).
