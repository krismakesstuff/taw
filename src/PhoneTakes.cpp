// A take from the phone into the session: imported at the cursor on a new track and, when the
// phone asked for drums or for notes, listened to (Hum.h) and built as a part beside it.

#include "App.h"

#include <chrono>

namespace taw
{
namespace
{
juce::String titled (const juce::String& kind) { return kind.substring (0, 1).toUpperCase() + kind.substring (1); }

// The library's sample of a kind for the mouth's version of it, or none. A mouth is nowhere near
// a drum in Hz (its kick sits around 200 Hz, a kick drum around 50), so they're matched by where
// each stands in its own range: a dark mouth kick is a dark kick of the library's. Of the samples
// about that bright, the one that rings nearest as long.
juce::String sampleFor (const Library* library, const juce::String& kind, double brightnessHz, double decayMs)
{
    std::vector<const SampleInfo*> found;

    if (library != nullptr)
        for (const auto& s : library->samples())
            if (s.kind() == kind && s.seconds <= 3.0 && s.centroidHz > 0.0 && juce::File (s.path).existsAsFile())
                found.push_back (&s);

    if (found.empty())
        return {};

    std::sort (found.begin(), found.end(), [] (const SampleInfo* a, const SampleInfo* b) { return a->centroidHz < b->centroidHz; });

    // What a mouth makes of each drum, darkest to brightest (a kick or tom by its body, the rest by their attack).
    const auto [dark, bright] = kind == "kick" || kind == "tom" ? std::pair { 150.0, 450.0 }
                              : kind == "snare" || kind == "clap" || kind == "rim" ? std::pair { 800.0, 4000.0 }
                              : kind == "hihat" || kind == "open hat" || kind == "cymbal" ? std::pair { 2000.0, 9000.0 }
                              : std::pair { 500.0, 6000.0 };
    const double along = juce::jlimit (0.0, 1.0, std::log (std::max (20.0, brightnessHz) / dark) / std::log (bright / dark));
    const int count = (int) found.size(), at = juce::roundToInt (along * (count - 1)), reach = std::max (2, count / 13);
    const SampleInfo* best = found[(size_t) at];
    double nearest = 1.0e9;

    for (int i = std::max (0, at - reach); i <= std::min (count - 1, at + reach); ++i)
        if (const double off = std::abs (std::log (std::max (5.0, found[(size_t) i]->decayMs) / std::max (5.0, decayMs))); off < nearest)
        {
            nearest = off;
            best = found[(size_t) i];
        }

    return best->path;
}

// How bright the take's hits of a kind are: a kick or tom by its body, a snare or hat by its attack.
double brightnessOf (const Heard& heard, const juce::String& kind)
{
    std::vector<double> values;

    for (const auto& hit : heard.hits)
        if (hit.kind == kind)
            values.push_back (kind == "kick" || kind == "tom" ? hit.centroidHz : hit.attackHz);

    if (values.empty())
        return 0.0;

    std::nth_element (values.begin(), values.begin() + (std::ptrdiff_t) values.size() / 2, values.end());
    return values[values.size() / 2];
}

// How long the take's hits of a kind ring (the middle one).
double decayOf (const Heard& heard, const juce::String& kind)
{
    std::vector<double> values;

    for (const auto& hit : heard.hits)
        if (hit.kind == kind)
            values.push_back (hit.decayMs);

    if (values.empty())
        return 0.0;

    std::nth_element (values.begin(), values.begin() + (std::ptrdiff_t) values.size() / 2, values.end());
    return values[values.size() / 2];
}
} // namespace

juce::String App::phoneStatus() const
{
    if (phoneJob == nullptr)
        return {};

    const auto name = phoneJob->take.file.getFileName();

    switch (phoneJob->stage)
    {
        case PhoneJob::Stage::importing: return "bringing in " + name;
        case PhoneJob::Stage::listening: return "listening to " + name + " for " + phoneJob->take.as;
        case PhoneJob::Stage::drums:     return "building drums from " + name;
    }

    return {};
}

void App::pollPhone()
{
    if (! phone.running())
        return;

    if (session != nullptr)
        phone.setSession (session->name(), session->bpm(), session->beatsPerBar(), session->numTracks() == 0 && phoneJob == nullptr, phoneKeyName());
    else
        phone.setSession ({});

    phone.setTransport (recording ? "recording" : engine.isRolling() ? "playing" : "stopped");

    // Play and stop, from the phone. A recording made at the keys isn't the phone's to stop.
    for (const auto& ask : phone.asksReceived())
    {
        if (session == nullptr)
            continue;

        if (ask.play)
            say (phonePlay (ask.bars, true));
        else if (recording)
            say (Result::fail ("the phone asked for stop: taw is recording, so it's left to you"));
        else if (engine.isRolling())
            say (stop());
    }

    for (auto& take : phone.takeReceived())
        phoneWaiting.push_back (std::move (take));

    if (phoneJob != nullptr)
    {
        const bool playAfter = phoneJob->take.playAfter;
        const int bars = phoneJob->take.bars;
        stepPhoneJob();

        // The take is in (or wasn't to be): the loop plays, if the phone asked, once nothing more is waiting.
        if (phoneJob == nullptr && playAfter && phoneWaiting.empty() && session != nullptr && ! recording)
            if (const auto r = phonePlay (bars, false); ! r.ok)
                say (r);

        return;
    }

    if (phoneWaiting.empty() || session == nullptr || import != nullptr || recording)
        return;

    auto job = std::make_unique<PhoneJob>();
    job->take = phoneWaiting.front();
    phoneWaiting.erase (phoneWaiting.begin());
    job->tracksBefore = session->numTracks();

    if (const auto r = startImport ({ job->take.file.getFullPathName() }, -1, ImportAs::audio); ! r.ok)
        return say (r);

    // Listened to while it's imported (off this thread: a long take takes a second or two).
    if (job->take.as != "audio")
        job->heard = std::async (std::launch::async, [file = job->take.file]
        {
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            return hear (file, formats);
        });

    say (Result::good ("from the phone: " + job->take.file.getFileName() + (job->take.as != "audio" ? ", to be made into " + job->take.as : juce::String())));
    phoneJob = std::move (job);
}

Result App::phonePlay (int bars, bool restart)
{
    if (session == nullptr)
        return Result::fail ("no session open");

    if (recording)
        return Result::fail ("the phone asked for play: taw is recording");

    if (engine.isRolling() && ! restart)
        return Result::good();

    // The loop: from the bar the phone's parts start on. (Not an undo step: ctrl+z after a take takes the take back.)
    if (bars > 0 && phoneStartBeat >= 0.0 && phoneStartIn == session->location())
    {
        const double spb = session->samplesPerBeat();
        const auto from = (juce::int64) std::llround (phoneStartBeat * spb);
        const auto to = (juce::int64) std::llround ((phoneStartBeat + bars * juce::jmax (1, session->beatsPerBar())) * spb);
        auto s = session->tree();

        if ((juce::int64) s[ids::loopStart] != from || (juce::int64) s[ids::loopEnd] != to || ! (bool) s[ids::loop])
            s.setProperty (ids::loopStart, from, nullptr).setProperty (ids::loopEnd, to, nullptr).setProperty (ids::loop, true, nullptr);
    }

    if (engine.isRolling())
        return returnPlayhead();

    return play();
}

void App::writePhoneHits (int index, const juce::String& kind)
{
    auto track = session->track (index);
    track.setProperty (ids::name, titled (kind), um());
    auto clip = Session::makeHitClip (phoneJob->startBeat, 0.0, phoneJob->part.beats);
    track.appendChild (clip, um());

    for (const auto& hit : phoneJob->part.hits)
        if (hit.kind == kind)
            clip.appendChild (Session::makeHit (hit.beat, hit.vel), um());
}

void App::stepPhoneJob()
{
    auto& job = *phoneJob;
    const auto name = job.take.file.getFileName();
    const bool drums = job.take.as == "drums";

    if (session == nullptr)
        return phoneJob.reset(); // the session closed under it

    if (import != nullptr || recording)
        return;

    // Recorded on the phone to its click: the tempo and where beat one is in the take are known.
    const bool first = job.tracksBefore == 0;
    const bool clicked = job.take.downbeat >= 0.0 && job.take.bpm > 0.0;

    // A layer of a loop (made to the click, the phone's loop so many bars): nothing of it past the loop's end.
    const double loopBeats = clicked ? job.take.bars * (double) juce::jmax (1, session->beatsPerBar()) : 0.0;

    // Every part starts on the same bar line, so one take sits over the last: the first bar
    // line the first take's first beat could reach from the cursor ("phone here" moves it).
    // The recording moves along to sit under its part, losing what won't fit before it.
    const auto place = [this, loopBeats] (juce::ValueTree take, double leadSeconds)
    {
        const double spb = session->samplesPerBeat(), bar = juce::jmax (1, session->beatsPerBar());
        const double lead = leadSeconds * sampleRate();

        if (phoneStartBeat < 0.0 || phoneStartIn != session->location())
        {
            phoneStartBeat = std::ceil (((double) (juce::int64) take[ids::start] + lead) / spb / bar - 1.0e-6) * bar;
            phoneStartIn = session->location();
        }

        const auto from = (juce::int64) std::llround (phoneStartBeat * spb - lead);
        const auto cut = juce::jmax ((juce::int64) 0, -from);
        take.setProperty (ids::start, from + cut, um());
        take.setProperty (ids::offset, (juce::int64) take[ids::offset] + cut, um());
        auto length = juce::jmax ((juce::int64) 1, (juce::int64) take[ids::length] - cut);

        if (loopBeats > 0.0)
            length = juce::jlimit ((juce::int64) 1, length, (juce::int64) std::llround ((phoneStartBeat + loopBeats) * spb) - (from + cut));

        take.setProperty (ids::length, length, um());
        return phoneStartBeat;
    };

    if (job.stage == PhoneJob::Stage::importing)
    {
        // Its import is over: with a new track (the last), or not at all (the import said why).
        if (session->numTracks() <= job.tracksBefore)
            return phoneJob.reset();

        if (job.take.as == "audio")
        {
            // A plain recording made to the click: its beat one on the bar line, like a part's.
            if (clicked)
            {
                if (first)
                    session->tree().setProperty (ids::bpm, std::round (job.take.bpm), um());

                place (session->track (session->numTracks() - 1).getChildWithName (ids::CLIP), job.take.downbeat);
            }

            return phoneJob.reset();
        }

        // Muted: it's there to check the part against. (Still in the import's undo step.)
        session->track (session->numTracks() - 1).setProperty (ids::mute, true, um());
        job.stage = PhoneJob::Stage::listening;
    }

    if (job.stage == PhoneJob::Stage::listening)
    {
        if (job.heard.wait_for (std::chrono::seconds (0)) != std::future_status::ready)
            return;

        const auto heard = job.heard.get();

        if (! heard.has_value() || (drums ? heard->hits.empty() : heard->notes.empty()))
        {
            say (Result::fail ("from the phone: nothing to make " + job.take.as + " of was heard in " + name + L" \x00b7 the recording is in, muted"));
            return phoneJob.reset();
        }

        // One undo step from here (and no plugin window: nobody at the keys asked for one).
        const juce::ScopedValueSetter<bool> quiet (agentEditing, true);
        um()->beginNewTransaction ("phone: " + job.take.as + " from " + name);

        // The tempo: the click's if it was made to one. Else, in a session with nothing in it
        // yet the take sets it, and otherwise it was hummed to the session's.
        if (first && clicked)
            session->tree().setProperty (ids::bpm, std::round (job.take.bpm), um());

        // How late the phone's takes come back is found from a beat (its hits say it plainly) and
        // kept for what's sung after it, whose notes start too softly to tell.
        job.part = clicked ? arrange (*heard, drums, session->bpm(), job.take.downbeat, job.take.onGrid, drums ? -1.0 : phoneLate)
                           : arrange (*heard, drums, first ? 0.0 : session->bpm(), -1.0, job.take.onGrid);

        if (clicked && drums && heard->hits.size() >= 3)
            phoneLate = job.part.late;

        if (loopBeats > 0.0)
        {
            auto& part = job.part;
            std::erase_if (part.hits, [&] (const auto& hit) { return hit.beat >= loopBeats - 1.0e-6; });
            std::erase_if (part.notes, [&] (const auto& note) { return note.beat >= loopBeats - 1.0e-6; });

            for (auto& note : part.notes)
                note.length = std::min (note.length, loopBeats - note.beat);

            part.beats = loopBeats; // a short take's clip is the loop's length too
        }
        job.heardTake = *heard;

        // One drum asked for on the phone: every hit is that one, whatever it sounded like.
        if (drums && juce::StringArray { "kick", "snare", "hihat", "perc", "other" }.contains (job.take.instrument))
        {
            for (auto& hit : job.part.hits)
                hit.kind = job.take.instrument;

            for (auto& hit : job.heardTake.hits)
                hit.kind = job.take.instrument;
        }

        // Notes kept to a key, so one sung part agrees with the next: the one the phone named,
        // else the session's so far, else the one this take fits best (the session's from now).
        juce::String inKey;

        if (! drums)
        {
            if (const auto named = HumKey::named (job.take.key))
                phoneKey = named;
            else if (phoneKeyName().isEmpty())
                phoneKey = keyOf (job.part);

            phoneKeyIn = session->location();

            // The scale on the key's root that the notes go to: chromatic leaves them as sung.
            if (const auto& scale = job.take.scale; scale != "chromatic")
            {
                auto to = *phoneKey;
                to.minor = scale.startsWith ("minor") || (! scale.startsWith ("major") && to.minor);
                to.five = scale.endsWith ("pentatonic");
                snapToKey (job.part, to);
                inKey = " in " + to.name();
            }
        }

        // Chords: one of the key on each note sung (its own seven notes, whatever the scale snapped to).
        if (! drums && job.take.chords)
        {
            const auto key = *phoneKey;
            chordsOf (job.part, key);
            inKey = " as chords in " + key.name();
        }

        if (first && ! clicked)
            session->tree().setProperty (ids::bpm, std::round (job.part.bpm), um());

        job.startBeat = place (session->track (session->numTracks() - 1).getChildWithName (ids::CLIP), job.part.firstOnset);
        const auto at = formatBars ((juce::int64) std::llround (job.startBeat * session->samplesPerBeat()));

        if (drums)
        {
            for (const auto& hit : job.part.hits)
                job.kinds.addIfNotAlreadyThere (hit.kind);

            job.stage = PhoneJob::Stage::drums;
            return; // a sample track for each, from the next frame on
        }

        // Notes: on the instrument asked for, if taw has it; else on a track waiting for one.
        int index = -1;

        if (job.take.instrument.isNotEmpty() && plugins.hasScanned() && plugins.findInstrument (job.take.instrument).has_value()
            && loadInstrument (std::vector<int>(), job.take.instrument).ok)
        {
            index = session->numTracks() - 1;
            session->track (index).setProperty (ids::armed, false, um()); // the controller keeps playing what it played
        }
        else
        {
            session->addTrack ("Notes", 0, um()).setProperty (ids::kind, "instrument", um());
            index = session->numTracks() - 1;
        }

        auto clip = Session::makeMidiClip (job.startBeat, 0.0, job.part.beats);
        session->track (index).appendChild (clip, um());

        for (const auto& note : job.part.notes)
            clip.appendChild (Session::makeNote (note.beat, note.length, note.pitch, note.vel), um());

        const auto plugin = session->track (index)[ids::pluginName].toString();
        say (Result::good ("from the phone: " + juce::String ((int) job.part.notes.size()) + " notes" + inKey + " on track " + trackLabel (index)
                           + (plugin.isNotEmpty() ? " (" + plugin + ")" : juce::String()) + " at " + at
                           + (plugin.isEmpty() ? L" \x00b7 " + trackLabel (index) + " inst <name> gives it a sound" : juce::String())
                           + L" \x00b7 the recording is muted beside them"));
        return phoneJob.reset();
    }

    // Drums: a sample track for each drum heard, one at a time (a sample is imported, like any).
    if (job.sampleComing)
    {
        job.sampleComing = false;

        if (session->numTracks() > job.tracksBefore + 1 + job.kind) // its track is in (the import's undo step takes the hits too)
            writePhoneHits (session->numTracks() - 1, job.kinds[job.kind]);

        ++job.kind;
    }

    while (job.kind < job.kinds.size())
    {
        const auto kind = job.kinds[job.kind];
        loadLibrary();

        if (const auto sample = sampleFor (library.get(), kind, brightnessOf (job.heardTake, kind), decayOf (job.heardTake, kind));
            sample.isNotEmpty() && startImport ({ sample }, -1, ImportAs::sample).ok)
        {
            job.sampleComing = true;
            return;
        }

        // The library has none of this kind: an empty sample track, for one to be given (3 sample <file>).
        const juce::ScopedValueSetter<bool> quiet (agentEditing, true);
        um()->beginNewTransaction ("phone: " + kind + " from " + name);
        session->addTrack (titled (kind), 0, um()).setProperty (ids::kind, "sample", um());
        writePhoneHits (session->numTracks() - 1, kind);
        ++job.kind;
    }

    say (Result::good ("from the phone: " + juce::String ((int) job.part.hits.size()) + " hits (" + job.kinds.joinIntoString (", ") + ") at "
                       + formatBars ((juce::int64) std::llround (job.startBeat * session->samplesPerBeat()))
                       + (job.tracksBefore == 0 ? ", tempo " + juce::String (session->bpm(), 0) : juce::String())
                       + L" \x00b7 the recording is muted beside them"));
    phoneJob.reset();
}
} // namespace taw
