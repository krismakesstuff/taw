// Inserts: five effect slots per track (A to E), run after the track's source (and its
// instrument), before its sends and fader. Each is an INSERT in the track holding the same
// plugin, pluginName and pluginState an instrument track has.

#include "App.h"

namespace taw
{
namespace
{
int slotOf (const juce::String& token) // "b" -> 1, else -1
{
    const auto t = token.toLowerCase();
    return t.length() == 1 && t[0] >= 'a' && t[0] < 'a' + Session::numSends ? (int) (t[0] - 'a') : -1;
}
} // namespace

void App::addInserts (TrackPlay& tp, const juce::ValueTree& track, bool offline)
{
    for (int s = 0; s < Session::numSends; ++s)
    {
        const auto node = Session::insert (track, s);

        if (! node.isValid() || (bool) node[ids::bypass])
            continue;

        auto* in = offline ? hostedEntry (node) : liveEntry (node);

        if (in == nullptr || in->slot == nullptr)
            continue;

        // Low latency mode: plugins with more latency than the limit sit out (never in a bounce).
        if (! offline && lowLatency && in->slot->latency() > (int) session->tree()[ids::lowLatencyMax])
            continue;

        const auto prefix = "fx " + Session::slotName (s).toLowerCase() + "/";

        // Sidechain: the track its key input hears (applyRouting drops one that can't run first).
        TrackPlay::Key key;

        if (const auto id = node[ids::key].toString(); id.isNotEmpty() && track.hasType (ids::TRACK) && in->slot->hasSidechain())
            key.source = session->trackById (id);

        if (! offline || handOffPlugins) // live, or closing (the bounce takes the session's own)
        {
            if (key.source >= 0)
                in->slot->setSidechain (true);

            tp.inserts.push_back (in->slot);
            tp.keys.push_back (key);
            addParameterCurves (tp, track, in->slot, prefix);
            continue;
        }

        // A bounce plays its own copy, so the live one keeps running meanwhile.
        juce::String problem;

        if (auto copy = createPlugin (node, sampleRate(), 8192, problem))
        {
            if (key.source >= 0)
                copy->setSidechain (true);

            tp.keys.push_back (key);
            copy->setState (in->slot->getState());
            copy->setNonRealtime (true);
            addParameterCurves (tp, track, copy, prefix);
            tp.inserts.push_back (std::move (copy));
        }
    }
}

void App::dropPlugin (const juce::ValueTree& node)
{
    for (auto it = hosted.begin(); it != hosted.end(); ++it)
        if (it->node == node)
        {
            writePluginState (*it);

            if (it->slot != nullptr)
                it->slot->closeEditor();

            hosted.erase (it);
            return;
        }
}

bool App::insertSittingOut (const juce::ValueTree& node) const
{
    if (! lowLatency)
        return false;

    for (const auto& in : hosted)
        if (in.node == node)
            return in.slot != nullptr && in.slot->latency() > (int) session->tree()[ids::lowLatencyMax];

    return false;
}

juce::String App::insertProblem (const juce::ValueTree& node) const
{
    for (const auto& in : hosted)
        if (in.node == node)
            return in.slot == nullptr ? in.problem : juce::String();

    return {};
}

//==============================================================================
juce::String App::insertOwnerName (int track) const
{
    return track < 0 ? juce::String ("the mix") : "track " + trackLabel (track);
}

juce::String App::describeInserts (int track) const
{
    juce::StringArray parts;

    for (int s = 0; s < Session::numSends; ++s)
        if (const auto insert = Session::insert (automationOwner (track), s); insert.isValid())
        {
            const auto key = session->trackById (insert[ids::key].toString());
            parts.add (Session::slotName (s) + " " + insert[ids::pluginName].toString() + ((bool) insert[ids::bypass] ? " (bypassed)" : "")
                       + (key >= 0 ? L" (key \x2190 " + trackLabel (key) + " " + session->track (key)[ids::name].toString() + ")" : juce::String()));
        }

    return parts.joinIntoString (juce::String (L" \x00b7 "));
}

std::vector<int> App::insertsMeant (int track, int slot, const juce::String& words, juce::String& error) const
{
    const auto owner = automationOwner (track);
    const auto prefix = routingPrefix (track);
    std::vector<int> all, matching;

    for (int s = 0; s < Session::numSends; ++s)
        if (const auto insert = Session::insert (owner, s); insert.isValid())
        {
            all.push_back (s);

            const auto name = insert[ids::pluginName].toString().toLowerCase();
            bool every = words.isNotEmpty();

            for (const auto& w : juce::StringArray::fromTokens (words.toLowerCase(), " ", ""))
                every = every && name.contains (w);

            if (every)
                matching.push_back (s);
        }

    if (slot >= 0)
    {
        if (std::find (all.begin(), all.end(), slot) == all.end())
            error = insertOwnerName (track) + " insert " + Session::slotName (slot) + " is empty";

        return error.isEmpty() ? std::vector<int> { slot } : std::vector<int>();
    }

    if (all.empty())
        error = insertOwnerName (track) + " has no inserts";
    else if (words.isNotEmpty() && matching.empty())
        error = "no insert on " + insertOwnerName (track) + " matches " + words.quoted() + L" \x00b7 " + describeInserts (track);
    else if (words.isEmpty() && all.size() > 1)
        error = L"which insert? " + describeInserts (track) + L" \x00b7 e.g. " + prefix + " ins " + Session::slotName (all.back()).toLowerCase() + " x";

    return error.isNotEmpty() ? std::vector<int>() : words.isNotEmpty() ? matching : all;
}

Result App::loadEffect (int index, int slot, const juce::PluginDescription& desc)
{
    if (session == nullptr || index < -1 || index >= session->numTracks())
        return Result::fail ("no such track");

    if (recording)
        return Result::fail ("stop recording first");

    const auto rate = engine.deviceSampleRate() > 0.0 ? engine.deviceSampleRate() : sampleRate();
    juce::String error;
    auto track = automationOwner (index);
    auto plugin = plugins.create (desc, rate, engine.maxBlockSize(), error, trackIsStereo (track) ? 2 : 1);

    if (plugin == nullptr)
        return Result::fail (error);

    beginEdit ("fx " + desc.name);

    // Replacing: the old one's state is kept on disk, so undo brings it back.
    if (auto old = Session::insert (track, slot); old.isValid())
    {
        dropPlugin (old);
        track.removeChild (old, um());
    }

    const auto base = (index < 0 ? juce::String ("mix") : juce::String (index + 1).paddedLeft ('0', 2)) + "-" + juce::File::createLegalFileName (desc.name).replaceCharacter (' ', '_');
    const auto stateFile = newPluginStateFile (base);

    juce::ValueTree node (ids::INSERT);
    node.setProperty (ids::slot, Session::slotName (slot).toLowerCase(), nullptr)
        .setProperty (ids::plugin, desc.createIdentifierString(), nullptr)
        .setProperty (ids::pluginName, desc.name, nullptr)
        .setProperty (ids::pluginState, stateFile.getRelativePathFrom (session->ownFolder()).replaceCharacter ('\\', '/'), nullptr);
    track.appendChild (node, um());

    hosted.push_back ({ node, std::move (plugin), {}, {} });
    rebuildGraph();

    // Like Pro Tools: a new plugin opens its window, in place of any other (not when an agent
    // added it: the user didn't ask for it, and a plugin's own dialog would hold taw).
    if (console.isOpen() && ! agentEditing)
        toggleInsertEditor (index, slot);

    const auto cmd = routingPrefix (index) + " ins " + Session::slotName (slot).toLowerCase();
    return Result::good (insertOwnerName (index) + " insert " + Session::slotName (slot) + ": " + desc.name
                         + L" \x00b7 " + cmd + L" x removes it \x00b7 " + cmd + " off bypasses it");
}

Result App::removeInsert (int index, int slot)
{
    auto track = automationOwner (index);
    const auto node = Session::insert (track, slot);

    if (! node.isValid())
        return Result::fail ("insert " + Session::slotName (slot) + " is empty");

    const auto name = node[ids::pluginName].toString();
    dropPlugin (node);
    track.removeChild (node, um());
    return Result::good (insertOwnerName (index) + " insert " + Session::slotName (slot) + ": removed " + name
                         + L" \x00b7 ctrl+z brings it back");
}

Result App::toggleInsertEditor (int index, int slot)
{
    const auto track = automationOwner (index);
    const auto node = Session::insert (track, slot);

    if (! node.isValid())
        return Result::fail ("insert " + Session::slotName (slot) + " is empty");

    auto* in = hostedEntry (node);

    if (in == nullptr || in->slot == nullptr)
        return Result::fail ("insert " + Session::slotName (slot) + ": " + (in != nullptr ? in->problem : juce::String ("didn't load")));

    if (in->slot->editorShowing())
    {
        in->slot->closeEditor();
        writePluginState (*in);
        return Result::good ("closed " + in->slot->name());
    }

    // One plugin window at a time: it follows you from slot to slot.
    closePluginWindows();
    in->touched = true; // whatever happens in there may differ from the save
    in->slot->showEditor ((index < 0 ? juce::String ("Mix") : trackLabel (index) + " " + track[ids::name].toString()) + L" \x00b7 " + Session::slotName (slot) + L" \x00b7 "
                          + in->slot->name() + L" \x00b7 taw");
    return Result::good (in->slot->name() + L" window open \x00b7 | again (or its close button) closes it");
}

void App::closePluginWindows()
{
    for (auto& in : hosted)
        if (in.slot != nullptr && in.slot->editorShowing())
        {
            in.slot->closeEditor();
            writePluginState (in);
        }
}

// | (shift+\): open or close the plugin under the cursor, playing or not. In the routing column,
// the slot there: an insert's window (empty: the effects picker), or the bus picker on a send or
// the output. On a track: its instrument, else its first insert, else the effects picker for
// insert A. On the mix, the same for its inserts.
Result App::togglePluginHere()
{
    if (session == nullptr || onTopLane())
        return Result::fail (L"| opens a track's plugin \x2014 \x2193 to one");

    // On the mix: its inserts.
    const auto who = ioTrack();
    const auto track = automationOwner (who);

    if (ioCell >= ioFirstSend && who >= 0)
    {
        openBusPicker (focused, ioCell == ioOutput ? 0 : ioCell - ioFirstSend + 1);
        return Result::good();
    }

    if (ioCell < 0 && who >= 0 && Session::isInstrumentTrack (track))
        return toggleEditor (focused);

    int slot = ioCell;

    for (int k = 0; slot < 0 && k < Session::numSends; ++k)
        if (Session::insert (track, k).isValid())
            slot = k;

    if (slot >= 0 && Session::insert (track, slot).isValid())
        return toggleInsertEditor (who, slot);

    openPluginPicker (who, std::max (0, slot));
    return Result::good();
}

void App::followWindow (int index, int slot)
{
    const bool anyOpen = std::any_of (hosted.begin(), hosted.end(), [] (const auto& in) { return in.slot != nullptr && in.slot->editorShowing(); });

    if (! anyOpen || slot < 0 || index < -1 || index >= session->numTracks())
        return;

    const auto node = Session::insert (automationOwner (index), slot);

    if (! node.isValid())
        return;

    if (auto* in = hostedEntry (node); in != nullptr && in->slot != nullptr && ! in->slot->editorShowing())
        toggleInsertEditor (index, slot);
}

Result App::swapInserts (int index, int slot, int other)
{
    if (other < 0 || other >= Session::numSends || other == slot)
        return Result::fail ("inserts run A to E");

    const auto track = automationOwner (index);
    auto a = Session::insert (track, slot), b = Session::insert (track, other);

    if (! a.isValid() && ! b.isValid())
        return Result::good();

    if (a.isValid())
        a.setProperty (ids::slot, Session::slotName (other).toLowerCase(), um());

    if (b.isValid())
        b.setProperty (ids::slot, Session::slotName (slot).toLowerCase(), um());

    juce::StringArray chain;

    for (int s = 0; s < Session::numSends; ++s)
        if (const auto n = Session::insert (track, s); n.isValid())
            chain.add (Session::slotName (s) + " " + n[ids::pluginName].toString());

    return Result::good (insertOwnerName (index) + L" inserts: " + chain.joinIntoString (juce::String (L" \x2192 ")));
}

Result App::toggleBypass (int index, int slot)
{
    auto node = Session::insert (automationOwner (index), slot);

    if (! node.isValid())
        return Result::fail ("insert " + Session::slotName (slot) + " is empty");

    node.setProperty (ids::bypass, ! (bool) node[ids::bypass], um());
    return Result::good ("insert " + Session::slotName (slot) + " " + node[ids::pluginName].toString() + ((bool) node[ids::bypass] ? " bypassed" : " on"));
}

// Sidechain. The insert's plugin hears another track on its key input: that track as it is after
// its own inserts, before its pan and fader, and whether or not it's muted (a kick you don't
// hear can still duck the bass). from: a track ("1", "kick"), or off.
Result App::keyInsert (int track, int slot, const juce::String& from)
{
    if (track < 0)
        return Result::fail ("the mix's inserts take no key: key an insert on a track or a bus");

    juce::String error;
    const auto meant = insertsMeant (track, slot, {}, error);

    if (meant.size() != 1)
        return Result::fail (error.isNotEmpty() ? error : "which insert? " + describeInserts (track));

    slot = meant.front();
    auto node = Session::insert (session->track (track), slot);
    const auto name = node[ids::pluginName].toString();
    const auto where = insertOwnerName (track) + " insert " + Session::slotName (slot) + " " + name;
    const auto cmd = routingPrefix (track) + " ins " + Session::slotName (slot).toLowerCase() + " key";
    const auto word = from.trim().toLowerCase();

    if (word.isEmpty())
    {
        const auto source = session->trackById (node[ids::key].toString());
        return Result::good (source >= 0 ? where + " is keyed from " + trackLabel (source) + " " + session->track (source)[ids::name].toString() + L" \x00b7 " + cmd + " off unkeys it"
                                         : where + L" has no key \x00b7 " + cmd + " 1 keys it from track 1");
    }

    if (word == "off" || word == "x" || word == "none")
    {
        if (! node.hasProperty (ids::key))
            return Result::good (where + " has no key");

        node.removeProperty (ids::key, um());
        return Result::good (where + ": key off");
    }

    const auto sources = tracksNamed (from, error);

    if (sources.size() != 1)
        return Result::fail (error.isNotEmpty() ? error : juce::String ("a key comes from one track: ") + cmd + " 1");

    const auto source = sources.front();
    const auto sourceName = trackLabel (source) + " " + session->track (source)[ids::name].toString();

    if (source == track)
        return Result::fail ("that's the track itself: a key comes from another track");

    if (feeds (track, source))
        return Result::fail (insertOwnerName (track) + " plays into " + sourceName + ", so it can't be keyed from it");

    auto* in = hostedEntry (node);

    if (in == nullptr || in->slot == nullptr)
        return Result::fail (name + ": " + (in != nullptr ? in->problem : juce::String ("didn't load")));

    if (! in->slot->hasSidechain())
        return Result::fail (name + " has no sidechain input");

    if (! in->slot->setSidechain (true))
        return Result::fail (name + " wouldn't turn its sidechain input on");

    node.setProperty (ids::key, session->track (source)[ids::uid], um());
    rebuildGraph();
    return Result::good (where + " keyed from " + sourceName + L" \x00b7 switch the plugin to its external sidechain \x00b7 " + cmd + " off unkeys it");
}

// Copies inserts onto other tracks, as they are now (settings, bypass, key): slot < 0 every
// insert of from, each into the same slot where that's free, else the first free one; one insert
// can name its slot there (toSlot), replacing what's in it.
Result App::copyInserts (int from, int slot, const std::vector<int>& to, int toSlot)
{
    const auto source = automationOwner (from);
    std::vector<int> slots;

    for (int s = 0; s < Session::numSends; ++s)
        if ((slot < 0 || s == slot) && Session::insert (source, s).isValid())
            slots.push_back (s);

    if (slots.empty())
        return Result::fail (slot >= 0 ? insertOwnerName (from) + " insert " + Session::slotName (slot) + " is empty" : insertOwnerName (from) + " has no inserts");

    if (toSlot >= 0 && slots.size() > 1)
        return Result::fail ("a slot there takes one insert: " + routingPrefix (from) + " ins b copy 5 c");

    if (recording)
        return Result::fail ("stop recording first");

    // Everything has a place before anything changes.
    for (auto d : to)
    {
        if (d == from)
            return Result::fail ("that's the track they're on");

        int free = 0;

        for (int s = 0; s < Session::numSends; ++s)
            free += Session::insert (session->track (d), s).isValid() ? 0 : 1;

        if (toSlot < 0 && free < (int) slots.size())
            return Result::fail ("track " + trackLabel (d) + " has " + juce::String (free) + " free insert" + (free == 1 ? "" : "s") + ", not " + juce::String ((int) slots.size())
                                 + L" \x00b7 " + routingPrefix (d) + " ins e x frees one");
    }

    juce::StringArray reserved, names;

    for (auto d : to)
    {
        auto dest = session->track (d);
        const bool stereo = trackIsStereo (dest);

        for (auto s : slots)
        {
            const auto original = Session::insert (source, s);
            int at = toSlot >= 0 ? toSlot : Session::insert (dest, s).isValid() ? -1 : s;

            for (int k = 0; at < 0 && k < Session::numSends; ++k)
                if (! Session::insert (dest, k).isValid())
                    at = k;

            if (auto old = Session::insert (dest, at); old.isValid())
            {
                dropPlugin (old);
                dest.removeChild (old, um());
            }

            auto copy = original.createCopy();
            copy.setProperty (ids::slot, Session::slotName (at).toLowerCase(), nullptr);

            // Onto a track of the other width: the plugin's version for it, where it comes in
            // both ("X Mono", "X Stereo"); its settings go along.
            if (stereo != trackIsStereo (source))
            {
                auto base = original[ids::pluginName].toString();

                for (auto* suffix : { " Mono/Stereo", " Mono", " Stereo" })
                    if (base.endsWithIgnoreCase (suffix))
                    {
                        base = base.dropLastCharacters ((int) juce::String (suffix).length());
                        break;
                    }

                if (const auto other = plugins.findEffect (base, ! stereo); other && other->name.startsWithIgnoreCase (base))
                    copy.setProperty (ids::plugin, other->createIdentifierString(), nullptr).setProperty (ids::pluginName, other->name, nullptr);
            }

            // A key from the track it lands on, or one that track plays into, can't be.
            if (const auto key = session->trackById (copy[ids::key].toString()); key == d || (key >= 0 && feeds (d, key)))
                copy.removeProperty (ids::key, nullptr);

            // Its settings as they are now (its window may have changed them since the last
            // save), in a state file of the copy's own.
            juce::MemoryBlock state;
            bool have = false;

            for (auto& in : hosted)
                if (in.node == original && in.slot != nullptr)
                {
                    state = in.slot->getState();
                    have = true;
                }

            if (const auto path = original[ids::pluginState].toString(); ! have && path.isNotEmpty())
                have = pluginStateFile (path, false).loadFileAsData (state);

            const auto base = juce::String (d + 1).paddedLeft ('0', 2) + "-" + juce::File::createLegalFileName (copy[ids::pluginName].toString()).replaceCharacter (' ', '_');
            juce::String rel;

            for (int n = 1; rel.isEmpty() || reserved.contains (rel); ++n)
                rel = newPluginStateFile (n > 1 ? base + "_" + juce::String (n) : base).getRelativePathFrom (session->ownFolder()).replaceCharacter ('\\', '/');

            reserved.add (rel);
            copy.setProperty (ids::pluginState, rel, nullptr);

            if (have)
            {
                const auto file = pluginStateFile (rel, true);
                file.getParentDirectory().createDirectory();
                file.replaceWithData (state.getData(), state.getSize());
            }

            dest.appendChild (copy, um());
            names.addIfNotAlreadyThere (copy[ids::pluginName].toString());
        }
    }

    rebuildGraph(); // they load as a session's plugins do, one a frame

    juce::StringArray onto;

    for (auto d : to)
        onto.add (trackLabel (d));

    return Result::good ("copied " + names.joinIntoString (", ") + " from " + insertOwnerName (from) + " to track" + (to.size() == 1 ? " " : "s ") + onto.joinIntoString (", ")
                         + L", settings and all \x00b7 ctrl+z takes them off");
}

// ins                the effects picker, for the first free slot (and what's in the slots)
// ins valhalla       into the first free slot
// ins b | ins b valhalla | ins b>d
//                    open/close slot B's window (empty: the picker), load into it, swap with D
// ins b x | ins l3 x | ins x      remove it: by slot, by name, or the only one ("del",
// ins b off | ins l3 on           "remove" too); bypass it or back on, the same ways
// ins a key 1 | ins a key off     sidechain: its key input hears track 1 (keyInsert)
// ins copy 5-7 | ins b copy 5 c   all its inserts, or one, onto other tracks (copyInserts)
// (fx: the old name, still understood.)
Result App::editInserts (const std::vector<int>& tracks, const juce::StringArray& argsIn)
{
    if (tracks.empty())
        return Result::fail (L"ins works on a track \x2014 \x2193 to one, or 2 ins");

    auto args = argsIn;
    const auto joined = args.joinIntoString ("").removeCharacters (" ").toLowerCase();

    // b>d: swap.
    if (joined.length() == 3 && joined[1] == '>' && slotOf (joined.substring (0, 1)) >= 0 && slotOf (joined.substring (2)) >= 0)
    {
        Result last;

        for (auto t : tracks)
            last = swapInserts (t, slotOf (joined.substring (0, 1)), slotOf (joined.substring (2)));

        return last;
    }

    int slot = args.isEmpty() ? -1 : slotOf (args[0]);

    if (slot >= 0)
        args.remove (0);

    const auto first = tracks.front();

    // ins a key 1 | ins a key off | ins a key: the sidechain.
    if (! args.isEmpty() && args[0].equalsIgnoreCase ("key"))
    {
        args.remove (0);
        Result last;

        for (auto t : tracks)
            if (last = keyInsert (t, slot, args.joinIntoString (" ")); ! last.ok)
                return last;

        return last;
    }

    // ins copy 5-7 | ins b copy 5 [c]: onto other tracks.
    if (! args.isEmpty() && args[0].equalsIgnoreCase ("copy"))
    {
        juce::String error;
        const auto usage = routingPrefix (first) + " ins copy 5 (all its inserts onto track 5), " + routingPrefix (first) + " ins b copy 5-7, " + routingPrefix (first) + " ins b copy 5 c";
        const auto to = tracksNamed (args[1], error);

        if (to.empty())
            return Result::fail (args[1].isEmpty() ? "copy onto which track? " + usage : error);

        if (tracks.size() != 1 || (args[2].isNotEmpty() && slotOf (args[2]) < 0) || args.size() > 3)
            return Result::fail (usage);

        return copyInserts (first, slot, to, args[2].isNotEmpty() ? slotOf (args[2]) : -1);
    }

    // Removing or bypassing: the word anywhere, the insert by slot, name, or as the only one.
    bool remove = false;
    juce::String onOff;
    juce::StringArray words;

    for (const auto& a : args)
    {
        const auto lower = a.toLowerCase();

        if (lower == "x" || lower == "del" || lower == "remove")
            remove = true;
        else if (lower == "off" || lower == "on")
            onOff = lower;
        else
            words.add (a);
    }

    if (remove || onOff.isNotEmpty())
    {
        Result last;
        juce::StringArray done;

        for (auto t : tracks)
        {
            juce::String error;
            const auto meant = insertsMeant (t, slot, words.joinIntoString (" "), error);

            if (meant.empty())
                return Result::fail (error);

            for (auto s : meant)
            {
                if (remove)
                {
                    if (last = removeInsert (t, s); ! last.ok)
                        return last;

                    continue;
                }

                auto node = Session::insert (automationOwner (t), s);
                node.setProperty (ids::bypass, onOff == "off", um());
                done.add (insertOwnerName (t) + " insert " + Session::slotName (s) + " " + node[ids::pluginName].toString() + (onOff == "off" ? " bypassed" : " on"));
            }
        }

        return remove ? last : Result::good (done.joinIntoString (juce::String (L" \x00b7 ")));
    }

    const auto rest = args.joinIntoString (" ").trim();

    // No slot: the first free one (on the first track named).
    if (slot < 0)
    {
        for (int s = 0; s < Session::numSends && slot < 0; ++s)
            if (! Session::insert (automationOwner (first), s).isValid())
                slot = s;

        if (slot < 0)
            return Result::fail (insertOwnerName (first) + L"'s inserts are all used: " + describeInserts (first)
                                 + L" \x00b7 " + routingPrefix (first) + " ins e <name> replaces E, " + routingPrefix (first) + " ins e x removes it");
    }
    else if (rest.isEmpty())
    {
        if (Session::insert (automationOwner (first), slot).isValid())
            return toggleInsertEditor (first, slot);
    }

    if (rest.isEmpty())
    {
        openPluginPicker (first, slot);

        if (! plugins.hasScanned())
            return Result::good (juce::String (L"scanning plugins (first time)\x2026"));

        // What's there already, and how it comes out, under the picker.
        if (const auto there = describeInserts (first); there.isNotEmpty())
            return Result::good (insertOwnerName (first) + " inserts " + there + L" \x00b7 " + routingPrefix (first) + " ins <slot or name> x removes one");

        return Result::good();
    }

    if (! plugins.hasScanned())
        return Result::fail (L"no plugins scanned yet \x2014 type scan (takes a moment), then " + routingPrefix (first) + " ins " + rest);

    const auto desc = plugins.findEffect (rest, ! trackIsStereo (automationOwner (first)));

    if (! desc)
        return Result::fail ("no effect matches " + rest.quoted() + L" \x00b7 " + routingPrefix (first) + L" ins alone lists them \x00b7 scan finds new ones");

    Result last;

    for (auto t : tracks)
        if (last = loadEffect (t, slot, *desc); ! last.ok)
            return last;

    return last;
}
} // namespace taw
