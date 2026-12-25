// taw --paramtest <folder>: plugin settings by name and value, and the OpenPresets reader, with no
// audio device. The parts that need a real plugin run on one of taw's own when they're beside taw
// (they are in a full build), and are said to be skipped when they aren't.

#include "App.h"
#include "StockPlugins.h"

#include <filesystem>

namespace taw
{
namespace
{
// A plugin's parameter that shows its number some way, and may be no help with text typed.
struct Odd final : juce::AudioProcessorParameter
{
    Odd (std::function<juce::String (float)> s, juce::String l = {}, float back = 0.0f) : shows (std::move (s)), label (std::move (l)), nonsense (back) {}

    float getValue() const override { return value; }
    void setValue (float v) override { value = v; }
    float getDefaultValue() const override { return 0.25f; }
    juce::String getName (int) const override { return "Odd"; }
    juce::String getLabel() const override { return label; }
    float getValueForText (const juce::String&) const override { return nonsense; }
    juce::String getText (float v, int) const override { return shows (v); }

    std::function<juce::String (float)> shows;
    juce::String label;
    float nonsense, value = 0.5f;
};

struct Tests
{
    int failures = 0, passed = 0;

    void check (bool ok, const juce::String& what)
    {
        std::printf ("%s  %s\n", ok ? "ok    " : "FAILED", what.toRawUTF8());
        ++(ok ? passed : failures);
    }

    void reads (juce::AudioProcessorParameter& p, const char* typed, const char* shown)
    {
        const auto v = params::read (p, typed);
        const auto got = v ? params::show (p, *v) : juce::String ("(not taken)");
        check (got == shown, juce::String (typed) + " on " + params::range (p) + ": " + got + (got == shown ? "" : ", should be " + juce::String (shown)));
    }

