# Plan: hosted taw

Status (2026-12-26): an idea, talked through with the user. Nothing here is built or scheduled.

taw is headless so that it can one day run where people don't have to install it: in their own
cloud sessions first, then as a service with saved sessions and a connector, then as a web app.

## Who it's for

Producers and engineers. Agents make taw approachable, but what they're handling is a DAW:
"duck the pads 4 dB from the kick, 190 ms release" is a normal request, and what comes back is a
session with every move visible, editable and credited, not a finished file. The hosted version
keeps all of that.

## Decided

- The goal is a server with storage and a connector, then a hosted web app.
- **Saving sessions and coming back to them is the paid feature.** Trying it isn't.
- taw stays AGPL with no closed edition (`docs/design.md`, "Stack"). What's sold is the hosting.
- People's own third-party plugins don't run in the cloud. It uses taw's own, and bundled samples.

## Steps

Each is useful by itself.

| Step | What | Needs |
|---|---|---|
| 1 | **Remix in your own cloud session:** a repo with "Between" in it; start a session from it, ask for changes, get a bounce, a spectrogram and the credits | a Linux download; the repo, with instructions agents read by themselves |
| 2 | **Bundled samples** (below) | a starter set; a sampler plugin for pitched instruments |
| 3 | **A connector, sessions temporary:** the free tier | taw's MCP tools over the web; one isolated taw per person; limits; a way to listen |
| 4 | **Accounts and saved sessions:** the paid tier | sign-in, storage, version history, billing |
| 5 | **Desktop and cloud:** start on a phone, finish in the studio, send it back | sending a session both ways; rendering tracks whose plugins the cloud hasn't got |
| 6 | **Web app:** timeline, players and chat first | the same server as the connector |

## What there is already

Seen in a cloud session (4 cores, no screen or audio device), making three versions of "Between":

- taw and all its own plugins build and run headless on Linux. `docs/cloud-sessions.md` says how.
- A 2:32 song with 16 tracks bounces in 26 seconds on one core. Nothing has to run between edits.
- A session made only of MIDI and taw's plugins is under 1 MB without its bounces.
- Agents can check their work without hearing it (`get_analysis`).
- Credits say who asked for what. Remixes that keep them would carry a song's whole family tree.

## What's hard

- **The connection.** `taw --mcp` talks to a taw on the same machine. Hosted, it needs an
  address on the web, sign-in, and a taw started for whoever is calling.
- **Listening.** A connector gives back text and pictures. A bounce needs a private link to a page
  that plays it. That page can grow into the web app.
- **Keeping people apart.** taw reads and writes files by path, on purpose. Hosted, each person's
  taw can only be allowed to see their own folder, so isolate the whole process, not the commands.
- **Playing live.** Sound from a server arrives late: fine for listening back, poor for playing
  keys or recording. The first web app doesn't try. Recording stays on the desktop (step 5).

## Third-party plugins

There's no way round this in the cloud: they're licensed to a person's machine, few have Linux
builds, and running anything people upload isn't safe. Two things make it matter less:

- Step 5 renders those tracks to audio on the way up, so the cloud can mix around them. Their
  settings stay in the session, and they're live again back on the desktop.
- taw's own instruments and effects, with samples, have to be good enough to make a whole record.

## Bundled samples

They help in every step, and on the desktop too: today a new user has no sounds until they add some.

- **Drums can come first.** Sample tracks and kits already play one-shots, and the library already
  measures, sorts and searches them. It needs a folder that ships with taw and is indexed at once.
- **Instruments need a sampler.** A sample track plays one sound at its own pitch. A piano or
  strings need samples spread over keys and velocities: a ninth plugin (`taw Sampler`), reading
  SFZ, which these libraries mostly come in.
- **CC0 only, to start.** Songs made with them are then free of conditions, and nobody has to
  carry a credit line. Attribution licences are possible later, with the credits report listing them.
- **Keep the download small.** The full libraries are gigabytes. Ship a chosen starter set, and
  fetch larger packs when asked for.

Candidates. These are the licences and sizes their listings give; **read each one's own licence file
before shipping it**, and pin what's used in `THIRD_PARTY_NOTICES.md`.

| Library | What | Listed licence | Size |
|---|---|---|---|
| [VCSL](https://github.com/sgossner/VCSL) | orchestral and world instruments, percussion | CC0 | about 5 GB |
| [VCSL Keys](https://versilian-studios.com/vcsl-keys/) | ten keyboard instruments | CC0 | 680 MB |
| [Virtuosity Drums](https://www.kvraudio.com/product/virtuosity-drums-by-versilian-studios/details) | jazz kit, sticks | CC0 | not checked |
| [Big Rusty Drums](https://sfzinstruments.github.io/drums) | oversized 1980s kit | CC0 | about 2.3 GB |
| [Salamander Grand Piano](https://sfzinstruments.github.io/pianos/salamander) | concert grand | CC BY 3.0: needs credit, so not at first | not checked |

Be careful with "free" packs of sampled drum machines and records: free to download often isn't free
to pass on. taw Drums covers the 808 and 909.

## Licences

- AGPL lets us charge for hosting. People who use taw over a network have to be offered the source
  of the version they're using, changes included, so the hosted taw is built from the public repo.
- JUCE is used under its AGPL option. Anything closed that's built on it would need its paid licence.
- Worth a lawyer's hour before charging anyone: this, the terms for what people make and upload,
  and what "saved" promises.

## Open questions

1. What does the free tier keep: nothing, or the last session for some days?
2. Who pays for the agent: people bring their own (a connector in their Claude), or it's in the
   price (the web app's chat)? The connector is much cheaper to run.
3. Are remixes public, with their credits, or private unless shared?
4. How big may the starter samples make the download?

## Next

Step 1. It's the cheapest, every later step needs the Linux build, and it shows whether people want
to remix at all before there's a server to pay for.
