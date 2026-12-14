// Copy, cut, paste, duplicate, delete and consolidate over a time selection. Audio tracks move
// clips (which only point into files, so nothing is copied on disk); instrument and sample tracks
// move their MIDI and hit clips, trimmed to the selection. Each operation is one undo step: the
// caller opens it with beginEdit.

#include "App.h"

namespace taw
{
namespace
{
bool overlaps (juce::int64 s, juce::int64 e, juce::Range<juce::int64> r) { return s < r.getEnd() && e > r.getStart(); }

void clearFadeIn (juce::ValueTree clip, juce::UndoManager* um)
{
    clip.removeProperty (ids::fadeIn, um);
    clip.removeProperty (ids::fadeInShape, um);
}

void clearFadeOut (juce::ValueTree clip, juce::UndoManager* um)
{
    clip.removeProperty (ids::fadeOut, um);
    clip.removeProperty (ids::fadeOutShape, um);
}
} // namespace

double App::snapBeats (juce::int64 samples) const
{
    // Positions are whole samples, so at tempos like 99 bpm a step lands a fraction of a sample
    // off the exact beat. Anything within half a sample of a step is on it.
    const auto spb = session->samplesPerBeat();
    const auto step = session->fineStepBeats();
    const auto b = (double) samples / spb;
    const auto onStep = std::round (b / step) * step;
    return std::abs (onStep - b) <= 0.5 / spb ? onStep : b;
}

bool App::hitInRange (double beat, double from, double to) const
{
    const auto halfSample = 0.5 / session->samplesPerBeat();
    return beat >= from - halfSample && beat < to - halfSample;
}

Clipboard App::gather (const std::vector<int>& tracks, juce::Range<juce::int64> range) const
{
    Clipboard c;
    c.length = range.getLength();
    const auto from = snapBeats (range.getStart()), to = snapBeats (range.getEnd());
    c.beats = to - from;

    for (auto t : tracks)
        c.lanes.push_back (gatherLane (session->track (t), clipHolder (t), range));

    return c;
}

// One track's clips over the range, from holder: the track, or one of its playlists (whose
// clips leave the track's automation where it is).
Clipboard::Lane App::gatherLane (const juce::ValueTree& track, const juce::ValueTree& holder, juce::Range<juce::int64> range) const
{
    const auto from = snapBeats (range.getStart()), to = snapBeats (range.getEnd());
    Clipboard::Lane lane;
    lane.sample = Session::isSampleTrack (track);
    lane.instrument = Session::isInstrumentTrack (track);

    if (lane.instrument || lane.sample)
    {
        // MIDI or hit clips trimmed to the range, with the notes or hits that start in what's left.
        for (const auto& clip : Session::beatClips (holder))
            if (auto piece = Session::trimmedMidiClip (clip, from, to); piece.isValid())
            {
                piece.setProperty (ids::beat, (double) piece[ids::beat] - from, nullptr);
                lane.items.push_back (piece);
            }
    }
    else
    {
        // Clips trimmed to the range, in their original order so layering is kept.
        for (const auto& clip : Session::clips (holder))
        {
            const auto s = (juce::int64) clip[ids::start], e = s + (juce::int64) clip[ids::length];

            if (! overlaps (s, e, range))
                continue;

            // A fade comes along with its edge; an edge the range cuts is new.
            const auto lo = juce::jmax (s, range.getStart()), hi = juce::jmin (e, range.getEnd());
            auto piece = clip.createCopy();
            piece.setProperty (ids::start, lo - range.getStart(), nullptr)
                .setProperty (ids::offset, (juce::int64) clip[ids::offset] + (lo - s), nullptr)
                .setProperty (ids::length, hi - lo, nullptr);

            if (lo != s)
                clearFadeIn (piece, nullptr);

            if (hi != e)
                clearFadeOut (piece, nullptr);

            lane.items.push_back (piece);
        }
    }

    // The automation over the range goes with the clips (the main's: it's the track's).
    if (holder == track)
        lane.automation = gatherAutomation (track, from, to);

    return lane;
}

int App::clearRange (int trackIndex, juce::Range<juce::int64> range)
{
    return clearClips (session->track (trackIndex), clipHolder (trackIndex), range);
}

// A clip just put down (recorded, moved, trimmed out, copied, dropped in) goes on top, and what
// it covers of the clips under it goes, as when a range is cleared: they're trimmed, split in
// two around it or removed. So what shows on the lane is all there is, as in Pro Tools; nothing
// is lost (clips are windows into their files, and trim back out). Under the clip's fades the
// others stay: there the fade is a crossfade with them.
int App::layOver (juce::ValueTree clip)
{
    auto holder = clip.getParent();

    if (session == nullptr || ! clip.hasType (ids::CLIP) || ! holder.isValid())
        return 0;

    holder.moveChild (holder.indexOf (clip), holder.getNumChildren() - 1, um()); // later clips play on top
    return carveUnder (clip);
}

// What the clip covers of the clips before it in the order (the ones under it), cleared.
int App::carveUnder (const juce::ValueTree& clip)
{
    const auto holder = clip.getParent();
    const auto s = (juce::int64) clip[ids::start], e = s + (juce::int64) clip[ids::length];
    const auto a = s + (juce::int64) clip[ids::fadeIn], b = e - (juce::int64) clip[ids::fadeOut];
    return b > a ? clearClips (Session::trackOf (holder), holder, { a, b }, clip) : 0;
}

// clip tidy: every audio track (and its playlists) as layOver would have left it, for sessions
// made before clips cut what they cover. Returns how many clips were trimmed, split or removed.
int App::tidyOverlaps()
{
    int changed = 0;

    for (int t = 0; session != nullptr && t < session->numTracks(); ++t)
    {
        const auto track = session->track (t);

        if (! Session::isAudioTrack (track))
            continue;

        std::vector<juce::ValueTree> holders { track };

        for (const auto& p : Session::playlists (track))
            holders.push_back (p);

        for (const auto& holder : holders)
            for (const auto& clip : Session::clips (holder)) // as they were, from the bottom up: each cuts what's under it
                if (clip.getParent() == holder)
                    changed += carveUnder (clip);
    }

    return changed;
}

int App::clearClips (const juce::ValueTree& kindOf, juce::ValueTree track, juce::Range<juce::int64> range, const juce::ValueTree& under)
{
    int changed = 0;

    if (Session::isInstrumentTrack (kindOf) || Session::isSampleTrack (kindOf))
    {
        // As with audio clips: trimmed, split or removed. Trimming only hides notes and hits; the
        // tail of a split keeps just the ones that start in it.
        const auto a = snapBeats (range.getStart()), b = snapBeats (range.getEnd());
        const auto slack = 0.5 / session->samplesPerBeat();

        for (auto clip : Session::beatClips (track))
        {
            const double s = clip[ids::beat], e = Session::clipEnd (clip), offset = clip[ids::offset];

            if (s >= b - slack || e <= a + slack)
                continue;

            ++changed;

            if (s >= a - slack && e <= b + slack)
            {
                track.removeChild (clip, um());
            }
            else if (s < a && e > b)
            {
                track.addChild (Session::trimmedMidiClip (clip, b, e), track.indexOf (clip) + 1, um());
                clip.setProperty (ids::len, a - s, um());
            }
            else if (s < a)
            {
                clip.setProperty (ids::len, a - s, um());
            }
            else
            {
                clip.setProperty (ids::beat, b, um()).setProperty (ids::offset, offset + (b - s), um()).setProperty (ids::len, e - b, um());
            }
        }

        return changed;
    }

    for (auto clip : Session::clips (track))
    {
        const auto s = (juce::int64) clip[ids::start], len = (juce::int64) clip[ids::length], e = s + len;
        const auto offset = (juce::int64) clip[ids::offset];
        const auto a = range.getStart(), b = range.getEnd();

        if (! overlaps (s, e, range))
            continue;

        // Only the clips under this one (before it in the order), and never itself.
        if (under.isValid() && track.indexOf (clip) >= track.indexOf (under))
            continue;

        ++changed;

        if (s >= a && e <= b)
        {
            track.removeChild (clip, um());
        }
        else if (s < a && e > b)
        {
            // The range is inside the clip: keep the head, add the tail right above it. The
            // edges the range leaves are new, so they have no fades.
            auto tail = clip.createCopy();
            tail.setProperty (ids::start, b, nullptr).setProperty (ids::offset, offset + (b - s), nullptr).setProperty (ids::length, e - b, nullptr);
            clearFadeIn (tail, nullptr);
            track.addChild (tail, track.indexOf (clip) + 1, um());
            clip.setProperty (ids::length, a - s, um());
            clearFadeOut (clip, um());
        }
        else if (s < a)
        {
            clip.setProperty (ids::length, a - s, um());
            clearFadeOut (clip, um());
        }
        else
        {
            clip.setProperty (ids::start, b, um())
                .setProperty (ids::offset, offset + (b - s), um())
                .setProperty (ids::length, e - b, um());
            clearFadeIn (clip, um());
        }
    }

    return changed;
}

Result App::pasteAt (const Clipboard& c, const std::vector<int>& dest, juce::int64 at)
{
    if (c.lanes.empty())
        return Result::fail (L"nothing copied \x2014 select a range (shift + \x2190 \x2192), then ctrl+c");

    juce::StringArray pasted, skipped;

    for (size_t i = 0; i < c.lanes.size(); ++i)
    {
        const auto& lane = c.lanes[i];
        const int t = i < dest.size() ? dest[i] : session->numTracks();

        if (t >= session->numTracks())
        {
            skipped.add (juce::String ((int) (c.lanes.size() - i)) + " more track" + (c.lanes.size() - i == 1 ? "" : "s") + " (past the last track)");
            break;
        }

        auto track = session->track (t);

        if (Session::isBusTrack (track))
        {
            skipped.add ("track " + trackLabel (t) + " (a bus)");
            continue;
        }

        if (lane.sample != Session::isSampleTrack (track) || lane.instrument != Session::isInstrumentTrack (track))
        {
            skipped.add ("track " + trackLabel (t) + " ("
                         + (lane.sample ? "hits need a sample track" : lane.instrument ? "notes need an instrument track" : "audio needs an audio track") + ")");
            continue;
        }

        pasteLane (track, clipHolder (t), lane, at, c.beats);
        pasted.add (trackLabel (t));
    }

    if (pasted.isEmpty())
        return Result::fail ("nothing pasted: " + skipped.joinIntoString ("; "));

    auto msg = "pasted onto " + juce::String (pasted.size() == 1 ? "track " : "tracks ") + pasted.joinIntoString (",") + " at " + formatBars (at);

    if (! skipped.isEmpty())
        return Result::fail (msg + L" \x00b7 skipped " + skipped.joinIntoString ("; "));

    return Result::good (msg);
}

// One lane of a clipboard onto holder (the track, or one of its playlists) at a position.
void App::pasteLane (const juce::ValueTree& track, juce::ValueTree holder, const Clipboard::Lane& lane, juce::int64 at, double beats)
{
    const auto atBeats = snapBeats (at);

    // A pasted loop of hits replaces what was under it (two loops at once would double
    // every hit); MIDI clips add to what's there (overlapping ones both play).
    if (lane.sample)
        clearClips (track, holder, { at, at + std::llround (beats * session->samplesPerBeat()) });

    for (const auto& item : lane.items)
    {
        if (lane.instrument || lane.sample)
        {
            auto copy = item.createCopy();
            copy.setProperty (ids::beat, atBeats + (double) item[ids::beat], nullptr);
            holder.appendChild (copy, um());
        }
        else
        {
            // Appended clips play over what's already there (later wins).
            auto clip = item.createCopy();
            clip.setProperty (ids::start, at + (juce::int64) item[ids::start], nullptr);
            holder.appendChild (clip, um());
        }
    }

    if (holder == track)
        pasteAutomation (track, lane.automation, atBeats, beats);
}

// Cut and delete: the clips in the range, and the automation under them (on a playlist lane,
// only its clips: the automation is the track's).
int App::clearTracks (const std::vector<int>& tracks, juce::Range<juce::int64> range)
{
    int n = 0;

    for (auto t : tracks)
    {
        n += clearRange (t, range);

        if (clipHolder (t) == session->track (t))
            clearAutomationRange (session->track (t), snapBeats (range.getStart()), snapBeats (range.getEnd()));
    }

    return n;
}

Result App::checkEditable (const std::vector<int>& tracks, bool needsRange) const
{
    if (session == nullptr)
        return Result::fail ("no session");

    if (recording)
        return Result::fail ("stop recording first");

    if (needsRange && ! hasTimeSelection())
        return Result::fail (L"select a range first (shift + \x2190 \x2192)");

    if (tracks.empty())
        return Result::fail (L"choose a track (\x2191 \x2193), not the mix");

    return Result::good();
}

Result App::copySelection (const std::vector<int>& tracks)
{
    if (auto r = checkEditable (tracks, true); ! r.ok)
        return r;

    clipboard = gather (tracks, timeSelection());
    Console::setClipboardText (pasteMarker);

    int items = 0;

    for (const auto& l : clipboard.lanes)
        items += (int) l.items.size();

    return Result::good ("copied " + formatBars (timeSelection().getStart()) + L" \x2192 " + formatBars (timeSelection().getEnd())
                         + " from " + trackList (tracks) + L" \x00b7 " + juce::String (items) + (items == 1 ? " item" : " items")
                         + L" \x00b7 ctrl+v pastes at the cursor");
}

Result App::cutSelection (const std::vector<int>& tracks)
{
    if (auto r = copySelection (tracks); ! r.ok)
        return r;

    clearTracks (tracks, timeSelection());

    return Result::good ("cut " + formatBars (timeSelection().getStart()) + L" \x2192 " + formatBars (timeSelection().getEnd())
                         + " from " + trackList (tracks) + L" \x00b7 ctrl+v pastes it");
}

Result App::deleteSelection (const std::vector<int>& tracks)
{
    if (auto r = checkEditable (tracks, true); ! r.ok)
        return r;

    const auto n = clearTracks (tracks, timeSelection());

    return Result::good ("cleared " + formatBars (timeSelection().getStart()) + L" \x2192 " + formatBars (timeSelection().getEnd())
                         + " on " + trackList (tracks) + (n == 0 ? juce::String (" (it was empty)") : juce::String()));
}

Result App::paste (int firstTrack)
{
    if (auto r = checkEditable ({ firstTrack }, false); ! r.ok || firstTrack < 0)
        return r.ok ? Result::fail (L"choose a track (\x2191 \x2193), not the mix") : r;

    std::vector<int> dest;

    for (size_t i = 0; i < clipboard.lanes.size(); ++i)
        dest.push_back (firstTrack + (int) i);

    // At the cursor, playing or stopped (during playback the arrows move it, not the playhead).
    return pasteAt (clipboard, dest, cursor);
}

Result App::duplicateSelection (const std::vector<int>& tracks)
{
    if (auto r = checkEditable (tracks, true); ! r.ok)
        return r;

    // Right after itself, then the selection moves onto the copy so you can keep going.
    const auto range = timeSelection();
    const auto copy = gather (tracks, range);

    if (auto r = pasteAt (copy, tracks, range.getEnd()); ! r.ok)
        return r;

    timeAnchor = range.getEnd();
    timeHead = range.getEnd() + range.getLength();

    if (! engine.isRolling())
        setCursor (timeHead);

    return Result::good ("duplicated to " + formatBars (timeAnchor) + L" \x2192 " + formatBars (timeHead) + L" \x00b7 ctrl+d again repeats");
}
// Every clip on holder (a track, or one of its playlists) that runs across at becomes two:
// the head keeps its place, the tail goes right above it, carrying on where the head now ends.
int App::splitClipsAt (juce::ValueTree holder, juce::int64 at)
{
    int n = 0;

    for (auto clip : Session::clips (holder))
    {
        const auto s = (juce::int64) clip[ids::start], e = s + (juce::int64) clip[ids::length];

        if (at <= s || at >= e)
            continue;

        auto tail = clip.createCopy(); // whatever else it carries goes with both halves
        tail.setProperty (ids::start, at, nullptr)
            .setProperty (ids::offset, (juce::int64) clip[ids::offset] + (at - s), nullptr)
            .setProperty (ids::length, e - at, nullptr);
        clearFadeIn (tail, nullptr); // the cut is a new edge on both sides
        clip.setProperty (ids::length, at - s, um());
        clearFadeOut (clip, um());
        holder.addChild (tail, holder.indexOf (clip) + 1, um());
        ++n;
    }

    // MIDI and hit clips: as when a range is cleared out of one, the tail keeps the notes and
    // hits that start in it.
    const auto beat = snapBeats (at);
    const auto slack = 0.5 / session->samplesPerBeat();

    for (auto clip : Session::beatClips (holder))
    {
        const double s = clip[ids::beat], e = Session::clipEnd (clip);

        if (beat <= s + slack || beat >= e - slack)
            continue;

        holder.addChild (Session::trimmedMidiClip (clip, beat, e), holder.indexOf (clip) + 1, um());
        clip.setProperty (ids::len, beat - s, um());
        ++n;
    }

    return n;
}

// Ctrl+E (Pro Tools' separate clip): with a range selected, the clips are cut at both its
// edges, so what's inside becomes a clip of its own (one clip makes three); without one, at
// the cursor (the playhead, while playing) on the nearest grid line (with the grid on).
Result App::separateClips (const std::vector<int>& tracks)
{
    if (auto r = checkEditable (tracks, false); ! r.ok)
        return r;

    const bool ranged = hasTimeSelection();
    std::vector<juce::int64> cuts;

    if (ranged)
    {
        cuts = { timeSelection().getStart(), timeSelection().getEnd() };
    }
    else
    {
        // The grid off: right where it is.
        const auto at = engine.isRolling() ? heardPlayhead() : cursor;
        const auto step = session->gridOn() ? hitStepBeats() * session->samplesPerBeat() : 0.0;
        cuts = { step > 0.0 ? std::llround (std::round ((double) at / step) * step) : at };
    }

    int n = 0;
    juce::StringArray on;

    for (auto t : tracks)
    {
        int here = 0;

        for (auto at : cuts)
            here += splitClipsAt (clipHolder (t), at);

        if (here > 0)
            on.add (trackLabel (t));

        n += here;
    }

    const auto where = ranged ? formatBars (cuts[0]) + L" \x2192 " + formatBars (cuts[1]) : formatBars (cuts[0]);

    if (n == 0)
        return Result::fail ((ranged ? "no clip runs across " : "no clip runs through ") + where + " on " + trackList (tracks));

    return Result::good ((ranged ? "separated " + where + " into a clip of its own" : "separated at " + where) + " on "
                         + (on.size() == 1 ? "track " : "tracks ") + on.joinIntoString (",") + L" \x00b7 ctrl+z undoes");
}

Result App::selectClipAtCursor()
{
    if (session == nullptr || onTopLane() || mixFocused() || focused >= session->numTracks())
        return Result::fail (L"sel clip selects the clip under the cursor \x2014 focus a track (\x2191\x2193)");

    const auto track = clipHolder (focused);
    const auto at = engine.isRolling() ? heardPlayhead() : cursor;
    juce::int64 from = -1, to = -1;

    if (const auto clip = midiClipAt (focused, (double) at, (double) at + 1.0); clip.isValid())
    {
        from = std::llround ((double) clip[ids::beat] * session->samplesPerBeat());
        to = std::llround (Session::clipEnd (clip) * session->samplesPerBeat());
    }
    else
    {
        const auto audio = Session::clips (track);

        for (auto it = audio.rbegin(); it != audio.rend(); ++it) // the one on top
            if (const auto s = (juce::int64) (*it)[ids::start], e = s + (juce::int64) (*it)[ids::length]; s <= at && e > at)
            {
                from = s, to = e;
                break;
            }
    }

    if (from < 0)
        return Result::fail ("no clip under the cursor on track " + trackLabel (focused));

    timeAnchor = from;
    timeHead = to;

    if (! engine.isRolling())
        setCursor (from);

    return Result::good ("selected the clip " + formatBars (from) + L" \x2192 " + formatBars (to) + L" \x00b7 ctrl+c copies, ctrl+x cuts, ctrl+d repeats it");
}

void App::addHit (int t, double beat, float vel)
{
    auto track = session->track (t);
    const auto bar = (double) juce::jmax (1, session->beatsPerBar());
    const auto past = beat + 1.0 / 1024.0; // a clip's end is open: reach just past the hit
    juce::ValueTree clip;
    double reach = past;

    if (recording)
    {
        // Into this pass's clip, made with its first hit from where the pass began.
        auto& pass = midiPassClips[t];

        if (! pass.isValid() || ! pass.getParent().isValid())
        {
            const auto start = std::min (midiPassStart, beat);
            pass = Session::makeHitClip (start, start, past - start);
            track.appendChild (pass, um());
        }

        clip = pass;
    }
    else
    {
        const auto list = Session::hitClips (track);

        // The clip on top here.
        for (auto it = list.rbegin(); it != list.rend() && ! clip.isValid(); ++it)
            if ((double) (*it)[ids::beat] <= beat + 1.0e-9 && Session::clipEnd (*it) > beat + 1.0e-9)
                clip = *it;

        if (! clip.isValid())
        {
            // Else one ending in this bar before the hit grows to the bar's end, so entering
            // steps bar after bar keeps one clip; else a new clip the length of the bar.
            const auto barStart = std::floor (beat / bar + 1.0e-9) * bar;
            reach = barStart + bar;

            for (auto it = list.rbegin(); it != list.rend() && ! clip.isValid(); ++it)
                if (const auto e = Session::clipEnd (*it); e >= barStart - 1.0e-9 && e <= beat + 1.0e-9)
                    clip = *it;

            if (! clip.isValid())
            {
                clip = Session::makeHitClip (barStart, barStart, bar);
                track.appendChild (clip, um());
            }
        }
    }

    Session::growMidiClip (clip, beat, reach, um());
    clip.appendChild (Session::makeHit (beat - Session::contentZero (clip), vel), um());
}

Result App::consolidate (const std::vector<int>& tracks)
{
    if (auto r = checkEditable (tracks, true); ! r.ok)
        return r;

    const auto range = timeSelection();
    const auto from = snapBeats (range.getStart()), to = snapBeats (range.getEnd());
    juce::StringArray made, skipped;

    for (auto t : tracks)
    {
        const auto track = session->track (t);
        auto holder = clipHolder (t); // the playlist lane you're on, else the track
        const auto label = trackLabel (t);

        if (Session::isBusTrack (track))
        {
            skipped.add (label + " (a bus)");
            continue;
        }

        if (Session::isInstrumentTrack (track) || Session::isSampleTrack (track))
        {
            // Everything that plays in the range, in one clip of exactly the range. Notes keep
            // the length they played for (cut off where their clip or the range ended).
            auto clip = Session::isSampleTrack (track) ? Session::makeHitClip (from, 0.0, to - from) : Session::makeMidiClip (from, 0.0, to - from);

            if (Session::isSampleTrack (track))
            {
                for (const auto& h : Session::placedHits (holder))
                    if (hitInRange (h.beat, from, to))
                    {
                        auto hit = Session::makeHit (h.beat - from, h.vel);
                        Credits::carry (h.node, hit);
                        clip.appendChild (hit, nullptr);
                    }
            }
            else
            {
                for (const auto& n : Session::placedNotes (holder))
                    if (hitInRange (n.start, from, to))
                    {
                        auto copy = n.node.createCopy();
                        copy.setProperty (ids::beat, n.start - from, nullptr).setProperty (ids::len, std::min (n.end, to) - n.start, nullptr);
                        clip.appendChild (copy, nullptr);
                    }

                for (const auto& c : Session::placedControls (holder))
                    if (hitInRange (c.at, from, to))
                        clip.appendChild (c.node.createCopy().setProperty (ids::beat, c.at - from, nullptr), nullptr);
            }

            const auto holderClips = Session::beatClips (holder);

            if (std::none_of (holderClips.begin(), holderClips.end(), [&] (const juce::ValueTree& c) { return (double) c[ids::beat] < to && Session::clipEnd (c) > from; }))
            {
                skipped.add (label + " (empty)");
                continue;
            }

            clearRange (t, range);
            holder.appendChild (clip, um());
            made.add (label);
            continue;
        }

        // Audio: what plays in the range rendered to a new file (silence where nothing does),
        // later clips over earlier ones as they play. The old files stay in audio/.
        const auto a = range.getStart(), b = range.getEnd();
        struct Piece { const ClipData* data; juce::int64 start, offset, length; float gain; };
        std::vector<Piece> pieces;
        int channels = 1;

        bool anySounding = false;

        for (const auto& c : Session::clips (holder))
            if (const auto s = (juce::int64) c[ids::start], e = s + (juce::int64) c[ids::length]; s < b && e > a)
                if (const auto* data = clipFor (c))
                {
                    // A muted clip is silence over what's under it, as it plays.
                    const bool muted = c[ids::clipMute];
                    pieces.push_back ({ data, s, (juce::int64) c[ids::offset], e - s,
                                        muted ? 0.0f : juce::Decibels::decibelsToGain ((float) (double) c.getProperty (ids::clipDb, 0.0), -96.0f) }); // clip gain goes into the file
                    channels = std::max (channels, data->audio->getNumChannels());
                    anySounding = anySounding || ! muted;
                }

        if (! anySounding)
        {
            skipped.add (label + " (no audio there)");
            continue;
        }

        juce::AudioBuffer<float> out (channels, (int) (b - a));
        out.clear();

        for (const auto& pc : pieces)
        {
            const auto& src = *pc.data->audio;
            const auto lo = std::max (pc.start, a), hi = std::min (pc.start + pc.length, b);
            const auto srcAt = pc.offset + (lo - pc.start);
            const auto n = (int) std::min<juce::int64> (hi - lo, (juce::int64) src.getNumSamples() - srcAt);

            if (n <= 0 || srcAt < 0)
                continue;

            for (int ch = 0; ch < channels; ++ch)
                out.copyFrom (ch, (int) (lo - a), src.getReadPointer (std::min (ch, src.getNumChannels() - 1), (int) srcAt), n, pc.gain);
        }

        const auto base = juce::String (t + 1).paddedLeft ('0', 2) + "-"
                          + juce::File::createLegalFileName (track[ids::name].toString()).replaceCharacter (' ', '_') + "-cons";
        const auto file = session->audioFolder().getNonexistentChildFile (base, ".wav", false);
        std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream> (file);
        auto writer = juce::WavAudioFormat().createWriterFor (stream, juce::AudioFormatWriterOptions{}
                                                                           .withSampleRate (sampleRate())
                                                                           .withNumChannels (channels)
                                                                           .withBitsPerSample (32)
                                                                           .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));

        if (writer == nullptr || ! writer->writeFromAudioSampleBuffer (out, 0, out.getNumSamples()))
        {
            writer.reset();
            file.deleteFile();
            skipped.add (label + " (couldn't write " + file.getFileName() + ")");
            continue;
        }

        writer.reset();
        const auto camNote = consolidateCam (holder, a, b, file); // the video follows the audio
        clearRange (t, range);
        holder.appendChild (Session::makeClip (file.getRelativePathFrom (session->folder()).replaceCharacter ('\\', '/'), a, 0, b - a), um());
        made.add (label + (camNote.isNotEmpty() ? " (" + camNote + ")" : juce::String()));
    }