    void values()
    {
        // JUCE's own: they read their numbers back.
        juce::AudioParameterFloat gain ({ "g", 1 }, "Gain", { -18.0f, 18.0f }, 0.0f,
                                        juce::AudioParameterFloatAttributes().withLabel ("dB").withStringFromValueFunction ([] (float v, int) { return juce::String (v, 1); }));
        reads (gain, "-6", "-6.0 dB");
        reads (gain, "-6 dB", "-6.0 dB");
        reads (gain, "+3dB", "3.0 dB");
        reads (gain, "40", "18.0 dB");
        reads (gain, "up 2", "2.0 dB");
        reads (gain, "down", "-1.0 dB");
        reads (gain, "reset", "0.0 dB");
        reads (gain, "loud", "(not taken)");
        reads (gain, "50%", "0.0 dB");

        juce::AudioParameterChoice slope ({ "s", 1 }, "Slope", { "12 dB/oct", "24 dB/oct", "48 dB/oct" }, 0);
        reads (slope, "24", "24 dB/oct");
        reads (slope, "48 db/oct", "48 dB/oct");
        reads (slope, "up", "24 dB/oct");
        reads (slope, "30", "(not taken)");

        juce::AudioParameterChoice ahead ({ "l", 1 }, "Lookahead", { "1 ms", "5 ms", "10 ms" }, 1);
        reads (ahead, "1", "1 ms");
        reads (ahead, "10 ms", "10 ms");

        juce::AudioParameterChoice note ({ "n", 1 }, "Division", { "1/8", "1/8d", "1/8t", "1/4" }, 0);
        reads (note, "1/8 dotted", "1/8d");
        reads (note, "1/8", "1/8");

        juce::AudioParameterChoice shape ({ "w", 1 }, "Shape", { "Sine", "Saw", "Square", "Soft Square" }, 0);
        reads (shape, "saw", "Saw");
        reads (shape, "soft", "Soft Square");
        reads (shape, "square", "Square");
        reads (shape, "s", "(not taken)");

        juce::AudioParameterBool on ({ "b", 1 }, "Invert", false);
        reads (on, "on", "On");
        reads (on, "off", "Off");
        reads (on, "yes", "On");

        // Ones that make nothing of text: found by how they show it.
        const auto hz = [] (float v)
        {
            const auto f = 20.0f * std::pow (1000.0f, v);
            return f >= 1000.0f ? juce::String (f / 1000.0f, 2) + " kHz" : juce::String (f, 1) + " Hz";
        };
        Odd freq (hz), deaf (hz, {}, 1.0f);
        reads (freq, "2k", "2.00 kHz");
        reads (freq, "440", "440.0 Hz");
        reads (freq, "2.5 khz", "2.50 kHz");
        reads (freq, "5", "20.0 Hz");
        reads (deaf, "440hz", "440.0 Hz");

        Odd time ([] (float v) { const auto s = 0.01f + v * v * 5.0f; return s < 1.0f ? juce::String (s * 1000.0f, 0) + " ms" : juce::String (s, 2) + " s"; });
        reads (time, "250ms", "250 ms");
        reads (time, "1.5s", "1.50 s");

        Odd threshold ([] (float v) { return v < 0.01f ? juce::String ("-inf") : juce::String (-60.0f + v * 60.0f, 1); }, "dB");
        reads (threshold, "-20", "-20.0 dB");
        reads (threshold, "-inf", "-inf dB");

        Odd down ([] (float v) { return juce::String (100.0f - v * 100.0f, 0) + "%"; });
        reads (down, "30", "30%");
        reads (down, "30%", "30%");

        Odd unit ([] (float v) { return juce::String (v, 2); });
        reads (unit, "0.4", "0.40");
        reads (unit, "40", "0.40");
        reads (unit, "40%", "0.40");

        Odd words ([] (float v) { return juce::String (v < 0.3f ? "dark" : v < 0.6f ? "plain" : "bright"); });
        reads (words, "40", "plain");
        reads (words, "0.9", "bright");
        reads (words, "400", "(not taken)");

        Odd sync ([] (float v) { return juce::StringArray { "1/64", "1/32", "1/16", "1/8", "1/4" }[juce::roundToInt (v * 4.0f)]; }, {}, 0.75f);
        reads (sync, "1/8", "1/8");
        reads (sync, "1/3", "(not taken)");
    }

    static juce::String manifest (const juce::String& id, const juce::String& presets, const juce::String& version = "0.1")
    {
        return R"({"openpresets":")" + version + R"(","plugin":{"name":"Test Synth","vendor":"Acme","version":"1.0","kind":"instrument","ids":{"vst3":")" + id + R"("}},"presets":[)" + presets + "]}";
    }

    static juce::String preset (const juce::String& id, const juce::String& load, const juce::String& name = "Warm Pad", const juce::String& tags = R"("pad","warm")")
    {
        return R"({"id":")" + id + R"(","name":")" + name + R"(","description":"A slow, dark pad.","tags":[)" + tags + R"(],"source":"patch","load":[)" + load + "]}";
    }

