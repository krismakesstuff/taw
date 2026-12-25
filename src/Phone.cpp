// The phone link: a very small HTTP server (one page, one upload) for the local network.

#include "Phone.h"
#include "PhoneTls.h"

#include <qrcodegen.hpp>

#include <atomic>
#include <list>
#include <thread>

namespace taw
{
juce::File configFolder(); // Session.h

namespace
{
constexpr int firstPort = 8317, portsToTry = 12;
constexpr juce::int64 maxUpload = 500LL * 1024 * 1024;

// The page. One file: no scripts or styles from anywhere else.
const char* const page = R"html(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">
<title>taw</title>
<style>
  /* A control deck for a phone in one hand: a display, tiles a thumb high, and the transport
     (play, record) docked at the bottom where the thumb is. Text 16px and up in fields (smaller,
     and iOS zooms in on one). Amber is "on", red is recording. */
  :root { color-scheme: dark; --bg: #14161a; --tile: #262a31; --deep: #0c0d10; --ink: #e8e6e1; --dim: #9a9890; --amber: #ffb000; --red: #c8452f; }
  [hidden] { display: none !important; }
  html { -webkit-text-size-adjust: 100%; }
  body { max-width: 520px; margin: 0 auto; padding: 14px 12px calc(124px + env(safe-area-inset-bottom)); background: var(--bg); color: var(--ink); font: 16px/1.35 system-ui, sans-serif; touch-action: manipulation; -webkit-tap-highlight-color: transparent; }
  h1 { font-size: 18px; margin: 0; }
  p { margin: 0 0 12px; color: var(--dim); overflow-wrap: anywhere; }
  p b { color: var(--ink); }
  p.off { color: #e0705c; }
  a { color: var(--ink); }
  .top { display: flex; align-items: center; gap: 10px; margin: 0 0 10px; }
  .top #session { flex: 1; min-width: 0; margin: 0; font-size: 14px; }
  .icon { flex: none; display: flex; align-items: center; justify-content: center; width: 48px; height: 48px; border-radius: 12px; background: var(--tile); color: var(--ink); }
  input[type=file] { display: none; }

  .deck { display: grid; grid-template-columns: repeat(6, 1fr); gap: 8px; margin: 0 0 10px; }
  .lcd { grid-column: span 6; display: flex; align-items: center; gap: 12px; min-height: 88px; padding: 8px 10px 8px 16px; box-sizing: border-box; border: 1px solid var(--tile); border-radius: 14px; background: var(--deep); }
  .lcd label { display: flex; flex-direction: column; color: var(--dim); font-size: 12px; letter-spacing: 0.1em; }
  #bpm { width: 96px; padding: 0; border: 0; background: none; color: var(--amber); font: 700 44px/1.1 ui-monospace, Consolas, monospace; -moz-appearance: textfield; }
  #bpm::-webkit-inner-spin-button { -webkit-appearance: none; }
  #bpm:disabled { color: var(--ink); opacity: 1; }
  #pulse, #idle { flex: 1; text-align: right; }
  #pulse { padding: 8px 12px; border-radius: 10px; }
  #pulse.beat { background: var(--ink); color: var(--bg); }
  #pulse.beat.one { background: var(--amber); color: var(--bg); }
  #pulse b { display: block; font: 700 36px/1 ui-monospace, Consolas, monospace; }
  #pulse small { font-size: 13px; opacity: 0.75; }
  #pulse:not([hidden]) + #idle { display: none; }
  #idle { padding-right: 6px; color: var(--dim); font-size: 13px; }

  .tile { grid-column: span 3; display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 2px; min-height: 62px; padding: 6px; box-sizing: border-box; border: 0; border-radius: 14px; background: var(--tile); color: var(--ink); font: 600 16px/1.2 system-ui, sans-serif; text-align: center; }
  .tile small { font-weight: 400; font-size: 12px; color: var(--dim); }
  .tile:disabled { opacity: 0.5; }
  .tile.on, .tog input:checked + span { background: var(--amber); color: var(--bg); }
  .tile.on small, .tog input:checked + span small { color: var(--bg); opacity: 0.7; }
  .tile.hit { background: var(--ink); color: var(--bg); transform: scale(0.97); }
  .tile.hit small { color: var(--bg); }
  .tog { padding: 0; background: none; }
  .tog input { position: absolute; opacity: 0; }
  .tog span { display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 2px; width: 100%; min-height: 62px; padding: 6px; box-sizing: border-box; border-radius: 14px; background: var(--tile); }
  .togs { display: grid; grid-auto-flow: column; grid-auto-columns: 1fr; gap: 8px; margin: 0 0 10px; }
  .seg { grid-column: span 6; display: flex; align-items: center; gap: 4px; padding: 6px 6px 6px 14px; border-radius: 14px; background: var(--tile); }
  .seg span { margin-right: 6px; color: var(--dim); font-size: 14px; }
  .seg button { flex: 1; min-height: 48px; padding: 0; border: 0; border-radius: 10px; background: none; color: var(--ink); font: 600 16px system-ui, sans-serif; }
  .seg button.on { background: var(--amber); color: var(--bg); }
  select { width: 100%; min-height: 54px; margin: 0 0 10px; padding: 10px 12px; border: 0; border-radius: 14px; background: var(--tile); color: var(--ink); font: inherit; }
  .deck select { grid-column: span 3; margin: 0; font-size: 15px; }
  #soundNote { font-size: 14px; }

  /* What the take becomes: three tabs, and under them the chosen one's own settings. */
  .what { display: flex; gap: 4px; margin: 0; }
  .what label { flex: 1; }
  .what input { position: absolute; opacity: 0; }
  .what b { display: block; padding: 14px 4px; border-radius: 14px 14px 0 0; background: #1b1e23; color: var(--dim); text-align: center; font-weight: 600; }
  .what input:checked + b { background: var(--tile); color: var(--ink); box-shadow: inset 0 3px 0 var(--amber); }
  #panel { margin: 0 0 10px; padding: 12px 12px 2px; border-radius: 0 0 14px 14px; background: var(--tile); }
  #panel select { background: var(--bg); }
  #hint { font-size: 14px; margin: 0 0 10px; }

  .dock { position: fixed; left: 0; right: 0; bottom: 0; display: flex; gap: 10px; padding: 18px max(12px, calc(50% - 248px)) calc(12px + env(safe-area-inset-bottom)); background: linear-gradient(transparent, var(--bg) 24%); }
  .big { flex: 1; display: flex; align-items: center; justify-content: center; gap: 12px; height: 84px; padding: 0 10px; box-sizing: border-box; border: 0; border-radius: 18px; background: var(--tile); color: var(--ink); font: 700 20px/1.15 system-ui, sans-serif; }
  .big span { display: flex; flex-direction: column; align-items: flex-start; }
  .big small { font-weight: 400; font-size: 12px; opacity: 0.75; }
  .big i { flex: none; width: 18px; height: 18px; background: currentColor; }
  .big:disabled { opacity: 0.5; }
  #play i { clip-path: polygon(0 0, 100% 50%, 0 100%); }
  #play.on { background: var(--amber); color: var(--bg); }
  #play.on i { clip-path: none; border-radius: 2px; }
  .rec { flex: 1.5; background: var(--red); color: #fff; }
  .rec i { border-radius: 50%; }
  .rec.on { background: var(--ink); color: var(--bg); }
  .rec.on i { border-radius: 2px; }

  .button { display: block; box-sizing: border-box; width: 100%; margin: 0 0 12px; padding: 18px; border: 0; border-radius: 14px; text-align: center; font: inherit; font-weight: 600; }
  .pick { background: var(--tile); color: var(--ink); }
  ul { list-style: none; margin: 14px 0 0; padding: 0; }
  li { padding: 12px 0; border-top: 1px solid var(--tile); overflow-wrap: anywhere; }
  li small { display: block; color: var(--dim); }
  li.ok small { color: #7fbf7f; }
  li.bad small { color: #e0705c; }
  .bar { height: 4px; margin-top: 8px; border-radius: 2px; background: var(--tile); }
  .bar i { display: block; height: 4px; width: 0; border-radius: 2px; background: var(--ink); }
</style>
</head>
)html" R"html(<body>
<div class="top">
  <h1>taw</h1>
  <p id="session">&nbsp;</p>
  <label class="icon" id="up" aria-label="Upload a file" title="Upload a file"><svg width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M12 16V4M7 9l5-5 5 5M4 16v3a1 1 0 0 0 1 1h14a1 1 0 0 0 1-1v-3"/></svg><input id="pick" type="file" accept="audio/*,.m4a,.mp3,.wav,.aac,.flac,.ogg,.aif,.aiff,.wma" multiple></label>
</div>
<div id="gone" hidden>
  <p id="why" class="off"></p>
  <button id="shut" class="button pick">Close this tab</button>
  <p id="shutNote">This page comes back by itself if taw does.</p>
</div>
<div id="main">
<div class="deck">
  <div class="lcd live" hidden>
    <label><input id="bpm" type="number" min="40" max="240" step="1" inputmode="numeric">BPM</label>
    <div id="pulse" hidden><b id="count"></b><small id="counting"></small></div>
    <div id="idle">Listen plays the click<br>Tap sets the tempo</div>
  </div>
  <button id="tap" type="button" class="tile live" hidden>Tap<small>the tempo</small></button>
  <button id="hear" type="button" class="tile live" hidden>Listen<small>the click</small></button>
  <div class="seg" id="barsSeg">
    <span>Loop</span>
    <button type="button" data-v="0">free</button>
    <button type="button" data-v="2">2</button>
    <button type="button" data-v="4">4</button>
    <button type="button" data-v="8">8</button>
    <button type="button" data-v="16">16</button>
  </div>
  <input id="bars" type="hidden" value="8">
  <select id="key"></select>
  <select id="sound" class="live" hidden>
    <option value="plain">click: plain</option>
    <option value="root">click: root note</option>
    <option value="chord">click: the chord</option>
  </select>
</div>
<p id="soundNote" hidden>No key yet: pick one, or the click stays plain until a sung part finds it.</p>
<div class="what" role="tablist">
  <label><input type="radio" name="as" value="audio" checked><b>Recording</b></label>
  <label><input type="radio" name="as" value="drums"><b>Drums</b></label>
  <label><input type="radio" name="as" value="notes"><b>Notes</b></label>
</div>
<div id="panel">
  <select id="inst" hidden></select>
  <select id="part" hidden>
    <option value="melody">a melody: the notes you sing</option>
    <option value="chords">chords: each note you sing is a chord's root</option>
  </select>
  <select id="drum" hidden>
    <option value="">the whole kit: taw tells the drums apart</option>
    <option value="kick">kick: every hit is a kick</option>
    <option value="snare">snare: every hit is a snare</option>
    <option value="hihat">hi-hat: every hit is a hat</option>
    <option value="perc">percussion: every hit on one perc track</option>
    <option value="other">other: every hit on one track, for a sample of yours</option>
  </select>
  <select id="scale" hidden>
    <option value="chromatic">snap to: chromatic (as sung)</option>
    <option value="key">snap to: the key's own scale</option>
    <option value="major">snap to: major</option>
    <option value="minor">snap to: minor</option>
    <option value="major pentatonic">snap to: major pentatonic</option>
    <option value="minor pentatonic">snap to: minor pentatonic</option>
  </select>
  <p id="hint"></p>
</div>
<div class="togs">
  <label class="tile tog" id="gridRow" hidden><input id="grid" type="checkbox" checked><span>Grid<small>snap to sixteenths</small></span></label>
  <label class="tile tog"><input id="after" type="checkbox" checked><span>Play back<small>when the take is in</small></span></label>
  <label class="tile tog live" hidden><input id="during" type="checkbox"><span>Click in take<small>for headphones</small></span></label>
</div>
<p id="plain" hidden>To record here with a count-in, open <a id="secure">the secure page</a> (the phone asks once whether to go on).</p>
<div class="dock">
  <button id="go" type="button" class="big rec"><i></i><span><b id="goText">Record</b><small id="goNote">with a count-in</small></span></button>
  <label class="big rec" id="old"><i></i><span><b>Record now</b><small>the phone's recorder</small></span><input id="record" type="file" accept="audio/*" capture></label>
  <button id="play" type="button" class="big"><i></i><span><b id="playText">Play</b><small>the loop in taw</small></span></button>
  <button id="cancel" type="button" class="big" hidden><span><b>Cancel</b><small>nothing is sent</small></span></button>
</div>
</div>
<ul id="list"></ul>
)html" R"html(<script>
  const list = document.getElementById('list');
  const session = document.getElementById('session');
  const home = location.pathname.replace (/\/$/, '');
  let queue = Promise.resolve();

  // Which session this goes into, asked again every few seconds (it can change, or taw can go).
  function showSession (name, reached) {
    session.className = reached ? '' : 'off';
    session.textContent = '';

    if (! reached)
      session.textContent = "can't reach taw (is the phone link still on?)";
    else if (name) {
      session.append ('Recordings go into ');
      const b = document.createElement ('b');
      b.textContent = name;
      session.append (b);
    }
    else
      session.textContent = 'No session open in taw: recordings wait for one.';
  }

  // The session closed in taw, or taw can't be reached any more: the page says so in place of
  // its controls (a take being recorded is left to finish first). It comes back if taw does.
  const main = document.getElementById('main'), gone = document.getElementById('gone');
  const shutNote = document.getElementById('shutNote');
  let hadSession = false, misses = 0;

  function showGone (why) {
    if (why && typeof take !== 'undefined' && take)
      return;

    if (why) {
      stopTrial();
      document.getElementById('why').textContent = why;
    }
    else if (! gone.hidden)
      shutNote.textContent = 'This page comes back by itself if taw does.';

    gone.hidden = ! why;
    main.hidden = document.getElementById('up').hidden = !! why;
  }

  // A page the phone opened itself (from the QR code) often may not close its own tab.
  document.getElementById('shut').addEventListener ('click', () => {
    window.close();
    setTimeout (() => { shutNote.textContent = "The browser won't let this page close itself: close the tab from its tab list."; }, 400);
  });

  function ask () {
    const stop = new AbortController(), timer = setTimeout (() => stop.abort(), 2500);

    fetch (home + '/session', { cache: 'no-store', signal: stop.signal })
      .then (r => r.ok ? r.text() : Promise.reject())
      .then (name => {
        misses = 0;
        hadSession = hadSession || !! name;
        showSession (name, true);
        showGone (! name && hadSession ? 'The taw session closed.' : '');
      })
      .catch (() => {
        showSession ('', false);

        if (++misses >= 2)
          showGone ('Lost the connection to taw.');
      })
      .then (() => clearTimeout (timer));
  }

  ask();
  setInterval (ask, 3000);

  // What the recording is to become: remembered on this phone.
  const inst = document.getElementById('inst');
  const hint = document.getElementById('hint');
  const kept = key => { try { return localStorage.getItem (key); } catch (e) { return null; } };
  const keep = (key, value) => { try { localStorage.setItem (key, value); } catch (e) {} };
  const chosen = () => document.querySelector ('input[name=as]:checked').value;

  // Notes kept to a key (so one sung part agrees with the next), and everything on the grid:
  // both on unless turned off here.
  const keyBox = document.getElementById('key'), gridRow = document.getElementById('gridRow'), gridBox = document.getElementById('grid');
  const keyAuto = document.createElement ('option');
  keyAuto.value = 'auto';
  keyAuto.textContent = 'key: auto';
  keyBox.append (keyAuto);

  for (const mode of ['major', 'minor'])
    for (const root of ['C', 'C#', 'D', 'Eb', 'E', 'F', 'F#', 'G', 'Ab', 'A', 'Bb', 'B'])
      keyBox.append (new Option ('key: ' + root + ' ' + mode, root + ' ' + mode));

  keyBox.value = kept ('taw.key') || 'auto';
  if (keyBox.selectedIndex < 0) keyBox.value = 'auto';
  keyBox.addEventListener ('change', () => keep ('taw.key', keyBox.value));
  const scaleBox = document.getElementById('scale');
  scaleBox.value = kept ('taw.scale') || 'chromatic';
  if (scaleBox.selectedIndex < 0) scaleBox.value = 'chromatic';
  scaleBox.addEventListener ('change', () => keep ('taw.scale', scaleBox.value));
  gridBox.checked = kept ('taw.grid') !== '0';
  gridBox.addEventListener ('change', () => keep ('taw.grid', gridBox.checked ? '1' : '0'));

  const drumBox = document.getElementById('drum');
  drumBox.value = kept ('taw.drum') || '';
  if (drumBox.selectedIndex < 0) drumBox.value = '';
  drumBox.addEventListener ('change', () => { keep ('taw.drum', drumBox.value); showChoice(); });

  const partBox = document.getElementById('part');
  partBox.value = kept ('taw.part') || 'melody';
  if (partBox.selectedIndex < 0) partBox.value = 'melody';
  partBox.addEventListener ('change', () => { keep ('taw.part', partBox.value); showChoice(); });

  function showChoice () {
    const as = chosen();
    inst.hidden = as !== 'notes';
    drumBox.hidden = as !== 'drums';
    partBox.hidden = as !== 'notes';
    scaleBox.hidden = as !== 'notes';
    gridRow.hidden = as === 'audio';
    hint.textContent = as === 'drums' ? (drumBox.value ? 'One drum at a time: every hit goes on one track, with the recording beside it, muted.'
                                         : 'Beatbox it: kicks, snares, hats. taw puts the hits on drum tracks, with the recording beside them, muted.')
                     : as === 'notes' ? (partBox.value === 'chords' ? 'Hum or sing the roots. taw writes a chord of the key on each, with the recording beside them, muted.'
                                                    : 'Hum or sing it. taw writes the notes for the instrument, with the recording beside them, muted.')
                     : 'The recording goes on a track as it is.';
  }

  for (const radio of document.querySelectorAll ('input[name=as]')) {
    radio.checked = radio.value === (kept ('taw.as') || 'audio');
    radio.addEventListener ('change', () => { keep ('taw.as', chosen()); showChoice(); });
  }

  inst.addEventListener ('change', () => keep ('taw.inst', inst.value));

  fetch (home + '/instruments', { cache: 'no-store' })
    .then (r => r.ok ? r.text() : '')
    .then (text => {
      const none = document.createElement ('option');
      none.value = '';
      none.textContent = 'no instrument yet (pick in taw)';
      inst.append (none);

      for (const name of text.split ('\n').filter (n => n)) {
        const o = document.createElement ('option');
        o.value = o.textContent = name;
        inst.append (o);
      }

      inst.value = kept ('taw.inst') || '';

      if (inst.selectedIndex < 0)
        inst.value = '';
    })
    .catch (() => {});

  showChoice();

  function send (file, click) {
    const as = chosen(), instrument = as === 'notes' ? inst.value : as === 'drums' ? drumBox.value : '';
    const clicked = (click ? '&at=' + click.at.toFixed (4) + '&bpm=' + click.bpm : '')
                  + '&grid=' + (gridBox.checked ? 1 : 0) + '&key=' + encodeURIComponent (keyBox.value) + '&scale=' + encodeURIComponent (scaleBox.value) + (as === 'notes' && partBox.value === 'chords' ? '&part=chords' : '')
                  + '&bars=' + document.getElementById('bars').value + (document.getElementById('after').checked ? '&play=1' : '');
    const row = document.createElement('li');
    const note = document.createElement('small');
    const bar = document.createElement('div');
    const fill = document.createElement('i');
    row.textContent = file.name;
    note.textContent = 'waiting';
    bar.className = 'bar';
    bar.appendChild (fill);
    row.appendChild (note);
    row.appendChild (bar);
    list.prepend (row);

    queue = queue.then (() => new Promise (done => {
      const x = new XMLHttpRequest();
      x.open ('POST', home + '/up?name=' + encodeURIComponent (file.name) + '&as=' + as + '&inst=' + encodeURIComponent (instrument) + clicked);
      x.upload.onprogress = e => {
        if (e.lengthComputable) {
          fill.style.width = (100 * e.loaded / e.total) + '%';
          note.textContent = 'sending ' + Math.round (100 * e.loaded / e.total) + '%';
        }
      };
      x.onload = () => {
        const ok = x.status === 200;
        row.className = ok ? 'ok' : 'bad';
        note.textContent = ok ? (x.responseText ? 'in ' + x.responseText : 'in taw, waiting for a session') + (as === 'audio' ? '' : ', being made into ' + as)
                              : (x.responseText || 'taw said no');
        bar.remove();
        done();
      };
      x.onerror = () => {
        row.className = 'bad';
        note.textContent = "couldn't reach taw (is the phone link still on?)";
        bar.remove();
        done();
      };
      x.send (file);
    }));
  }

  for (const id of ['record', 'pick'])
    document.getElementById (id).addEventListener ('change', e => {
      for (const f of e.target.files) send (f);
      e.target.value = '';
    });

)html" /* (in pieces: a compiler's limit on one string) */ R"html(
  // Recording here, to a click: a bar counted in at the session's tempo, then the take, which
  // starts on beat one. Only a secure page may record (the https address).
  const canRecord = window.isSecureContext && navigator.mediaDevices && navigator.mediaDevices.getUserMedia
                    && (window.AudioContext || window.webkitAudioContext);
  const bpmBox = document.getElementById('bpm'), during = document.getElementById('during'), go = document.getElementById('go');
  const pulse = document.getElementById('pulse'), count = document.getElementById('count'), counting = document.getElementById('counting');
  const cancel = document.getElementById('cancel'), goText = document.getElementById('goText'), goNote = document.getElementById('goNote');
  const tapBox = document.getElementById('tap'), hear = document.getElementById('hear');
  const soundBox = document.getElementById('sound'), soundNote = document.getElementById('soundNote');
  let beatsPerBar = 4, bpmTouched = false, take = null, sessionKey = '';

  go.hidden = ! canRecord;
  for (const live of document.querySelectorAll ('.live')) live.hidden = ! canRecord;
  document.getElementById('old').hidden = !! canRecord;

  if (! canRecord && location.protocol === 'http:') {
    document.getElementById('plain').hidden = false;
    document.getElementById('secure').href = 'https://' + location.host + location.pathname;
  }

  during.checked = kept ('taw.during') === '1';
  during.addEventListener ('change', () => keep ('taw.during', during.checked ? '1' : '0'));
  bpmBox.addEventListener ('input', () => { bpmTouched = true; keep ('taw.bpm', bpmBox.value); });

  // The session's tempo; with nothing in the session yet, the phone's own (the take sets it).
  function askTempo () {
    fetch (home + '/tempo', { cache: 'no-store' })
      .then (r => r.ok ? r.text() : Promise.reject())
      .then (text => {
        const parts = text.split (' ');
        const bpm = Math.round (parseFloat (parts[0]) || 120), empty = parts[2] === '1';
        beatsPerBar = parseInt (parts[1]) || 4;
        const key = parts.slice (3).join (' ');
        keyAuto.textContent = key ? 'key: auto (' + key + ')' : 'key: auto';
        sessionKey = key;
        showSound();

        if (take)
          return;

        bpmBox.disabled = tapBox.disabled = ! empty;

        if (! empty)
          bpmBox.value = bpm;
        else if (! bpmTouched)
          bpmBox.value = kept ('taw.bpm') || bpm;
      })
      .catch (() => {});
  }

  if (canRecord) {
    askTempo();
    setInterval (askTempo, 4000);
  }

  // The microphone's samples, each block with the time (the audio clock's) of its first.
  const tap = 'registerProcessor ("tap", class extends AudioWorkletProcessor {'
            + '  process (inputs) {'
            + '    const x = inputs[0] && inputs[0][0];'
            + '    if (x) this.port.postMessage ({ time: currentTime, samples: x.slice (0) });'
            + '    return true;'
            + '  }'
            + '});';

  function wav (samples, rate) {
    const view = new DataView (new ArrayBuffer (44 + 2 * samples.length));
    const text = (at, s) => { for (let i = 0; i < s.length; ++i) view.setUint8 (at + i, s.charCodeAt (i)); };
    text (0, 'RIFF'); view.setUint32 (4, 36 + 2 * samples.length, true); text (8, 'WAVE'); text (12, 'fmt ');
    view.setUint32 (16, 16, true); view.setUint16 (20, 1, true); view.setUint16 (22, 1, true);
    view.setUint32 (24, rate, true); view.setUint32 (28, 2 * rate, true); view.setUint16 (32, 2, true); view.setUint16 (34, 16, true);
    text (36, 'data'); view.setUint32 (40, 2 * samples.length, true);

    for (let i = 0; i < samples.length; ++i)
      view.setInt16 (44 + 2 * i, Math.max (-32768, Math.min (32767, Math.round (samples[i] * 32767))), true);

    return view.buffer;
  }

  // The key the click's notes are in: the one chosen for sung parts, or the session's. None: null.
  function clickKey () {
    const m = /^([A-G])([#b]?) (major|minor)/.exec (keyBox.value === 'auto' ? sessionKey : keyBox.value);
    return m ? { root: ({ C: 0, D: 2, E: 4, F: 5, G: 7, A: 9, B: 11 }[m[1]] + (m[2] === '#' ? 1 : m[2] === 'b' ? 11 : 0)) % 12, minor: m[3] === 'minor' } : null;
  }

  function showSound () {
    soundNote.hidden = soundBox.value === 'plain' || !! clickKey();
  }

  // One click, on a beat of the bar (0: beat one). Plain, or a note to sing to: the key's root
  // (an octave up on beat one), or its chord a note a beat (root, third, fifth, third).
  function tick (ctx, time, beat) {
    const osc = ctx.createOscillator(), gain = ctx.createGain();
    const key = soundBox.value === 'plain' ? null : clickKey();
    let length = 0.045, level = 0.9, rise = 0.002;

    if (key) {
      const third = key.minor ? 3 : 4;
      const up = soundBox.value === 'chord' ? [0, third, 7, third][beat % 4] : beat === 0 ? 12 : 0;
      osc.type = 'triangle';
      osc.frequency.value = 261.626 * Math.pow (2, (key.root + up) / 12); // the root from middle C up
      length = 0.22; rise = 0.004;
      level = beat === 0 ? 0.9 : 0.6;
    }
    else
      osc.frequency.value = beat === 0 ? 1760 : 1175;

    gain.gain.setValueAtTime (0.0001, time);
    gain.gain.exponentialRampToValueAtTime (level, time + rise);
    gain.gain.exponentialRampToValueAtTime (0.0001, time + length);
    osc.connect (gain).connect (ctx.destination);
    osc.start (time);
    osc.stop (time + length + 0.02);
    return gain;
  }

  const bpmNow = () => Math.max (40, Math.min (240, Math.round (parseFloat (bpmBox.value) || 120)));

  async function begin () {
    stopTrial();
    hear.disabled = tapBox.disabled = true;
    const bpm = bpmNow();
    const t = { bpm, bar: beatsPerBar, beat: 60 / bpm, blocks: [], next: 0, loop: parseInt (barsBox.value) || 0 };

    if (rolling === 'playing')
      transport ('stop'); // taw's speakers would be in the take
    t.stream = await navigator.mediaDevices.getUserMedia ({ audio: { echoCancellation: false, noiseSuppression: false, autoGainControl: false, channelCount: 1 } });
    t.ctx = new (window.AudioContext || window.webkitAudioContext)();
    await t.ctx.resume();
    const source = t.ctx.createMediaStreamSource (t.stream), silent = t.ctx.createGain();
    silent.gain.value = 0;

    if (t.ctx.audioWorklet) {
      const url = URL.createObjectURL (new Blob ([tap], { type: 'application/javascript' }));
      await t.ctx.audioWorklet.addModule (url);
      URL.revokeObjectURL (url);
      t.node = new AudioWorkletNode (t.ctx, 'tap', { numberOfInputs: 1, numberOfOutputs: 1, channelCount: 1 });
      t.node.port.onmessage = e => t.blocks.push (e.data);
    }
    else {
      // An older browser: bigger blocks, their time less sure.
      t.node = t.ctx.createScriptProcessor (2048, 1, 1);
      t.node.onaudioprocess = e => t.blocks.push ({ time: e.playbackTime - 2 * 2048 / t.ctx.sampleRate, samples: e.inputBuffer.getChannelData (0).slice (0) });
    }

    source.connect (t.node).connect (silent).connect (t.ctx.destination);

    // A click is heard, and a sound made to it comes back, a little late: the way out and the way in.
    const settings = t.stream.getAudioTracks()[0].getSettings ? t.stream.getAudioTracks()[0].getSettings() : {};
    const known = (t.ctx.outputLatency || 0) + (settings.latency || 0);
    t.late = known > 0 ? known + (t.ctx.baseLatency || 0) : 0.03;
    t.start = t.ctx.currentTime + 0.25;
    t.one = t.start + t.bar * t.beat; // beat one of the take

    // Clicks, set a little ahead of time: the count-in, and on through the take if asked for.
    t.timer = setInterval (() => {
      for (; t.start + t.next * t.beat < t.ctx.currentTime + 0.4; ++t.next)
        if (t.next < t.bar || during.checked)
          tick (t.ctx, t.start + t.next * t.beat, t.next % t.bar);

      // A loop's take ends itself, at the end of its last bar (and a moment: what's played comes back late).
      if (t.loop && t.ctx.currentTime >= t.one + t.loop * t.bar * t.beat + t.late + 0.15)
        finish (t, true);
    }, 50);

    const show = () => {
      if (take !== t)
        return;

      const beats = (t.ctx.currentTime - (t.ctx.outputLatency || 0) - t.start) / t.beat, whole = Math.floor (beats);
      const lit = beats >= 0 && beats - whole < 0.25;
      pulse.className = lit ? (((whole % t.bar) + t.bar) % t.bar === 0 ? 'beat one' : 'beat') : '';
      count.textContent = whole < 0 ? '' : whole < t.bar ? String (t.bar - whole) : String (whole % t.bar + 1);
      counting.textContent = whole < t.bar ? 'counting in' : 'recording: bar ' + Math.floor (whole / t.bar) + (t.loop ? ' of ' + t.loop : '');
      requestAnimationFrame (show);
    };

    take = t;
    showRolling (rolling);
    pulse.hidden = false;
    cancel.hidden = false;
    goText.textContent = 'Stop';
    goNote.textContent = 'and send';
    go.classList.add ('on');
    requestAnimationFrame (show);
  }

  function finish (t, sendIt) {
    clearInterval (t.timer);
    const until = t.ctx.currentTime;
    t.stream.getTracks().forEach (track => track.stop());
    t.node.disconnect();
    const rate = t.ctx.sampleRate;
    t.ctx.close();
    take = null;
    showRolling (rolling);
    pulse.hidden = true;
    cancel.hidden = true;
    hear.disabled = false;
    tapBox.disabled = bpmBox.disabled;
    goText.textContent = 'Record';
    goNote.textContent = 'with a count-in';
    go.classList.remove ('on');

    // From a tenth of a second before beat one (as it came back in): a first hit a touch early is kept.
    const lead = 0.1, from = t.one + t.late - lead;

    if (! sendIt || ! t.blocks.length || until < t.one + 0.3)
      return;

    let total = 0;
    for (const b of t.blocks) total += b.samples.length;
    const all = new Float32Array (total);
    let at = 0;
    for (const b of t.blocks) { all.set (b.samples, at); at += b.samples.length; }

    const skip = Math.max (0, Math.round ((from - t.blocks[0].time) * rate));
    const stamp = new Date(), two = n => String (n).padStart (2, '0');
    const name = 'take ' + two (stamp.getHours()) + '-' + two (stamp.getMinutes()) + '-' + two (stamp.getSeconds()) + '.wav';
    const file = new File ([wav (all.subarray (Math.min (skip, total)), rate)], name, { type: 'audio/wav' });
    send (file, { at: lead - Math.max (0, (t.blocks[0].time - from)), bpm: t.bpm });
  }

  // Stops and throws the take away.
  cancel.addEventListener ('click', () => { if (take) finish (take, false); });

  go.addEventListener ('click', () => {
    if (take)
      return finish (take, true);

    go.disabled = true;
    begin().catch (e => {
      hear.disabled = false;
      tapBox.disabled = bpmBox.disabled;
      const row = document.createElement('li'), note = document.createElement('small');
      row.className = 'bad';
      row.textContent = "couldn't record";
      note.textContent = e && e.name === 'NotAllowedError' ? 'the browser was told not to let this page use the microphone' : String (e && e.message || e);
      row.appendChild (note);
      list.prepend (row);
    }).then (() => { go.disabled = false; });
  });

)html" R"html(
  // The click on its own, before a take: to hear the tempo and the key, with no microphone. It
  // goes by the tempo box beat by beat, so typing or tapping a new tempo is heard at once.
  let trial = null;

  function stopTrial () {
    if (! trial)
      return;

    clearInterval (trial.timer);
    trial.ctx.close();
    trial = null;
    hear.firstChild.nodeValue = 'Listen';
    hear.classList.remove ('on');
    pulse.hidden = true;
  }

  function startTrial () {
    const a = { ctx: new (window.AudioContext || window.webkitAudioContext)(), n: 0, ahead: [] };
    a.ctx.resume();
    a.next = a.ctx.currentTime + 0.1;

    // Clicks set only a little ahead, so a change of tempo isn't kept waiting.
    a.fill = () => {
      for (; a.next < a.ctx.currentTime + 0.2; ++a.n) {
        a.ahead.push ({ time: a.next, n: a.n, node: tick (a.ctx, a.next, a.n % beatsPerBar) });
        a.next += 60 / bpmNow();
      }

      while (a.ahead.length > 8)
        a.ahead.shift();
    };

    const show = () => {
      if (trial !== a)
        return;

      const now = a.ctx.currentTime - (a.ctx.outputLatency || 0);
      let last = null;
      for (const b of a.ahead) if (b.time <= now) last = b;
      pulse.className = last && now - last.time < 0.12 ? (last.n % beatsPerBar === 0 ? 'beat one' : 'beat') : '';
      count.textContent = last ? String (last.n % beatsPerBar + 1) : '';
      counting.textContent = 'the click at ' + bpmNow();
      requestAnimationFrame (show);
    };

    trial = a;
    a.timer = setInterval (a.fill, 40);
    a.fill();
    hear.firstChild.nodeValue = 'Stop';
    hear.classList.add ('on');
    pulse.hidden = false;
    requestAnimationFrame (show);
  }

  hear.addEventListener ('click', () => { if (trial) stopTrial(); else if (! take) startTrial(); });

  soundBox.value = kept ('taw.sound') || 'plain';
  if (soundBox.selectedIndex < 0 || ! canRecord) soundBox.value = 'plain';
  soundBox.addEventListener ('change', () => { keep ('taw.sound', soundBox.value); showChoice(); showSound(); });
  keyBox.addEventListener ('change', showSound);
  showChoice();
  showSound();

  // Tap the tempo: the beat of the last few taps (a pause of two seconds starts over). While the
  // click is being heard it falls in with the taps: each tap is a beat, the next click one beat on.
  let taps = [];

  tapBox.addEventListener ('pointerdown', e => {
    e.preventDefault();

    if (tapBox.disabled)
      return;

    const now = performance.now();

    // Lit for a moment: this tap counted.
    tapBox.classList.add ('hit');
    clearTimeout (tapBox.lit);
    tapBox.lit = setTimeout (() => tapBox.classList.remove ('hit'), 110);

    if (taps.length && now - taps[taps.length - 1] > 2000)
      taps = [];

    taps.push (now);

    if (taps.length > 1) {
      const from = Math.max (0, taps.length - 7);
      const bpm = Math.round (60000 * (taps.length - 1 - from) / (now - taps[from]));
      bpmBox.value = Math.max (40, Math.min (240, bpm));
      bpmTouched = true;
      keep ('taw.bpm', bpmBox.value);
    }

    if (trial) {
      const a = trial, at = a.ctx.currentTime;
      a.ahead = a.ahead.filter (b => b.time <= at + 0.01 || (b.node.disconnect(), false));
      a.n = taps.length;
      a.next = at + 60 / bpmNow();
    }
  });

  // taw's transport, from here: the loop the takes make (from the bar they all start on, as many
  // bars as chosen), played in taw, out of its speakers. A take stops it first.
  const barsBox = document.getElementById('bars'), playBox = document.getElementById('play'), afterBox = document.getElementById('after');
  let rolling = '';

  // The loop's length: one of a row of buttons.
  function showBars (value) {
    barsBox.value = value;

    for (const b of document.querySelectorAll ('#barsSeg button'))
      b.classList.toggle ('on', b.dataset.v === value);
  }

  for (const b of document.querySelectorAll ('#barsSeg button'))
    b.addEventListener ('click', () => { showBars (b.dataset.v); keep ('taw.bars', b.dataset.v); });

  showBars (['0', '2', '4', '8', '16'].includes (kept ('taw.bars')) ? kept ('taw.bars') : '8');
  afterBox.checked = kept ('taw.after') !== '0';
  afterBox.addEventListener ('change', () => keep ('taw.after', afterBox.checked ? '1' : '0'));

  function showRolling (state) {
    rolling = state;
    document.getElementById('playText').textContent = state === 'playing' ? 'Stop' : state === 'recording' ? 'Recording' : 'Play';
    playBox.classList.toggle ('on', state === 'playing');
    playBox.disabled = state === 'recording';
    playBox.hidden = !! take; // Cancel has its place
  }

  // Asks for play or stop, or (nothing asked) what taw is doing.
  function transport (what) {
    return fetch (home + '/transport' + (what ? '?do=' + what + '&bars=' + barsBox.value : ''), { method: what ? 'POST' : 'GET', cache: 'no-store' })
      .then (r => r.ok ? r.text() : Promise.reject())
      .then (state => { if (! what) showRolling (state); })
      .catch (() => {});
  }

  playBox.addEventListener ('click', () => {
    const what = rolling === 'playing' ? 'stop' : 'play';
    showRolling (what === 'play' ? 'playing' : 'stopped');
    transport (what).then (() => setTimeout (transport, 300));
  });

  transport();
  setInterval (() => transport(), 1000);
</script>
</body>
</html>
)html";

// 10.x, 172.16-31.x, 192.168.x, 169.254.x (link-local) and this machine itself.
bool isLocalAddress (const juce::String& address)
{
    const auto parts = juce::StringArray::fromTokens (address, ".", "");

    if (parts.size() != 4)
        return address == "::1";

    const int a = parts[0].getIntValue(), b = parts[1].getIntValue();
    return a == 10 || a == 127 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) || (a == 169 && b == 254);
}

// This machine's address on the local network: a home network's 192.168 first, then 10, then
// 172.16-31 (which virtual adapters like to take).
juce::String localAddress()
{
    juce::String best;
    int bestRank = 99;

    for (const auto& ip : juce::IPAddress::getAllAddresses (false))
    {
        const auto text = ip.toString();
        const auto parts = juce::StringArray::fromTokens (text, ".", "");

        if (parts.size() != 4 || ! isLocalAddress (text))
            continue;

        const int a = parts[0].getIntValue();
        const int rank = a == 192 ? 0 : a == 10 ? 1 : a == 172 ? 2 : 9; // 127 and 169.254: no use to a phone

        if (rank < bestRank)
        {
            best = text;
            bestRank = rank;
        }
    }

    return bestRank < 9 ? best : juce::String();
}

juce::String makeToken()
{
    // Without the look-alikes (0 o, 1 l): it may be typed.
    const char* const letters = "abcdefghijkmnpqrstuvwxyz23456789";
    juce::Random random;
    random.setSeedRandomly();
    juce::String token;

    for (int i = 0; i < 6; ++i)
        token += letters[random.nextInt (32)];

    return token;
}
} // namespace

struct PhoneLink::Server final : private juce::Thread
{
    Server() : juce::Thread ("taw phone link") {}

    ~Server() override
    {
        stopping = true;
        signalThreadShouldExit();
        listener.close();
        stopThread (3000);

        for (auto& w : workers)
            if (w.thread.joinable())
                w.thread.join();

        folder.deleteRecursively();
    }

    bool start (juce::String& error)
    {
        address = localAddress();

        if (address.isEmpty())
        {
            error = "no local network to be reached on";
            return false;
        }

        for (port = firstPort; port < firstPort + portsToTry; ++port)
            if (listener.createListener (port))
                break;

        if (port == firstPort + portsToTry)
        {
            error = "couldn't open a port (" + juce::String (firstPort) + " to " + juce::String (firstPort + portsToTry - 1) + " are taken)";
            return false;
        }

        token = makeToken();
        folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("taw-phone-" + token);
        folder.createDirectory();

        // HTTPS if it can be had (without it the page can send files, not record).
        juce::String why;
        secure = tls.prepare (configFolder().getChildFile ("phone"), address, why);
        startThread();
        return true;
    }

    void run() override
    {
        while (! threadShouldExit())
        {
            // Finished connections out of the list.
            for (auto w = workers.begin(); w != workers.end();)
            {
                if (w->done)
                {
                    w->thread.join();
                    w = workers.erase (w);
                }
                else
                    ++w;
            }

            if (listener.waitUntilReady (true, 200) != 1)
                continue;

            if (auto* connection = listener.waitForNextConnection())
            {
                auto& w = workers.emplace_back();
                w.thread = std::thread ([this, connection, &w]
                {
                    std::unique_ptr<juce::StreamingSocket> socket (connection);
                    serve (*socket);
                    w.done = true;
                });
            }
        }
    }

    // A connection, plain or under TLS.
    struct Wire
    {
        juce::StreamingSocket& socket;
        std::unique_ptr<PhoneTls::Line> tls;

        int read (void* to, int most, int timeoutMs) // bytes; 0: none in that time; under 0: closed
        {
            if (tls != nullptr)
                return tls->read (to, most, timeoutMs);

            if (socket.waitUntilReady (true, timeoutMs) != 1)
                return 0;

            const int got = socket.read (to, most, false);
            return got > 0 ? got : -1;
        }

        void write (const void* from, int size)
        {
            if (tls != nullptr)
                tls->write (from, size);
            else
                socket.write (from, size);
        }
    };

    static void reply (Wire& socket, const char* status, const char* type, const juce::String& body)
    {
        const auto utf8 = body.toRawUTF8();
        const auto length = (int) body.getNumBytesAsUTF8();
        const auto head = juce::String ("HTTP/1.1 ") + status + "\r\nContent-Type: " + type + "\r\nContent-Length: " + juce::String (length)
                          + "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
        socket.write (head.toRawUTF8(), (int) head.getNumBytesAsUTF8());
        socket.write (utf8, length);
    }

    void say (const juce::String& text)
    {
        const juce::ScopedLock sl (lock);
        statusText = text;
    }

    void serve (juce::StreamingSocket& connection)
    {
        // Nothing from outside the local network gets a word back.
        if (! isLocalAddress (connection.getHostName()))
            return;

        Wire socket { connection, nullptr };
        bool sniffed = false;

        // The request's head: up to the blank line.
        juce::MemoryBlock data;
        int headEnd = -1;

        while (headEnd < 0 && data.getSize() < 16384 && ! stopping)
        {
            char buffer[2048];
            const int got = socket.read (buffer, sizeof (buffer), 3000);

            if (got <= 0)
                return;

            // HTTPS starts with a TLS handshake (its first byte says so); plain HTTP with a letter.
            if (! std::exchange (sniffed, true) && buffer[0] == 0x16)
            {
                socket.tls = secure ? tls.accept (connection, buffer, got, stopping) : nullptr;

                if (socket.tls == nullptr)
                    return;

                continue;
            }

            data.append (buffer, (size_t) got);
            const auto* bytes = static_cast<const char*> (data.getData());

            for (int i = 0; i + 3 < (int) data.getSize(); ++i)
                if (bytes[i] == '\r' && bytes[i + 1] == '\n' && bytes[i + 2] == '\r' && bytes[i + 3] == '\n')
                {
                    headEnd = i + 4;
                    break;
                }
        }

        if (headEnd < 0)
            return;

        const auto lines = juce::StringArray::fromLines (juce::String::fromUTF8 (static_cast<const char*> (data.getData()), headEnd));
        const auto request = juce::StringArray::fromTokens (lines[0], " ", "");
        const auto method = request[0];
        const auto path = request[1].upToFirstOccurrenceOf ("?", false, false);
        const auto query = request[1].fromFirstOccurrenceOf ("?", false, false);
        juce::int64 length = -1;

        for (int i = 1; i < lines.size(); ++i)
            if (lines[i].upToFirstOccurrenceOf (":", false, false).trim().equalsIgnoreCase ("content-length"))
                length = lines[i].fromFirstOccurrenceOf (":", false, false).trim().getLargeIntValue();

        const auto home = "/" + token;

        if (method == "GET" && (path == home || path == home + "/"))
            return reply (socket, "200 OK", "text/html; charset=utf-8", page);

        if (method == "GET" && path == home + "/session")
            return reply (socket, "200 OK", "text/plain; charset=utf-8", sessionName());

        if (method == "GET" && path == home + "/tempo")
        {
            const juce::ScopedLock sl (lock);
            return reply (socket, "200 OK", "text/plain; charset=utf-8", tempo);
        }

        if (method == "GET" && path == home + "/instruments")
        {
            const juce::ScopedLock sl (lock);
            return reply (socket, "200 OK", "text/plain; charset=utf-8", instruments.joinIntoString ("\n"));
        }

        // A refusal is read by the phone only if what it was sending is taken off the line first
        // (closing on unread data resets the connection, and the answer goes with it). Up to 32 MB
        // of it: more isn't worth the wait.
        auto refuse = [&] (const char* status, const char* why)
        {
            auto left = std::min<juce::int64> (length, 32LL * 1024 * 1024) - ((juce::int64) data.getSize() - headEnd);
            std::vector<char> sink (64 * 1024);

            while (method == "POST" && left > 0 && ! stopping)
            {
                const int got = socket.read (sink.data(), (int) std::min<juce::int64> ((juce::int64) sink.size(), left), 3000);

                if (got <= 0)
                    break;

                left -= got;
            }

            reply (socket, status, "text/plain; charset=utf-8", why);
        };

        // The transport: what taw is doing ("stopped", "playing", "recording"), and, posted, play
        // (the loop, so many bars long) or stop: kept for taw to do when it next asks.
        if (path == home + "/transport" && (method == "GET" || method == "POST"))
        {
            const juce::ScopedLock sl (lock);

            if (method == "POST")
            {
                Ask ask;
                bool known = false;

                for (const auto& pair : juce::StringArray::fromTokens (query, "&", ""))
                {
                    const auto value = pair.fromFirstOccurrenceOf ("=", false, false);

                    if (pair.startsWith ("do="))
                    {
                        known = value == "play" || value == "stop";
                        ask.play = value == "play";
                    }
                    else if (pair.startsWith ("bars="))
                        ask.bars = juce::jlimit (0, 64, value.getIntValue());
                }

                if (known && asks.size() < 8)
                    asks.push_back (ask);
            }

            return reply (socket, "200 OK", "text/plain; charset=utf-8", transport);
        }

        if (method != "POST" || path != home + "/up")
            return refuse ("404 Not Found", "not here");

        // An upload: the file's name and what to make of it in the query, the file itself as the body.
        juce::String name, as ("audio"), instrument;
        double downbeat = -1.0, bpm = 0.0;
        bool onGrid = true, chords = false, playAfter = false;
        int bars = 0;
        juce::String key ("auto"), scale ("chromatic");

        for (const auto& pair : juce::StringArray::fromTokens (query, "&", ""))
        {
            const auto value = juce::URL::removeEscapeChars (pair.fromFirstOccurrenceOf ("=", false, false));

            if (pair.startsWith ("name="))
                name = value;
            else if (pair.startsWith ("as=") && (value == "drums" || value == "notes"))
                as = value;
            else if (pair.startsWith ("inst="))
                instrument = value.trim().substring (0, 80);
            else if (pair.startsWith ("at="))
                downbeat = juce::jlimit (0.0, 60.0, value.getDoubleValue());
            else if (pair.startsWith ("grid="))
                onGrid = value != "0";
            else if (pair.startsWith ("scale="))
                scale = value.trim().toLowerCase().substring (0, 20);
            else if (pair.startsWith ("part="))
                chords = value == "chords";
            else if (pair.startsWith ("key="))
                key = value.trim().substring (0, 20);
            else if (pair.startsWith ("bpm="))
                bpm = juce::jlimit (0.0, 400.0, value.getDoubleValue());
            else if (pair.startsWith ("bars="))
                bars = juce::jlimit (0, 64, value.getIntValue());
            else if (pair.startsWith ("play="))
                playAfter = value == "1";
        }

        name = juce::File::createLegalFileName (name.trim()).substring (0, 120);

        // What a phone's recorder makes, and what the importer can read.
        static const juce::StringArray audio { ".wav", ".aif", ".aiff", ".flac", ".ogg", ".mp3", ".m4a", ".aac", ".wma", ".mp4", ".3gp" };

        if (name.isEmpty() || ! audio.contains (juce::File::createLegalFileName (name).fromLastOccurrenceOf (".", true, false), true))
            return refuse ("415 Unsupported Media Type", "taw takes audio files only");

        if (length <= 0 || length > maxUpload)
            return refuse ("413 Payload Too Large", "too big for taw (500 MB at most)");

        const auto file = folder.getChildFile (name).getNonexistentSibling();
        const auto partial = file.getSiblingFile (file.getFileName() + ".part");
        juce::int64 written = 0;
        bool failed = false;

        {
            juce::FileOutputStream out (partial);

            if (out.failedToOpen())
                return reply (socket, "500 Internal Server Error", "text/plain; charset=utf-8", "taw couldn't keep the file");

            // What came with the head, then the rest.
            const auto already = std::min<juce::int64> (length, (juce::int64) data.getSize() - headEnd);
            failed = ! out.write (static_cast<const char*> (data.getData()) + headEnd, (size_t) already);
            written = already;
            std::vector<char> buffer (64 * 1024);

            while (written < length && ! failed && ! stopping)
            {
                const int got = socket.read (buffer.data(), (int) std::min<juce::int64> ((juce::int64) buffer.size(), length - written), 20000);

                if (got <= 0 || ! out.write (buffer.data(), (size_t) got))
                {
                    failed = true;
                    break;
                }

                written += got;
                say ("receiving " + name + " " + juce::String (juce::roundToInt (100.0 * (double) written / (double) length)) + "%");
            }
        }

        if (failed || stopping || written < length || ! partial.moveFileTo (file))
        {
            partial.deleteFile();
            say ("lost " + name + " part way");
            return reply (socket, "400 Bad Request", "text/plain; charset=utf-8", "it didn't all arrive");
        }

        {
            const juce::ScopedLock sl (lock);
            arrived.push_back ({ file, as, instrument, bpm >= 20.0 ? downbeat : -1.0, bpm >= 20.0 ? bpm : 0.0, onGrid, key, scale, chords && as == "notes", bars, playAfter });
            ++count;
            statusText = "got " + name;
        }

        reply (socket, "200 OK", "text/plain; charset=utf-8", sessionName()); // where it went
    }

    juce::String sessionName()
    {
        const juce::ScopedLock sl (lock);
        return session;
    }

    struct Worker
    {
        std::thread thread;
        std::atomic<bool> done { false };
    };

    juce::StreamingSocket listener;
    std::list<Worker> workers; // the accept thread's own
    std::atomic<bool> stopping { false };

    juce::String address, token;
    int port = 0;
    juce::File folder;

    juce::CriticalSection lock;
    std::vector<Take> arrived;
    std::vector<Ask> asks;
    juce::String statusText, session, tempo, transport { "stopped" };
    juce::StringArray instruments;
    PhoneTls tls;
    bool secure = false; // the key and certificate are there: HTTPS is answered
    int count = 0;
};

void PhoneLink::setInstruments (const juce::StringArray& names)
{
    if (server == nullptr)
        return;

    const juce::ScopedLock sl (server->lock);
    server->instruments = names;
}

void PhoneLink::setSession (const juce::String& name, double bpm, int beatsPerBar, bool empty, const juce::String& key)
{
    if (server == nullptr)
        return;

    const juce::ScopedLock sl (server->lock);
    server->session = name;
    server->tempo = juce::String (bpm, 2) + " " + juce::String (beatsPerBar) + " " + (empty ? "1" : "0") + " " + key;
}

PhoneLink::PhoneLink() = default;
PhoneLink::~PhoneLink() = default;

bool PhoneLink::start (juce::String& error)
{
    if (server != nullptr)
        return true;

    auto starting = std::make_unique<Server>();

    if (! starting->start (error))
        return false;

    server = std::move (starting);
    return true;
}

void PhoneLink::stop() { server.reset(); }
bool PhoneLink::running() const { return server != nullptr; }

juce::String PhoneLink::url() const
{
    return server != nullptr ? juce::String (server->secure ? "https://" : "http://") + server->address + ":" + juce::String (server->port) + "/" + server->token : juce::String();
}

std::vector<PhoneLink::Take> PhoneLink::takeReceived()
{
    if (server == nullptr)
        return {};

    const juce::ScopedLock sl (server->lock);
    return std::exchange (server->arrived, {});
}

std::vector<PhoneLink::Ask> PhoneLink::asksReceived()
{
    if (server == nullptr)
        return {};

    const juce::ScopedLock sl (server->lock);
    return std::exchange (server->asks, {});
}

void PhoneLink::setTransport (const juce::String& state)
{
    if (server == nullptr)
        return;

    const juce::ScopedLock sl (server->lock);
    server->transport = state;
}

int PhoneLink::received() const
{
    if (server == nullptr)
        return 0;

    const juce::ScopedLock sl (server->lock);
    return server->count;
}

juce::String PhoneLink::status() const
{
    if (server == nullptr)
        return {};

    const juce::ScopedLock sl (server->lock);
    return server->statusText;
}

std::vector<std::vector<bool>> PhoneLink::qr (const juce::String& text)
{
    try
    {
        const auto code = qrcodegen::QrCode::encodeText (text.toRawUTF8(), qrcodegen::QrCode::Ecc::MEDIUM);
        const int size = code.getSize();
        std::vector<std::vector<bool>> rows ((size_t) size, std::vector<bool> ((size_t) size));

        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
                rows[(size_t) y][(size_t) x] = code.getModule (x, y);

        return rows;
    }
    catch (const std::exception&)
    {
        return {};
    }
}
} // namespace taw
