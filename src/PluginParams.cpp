// Plugin settings from the command line and agents: naming a plugin on a track, a parameter in it
// and a value (the language is ParamLanguage.h's, shared with taw's own plugins), and loading
// presets that OpenPresets files describe. What a plugin's set to isn't in the session's tree, so
// each change goes into its undo history as a PluginChange.

#include "PluginParams.h"
#include "App.h"

namespace taw
{
namespace params
{
namespace
{
using Parameter = juce::AudioProcessorParameter;
const juce::String dot (juce::String::fromUTF8 (" \xc2\xb7 "));

int numChoices (const Parameter& p) // 0: it isn't a list of them
{
    const auto n = p.getNumSteps();
    return p.isDiscrete() && n >= 2 && n <= 256 ? n : 0;
}

juce::String plain (const juce::String& s) { return s.toLowerCase().removeCharacters (" "); }

struct Shown
{
    double value;
    double precision; // half its last digit
};

// The number in how a plugin shows a value: "2.50 kHz" 2500, "-6.0 dB" -6. seconds: "250 ms" is
// 0.25 (else "1.2 s" is 1200). Units it doesn't know are left off ("12 semi" 12), but "1/8" isn't 1.
std::optional<Shown> numberIn (const juce::String& text, bool seconds)
{
    const auto digits = text.trim().initialSectionContainingOnly ("+-0123456789.");

    if (! digits.containsAnyOf ("0123456789"))
        return lang::number (text) ? std::optional<Shown> ({ *lang::number (text), 0.0 }) : std::nullopt; // -inf

    if (text.trim().substring (digits.length()).trimStart().startsWithChar ('/') && ! text.contains ("/s"))
        return std::nullopt;

    const auto asIs = digits.getDoubleValue();
    const auto value = lang::number (text, seconds).value_or (asIs);
    const auto places = digits.containsChar ('.') ? digits.fromFirstOccurrenceOf (".", false, false).length() : 0;
    const auto scale = std::abs (asIs) > 0.0 ? std::abs (value / asIs) : 1.0;
    return Shown { value, 0.5 * std::pow (10.0, -places) * scale };
}

bool near (const std::optional<Shown>& shown, double wanted)
{
    return shown && std::abs (shown->value - wanted) <= shown->precision * 1.01 + std::abs (wanted) * 0.002 + 1.0e-6;
}

bool showsSeconds (const juce::String& text) { return text.endsWithIgnoreCase (" s") && ! text.endsWithIgnoreCase ("/ s"); }

// Whether a plain number typed for this one is seconds. One that shows "250 ms" and "1.20 s" may
// be either: what it makes of a plain number says.
bool inSeconds (const Parameter& p)
{
    if (showsSeconds (show (p, 0.0f)) && showsSeconds (show (p, 1.0f)))
        return true;

    if (! showsSeconds (show (p, 1.0f)))
        return false;

    for (const auto n : { 1.0, 2.0, 5.0, 10.0 })
    {
        const auto shown = numberIn (show (p, p.getValueForText (juce::String (n))), false);

        if (near (shown, n * 1000.0))
            return true;
        if (near (shown, n))
            return false;
    }

    return false;
}

// The value that shows a number, looked for by halving (what plugins show goes one way, up or
// down). Past either end is that end. within: it must come out as that number, not the nearest.
std::optional<float> search (const Parameter& p, double wanted, bool seconds, bool within)
{
    auto at = [&] (float v) { return numberIn (show (p, v), seconds); };

    // The ends; one that isn't a number ("off") by the first value in from it that is.
    float low = 0.0f, high = 1.0f;

    for (const float v : { 0.0f, 0.001f, 0.01f, 0.03f })
        if (low = v; at (v))
            break;

    for (const float v : { 1.0f, 0.999f, 0.99f, 0.97f })
        if (high = v; at (v))
            break;

    const auto first = at (low), last = at (high);

    if (! first || ! last || juce::exactlyEqual (first->value, last->value))
        return {};

    const double sign = last->value > first->value ? 1.0 : -1.0;
    double before = sign * first->value;

    for (int i = 1; i <= 16; ++i)
    {
        const auto x = at (low + (high - low) * (float) i / 16.0f);

        if (! x || sign * x->value < before - x->precision)
            return {}; // not in order, or not all numbers: nothing to go by

        before = sign * x->value;
    }

    const auto goal = sign * wanted;

    if (goal <= sign * first->value)
        return near (first, wanted) ? low : 0.0f;
    if (goal >= sign * last->value)
        return near (last, wanted) ? high : 1.0f;

    // The lowest value showing at least this much (over: more than this).
    auto reaching = [&] (double much, bool over)
    {
        float a = low, b = high;

        for (int i = 0; i < 30; ++i)
        {
            const auto mid = (a + b) * 0.5f;
            const auto x = at (mid);
            const auto y = x ? sign * x->value : 0.0;
            (over ? y > much : y >= much) ? b = mid : a = mid;
        }

        return std::pair (a, b);
    };

    // Between two numbers it shows, the nearer; then the middle of the values that show that one.
    const auto [under, up] = reaching (goal, false);
    const auto x = at (under), y = at (up);

    if (! x || ! y)
        return {};

    const auto shown = std::abs (sign * x->value - goal) < std::abs (sign * y->value - goal) ? *x : *y;

    if (within && ! near (shown, wanted))
        return {};

    const auto value = (reaching (sign * shown.value, false).second + reaching (sign * shown.value, true).first) * 0.5f;
    return near (at (value), shown.value) ? value : up;
}

std::optional<float> choice (const Parameter& p, int n, const juce::String& typed)
{
    juce::StringArray names;

    for (int i = 0; i < n; ++i)
        names.add (show (p, (float) i / (float) (n - 1)));

    const auto value = [n] (int i) { return (float) i / (float) (n - 1); };

    for (int i = 0; i < n; ++i)
        if (plain (names[i]) == plain (typed))
            return value (i);

    // Note values said in full: "1/8 dotted" is 1/8d.
    if (const auto note = typed.toLowerCase().replace (" dotted", "d").replace (" triplet", "t"); note != typed.toLowerCase())
        return choice (p, n, note);

    // The same number, whole: "1" is "1 ms", not "10 ms".
    if (const auto number = lang::number (typed))
        for (int i = 0; i < n; ++i)
            if (const auto x = lang::number (names[i]); x && juce::exactlyEqual (*x, *number))
                return value (i);

    if (n == 2)
    {
        const auto t = typed.toLowerCase();

        if (juce::StringArray { "on", "yes", "true", "1" }.contains (t))
            return 1.0f;
        if (juce::StringArray { "off", "no", "false", "0" }.contains (t))
            return 0.0f;
    }

    // The only one with these words, then the only one it starts.
    for (const bool words : { true, false })
    {
        int found = -1, count = 0;

        for (int i = 0; i < n; ++i)
            if (words ? ! typed.containsChar ('/') && ! typed.startsWithChar ('-') && lang::hasWords (names[i], typed) : names[i].startsWithIgnoreCase (typed))
                found = i, ++count;

        if (count == 1)
            return value (found);
    }

    return {};
}

std::optional<float> stepped (const Parameter& p, const lang::Step& step)
{
    const auto now = p.getValue();

    if (const auto n = numChoices (p); n > 0)
        return juce::jlimit (0.0f, 1.0f, now + (float) (step.direction * juce::jmax (1.0, std::round (step.amount.value_or (1.0)))) / (float) (n - 1));

    const auto text = show (p, now);
    const bool ones = text.endsWithIgnoreCase ("dB") || text.endsWithChar ('%') || text.endsWith (" st") || text.endsWith (" ct");

    if (step.amount || ones)
    {
        const bool seconds = inSeconds (p);

        if (const auto shown = numberIn (text, seconds))
            if (const auto v = search (p, shown->value + step.direction * step.amount.value_or (1.0), seconds, false))
                return v;

        if (step.amount && *step.amount > 100.0)
            return {};
    }

    // No numbers to go by: hundredths of its range.
    return juce::jlimit (0.0f, 1.0f, now + (float) (step.direction * step.amount.value_or (2.0) / 100.0));
}
} // namespace

juce::String show (const Parameter& p, float value)
{
    // Somebody else's text: one line of it.
    auto text = p.getText (value, 64).replaceCharacters ("\r\n\t\x1b", "    ").trim();
    const auto label = p.getLabel().trim();

    if (label.isNotEmpty() && ! text.endsWithIgnoreCase (label))
        text << " " << label;

    return text.isNotEmpty() ? text : juce::String (juce::roundToInt (value * 100.0f)) + "%";
}

juce::String range (const Parameter& p)
{
    if (const auto n = numChoices (p); n > 0 && n <= 24)
    {
        juce::StringArray names;

        for (int i = 0; i < n; ++i)
            names.add (show (p, (float) i / (float) (n - 1)));

        if (n <= 12 || ! numberIn (names[0], false))
            return names.joinIntoString (", ");
    }

    return show (p, 0.0f) + " to " + show (p, 1.0f);
}

std::optional<float> read (const Parameter& p, const juce::String& typedIn)
{
    const auto typed = typedIn.trim();

    if (typed.isEmpty())
        return {};

    if (typed.equalsIgnoreCase ("reset") || typed.equalsIgnoreCase ("default"))
        return p.getDefaultValue();

    if (const auto step = lang::step (typed))
        return stepped (p, *step);

    const auto choices = numChoices (p);

    if (choices > 0)
        if (const auto v = choice (p, choices, typed))
            return v;

    // An end by its name: "off", "-inf".
    for (const float end : { 0.0f, 1.0f })
        if (plain (show (p, end)) == plain (typed) || plain (p.getText (end, 64)) == plain (typed))
            return end;

    const auto own = juce::jlimit (0.0f, 1.0f, p.getValueForText (typed));
    const auto number = lang::number (typed);

    if (! number && choices > 0)
        return {}; // none of them, or it could be several

    if (! number) // a word, "L30", "1/8": right when it shows it that way
        return plain (show (p, own)).startsWith (plain (typed)) || lang::hasWords (show (p, own), typed) ? std::optional<float> (own) : std::nullopt;

    const bool percent = typed.endsWithChar ('%'), unitless = typed.containsOnly ("+-0123456789. ");
    const bool seconds = unitless && inSeconds (p);

    // 40% of something that isn't shown in percent: that far along.
    if (percent && ! show (p, 1.0f).containsChar ('%') && ! show (p, 0.5f).containsChar ('%'))
        return *number >= 0.0 && *number <= 100.0 && choices == 0 ? std::optional<float> ((float) *number / 100.0f) : std::nullopt;

    if (near (numberIn (show (p, own), seconds), *number) && *number > -1000.0)
        return own;

    // Shown as 0 to 1, and 40 typed: per cent.
    if (const auto a = numberIn (show (p, 0.0f), false), b = numberIn (show (p, 1.0f), false);
        unitless && *number > 1.0 && *number <= 100.0 && near (a, 0.0) && near (b, 1.0) && choices == 0)
        return (float) *number / 100.0f;

    if (const auto v = search (p, *number, seconds, choices > 0))
        return v;

    // Nothing to check a number against: as pt takes it.
    if (choices == 0 && (unitless || percent) && *number >= 0.0 && *number <= 100.0
        && ! (numberIn (show (p, 0.0f), false) && numberIn (show (p, 1.0f), false)))
        return (float) (percent || ! typed.containsChar ('.') ? *number / 100.0 : juce::jmin (1.0, *number));

    return {};
}

std::vector<lang::Named> names (const PluginSlot& plugin)
{
    std::vector<lang::Named> out;

    for (const auto& p : plugin.settable())
        out.push_back ({ {}, p.name }); // a VST3's own IDs are only numbers

    return out;
}

int fit (const PluginSlot& plugin, const juce::String& line)
{
    // The more of the line names the parameter the better, once what's left is a value it takes:
    // "b1 freq 2k" is an EQ's Band 1 Freq 2k, not another's Bypass "1 freq 2k".
    const auto m = lang::match (names (plugin), line);
    const auto named = line.trim().length() - m.rest.length();

    if (m.index < 0)
        return m.error.startsWith ("which") ? 1000 : 0;

    const auto& p = *plugin.parameter (plugin.settable()[(size_t) m.index].index);
    return m.rest.isEmpty() || read (p, m.rest) ? 1000 + named : 1;
}

openpresets::Library& library()
{
    static openpresets::Library files;
    files.refresh();
    return files;
}
} // namespace params

namespace
{
using params::dot;

// A PluginChange in the undo history. It holds the session, which owns the history, and not the
// App: a closed session an agent edited is handed to the taw that opens it, history and all.
struct PluginUndo final : juce::UndoableAction
{
    PluginUndo (Session& s, PluginChange c) : session (s), change (std::move (c)) {}