    void files (const juce::File& scratch)
    {
        using namespace openpresets;
        const juce::String id ("ABCDEF019182FAEB5461776154774571"), other ("0123456789ABCDEF0123456789ABCDEF");
        const auto file = [] (const juce::String& path, const char* where = "manifest")
        { return R"({"type":"file","format":"vst3","location":")" + juce::String (where) + R"(","path":")" + path + R"("})"; };
        const juce::String manual (R"({"type":"manual","steps":["Open the browser","Pads"]})");
        const auto why = [] (const juce::String& json)
        {
            juce::String w;
            return parse (json, w).empty() ? w : juce::String();
        };

        for (const auto* path : { "/etc/passwd", "../x.vstpreset", "a/../../x.vstpreset", "C:/x.vstpreset", "a\\\\b.vstpreset", "a//b.vstpreset", "a/.. /b.vstpreset", "", "a/\\u0001.vstpreset" })
            check (why (manifest (id, preset ("a", file (path)))).contains ("unsafe path"), "a path that could leave its folder isn't taken: " + juce::String (path));

        check (why (manifest (id, preset ("a", manual))).isEmpty(), "a plain one is valid");
        check (why (manifest (id, preset ("a", R"({"type":"telepathy"},)" + manual))).isEmpty(), "a way to load it doesn't know is passed over");
        check (why (manifest (id, preset ("a", manual), "0.2")).contains ("0.2"), "another version: " + why (manifest (id, preset ("a", manual), "0.2")));
        check (why (manifest (id, preset ("a", manual) + "," + preset ("a", manual))).contains ("more than once"), "an id used twice");
        check (why (manifest (id, preset ("a", manual)).replace ("\"instrument\"", "\"gadget\"")).contains ("kind"), "a kind of plugin there isn't");
        check (why (manifest ("ABC", preset ("a", manual))).contains ("32"), "a class ID that isn't one");
        check (why (manifest (id, preset ("a", manual, "Warm Pad", "\"Big Pad\""))).contains ("tag"), "a tag that isn't lowercase and hyphenated");
        check (why ("{\"a\":" + juce::String::repeatedString ("[", 100000)).contains ("deep"), "brackets without end");
        check (why ("nonsense").contains ("JSON") && why ("[]").isNotEmpty() && why ("{}").isNotEmpty(), "not JSON, or nothing like it");
        {
            juce::String w;
            const auto p = parse (manifest (id, preset ("a", manual, R"(Red \u001b[31mPad\u202e)")), w);
            check (p.size() == 1 && p[0].name == "Red  [31mPad", "control characters don't reach the terminal");
        }

        // On disk: two folders, a link out of one, a file that's another plugin's.
        const auto all = scratch.getChildFile ("all"), user = scratch.getChildFile ("user"), presets = scratch.getChildFile ("presets");
        const auto in = [] (const juce::File& root) { return root.getChildFile ("Acme/Test Synth"); };
        const auto vstpreset = [] (const juce::String& cid) { return "VST3" + juce::String ("\1\1\1\1") + cid + "12345678" + "the state"; };

        for (const auto& root : { all, user, presets })
            in (root).createDirectory();

        in (all).getChildFile ("good.vstpreset").replaceWithText (vstpreset (id));
        in (all).getChildFile ("wrong.vstpreset").replaceWithText (vstpreset (other));
        in (all).getChildFile ("junk.vstpreset").replaceWithText ("junk");
        scratch.getChildFile ("secret.vstpreset").replaceWithText (vstpreset (id));
        in (presets).getChildFile ("Pads").createDirectory();
        in (presets).getChildFile ("Pads/Std.vstpreset").replaceWithText (vstpreset (id));
        in (all).getChildFile ("factory.openpresets.json")
            .replaceWithText (manifest (id, preset ("good", file ("good.vstpreset")) + "," + preset ("wrong", file ("wrong.vstpreset"), "Glass Bell", "\"bell\"") + ","
                                                + preset ("junk", file ("junk.vstpreset")) + "," + preset ("link", file ("link.vstpreset")) + "," + preset ("gone", file ("gone.vstpreset"))
                                                + "," + preset ("std", file ("Pads/Std.vstpreset", "standard"))));
        in (all).getChildFile ("bad.openpresets.json").replaceWithText ("{");
        in (user).getChildFile ("mine.openpresets.json").replaceWithText (manifest (id, preset ("good", manual, "My Pad")));

        openpresets::Library files ({ { all, user }, { presets }, {}, {} });
        files.refresh (true);
        juce::String w;
        check (files.all().size() == 6 && files.skipped().size() == 1, "six presets read, the broken file skipped: " + (files.skipped().empty() ? juce::String() : files.skipped()[0].why));
        check (files.find ("Test Synth", "good", w) != nullptr && files.find ("Test Synth", "good", w)->name == "My Pad", "the user's copy of a preset wins");
        in (user).getChildFile ("mine.openpresets.json").deleteFile();
        files.refresh (true);

        const auto read = [&] (const char* which) -> juce::String
        {
            const auto* p = files.find (id, which, w);
            juce::String problem;
            return p == nullptr ? w : files.read (*p, p->load[0], problem) ? juce::String ("read") : problem;
        };
        check (files.find ("synth", "good", w) != nullptr && files.find ("synth", "good", w)->name == "Warm Pad", "...and once it's gone, the one for everybody");
        check (read ("good") == "read" && read ("std") == "read", "a preset file beside the manifest, and one in the standard folder");
        check (read ("wrong").contains ("another plugin"), "another plugin's preset: " + read ("wrong"));
        check (read ("junk").contains ("not a VST3") && read ("gone") == "not found", "junk, and a file that isn't there");

        std::error_code error;
        std::filesystem::create_symlink (scratch.getChildFile ("secret.vstpreset").getFullPathName().toStdString(),
                                         in (all).getChildFile ("link.vstpreset").getFullPathName().toStdString(), error);
        check (error || read ("link").contains ("outside"), error ? juce::String ("(links can't be made here: not tried)") : "a link out of its folder: " + read ("link"));

        int total = 0;
        const auto hits = files.search ("a glass bell", {}, {}, {}, 10, total);
        check (total == 1 && hits[0]->id == "wrong", "search by name");
        check (files.search ("dark pad", {}, {}, { "warm" }, 2, total).size() == 2 && total == 5, "search by description, with a tag, two of five given");
        files.search ("dark pad", {}, "audio-effect", {}, 10, total);
        check (total == 0, "search among effects, when it's an instrument's");
        files.search ("dark pad", {}, "instrument", {}, 10, total);
        check (total == 6, "...and among instruments");
        files.search ("dark", "other plugin", {}, {}, 10, total);
        check (total == 0, "search in a plugin that has none");
    }