    if (made.isEmpty())
        return Result::fail ("nothing consolidated: " + skipped.joinIntoString ("; "));

    auto msg = "consolidated " + formatBars (range.getStart()) + L" \x2192 " + formatBars (range.getEnd()) + " into one clip on "
               + (made.size() == 1 ? "track " : "tracks ") + made.joinIntoString (",") + L" \x00b7 ctrl+z undoes";

    if (! skipped.isEmpty())
        return Result::fail (msg + L" \x00b7 skipped " + skipped.joinIntoString ("; "));

    return Result::good (msg);
}

// A section played again right after itself, on every track: what came after it moves later by
// its length (a clip running across its end is cut there), and the section's clips and
// automation go into the gap, on the playlists too. Markers and the loop at or after its end
// move with what they mark.
Result App::repeatSection (juce::Range<juce::int64> range, int times)
{
    if (session == nullptr)
        return Result::fail ("no session");

    if (recording)
        return Result::fail ("stop recording first");

    if (range.isEmpty())
        return Result::fail ("that range is empty");

    const auto a = range.getStart(), b = range.getEnd(), length = range.getLength();
    const auto from = snapBeats (a), to = snapBeats (b), beats = to - from;
    const auto slack = 0.5 / session->samplesPerBeat();

    for (int pass = 0; pass < times; ++pass)
    {
        for (int t = 0; t < session->numTracks(); ++t)
        {
            const auto track = session->track (t);
            std::vector<juce::ValueTree> holders { track };

            for (const auto& p : Session::playlists (track))
                holders.push_back (p);

            for (auto holder : holders)
            {
                const auto copy = gatherLane (track, holder, range);
                bool stretched = false;

                // A MIDI clip running across the section's end stays whole and grows: what it
                // plays after the section moves later inside it, a note held right through the
                // section holds through the repeat too (a drone stays one note), and one that
                // starts in the section stops at its end. The section's own notes go over it.
                if (copy.instrument)
                {
                    for (auto clip : Session::beatClips (holder))
                    {
                        const double s = clip[ids::beat], e = Session::clipEnd (clip);

                        if (s >= to - slack || e <= to + slack)
                            continue;

                        const auto zero = Session::contentZero (clip);

                        for (auto n : clip)
                        {
                            const double start = zero + (double) n[ids::beat];

                            if (start >= to - slack)
                                n.setProperty (ids::beat, (double) n[ids::beat] + beats, um());
                            else if (n.hasType (ids::NOTE) && start + (double) n[ids::len] > to + slack)
                                n.setProperty (ids::len, start <= from + slack ? (double) n[ids::len] + beats : to - start, um());
                        }

                        clip.setProperty (ids::len, e - s + beats, um());
                        stretched = true;
                    }
                }
                else
                {
                    splitClipsAt (holder, b);
                }

                for (auto clip : Session::clips (holder))
                    if (const auto s = (juce::int64) clip[ids::start]; s >= b)
                        clip.setProperty (ids::start, s + length, um());

                for (auto clip : Session::beatClips (holder))
                    if (const double s = clip[ids::beat]; s >= to - slack)
                        clip.setProperty (ids::beat, s + beats, um());

                for (const auto& item : copy.items)
                {
                    // Nothing of a clip that grew starts in the section: no empty clip over it.
                    if (stretched && item.getNumChildren() == 0 && (double) item[ids::len] >= beats - slack)
                        continue;

                    auto piece = item.createCopy();

                    if (copy.instrument || copy.sample)
                        piece.setProperty (ids::beat, to + (double) item[ids::beat], nullptr);
                    else
                        piece.setProperty (ids::start, b + (juce::int64) item[ids::start], nullptr);

                    holder.appendChild (piece, um());
                }
            }

            repeatAutomation (track, from, to);
        }

        repeatAutomation (session->tree(), from, to); // the mix's

        auto tree = session->tree();

        for (auto m : tree)
            if (m.hasType (ids::MARKER) && (juce::int64) m[ids::position] >= b)
                m.setProperty (ids::position, (juce::int64) m[ids::position] + length, um());

        if (const auto loopFrom = (juce::int64) tree[ids::loopStart], loopTo = (juce::int64) tree[ids::loopEnd]; loopTo > loopFrom && loopFrom >= b)
            tree.setProperty (ids::loopStart, loopFrom + length, um()).setProperty (ids::loopEnd, loopTo + length, um());
    }

    // The selection goes onto the (last) copy, as when duplicating.
    timeAnchor = b + length * (times - 1);
    timeHead = timeAnchor + length;

    if (! engine.isRolling())
        setCursor (timeHead);

    return Result::good ("repeated " + formatBars (a) + L" \x2192 " + formatBars (b) + (times > 1 ? " " + juce::String (times) + " times" : juce::String())
                         + L" on every track \x00b7 what came after starts at " + formatBars (b + length * times) + L" \x00b7 ctrl+z undoes");
}

