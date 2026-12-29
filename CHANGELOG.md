# Changelog

## Unreleased

- The audio hub (macOS) is no longer in taw's builds. With it running, the Mac's volume keys could
  stop working on the built-in speakers, and its app devices (taw 1 to taw 4) had no volume of their
  own. If you installed it, take it out with the taw you have now, before updating (the new one
  can't): `taw --uninstall-hub`, then `taw --uninstall-driver`, which asks for your password and
  stops all sound for a moment. Then choose another device in any app that used a taw one. The code
  is still there: build with `-DTAW_WITH_HUB=ON` to have it.

- Betas: builds of what's coming, marked Pre-release on the Releases page beside the last full
  release. `taw --version` says which one you have (`0.3.0-beta.1`).

- Linux (x64) downloads, experimental: for agents, bounces and cloud sessions, on machines without
  a screen or an audio device. Playing and recording live there is untested, and there's no video.

- taw Drums, a drum machine: a whole kit on one instrument track (`add inst taw drums`), made from
  oscillators and noise with no samples to find. Kick, snare, rim, clap, toms, hats and cymbals each
  have an 808 and a 909 model (`3 set inst kick model 909`), and there are congas, cowbell, clave and
  maracas. General MIDI's keys, 14 kits as presets.

- `analyse` measures the time selection (or the song): loudness in LUFS, levels, and a spectrogram
  with your markers on it. `3 analyse` does one track by itself, `analyse <file>` an audio file,
  and `taw --analyse <file>` works from the shell. Agents have it as `get_analysis`, which gives
  them the levels in nine bands for each section and shows them the picture, so they can check a
  mix. How to work that way in the cloud is in `docs/cloud-sessions.md`.

- Credits say each thing you asked an agent for once, with the choices it made for it listed
  underneath, instead of repeating your words for every edit it took.

- Loop recording: each earlier pass on its playlist now cuts what it covers out of the main's
  clips copied there, as the last pass does on the main (a clip under it no longer lay hidden
  in the playlist, to come back when that playlist was made the main).

- Pasting text: commands and paths pasted into taw land on the line you're typing in, at its
  cursor: the command line (a marker's name and `save as` too), the session screen's name, its
  `:` line and ctrl+l's folder, the hub page's line, the plugin / bus / automation pickers'
  filters and the browser's filter. Pasted text never runs (press enter) and never fires
  hotkeys; short pastes like `2m` no longer fall through as keys. Line breaks become spaces
  (a trailing one is dropped) and quotes stay, so `video "D:\a b\c.mp4"` arrives intact.
  Where the terminal sends ctrl+v as a key (conhost, Windows Terminal without its binding),
  taw reads the clipboard itself: ctrl+v pastes taw's clip when one is copied and nothing is
  typed, otherwise the clipboard's text; ctrl+shift+v and shift+insert always paste the text.
  Typing `video` or `index` and then dropping a file now waits for enter, as a paste does.

- Re-rendered video: `video refresh` (or `video r`) opens the session's video file again, in
  the same window with the same start and offset, on the frame for the playhead, for a render
  written over the old one (a new length is fine). taw also notices by itself: once the file
  has changed on disk and held still for a moment (a render is written a bit at a time), it
  reloads it, or, while taw plays or records, says so and reloads it when taw stops. `video
  latest` switches to the newest version beside it (`shot_v001.mp4` to `shot_v004.mp4`: same
  folder, name and extension, the highest number), one undo step, start and offset kept.
  `video follow` (on / off, saved with the session, a row in `project`) does that by itself
  whenever a newer version is rendered, again once it's finished and not while taw plays; an
  undone switch isn't made again until there's a newer one still. The audio is never touched.

- Save as: `save as Song 2` (or ctrl+shift+s, which puts `save as <this name>` on the line to
  edit) saves the session as it is now, unsaved edits and plugin settings too, as `Song
  2.session.json` in the same folder, and taw carries on in it, undo history and all. It
  shares the folder's audio and samples, so it's instant; its own plugin states, credits,
  history, backups and unsaved edits go in `Song 2.session\` beside it. The original stays as
  it was last saved. A name that's taken is refused. A folder can hold several session files:
  the session screen lists each, `taw "Song 2"` opens one, and two can be open at once.

- Copy session: `copy session Song B` (or a full path) makes a new folder with real copies of
  everything the session uses, unsaved edits too, in the background with a bar on the status
  line, then carries on in the copy. The original stays as it was last saved.

- Zip a session: `copy session zip` (or `copy session Song B zip`) writes one .zip beside the
  session for another machine: files from outside its folder (library samples, the scoring
  video, imported audio) gathered in, every path relative. taw stays in the session. `taw
  Song.zip`, `open Song.zip` on the session screen's `:` line, dropping it there, or picking it
  in the list unpacks it into the sessions folder and opens it, on Windows or macOS.

- Mix mute: `mix m` (or shift+M on the Mix row) silences the mix bus in your ears, an M on the
  Mix row while it's on; again (or `mix m off`, `mix unmute`) to hear it. The mix's inserts keep
  running under it, so a reverb or limiter picks up where it was. Bounces ignore it and play the
  mix as it is. It's saved with the session.

- Zooming an editor with the keys (`r` `t`, `+` `-`) puts taw's cursor in the middle of the
  window, in all four editors, so what you zoomed in on is there without scrolling to it
  (while taw plays with follow on, the playhead). Ctrl+wheel still zooms around the mouse.
- The hit editor and the automation editor have a scroll bar for time along the bottom, as
  the audio and MIDI editors have: drag the thumb, or press beside it to bring the view there.
- Editors can stay put during playback: `follow off` (or the `follow` box in an editor's
  toolbar, or the row in `project`) stops the editor windows scrolling with the playhead, so
  an edit you're in the middle of isn't carried away while taw plays on. `follow` again turns
  it back on. It's for every session, and doesn't change the timeline. An editor never scrolls
  under a mouse drag either way, and the view still follows the cursor when the keys move it.
- The hit editor: a sample track's hits in a window of their own, for the mouse, like the
  other editors. Shift+E on a sample track (or `edit`, or a double-click on its lane) opens
  it; on a kit it opens with a row for every pad, so the whole beat is in one grid. Double-click
  a cell for a hit (on a hit: takes it away, as a right-click does); ctrl+click makes one at
  once, and dragging on draws one in every cell crossed. Hits drag in time to the snap grid
  (ctrl: off it; alt: a copy), a drag over empty space selects several, the arrows nudge them
  (up / down: velocity), and the lane underneath sets each hit's velocity. A new hit is heard
  as it lands, and a click on a row's name plays its sample.

- Noise meters: `noise` puts every meter (inputs, tracks, buses, the mix) on a low scale, a
  full bar at -40 dB and an empty one at -120, so the hiss or hum you can hear but the usual
  meters leave dark shows up, track by track. The peak readouts go down to -150 dB and light
  up from -80. NOISE METERS shows in the transport bar while it's on; `noise` again (or
  `noise off`) goes back. It isn't saved, and it's a row in `project` too.

- Buffer size: `buffer 128` sets the audio device's buffer (the nearest size its driver
  offers), `buffer` alone says what it is and lists the sizes. Also a row in `project`, where
  left and right step through them. It's kept with the device, for every session, and is
  separate from low latency mode (which only sits plugins out). A driver that keeps its own
  size says so: change it in `panel`.

- `repeat` plays a section again right after itself, on every track: `repeat 9 25` (bars 9 to
  25), `repeat chorus` (from the marker chorus to the next marker) or `repeat` alone (the time
  selection); `x2` at the end repeats it twice. What came after moves later with its markers,
  automation and loop; a clip running across the section's end is cut there. `again` is the
  same command, for an empty command line (where r zooms). Agents can run it too.
- Sidechain: `5 ins a key 1` gives insert A on track 5 a key from track 1 (by number or name, a
  bus too): the plugin hears that track on its sidechain input, as it is after its own inserts
  and before its pan and fader, muted or not (a kick you don't hear can still duck the bass).
  Switch the plugin to its external sidechain. `5 ins a key off` unkeys it, `5 ins a key` says
  what it's keyed from, and `5 ins` lists it. A plugin with no sidechain input says so.
- Inserts copy to other tracks with their settings: `2 ins copy 5` (all of track 2's inserts
  onto track 5), `2 ins copy 5-7`, `2 ins b copy 5` (one), `2 ins b copy 5 c` (into slot C
  there). Each goes into the same slot where that's free, else the first free one.
- Clip gain: `clip gain -3` sets an audio clip's own level in dB (-96 to +24), before the
  track's inserts, sends and fader: the clips in the time selection, else the one under the
  cursor. `clip gain off` takes it away, `clip gain` says what it is. The clip shows it at its
  start, and its waveform is drawn at that level; consolidating writes it into the file.
- Solo with more than one track soloed played only the first of them (in track order): every
  soloed track plays now.
- While playing, the cursor's arrow stays in view when there are more tracks below.
- Tracks put into a kit (`1-3 kit drums`) stayed where they were, away from the kit they showed
  as pads of: they move under it now, after the pads it has, and the message gives their numbers
  as they end up.
- Credits: the session keeps who made what, on the things themselves: every track, clip, note,
  hit, controller move and automation point says whether a person made it or an agent did (on a
  person's request), and who changed it since. Agents' tools take `request` (the person's words)
  and `choices` (what the agent decided itself), kept with what they wrote. `credits` writes
  credits.txt in the session's folder, and opens the folder with the file picked out: totals,
  track by track, and the requests; every bounce gets one beside it (`name.credits.txt`), the song as it stood. Undo takes a credit back with
  the edit. What was there before shows as unknown. `history.log` in the session's folder keeps
  a line for every burst of edits, mixing too.
- Opening a session: while its plugins load, the loading box shows how far through them all it
  is ("plugin 7 of 23", with a bar) and stays up from the first to the last, where it came and
  went for each one. A track whose instrument or insert isn't in yet is greyed out until it is.
- Closing a session: its box comes up at once and counts the whole close: each plugin named
  before it's saved and unloaded (they went all at once, the screen stuck), then writing the
  session and letting its audio go.
- A track's playlists (shift+P) drew as empty lanes when their takes weren't on the main playlist
  too, after reopening the session: only the audio that plays was loaded. Showing the lanes
  loads theirs now.
- The automation editor: an automation lane in a window of its own, for fine moves. Shift+E on
  a lane (or `edit`, or a double-click on the lane) opens it: the curve against the parameter's
  own scale, zoomable in time and in value. Double-click makes a point (on one: takes it away);
  points drag (shift: a tenth as far in value, ctrl: value only, alt: off the grid), several
  select with a drag over empty space and move together, the arrows nudge them, and the value
  box takes a typed value (`-6`, `40%`). The lane box picks another of the track's lanes.
- The audio editor's mouse works by where it is, as Pro Tools' Smart Tool: a clip's upper half
  selects, its lower half (and name bar) moves the clip (alt: a copy; a click selects it), its
  edges trim, its top corners drag fades in and out (double-click a fade's handle: the next
  curve), the foot of a join between two clips drags a crossfade, and the level in the name bar
  drags the clip's gain (double-click: 0 dB). On a clip of any width, shift+drag up or down on
  its lower half changes its gain, and ctrl+shift+up / down moves it half a dB (`clip gain by
  0.5`); a clip too narrow for the number shows a line under its name when it has gain. Fades and crossfades are drawn on the clips. Off
  the grid is ctrl now (alt copies), as in the MIDI editor.
- Audio clips no longer lie hidden under one another: a clip put down over others (a take
  recorded there, a clip moved, copied, trimmed out or dropped in) cuts what it covers out of
  them, leaving the parts that show as clips of their own, as in Pro Tools. Nothing is lost
  (they trim back out), and under the clip's fades they stay, for the crossfade. `clip tidy`
  does it for a session made before this.
- In the audio editor a clip under other clips is out of the mouse's way: only joins and edges
  that show have handles (a take covered all along has none), and a join's triangle is lit only
  when there's a fade across it. A clip lying on a longer one fades in and out over it from the
  triangles at its ends.
- The audio editor has a scroll bar for time along the bottom, as the MIDI editor has; its view
  (and the automation editor's) follows the cursor when the keys move it out of sight.
- Clips mute: `alt+m` (or `clip mute`) silences the audio clips in the time selection, else the one under
  the cursor, where they are (again, with all of them muted: they play again; `clip mute on` /
  `off`, `clip unmute`). In the audio editor, `m`. A muted clip is drawn faint and says so; it
  is silence where it sits, in playback, bounces and consolidate, and still covers the clips
  under it (muting the top take doesn't bring up the take beneath).
- A freeze leaves a trace: when taw's main loop hasn't moved for 15 s, timing.log (in the
  config folder) gets a line saying what it was in the middle of (which plugin it was loading
  or had just loaded), and on Windows a dump of every thread goes in `crashes`
  (`hang-<time>.dmp`). The log of the run before is kept as `timing-previous.log`.
- `cam` shows a camera, live, in a window of its own, for screen recordings (taw records nothing
  of it): on top, sized by dragging, and it never takes the keyboard. `cam list` names the
  cameras, `cam 2` or `cam logi` picks one, `cam mirror` flips it, `cam fill` / `cam fit` crops
  the picture to the window or shows all of it; `cam` again (or its close button) turns the
  camera off. An experiment for now.

- Clips drag with the mouse on the timeline: along their track by the grid's step, selected as
  they go, their automation with them. In the MIDI editor, the clip's strip in the ruler drags
  it too.
- The MIDI editor has a scroll bar for time along the bottom, and the track's other clips show
  in the notes' colour, not grey.
- The MIDI editor works on every clip of the track: a press on another clip's note or strip
  makes that the clip being edited, and carries on as the edit. A drag from empty lane selects time.
- The mouse opens plugins and sends in the routing column with one click: an insert's window
  (an empty slot picks an effect), and a send's fader, to drag its level (an empty one picks a
  bus). Double-click the output to pick its bus, or an instrument track's name for its plugin.
- The MIDI editor copies notes: alt+drag takes copies of the selected notes, and ctrl+c / ctrl+x
  / ctrl+v copy, cut and paste them at the cursor (in another clip too). Off the grid is now
  ctrl+drag for notes (alt copies).
- The phone link: `phone` shows a QR code; a phone on the same network opens its page and sends
  recordings, which land at the cursor on a new track. `phone off` ends it.
- A recording sent from the phone as drums or as notes is made into the part: a beatboxed take
  becomes hits on a sample track for each drum (samples picked from the library), a hummed or
  sung one becomes notes on the instrument chosen on the phone. The recording sits beside the
  part, muted, lined up with it.
- A beatboxed take's drums are told apart by how its own hits group: low hits that fall into two
  sounds are a kick and a tom, middle ones a snare and percussion.
- Parts made from the phone's takes all start on the same bar line (the first one's);
  `phone here` moves that to the cursor's bar.
- The phone's page records on its own, to a click: a bar counted in at the session's tempo (the
  phone's, in a session with nothing in it yet), then the take, which lands with its beat one on
  the bar line, so a part that starts off the beat stays there. The click can carry on through
  the take, for headphones. For this the link is HTTPS with a certificate of taw's own: the phone
  warns once. The `http` address still sends files.
- Sung parts from the phone are kept to a key, so one agrees with the next: found from the first
  one (or chosen on the phone, or `phone key a minor`), and the notes outside it go to the nearest
  one inside. `phone key auto` finds it again; "no key" on the phone leaves the notes as sung.
- A take made to the phone's click comes back later than the phone knows (a tenth of a second
  and more), which put a whole beat a sixteenth late: how late is now found from the take itself
  (a beat says it plainly; what's sung after it uses the same), and the part and its recording
  are lined up by it.
- A beatboxed kick that rings ("boom") is one hit: a wobble in its tail isn't a second one.
- The sample picked for a beatboxed drum is matched by where the mouth's sound stands in a
  mouth's range, not by its Hz (which always gave the brightest kick in the library): a low
  "boom" gets a low kick, and of those, one that rings about as long.
- Drums from the phone can be one drum at a time: the page offers the whole kit (taw tells the
  drums apart, as before), or kick, snare, hi-hat, percussion or other, and then every hit of
  the take goes on that one track ("other": a sample track waiting for a sample of yours).
- Notes from the phone can be chords: the page offers a melody (the notes sung, as before) or
  chords, where each note sung is a root and taw writes the key's chord on it.
- Which notes a sung part snaps to is chosen on the phone, on the key's root: chromatic (every
  note, as sung: the default now), the key's own scale, major, minor, or either pentatonic. The
  key is still found (or chosen) either way, and chords are built from it.
- "Snap to the grid" on the phone (on unless turned off): off, hits and notes land where they
  were played.
- The phone's click can be heard before a take: "Listen" beside the tempo plays it (no
  microphone), and "Tap" sets the tempo from taps (in a session with nothing in it yet, where
  the tempo is the phone's). While it's heard, the click falls in with the taps.
- The phone's click can be a note to sing to: the key's root (an octave up on beat one), or the
  key's chord, a note a beat. The key is the one chosen on the page, or the session's; the
  count-in uses it too.
- Loops from the phone: the page has a loop length (2, 4, 8 or 16 bars, or free) and a Play
  button. Play plays the loop in taw, from the bar the phone's parts all start on, round and
  round; Stop stops it (a recording made at the keys is left alone). A take made to the click
  ends itself at the end of the loop's last bar, and nothing of it is kept past there.
- "Play it back in taw" on the phone (on unless turned off): once a take is in, the loop plays.
  Starting a take on the phone stops taw first, so its speakers aren't in the take.
- The phone's page says when the session closed in taw, or when taw can't be reached any more,
  with a button to close the tab; it comes back by itself if taw does.
- `taw --phone` starts a new session with the phone link on (`taw my-song --phone`: in my-song);
  `:phone` on the session screen does the same.

- The sample browser has a guide to its keys and mouse: `?` in it, or the toolbar's `?` button.
- The README explains the sample library: indexing folders, what's measured, and browsing.
- The session screen has a command line: `:` opens it, for what needs no session (`index`,
  `library`, `scan`, `agents`, `hub`, `keycast`, the theme, `dev`, `q`); `:help` shows the
  screen's own keys and commands. `ctrl+q` quits there, as `esc` does.
- The help shows the keys in yellow and what they do in plain text.
- `add` makes several tracks of a kind: `add 3 audio`, `add 3 inst` (empty, ready for
  `5-7 inst <name>`), `add 3 inst juno`, `add 4 sample` (empty, ready for a sample).
- Inserts are `ins` everywhere (help, messages, docs; `fx` still works). Removing an insert or a
  send reads the same: by slot, by name (`2 ins l3 x`, `2 send verb x`) or the only one
  (`2 ins x`); `del` and `remove` work as `x`. `2 ins` alone lists what's in the slots under
  the picker, and the messages name the command that removes or bypasses.
- The track list scrolls by rows: a track with many lanes, or an open kit, shows as far as it
  fits instead of leaving the view empty. The scroll bar is always there: grey with everything
  in view, else an accent thumb as long as the share in view; the Mix row says which tracks and
  rows are in view. The focused track's frame says what's open under it and the key that folds it.
- Plugins of taw's own, in the `plugins` folder beside it and listed without a scan: taw EQ, taw
  Compressor, taw Limiter, taw Reverb, taw Delay, taw Additive and taw Grain.
  `taw --install-plugins` copies them and their presets to your plugin folders, for other DAWs.
- Any plugin's settings by name, in its own units: `2 set b threshold -20`, `2 set ratio up 1`,
  `mix set a ceiling -1`, `3 set inst brightness 40`, `reset`; `2 set b` lists them. One undo each.
- Presets by what they're for: `2 preset b warm vocal`, `next`, `prev`, and alone the list, for any
  plugin with OpenPresets files.
- Agents can do both: `set_parameters`, `search_presets`, `get_preset`, `load_preset`.
- `taw --exec` could print a command's result blank, or an earlier one's, while a plugin was loading.
- Plugins that print to stdout (Waves) no longer write over the screen: it goes to
  `taw-stderr.log` with their stderr.
- macOS: once taw handed the keyboard back to the terminal, clicks in other apps could read as
  clicks in a plugin window, so every app you clicked lost the keyboard to the terminal until
  the session closed.

## [0.2.0] - 2026-11-01

The first public release: an early proof of concept, for Windows and macOS (Apple Silicon).
(0.1.0 was the first playable milestone, never released.)

- Recording-first timeline driven by the keyboard and a small command language (`2v-6`,
  `add Vox in2`, `1-3m`); the same commands run headless with `taw --exec` for scripts and agents.
- Audio, MIDI and sample tracks; VST3 instruments and effects (Audio Units too on macOS), five
  inserts and five sends per track, buses, latency compensation and a low-latency mode.
- Editing: copy, cut, paste, duplicate, consolidate, undo; markers; loop recording onto playlists;
  `Ctrl+Alt+↑/↓` makes the previous / next playlist the main.
- Clip fades and crossfades (`Ctrl+F` from the selection, `xfade`, `clip fade`), with a short
  declick on every clip edge.
- Automation lanes, written by hand or recorded from MIDI controllers.
- A sample library and browser, with a sound-alike map, in a window of its own: kind tabs, drag
  over the map to audition, auditions in time with the loop, "like this".
- Kits: sample tracks grouped on a bus, each on a pad; played from a pad controller or the
  keyboard's 4x4 (MPC layout), recorded as hits, with choke groups; built in the browser, where
  what you audition goes onto the lit pad.
- Video for scoring to picture, and bouncing with picture (`bv`).
- Bouncing to WAV and MP3.
- Importing Ableton Live sets.
- The audio hub (macOS): routing between apps and sessions through taw's own audio devices; the hub
  panel shows open sessions only (a closed one's routes come back with it).
- `click a` / `count a` for `always`; a blinking beat in the transport, the downbeat lit.
- Keys mode: a shortcut typed there (shift+R and the like) says, in red, how to leave it.
- The session screen: ←→ move between areas; the header names the audio device bounces play
  through, `alt+d` changes it. The hub comes first among devices, and taw's own app devices
  aren't offered to sessions.
- Keycast: a window showing the keys you press, for screen recordings.
- Agents in the open session: `taw --mcp` is an MCP server (Claude Code: `claude mcp add taw --
  taw --mcp`) that reads and edits the session open in a running taw, live: tracks, MIDI notes,
  hits, markers, automation (volume, pan, mute, sends, plugin parameters) and any command line,
  each one undo step. Never while playing or on what you just changed, and not on the track
  you're on or inside your selection until you've been away from the keys for 10 s. What an agent
  changes flashes violet; the title line shows who's connected and what their last edit did.
  Agents can list, make and open sessions (over an open one, taw asks you first). Agents never
  save.