    // A session that isn't open: edited in the background, then opened, its undo history with it.
    void closed (const juce::File& scratch, const juce::PluginDescription& desc, const PluginSlot::Parameter& number)
    {
        juce::String error;
        const auto open = scratch.getChildFile ("open song"), shut = scratch.getChildFile ("closed song");
        Session::create (open, {}, 48000.0, error);
        Session::create (shut, {}, 48000.0, error);
        const auto app = std::make_unique<App> (open, juce::File(), juce::String(), juce::String());
        app->interactive = true;
        const auto call = [&] (const juce::String& tool, const juce::String& json)
        {
            agents::Call c;
            c.agent = "test", c.tool = tool, c.args = juce::JSON::parse (json);
            c.args.getDynamicObject()->setProperty ("session", shut.getFullPathName());
            return app->agentCall (c);
        };
        const auto json = shut.getChildFile ("session.json").loadFileAsString();
        check (call ("run_command", R"({"command":"add Vox"})").ok && call ("run_command", R"({"command":"1 ins )" + desc.name + R"("})").ok, "a session that isn't open: " + desc.name + " on it");
        const auto states = shut.getChildFile ("unsaved/plugins");
        const auto state = [&]
        {
            juce::MemoryBlock b;

            for (const auto& f : states.findChildFiles (juce::File::findFiles, false))
                f.loadFileAsData (b);

            return b;
        };
        const auto before = state();
        const auto a = call ("set_parameters", R"({"track":"1","parameters":[{"param":")" + number.name + R"(","value":1}]})");
        check (a.ok && state().getSize() > 0 && state() != before, "set_parameters there: in its unsaved changes at once");

        app->releaseSession();
        App::SessionAsk ask;
        ask.agent = "test";
        ask.folder = shut;
        const auto r = app->switchSession (ask);

        for (int i = 0; i < 2000 && app->opening != nullptr; ++i)
        {
            app->stepOpening();
            app->pumpBackgroundWork();
        }

        const bool in = r.ok && app->session != nullptr && app->session->folder() == shut && ! app->pluginsOn (0).empty();
        check (in, "then opened");

        if (! in)
            return;

        const auto here = app->pluginsOn (0).front();
        const auto value = [&] { return app->loadedPlugin (here, error)->getParameter (number.index); };
        check (value() > 0.999f, "the setting came along");
        check (app->undoEdit().ok && value() < 0.999f, "and ctrl+z takes it back, in the taw that has it now");
        check (shut.getChildFile ("session.json").loadFileAsString() == json, "its session.json untouched");
    }