// "repeat" (or "again", which can be typed on an empty line, where r zooms): the time
// selection; "repeat 9 25": bars 9 to 25; "repeat chorus": from the marker chorus to the next
// one; "repeat chorus bridge": between two markers. A last "x3": that many times.
Result App::repeatCommand (juce::StringArray args)
{
    if (session == nullptr)
        return Result::fail ("no session");

    args.removeEmptyStrings();
    int times = 1;

    if (! args.isEmpty() && args[args.size() - 1].substring (0, 1).equalsIgnoreCase ("x") && args[args.size() - 1].substring (1).containsOnly ("0123456789")
        && args[args.size() - 1].length() > 1)
    {
        times = args[args.size() - 1].substring (1).getIntValue();
        args.remove (args.size() - 1);

        if (times < 1 || times > 32)
            return Result::fail ("repeat it 1 to 32 times (x2)");
    }

    const auto usage = Result::fail (L"repeat 9 25 (bars) \x00b7 repeat chorus (a marker, to the next one) \x00b7 repeat (the selection) \x00b7 x2 at the end: twice");

    // A marker's name may be more than one word ("beat in").
    if (args.size() >= 2)
        for (const auto& m : session->tree())
            if (m.hasType (ids::MARKER) && m[ids::name].toString().equalsIgnoreCase (args.joinIntoString (" ")))
            {
                args = juce::StringArray (args.joinIntoString (" "));
                break;
            }

    if (args.size() > 2)
        return usage;

    if (args.isEmpty())
        return hasTimeSelection() ? repeatSection (timeSelection(), times) : usage;

    // A marker dropped while playing lands a moment late: its section starts on the nearest beat.
    const auto spb = session->samplesPerBeat();
    auto onBeat = [spb] (juce::int64 pos) { return (juce::int64) std::llround (std::round ((double) pos / spb) * spb); };
    juce::int64 nextMarker = -1;

    auto place = [&] (const juce::String& spec, juce::int64& pos) -> juce::String
    {
        if (spec.containsOnly ("0123456789.:"))
        {
            const auto r = parsePosition (spec, pos);
            return r.wasOk() ? juce::String() : r.getErrorMessage();
        }

        juce::int64 found = -1;

        for (const auto& m : session->tree())
            if (m.hasType (ids::MARKER) && m[ids::name].toString().equalsIgnoreCase (spec) && found < 0)
                found = (juce::int64) m[ids::position];

        if (found < 0)
            return "no marker named " + spec;

        for (const auto& m : session->tree())
            if (const auto at = (juce::int64) m[ids::position]; m.hasType (ids::MARKER) && at > found && (nextMarker < 0 || at < nextMarker))
                nextMarker = at;

        pos = onBeat (found);
        return {};
    };

    juce::int64 from = 0, to = 0;

    if (const auto why = place (args[0], from); why.isNotEmpty())
        return Result::fail (why);

    if (args.size() == 2)
    {
        if (const auto why = place (args[1], to); why.isNotEmpty())
            return Result::fail (why);
    }
    else if (args[0].containsOnly ("0123456789.:"))
    {
        return usage;
    }
    else if (nextMarker < 0)
    {
        return Result::fail ("no marker after " + args[0] + L" \x00b7 repeat " + args[0] + " 25 says where it ends");
    }
    else
    {
        to = onBeat (nextMarker);
    }

    if (to <= from)
        return Result::fail (to == from ? "that range is empty" : "it ends before it starts");

    return repeatSection ({ from, to }, times);
}

Result App::selectRange (const juce::String& fromSpec, const juce::String& toSpec)
{
    juce::int64 from = 0, to = 0;

    if (fromSpec.isEmpty() || toSpec.isEmpty())
        return Result::fail ("sel from to, e.g. sel 3 5 (bars 3 to 5)");

    if (auto r = parsePosition (fromSpec, from); r.failed())
        return Result::fail (r.getErrorMessage());

    if (auto r = parsePosition (toSpec, to); r.failed())
        return Result::fail (r.getErrorMessage());

    if (from == to)
        return Result::fail ("that range is empty");

    timeAnchor = from;
    timeHead = to;

    if (! engine.isRolling())
        setCursor (to);

    return Result::good ("selected " + formatBars (juce::jmin (from, to)) + L" \x2192 " + formatBars (juce::jmax (from, to)));
}
} // namespace taw