    bool perform() override
    {
        if (std::exchange (done, true) && session.applyPluginChange) // it's been made already when it's added
            session.applyPluginChange (change, true);

        return true; // (false would throw the whole history away)
    }

    bool undo() override
    {
        if (session.applyPluginChange)
            session.applyPluginChange (change, false);

        return true;
    }

    int getSizeInUnits() override
    {
        return 10 + (int) juce::jmin ((size_t) 1000, (change.stateBefore.getSize() + change.stateAfter.getSize()) / 1000);
    }

    Session& session;
    PluginChange change;
    bool done = false;
};

int slotOf (const juce::String& word) // "b" -> 1, else -1
{
    const auto t = word.toLowerCase();
    return t.length() == 1 && t[0] >= 'a' && t[0] < 'a' + Session::numSends ? (int) (t[0] - 'a') : -1;
}

// A few of a list, and how many more.
juce::String some (const juce::StringArray& list, int most, const juce::String& more)
{
    if (list.size() <= most)
        return list.joinIntoString (dot);

    juce::StringArray first (list);
    first.removeRange (most, list.size());
    return first.joinIntoString (dot) + dot + "and " + juce::String (list.size() - most) + " more" + more;
}
} // namespace

//==============================================================================
juce::String App::PluginHere::param (const juce::String& id) const
{
    return (slot < 0 ? juce::String ("inst/") : "fx " + Session::slotName (slot).toLowerCase() + "/") + id;
}

// "track 2 B taw EQ", "the mix A taw Limiter", "track 3 Vital".
juce::String App::pluginLabel (const PluginHere& p) const
{
    return insertOwnerName (p.track) + " " + (p.slot >= 0 ? Session::slotName (p.slot) + " " : juce::String()) + p.node[ids::pluginName].toString();
}

// The instrument, then the inserts, not loaded yet.
std::vector<App::PluginHere> App::pluginsOn (int track) const
{
    std::vector<PluginHere> out;
    const auto owner = automationOwner (track);

    if (Session::isInstrumentTrack (owner) && owner[ids::plugin].toString().isNotEmpty())
        out.push_back ({ track, -1, owner });

    for (int s = 0; s < Session::numSends; ++s)
        if (const auto insert = Session::insert (owner, s); insert.isValid())
            out.push_back ({ track, s, insert });

    return out;
}

PluginSlot* App::loadedPlugin (const PluginHere& p, juce::String& error)
{
    auto* in = hostedEntry (p.node);

    if (in != nullptr && in->slot != nullptr)
        return in->slot.get();

    error = pluginLabel (p) + ": " + (in != nullptr && in->problem.isNotEmpty() ? in->problem : juce::String ("didn't load"));
    return nullptr;
}

// Which plugin on a track a line means: "b ..." or "inst ..." (taken off the line), the only one,
// else the one it fits best (an instrument first), else one it starts with the name of.
std::optional<App::PluginHere> App::pluginMeant (int track, juce::String& line, const juce::String& verb,
                                                 const std::function<int (PluginSlot&, const juce::String&)>& fits, juce::String& error)
{
    const auto all = pluginsOn (track);
    auto word = [&line] { return line.upToFirstOccurrenceOf (" ", false, false); };
    auto takeWord = [&line] { line = line.fromFirstOccurrenceOf (" ", false, false).trim(); };
    line = line.trim();

    // "ins b" and "fx b", as get_parameters says it.
    if ((word().equalsIgnoreCase ("ins") || word().equalsIgnoreCase ("fx")) && slotOf (line.fromFirstOccurrenceOf (" ", false, false).trim().upToFirstOccurrenceOf (" ", false, false)) >= 0)
        takeWord();

    if (const bool inst = word().equalsIgnoreCase ("inst"); inst || slotOf (word()) >= 0)
    {
        const auto slot = inst ? -1 : slotOf (word());

        for (const auto& p : all)
            if (p.slot == slot)
                return takeWord(), std::optional<PluginHere> (p);

        error = insertOwnerName (track) + (inst ? juce::String (" has no instrument") : " insert " + Session::slotName (slot) + " is empty");
        return {};
    }

    if (all.empty())
        error = insertOwnerName (track) + " has no plugins";

    if (all.size() <= 1)
        return all.empty() ? std::nullopt : std::optional<PluginHere> (all.front());

    std::vector<PluginHere> found;

    if (line.isNotEmpty())
    {
        int best = 0;

        for (const auto& p : all)
            if (auto* plugin = loadedPlugin (p, error))
                if (const auto fit = fits (*plugin, line); fit > 0 && fit >= best)
                {
                    if (fit > best)
                        found.clear();

                    best = fit;
                    found.push_back (p);
                }

        if (found.empty())
        {
            for (const auto& p : all)
                if (lang::hasWords (p.node[ids::pluginName].toString(), word()))
                    found.push_back (p);

            if (found.size() == 1)
                takeWord();
        }
    }

    error.clear();

    if (found.size() == 1 || (! found.empty() && found.front().slot < 0))
        return found.front();

    juce::StringArray names;

    for (const auto& p : found.empty() ? all : found)
        names.add ((p.slot < 0 ? juce::String ("inst") : Session::slotName (p.slot)) + " " + p.node[ids::pluginName].toString());

    const auto one = found.empty() ? all.back() : found.back();
    error = (found.empty() && line.isNotEmpty() ? "nothing on " + insertOwnerName (track) + " has " + line.quoted() + dot : juce::String ("which one? "))
            + names.joinIntoString (dot) + dot + "e.g. " + routingPrefix (track) + " " + verb + " "
            + (one.slot < 0 ? juce::String ("inst") : Session::slotName (one.slot).toLowerCase()) + (line.isNotEmpty() ? " " + line : juce::String());
    return {};
}

//==============================================================================
// A change that's just been made: into the undo history, with a mark on the plugin's node, so
// it's an edit like any other (unsaved, an agent's or the user's, hands off).
void App::notePluginChange (PluginChange change, const juce::String& preset)
{
    auto node = change.node;
    um()->perform (new PluginUndo (*session, std::move (change)));
    node.setProperty (ids::pluginEdits, (int) node[ids::pluginEdits] + 1, um());

    if (preset.isNotEmpty())
        node.setProperty (ids::pluginPreset, preset, um());

    pluginChanged (node);
}

void App::pluginChanged (const juce::ValueTree& node)
{
    for (auto& in : hosted)
        if (in.node == node)
            in.touched = true;

    // Its state goes to disk in a second (pollPlugins), when audio has been through it.
    lastStateSave = juce::jmin (lastStateSave, juce::Time::getMillisecondCounterHiRes() - 14000.0);
}

// Undo and redo (Session::applyPluginChange).
void App::applyPluginChange (const PluginChange& c, bool forward)
{
    auto* in = hostedEntry (c.node);

    // Another plugin there now, or it isn't installed any more: nothing to put back.
    if (in == nullptr || in->slot == nullptr || in->slot->description().uniqueId != c.plugin)
        return;

    if (const auto& state = forward ? c.stateAfter : c.stateBefore; state.getSize() > 0)
    {
        in->slot->getState(); // what's still on its way to it goes in first
        in->slot->setState (state);
    }

    for (const auto& v : c.values)
        in->slot->change (in->slot->findParameter (v.id), forward ? v.after : v.before);

    pluginChanged (c.node);
}

void App::setPluginValues (const PluginHere& here, PluginSlot& plugin, const std::vector<std::pair<PluginSlot::Parameter, float>>& values)
{
    PluginChange c;
    c.node = here.node;
    c.plugin = plugin.description().uniqueId;

    for (const auto& [p, v] : values)
    {
        c.values.push_back ({ p.id, plugin.getParameter (p.index), v });
        plugin.change (p.index, v);
    }

    notePluginChange (std::move (c), {});
}

App::PresetLoad App::loadPluginPreset (const PluginHere& here, const openpresets::Preset& preset)
{
    using Type = openpresets::Method::Type;
    PresetLoad done;
    auto* plugin = loadedPlugin (here, done.problem);

    if (plugin == nullptr)
        return done;

    PluginChange c;
    c.node = here.node;
    c.plugin = plugin->description().uniqueId;
    c.stateBefore = plugin->getState();
    juce::StringArray problems;

    // Best first, as the file lists them; the manual steps when nothing else worked.
    for (const auto& m : preset.load)
    {
        if (m.type == Type::file && m.format == "vst3")
        {
            juce::String why;
            const auto data = params::library().read (preset, m, why);

            if (data && plugin->loadPreset (*data))
                done.method = "file";
            else
                problems.add ("its file: " + (data ? juce::String ("the plugin wouldn't take it") : why));
        }
        else if (m.type == Type::parameter)
        {
            int index = m.vst3Param.isNotEmpty() ? plugin->findParameter (m.vst3Param) : -1;

            if (m.vst3Param.isEmpty())
                for (const auto& p : plugin->settable())
                    if (index < 0 && p.name.equalsIgnoreCase (m.name))
                        index = p.index;

            if (index >= 0)
            {
                plugin->change (index, m.value);
                plugin->getState(); // the plugin has it now, and may have put it back

                if (std::abs (plugin->getParameter (index) - m.value) < 0.001f && plugin->getState() != c.stateBefore)
                    done.method = "parameter";
            }

            if (done.method.isEmpty())
                problems.add ("its " + m.name + " parameter: " + (index < 0 ? "the plugin has none" : "nothing changed"));
        }
        else if (m.type == Type::manual && done.steps.isEmpty())
            done.steps = m.steps;

        if (done.method.isNotEmpty())
            break;
    }

    if (done.method.isEmpty())
    {
        if (plugin->getState() != c.stateBefore)
            plugin->setState (c.stateBefore);

        done.problem = problems.isEmpty() ? juce::String ("it can only be loaded by hand") : problems.joinIntoString ("; ");
        return done;
    }

    c.stateAfter = plugin->getState();
    notePluginChange (std::move (c), preset.id);
    done.steps.clear();
    return done;
}

//==============================================================================
// 2 set b threshold -20 | 2 set ratio up 1 | mix set a ceiling -1 | 3 set inst brightness 40
// 2 set b ratio reset | 2 set b reset (all of it) | 2 set b ratio (what it is and takes)
// 2 set b | 2 set b cut (what's there, by words)
Result App::setPlugin (const std::vector<int>& tracks, const juce::String& lineIn)
{
    if (tracks.empty())
        return Result::fail (L"set works on a track's plugins \x2014 \x2193 to one, or 2 set b threshold -20");

    // reset ratio, as the plugins' own windows take it, is ratio reset.
    auto resetFirst = [] (const juce::String& s) { return s.upToFirstOccurrenceOf (" ", false, false).equalsIgnoreCase ("reset"); };
    auto fits = [&] (PluginSlot& plugin, const juce::String& s) { return params::fit (plugin, resetFirst (s) ? s.substring (5).trim() : s); };

    struct Job
    {
        PluginHere here;
        PluginSlot* plugin;
        std::vector<std::pair<PluginSlot::Parameter, float>> values;
        bool all; // everything reset
    };
    std::vector<Job> jobs;
    juce::StringArray said;

    // All the tracks' worked out first, so a line that doesn't fit one of them changes none.
    for (const auto t : tracks)
    {
        auto line = lineIn;
        juce::String error;
        const auto here = pluginMeant (t, line, "set", fits, error);
        auto* plugin = here ? loadedPlugin (*here, error) : nullptr;

        if (plugin == nullptr)
            return Result::fail (error);

        const auto list = plugin->settable();
        const auto typed = routingPrefix (t) + " set " + (here->slot < 0 ? juce::String ("inst") : Session::slotName (here->slot).toLowerCase());
        const bool reset = resetFirst (line);

        if (reset && line.length() == 5)
        {
            Job job { *here, plugin, {}, true };

            for (const auto& p : list)
                if (const auto* x = plugin->parameter (p.index); ! juce::exactlyEqual (x->getValue(), x->getDefaultValue()))
                    job.values.push_back ({ p, x->getDefaultValue() });

            jobs.push_back (std::move (job));
            continue;
        }

        if (reset)
            line = line.substring (5).trim();

        const auto m = lang::match (params::names (*plugin), line);
        const auto value = reset ? juce::String ("reset") : m.rest;

        // Nothing to set: what's there, or what the one named is and takes.
        if (line.isEmpty() || (m.index < 0 && ! reset))
        {
            juce::StringArray there;

            for (const auto& p : list)
                if (lang::hasWords (p.name, line))
                    there.add (p.name + " " + params::show (*plugin->parameter (p.index), plugin->getParameter (p.index)));

            if (line.isNotEmpty() && there.isEmpty())
                return Result::fail (pluginLabel (*here) + ": " + m.error + dot + typed + " lists them");

            said.add (pluginLabel (*here) + ": " + (there.isEmpty() ? juce::String ("no parameters") : some (there, 8, dot + typed + " <words> narrows it")));
            continue;
        }

        if (m.index < 0)
            return Result::fail (pluginLabel (*here) + ": " + m.error);

        const auto& p = list[(size_t) m.index];
        const auto& x = *plugin->parameter (p.index);

        if (value.isEmpty())
        {
            said.add (pluginLabel (*here) + ": " + p.name + " " + params::show (x, x.getValue()) + dot + params::range (x));
            continue;
        }

        const auto v = params::read (x, value);

        if (! v)
            return Result::fail (p.name + " doesn't take " + value.quoted() + dot + params::range (x));

        jobs.push_back ({ *here, plugin, { { p, *v } }, false });
    }

    for (const auto& job : jobs)
    {
        if (job.values.empty())
        {
            said.add (pluginLabel (job.here) + ": everything's at its default already");
            continue;
        }

        setPluginValues (job.here, *job.plugin, job.values);
        const auto& p = job.values.front().first;
        const auto now = params::show (*job.plugin->parameter (p.index), job.plugin->getParameter (p.index));
        const bool automated = ! job.all && isAutomated (automationOwner (job.here.track), job.here.param (p.id));
        said.add (pluginLabel (job.here) + ": " + (job.all ? juce::String ("everything at its default") : p.name + " " + now)
                  + (automated ? dot + "its automation plays over this (shift+O on the lane turns that off)" : juce::String()));
    }

    return Result::good (some (said, 4, {}));
}

// 2 preset b warm vocal | 2 preset b next | prev | 2 preset b (what's there) | 3 preset inst glass
Result App::presetCommand (const std::vector<int>& tracks, const juce::String& lineIn)
{
    if (tracks.empty())
        return Result::fail (L"preset works on a track's plugins \x2014 \x2193 to one, or 2 preset b warm vocal");

    auto& files = params::library();
    const auto nextOrPrev = [] (const juce::String& s) { return s.equalsIgnoreCase ("next") ? 1 : s.equalsIgnoreCase ("prev") ? -1 : 0; };
    auto pick = [] (const std::vector<const openpresets::Preset*>& bank, const juce::String& words) -> const openpresets::Preset*
    {
        for (const auto* p : bank)
            if (p->name.equalsIgnoreCase (words) || p->id.equalsIgnoreCase (words))
                return p;

        for (const auto* p : bank)
            if (lang::hasWords (p->name + " " + p->category, words))
                return p;

        // The plugins' own windows stop there; here the tags are known too.
        for (const auto* p : bank)
            if (lang::hasWords (p->name + " " + p->category + " " + p->tags.joinIntoString (" "), words))
                return p;

        return nullptr;
    };
    auto fits = [&] (PluginSlot& plugin, const juce::String& s)
    {
        const auto bank = files.forPlugin (plugin.description());
        const auto* p = nextOrPrev (s) != 0 || bank.empty() ? nullptr : pick (bank, s);
        return bank.empty() ? 0 : nextOrPrev (s) != 0 ? 1 : p == nullptr ? 0 : p->name.equalsIgnoreCase (s) ? 3 : lang::hasWords (p->name, s) ? 2 : 1;
    };

    juce::StringArray said;
    std::vector<std::pair<PluginHere, openpresets::Preset>> jobs; // copies: reading a file looks the library over again

    for (const auto t : tracks)
    {
        auto line = lineIn;
        juce::String error;
        const auto here = pluginMeant (t, line, "preset", fits, error);
        auto* plugin = here ? loadedPlugin (*here, error) : nullptr;

        if (plugin == nullptr)
            return Result::fail (error);

        const auto bank = files.forPlugin (plugin->description());
        const auto typed = routingPrefix (t) + " preset " + (here->slot < 0 ? juce::String ("inst") : Session::slotName (here->slot).toLowerCase());

        if (bank.empty())
            return Result::fail (pluginLabel (*here) + L": taw knows no presets for it (it reads OpenPresets files) \x00b7 the plugin's own window may have some");

        const auto n = (int) bank.size();
        const auto current = here->node[ids::pluginPreset].toString();
        const auto found = std::find_if (bank.begin(), bank.end(), [&] (const auto* p) { return p->id == current; });
        const int at = found != bank.end() ? (int) (found - bank.begin()) : -1;

        if (line.isEmpty())
        {
            juce::StringArray names;

            for (const auto* p : bank)
                names.add (p->name);

            said.add (pluginLabel (*here) + ": " + (at >= 0 ? "last loaded " + (*found)->name + " (" + juce::String (at + 1) + " of " + juce::String (n) + ")" + dot : juce::String())
                      + some (names, 12, dot + typed + " <words> loads one"));
            continue;
        }

        const auto step = nextOrPrev (line);
        const auto* chosen = step == 0 ? pick (bank, line) : bank[(size_t) (at < 0 ? 0 : (at + step + n) % n)];

        if (chosen == nullptr)
            return Result::fail ("no preset matching " + line.quoted() + " for " + pluginLabel (*here) + dot + typed + " lists them");

        jobs.push_back ({ *here, *chosen });
    }

    for (const auto& [here, preset] : jobs)
    {
        const auto r = loadPluginPreset (here, preset);

        if (r.method.isEmpty())
            return Result::fail (pluginLabel (here) + ": " + preset.name + " didn't load (" + r.problem + ")"
                                 + (r.steps.isEmpty() ? juce::String() : dot + "by hand: " + r.steps.joinIntoString (", then ")));

        said.add (pluginLabel (here) + ": preset " + preset.name);
    }

    return Result::good (some (said, 4, {}));
}
} // namespace taw