    void plugin (const juce::File& scratch)
    {
        const auto beside = stock::folder();

        if (beside == juce::File())
        {
            std::puts ("--      taw's plugins aren't beside it: the rest skipped");
            return;
        }

        // The first effect of taw's that has presets.
        PluginCatalog catalog;
        std::optional<juce::PluginDescription> desc;

        for (const auto& d : catalog.effects())
            if (! desc && juce::File (d.fileOrIdentifier).isAChildOf (beside) && params::library().forPlugin (d).size() >= 2)
                desc = d;

        check (desc.has_value(), "taw's own plugins are listed without a scan, with their presets");

        if (! desc)
            return;

        juce::String error;
        const auto dir = scratch.getChildFile ("song");
        Session::create (dir, {}, 48000.0, error);
        juce::String chosen, saved;
        std::vector<openpresets::Preset> bank;

        for (const auto* p : params::library().forPlugin (*desc))
            bank.push_back (*p);

        const auto app = std::make_unique<App> (dir, juce::File(), juce::String(), juce::String());
        const auto run = [&] (const juce::String& line) { return app->execute (line); };
        run ("add Vox");
        check (run ("1 ins " + desc->name).ok, desc->name + " as an insert");
        const auto here = app->pluginsOn (0).front();
        auto* slot = app->loadedPlugin (here, error);
        check (slot != nullptr && openpresets::juceId (slot->classId()) == desc->uniqueId && slot->classId() == bank.front().vst3,
               "its class ID is the one in its OpenPresets file, and the one JUCE knows it by");

        // A parameter with numbers, set through its name.
        const auto list = slot->settable();
        const auto number = std::find_if (list.begin(), list.end(), [&] (const auto& p)
                                          { const auto& x = *slot->parameter (p.index); return ! x.isDiscrete() && params::show (x, 1.0f) != params::show (x, 0.0f); });
        check (number != list.end(), "a parameter to turn: " + (number != list.end() ? number->name : juce::String()));

        if (number == list.end())
            return;

        const auto text = [&] { return params::show (*slot->parameter (number->index), slot->getParameter (number->index)); };
        const auto was = text(), top = params::show (*slot->parameter (number->index), 1.0f);
        check (run ("1 set a " + number->name + " " + top).ok && text() == top, "1 set a " + number->name + " " + top);
        check (app->um()->getUndoDescription().startsWith ("1 set") && run ("undo").ok && text() == was, "ctrl+z puts it back: " + text());
        check (run ("redo").ok && text() == top, "ctrl+y sets it again");
        check (run ("1 set " + number->name + " reset").ok && ! run ("1 set a nosuchthing 3").ok && ! run ("1 set b " + number->name + " 1").ok, "reset; no such parameter; an empty insert");
        check (run ("1 set a").message.contains (list.front().name), "1 set a lists them");

        // Presets, by words and in turn; the parameters follow.
        const auto state = slot->getState();
        check (run ("1 preset a " + bank[0].name).ok && slot->getState() != state, "1 preset a " + bank[0].name);
        std::vector<float> first;

        for (const auto& p : list)
            first.push_back (slot->getParameter (p.index));

        check (run ("1 preset next").message.contains (bank[1].name), "next: " + bank[1].name);
        const auto now = [&]
        {
            std::vector<float> v;

            for (const auto& p : list)
                v.push_back (slot->getParameter (p.index));

            return v;
        };
        check (now() != first, "its settings read differently");
        check (run ("undo").ok && now() == first, "ctrl+z: the preset before, setting for setting");
        check (run ("1 preset").message.contains ("last loaded " + bank[0].name), "preset alone says which was loaded last");

        // Agents: the same, through their tools.
        const auto call = [&] (const juce::String& tool, const juce::String& json)
        {
            agents::Call c;
            c.agent = "test", c.tool = tool, c.args = juce::JSON::parse (json);
            return app->agentCall (c);
        };
        run ("add Other"); // the cursor off the track
        app->agentIdle = 0.0;
        const auto id = app->session->track (0)[ids::uid].toString();
        auto a = call ("set_parameters", R"({"track":")" + id + R"(","slot":"a","parameters":[{"param":")" + number->name + R"(","value":")" + was + R"("}]})");
        check (a.ok && a.data["parameters"][0]["text"].toString() == was && text() == was, "set_parameters, in its units: " + a.text);
        a = call ("set_parameters", R"({"track":")" + id + R"(","parameters":[{"param":")" + here.param (number->id) + R"(","value":1}]})");
        check (a.ok && text() == top, "...and by get_parameters' param, 0 to 1");
        a = call ("set_parameters", R"({"track":")" + id + R"(","parameters":[{"param":")" + number->name + R"(","value":0},{"param":"nosuchthing","value":1}]})");
        check (! a.ok && text() == top, "one it can't find: none set (" + a.text + ")");
        check (app->undoEdit().ok && text() == was, "an agent's edit is one ctrl+z");

        a = call ("search_presets", R"({"query":"","plugin":")" + desc->name + R"("})");
        check (a.ok && a.data["presets"].size() == juce::jmin (10, (int) bank.size()) && (bool) a.data["presets"][0]["loadable"], "search_presets: " + a.text);
        a = call ("get_preset", R"({"plugin":")" + desc->name + R"(","id":")" + bank[1].id + R"("})");
        check (a.ok && a.data["description"].toString() == bank[1].description, "get_preset gives its description");
        a = call ("load_preset", R"({"plugin":")" + desc->name + R"(","id":")" + bank[1].id + R"(","track":")" + id + R"("})");
        check (a.ok && (bool) a.data["loaded"] && now() != first, "load_preset: " + a.text);
        check (! call ("load_preset", R"({"plugin":")" + desc->name + R"(","id":")" + bank[1].id + R"(","track":"mix"})").ok, "...not onto the mix, where the plugin isn't");
        app->focused = 0;
        app->agentIdle = 1.0e9;
        const auto held = now();
        a = call ("set_parameters", R"({"track":")" + id + R"(","parameters":[{"param":")" + number->name + R"(","value":0.123}]})");
        check (a.code == "hands-off" && now() == held, "the track the user's on: refused, and as it was");

        // Every preset loads as itself, and what's set is what's saved.
        int loaded = 0;

        for (const auto& p : bank)
            loaded += app->loadPluginPreset (here, p).method == "file" ? 1 : 0;

        check (loaded == (int) bank.size(), juce::String (loaded) + " of " + juce::String ((int) bank.size()) + " presets load");
        run ("1 set a " + number->name + " " + top);
        app->releaseSession();
        {
            App again (dir, juce::File(), juce::String(), juce::String());
            auto* p = again.loadedPlugin (again.pluginsOn (0).front(), error);
            check (p != nullptr && params::show (*p->parameter (number->index), p->getParameter (number->index)) == top, "opened again: the setting was saved, though no audio ran");
        }

        closed (scratch, *desc, *number);
    }
};
} // namespace

int runPluginTests (const juce::File& scratch)
{
    scratch.deleteRecursively();
    scratch.createDirectory();
    Tests t;
    t.values();
    t.files (scratch);
    t.plugin (scratch);
    std::printf ("%d ok, %d failed\n", t.passed, t.failures);
    return t.failures > 0 ? 1 : 0;
}
} // namespace taw
