#include "Credits.h"

namespace taw
{
namespace
{
bool isItem (const juce::ValueTree& n)
{
    return n.hasType (ids::NOTE) || n.hasType (ids::HIT) || n.hasType (ids::CC) || n.hasType (ids::POINT);
}

bool isCreditable (const juce::ValueTree& n)
{
    return isItem (n) || n.hasType (ids::CLIP) || n.hasType (ids::MIDICLIP) || n.hasType (ids::HITCLIP) || n.hasType (ids::TRACK);
}

// What a thing is called in the history and the report: one, and several.
juce::String word (const juce::ValueTree& n, int count)
{
    const auto many = count != 1;

    if (n.hasType (ids::NOTE))  return many ? "notes" : "note";
    if (n.hasType (ids::HIT))   return many ? "hits" : "hit";
    if (n.hasType (ids::CC))    return many ? "controller moves" : "controller move";
    if (n.hasType (ids::POINT)) return many ? "automation points" : "automation point";
    if (n.hasType (ids::CLIP))  return many ? "audio clips" : "audio clip";
    if (n.hasType (ids::TRACK)) return many ? "tracks" : "track";
    return many ? "clips" : "clip";
}

// The track a node is in (by name), or "session" for the session's own.
juce::String whereOf (juce::ValueTree n)
{
    while (n.isValid() && ! n.hasType (ids::TRACK))
        n = n.getParent();

    return n.isValid() ? n[ids::name].toString() : juce::String ("session");
}

template <typename Fn>
void walk (const juce::ValueTree& n, Fn&& fn)
{
    fn (n);

    for (const auto& c : n)
        walk (c, fn);
}

// Changes that aren't anybody's work: what's shown, what's armed, where the loop is.
bool isHousekeeping (const juce::Identifier& id)
{
    static const juce::StringArray names { "uid", "nextTrackId", "lanes", "laneParams", "playlists", "folded", "videoShown", "videoWindow",
                                           "loop", "loopStart", "loopEnd", "trackHeight", "armed", "monitor", "solo", "input", "click",
                                           "clickWhen", "clickDb", "countIn", "countInWhen", "grid", "gridDiv", "inputQuantize",
                                           "bounceFormat", "bounceFolder", "bounceReveal", "creditsFrom" };
    return names.contains (id.toString()) || Credits::isCreditProperty (id);
}

juce::String stamp() { return juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H:%M:%S"); }

// Sets a property only when it differs (absent for empty), so nothing is written for nothing.
void put (juce::ValueTree n, const juce::Identifier& id, const juce::String& value, juce::UndoManager* um)
{
    if (value.isEmpty())
    {
        if (n.hasProperty (id))
            n.removeProperty (id, um);
    }
    else if (n[id].toString() != value)
        n.setProperty (id, value, um);
}

bool known (const juce::String& by) { return by.isNotEmpty() && by != Credits::unknown(); }
} // namespace

bool Credits::isCreditProperty (const juce::Identifier& id)
{
    return id == ids::by || id == ids::req || id == ids::ed || id == ids::edReq || id == ids::snd || id == ids::sndReq;
}

void Credits::watch (juce::ValueTree t, const juce::File& folder, juce::UndoManager* undo)
{
    writeHistory();

    if (root.isValid())
        root.removeListener (this);

    root = std::move (t);
    dir = folder;
    um = undo;
    pending.clear();

    if (! root.isValid())
        return;

    // The first time since credits were kept: what's here already is nobody's we know of.
    if (! root.hasProperty (ids::creditsFrom))
    {
        walk (root, [] (const juce::ValueTree& n)
        {
            if (isCreditable (n) && ! n.hasProperty (ids::by))
                juce::ValueTree (n).setProperty (ids::by, unknown(), nullptr);
        });

        root.setProperty (ids::creditsFrom, juce::Time::getCurrentTime().formatted ("%Y-%m-%d"), nullptr);
    }

    root.addListener (this);
}

void Credits::touched (Touch t)
{
    // Undo and redo bring things back as they were, credit and all; and our own stamps aren't edits.
    if (stamping || (um != nullptr && um->isPerformingUndoRedo()))
        return;

    if (t.kind == Touch::changed && isCreditProperty (t.property))
        return;

    pending.push_back (std::move (t));
}

void Credits::discard() { pending.clear(); }

juce::String Credits::requestId (const juce::String& actor, const Request& request)
{
    int highest = 0;
    juce::ValueTree last;

    for (const auto& c : root)
        if (c.hasType (ids::REQUEST))
            if (const auto n = c[ids::rid].toString().substring (1).getIntValue(); n > highest)
            {
                highest = n;
                last = c;
            }

    // The same request again (one ask is often several calls): the one it has.
    if (last.isValid() && last[ids::by].toString() == actor && last[ids::said].toString() == request.request
        && last[ids::chose].toString() == request.choices)
        return last[ids::rid].toString();

    juce::ValueTree node (ids::REQUEST);
    const auto id = "r" + juce::String (highest + 1);
    node.setProperty (ids::rid, id, nullptr).setProperty (ids::by, actor, nullptr).setProperty (ids::at, stamp(), nullptr);

    if (request.request.isNotEmpty())
        node.setProperty (ids::said, request.request, nullptr);

    if (request.choices.isNotEmpty())
        node.setProperty (ids::chose, request.choices, nullptr);

    root.appendChild (node, um);
    return id;
}

void Credits::flush (const juce::String& actor, const Request& request)
{
    if (pending.empty() || ! root.isValid())
    {
        pending.clear();
        return;
    }

    const auto touches = std::move (pending);
    pending.clear();
    const juce::ScopedValueSetter<bool> ours (stamping, true);

    // The request is kept only once something creditable is its doing.
    juce::String rid;
    bool asked = false;
    auto requested = [&]
    {
        if (! std::exchange (asked, true) && ! request.isEmpty())
            rid = requestId (actor, request);

        return rid;
    };

    const auto inTree = [this] (const juce::ValueTree& n) { return n == root || n.isAChildOf (root); };

    if (! burst.isEmpty() && (burst.actor != actor || burst.request != request.request))
        writeHistory();

    burst.actor = actor;
    burst.request = request.request;
    burst.last = juce::Time::getMillisecondCounterHiRes();

    juce::ValueTree lastChanged;

    for (const auto& t : touches)
    {
        if (t.kind == Touch::added || t.kind == Touch::removed)
        {
            const auto where = whereOf (t.kind == Touch::added ? t.node : (t.node.hasType (ids::TRACK) ? t.node : t.parent));
            const auto sign = juce::String (t.kind == Touch::added ? "+" : "-");

            if (t.node.hasType (ids::REQUEST))
                continue;

            if (! isCreditable (t.node)) // a send, an insert, a marker, a lane
            {
                burst.settings[where].addIfNotAlreadyThere (sign + t.node.getType().toString().toLowerCase());
                continue;
            }

            walk (t.node, [&] (const juce::ValueTree& n)
            {
                if (isCreditable (n))
                    ++burst.counts[where][sign + word (n, 2)];
            });

            // Made now: whoever is editing made it. What comes with a credit (a copy, something
            // moved) keeps it.
            if (t.kind == Touch::added && inTree (t.node))
                walk (t.node, [&] (const juce::ValueTree& n)
                {
                    if (isCreditable (n) && ! n.hasProperty (ids::by))
                    {
                        juce::ValueTree node (n);
                        node.setProperty (ids::by, actor, nullptr);

                        if (const auto id = requested(); id.isNotEmpty())
                            node.setProperty (ids::req, id, nullptr);
                    }
                });

            continue;
        }

        if (isHousekeeping (t.property))
            continue;

        const auto where = whereOf (t.node);

        if (isItem (t.node))
        {
            if (t.node != lastChanged) // a note moved and resized is one note changed
                ++burst.counts[where]["~" + word (t.node, 2)];

            lastChanged = t.node;

            // Somebody else's, changed: both hands. An automation point's place in time moves
            // with the arrangement (a section repeated), so only its value counts.
            if (inTree (t.node) && (! t.node.hasType (ids::POINT) || t.property == ids::val) && t.node[ids::by].toString() != actor)
            {
                put (t.node, ids::ed, actor, um);
                put (t.node, ids::edReq, requested(), um);
            }

            continue;
        }

        burst.settings[where].addIfNotAlreadyThere (t.node.hasType (ids::TRACK) || t.node == root ? t.property.toString()
                                                                                                 : t.node.getType().toString().toLowerCase());

        // The sound a track plays, chosen by someone other than whoever added the track.
        if (t.node.hasType (ids::TRACK) && inTree (t.node) && (t.property == ids::sample || t.property == ids::plugin)
            && t.node[ids::by].toString() != actor)
        {
            put (t.node, ids::snd, actor, um);
            put (t.node, ids::sndReq, requested(), um);
        }
    }

    if (rid.isNotEmpty())
        burst.rid = rid;
}

void Credits::writeHistory()
{
    if (burst.isEmpty() || dir == juce::File())
    {
        burst = {};
        return;
    }

    juce::StringArray places;
    std::map<juce::String, juce::StringArray> parts;

    for (const auto& [where, counts] : burst.counts)
        for (const auto& [what, n] : counts)
            parts[where].add (what.substring (0, 1) + juce::String (n) + " " + what.substring (1));

    for (const auto& [where, settings] : burst.settings)
        parts[where].addArray (settings);

    for (const auto& [where, list] : parts)
        places.add (where + ": " + list.joinIntoString (", "));

    auto line = stamp() + "  " + burst.actor + "  " + places.joinIntoString ("; ");

    if (burst.request.isNotEmpty())
        line << "  [" << (burst.rid.isNotEmpty() ? burst.rid + " " : juce::String()) << burst.request.replaceCharacters ("\r\n", "  ") << "]";

    dir.getChildFile ("history.log").appendText (line + "\n");
    burst = {};
}

void Credits::note (const juce::String& actor, const juce::String& what)
{
    writeHistory();

    if (dir != juce::File())
        dir.getChildFile ("history.log").appendText (stamp() + "  " + actor + "  " + what + "\n");
}

void Credits::tick()
{
    if (! burst.isEmpty() && juce::Time::getMillisecondCounterHiRes() - burst.last > 2000.0)
        writeHistory();
}

void Credits::carry (const juce::ValueTree& from, juce::ValueTree to)
{
    for (const auto* id : { &ids::by, &ids::req, &ids::ed, &ids::edReq })
        if (from.hasProperty (*id))
            to.setProperty (*id, from[*id], nullptr);
}

//==============================================================================
namespace
{
enum class Whose { human, agent, both, unknown };

Whose whoseIs (const juce::ValueTree& n)
{
    const auto by = n[ids::by].toString(), ed = n[ids::ed].toString();

    if (! known (by))
        return Whose::unknown;

    const bool madeByHuman = by == Credits::human();

    if (ed.isNotEmpty() && (ed == Credits::human()) != madeByHuman)
        return Whose::both;

    return madeByHuman ? Whose::human : Whose::agent;
}

// "Claude (r3), changed by human"
juce::String creditOf (const juce::ValueTree& n, juce::StringArray& requests)
{
    const auto by = n[ids::by].toString();
    auto text = known (by) ? by : juce::String ("unknown");

    if (const auto r = n[ids::req].toString(); r.isNotEmpty())
    {
        text << " (" << r << ")";
        requests.addIfNotAlreadyThere (r);
    }
    else if (known (by) && by != Credits::human())
        text << " (it gave no request)";

    if (const auto ed = n[ids::ed].toString(); ed.isNotEmpty())
    {
        text << ", changed by " << ed;

        if (const auto r = n[ids::edReq].toString(); r.isNotEmpty())
        {
            text << " (" << r << ")";
            requests.addIfNotAlreadyThere (r);
        }
    }

    return text;
}

struct Tally
{
    int counts[4] = {};
    void add (const juce::ValueTree& n) { ++counts[(int) whoseIs (n)]; }
    int of (Whose w) const { return counts[(int) w]; }
};

// What counts: the notes, hits, controller moves and audio clips on the playing playlists, and
// every automation point.
template <typename Fn>
void eachCounted (const juce::ValueTree& session, Fn&& fn)
{
    for (const auto& top : session)
    {
        if (top.hasType (ids::AUTO))
            for (const auto& p : top)
                fn (p);

        if (! top.hasType (ids::TRACK))
            continue;

        for (const auto& c : top)
        {
            if (c.hasType (ids::CLIP))
                fn (c);
            else if (c.hasType (ids::MIDICLIP) || c.hasType (ids::HITCLIP) || c.hasType (ids::AUTO))
                for (const auto& item : c)
                    fn (item);
        }
    }
}

juce::String kindOf (const juce::ValueTree& track)
{
    const auto kind = track[ids::kind].toString();

    if ((bool) track[ids::kit])
        return "kit";

    return kind.isEmpty() ? juce::String ("audio") : kind;
}

// "120 human · 64 Claude (r3)", biggest first.
juce::String grouped (const std::vector<juce::ValueTree>& nodes, juce::StringArray& requests)
{
    std::vector<std::pair<juce::String, int>> groups;

    for (const auto& n : nodes)
    {
        auto credit = creditOf (n, requests);

        // An audio clip: recorded in here by a person, or a file brought in (all an agent can do).
        if (n.hasType (ids::CLIP))
        {
            const bool imported = n[ids::file].toString().fromLastOccurrenceOf ("/", false, false).fromLastOccurrenceOf ("\\", false, false).startsWith ("imp-");
            const auto by = n[ids::by].toString();

            if (imported || (known (by) && by != Credits::human()))
                credit << ", a file brought in";
            else if (by == Credits::human())
                credit << ", recorded here";
        }

        const auto found = std::find_if (groups.begin(), groups.end(), [&] (const auto& g) { return g.first == credit; });

        if (found != groups.end())
            ++found->second;
        else
            groups.emplace_back (credit, 1);
    }

    std::stable_sort (groups.begin(), groups.end(), [] (const auto& a, const auto& b) { return a.second > b.second; });
    juce::StringArray parts;

    for (const auto& [credit, n] : groups)
        parts.add (juce::String (n) + " " + credit);

    return parts.joinIntoString (juce::String (L" \x00b7 "));
}
} // namespace

juce::String Credits::summary (const juce::ValueTree& session)
{
    Tally tally;
    eachCounted (session, [&] (const juce::ValueTree& n) { tally.add (n); });

    juce::StringArray parts;

    if (const auto n = tally.of (Whose::human))   parts.add (juce::String (n) + " human");
    if (const auto n = tally.of (Whose::agent))   parts.add (juce::String (n) + " agent-written on request");
    if (const auto n = tally.of (Whose::both))    parts.add (juce::String (n) + " both hands");
    if (const auto n = tally.of (Whose::unknown)) parts.add (juce::String (n) + " unknown");

    return parts.isEmpty() ? juce::String ("nothing to credit yet") : parts.joinIntoString (juce::String (L" \x00b7 "));
}

juce::String Credits::report (const juce::ValueTree& session, const juce::String& sessionName)
{
    juce::StringArray out, requests;
    const auto nl = juce::String ("\n");

    Tally tally;
    eachCounted (session, [&] (const juce::ValueTree& n) { tally.add (n); });

    out.add ("taw credits: " + sessionName + ", as it stood " + juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H:%M"));
    out.add ({});

    const auto row = [&] (const juce::String& label, int n, const juce::String& meaning)
    {
        if (n > 0)
            out.add ("  " + label.paddedRight (' ', 32) + juce::String (n).paddedLeft (' ', 6) + "   " + meaning);
    };

    row ("human", tally.of (Whose::human), "played, recorded, typed or drawn by a person");
    row ("human-directed, agent-written", tally.of (Whose::agent), "an agent wrote it, on a person's request (below)");
    row ("both hands", tally.of (Whose::both), "one changed what the other made");
    row ("unknown", tally.of (Whose::unknown), "there before credits were kept (" + session[ids::creditsFrom].toString() + ")");
    out.add ({});
    out.add ("  Counted: notes, hits, controller moves and audio clips on the playlists that play, and");
    out.add ("  automation points. Samples, plugins and their presets aren't credited: taw can't see who made them.");
    out.add ({});
    out.add ("TRACKS");

    const auto lanes = [&] (const juce::ValueTree& owner)
    {
        for (const auto& lane : owner)
            if (lane.hasType (ids::AUTO) && lane.getNumChildren() > 0)
            {
                std::vector<juce::ValueTree> points;

                for (const auto& p : lane)
                    points.push_back (p);

                out.add ("    automation, " + lane[ids::param].toString() + ": " + grouped (points, requests));
            }
    };

    int number = 0;

    for (const auto& track : session)
    {
        if (! track.hasType (ids::TRACK))
            continue;

        auto head = juce::String (++number).paddedLeft (' ', 3) + " " + track[ids::name].toString() + " [" + kindOf (track) + "]";

        if (known (track[ids::by].toString()))
            head << ", added by " << creditOf (track, requests);

        if (const auto snd = track[ids::snd].toString(); snd.isNotEmpty())
        {
            head << ", its sound chosen by " << snd;

            if (const auto r = track[ids::sndReq].toString(); r.isNotEmpty())
            {
                head << " (" << r << ")";
                requests.addIfNotAlreadyThere (r);
            }
        }

        out.add (head);

        std::vector<juce::ValueTree> notes, hits, controls, audio;
        int elsewhere = 0;

        for (const auto& c : track)
        {
            if (c.hasType (ids::CLIP))
                audio.push_back (c);
            else if (c.hasType (ids::PLAYLIST))
                walk (c, [&] (const juce::ValueTree& n) { elsewhere += isItem (n) || n.hasType (ids::CLIP) ? 1 : 0; });
            else if (c.hasType (ids::MIDICLIP) || c.hasType (ids::HITCLIP))
                for (const auto& item : c)
                    (item.hasType (ids::NOTE) ? notes : item.hasType (ids::HIT) ? hits : controls).push_back (item);
        }

        if (! audio.empty())    out.add ("    audio clips: " + grouped (audio, requests));
        if (! notes.empty())    out.add ("    notes: " + grouped (notes, requests));
        if (! hits.empty())     out.add ("    hits: " + grouped (hits, requests));
        if (! controls.empty()) out.add ("    controller moves: " + grouped (controls, requests));

        lanes (track);

        if (elsewhere > 0)
            out.add ("    (" + juce::String (elsewhere) + " more on playlists that aren't playing, not counted)");
    }

    if (std::any_of (session.begin(), session.end(), [] (const juce::ValueTree& c) { return c.hasType (ids::AUTO) && c.getNumChildren() > 0; }))
    {
        out.add ("    Mix");
        lanes (session);
    }

    if (! requests.isEmpty())
    {
        out.add ({});
        out.add ("REQUESTS");
        out.add ("  What a person asked an agent for, and what the agent says it decided itself.");

        // One ask is often many edits, each with its own choices: the ask once, then the choices
        // made for it, each with every request that made it.
        struct Choice
        {
            juce::String chose, at;
            juce::StringArray ids;
        };
        struct Ask
        {
            juce::String by, said;
            std::vector<Choice> choices;
        };
        std::vector<Ask> asks;

        for (const auto& c : session)
        {
            if (! c.hasType (ids::REQUEST) || ! requests.contains (c[ids::rid].toString()))
                continue;

            const auto by = c[ids::by].toString(), said = c[ids::said].toString(), chose = c[ids::chose].toString();
            auto ask = std::find_if (asks.begin(), asks.end(), [&] (const Ask& a) { return a.by == by && a.said == said; });

            if (ask == asks.end())
                ask = asks.insert (asks.end(), Ask { by, said, {} });

            auto choice = std::find_if (ask->choices.begin(), ask->choices.end(), [&] (const Choice& o) { return o.chose == chose; });

            if (choice == ask->choices.end())
                choice = ask->choices.insert (ask->choices.end(), Choice { chose, c[ids::at].toString(), {} });

            choice->ids.add (c[ids::rid].toString());
        }

        for (const auto& ask : asks)
        {
            out.add ({});
            out.add ("  " + ask.by + (ask.said.isNotEmpty() ? " was asked: " + ask.said : juce::String (" (it gave no request)")));

            for (const auto& choice : ask.choices)
            {
                out.add ("    " + choice.ids.joinIntoString (", ") + "  " + choice.at);

                if (choice.chose.isNotEmpty())
                    out.add ("      chose: " + choice.chose);
            }
        }
    }

    return out.joinIntoString (nl) + nl;
}
} // namespace taw
