// taw --copysessiontest and taw --ziptest: copy session (a new folder with real copies, in the
// background) and its zip (gathered, relative, opened on a fresh unpack, zip-slip refused).

#include "App.h"
#include "Safety.h"

#include <iostream>

namespace taw
{
namespace
{
struct Checker
{
    int failures = 0;

    void operator() (const juce::String& what, bool ok)
    {
        std::cout << (ok ? "ok      " : "FAILED  ") << what << std::endl;
        failures += ok ? 0 : 1;
    }
};

void writeWav (const juce::File& file, int samples, float level)
{
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream> (file);
    auto writer = juce::WavAudioFormat().createWriterFor (stream, juce::AudioFormatWriterOptions{}.withSampleRate (44100.0).withNumChannels (1).withBitsPerSample (16));
    juce::AudioBuffer<float> b (1, samples);

    for (int i = 0; i < samples; ++i)
        b.setSample (0, i, level * (float) std::sin (i * 0.05));

    writer->writeFromAudioSampleBuffer (b, 0, samples);
}

bool sameBytes (const juce::File& a, const juce::File& b)
{
    juce::MemoryBlock x, y;
    return a.existsAsFile() && b.existsAsFile() && a.loadFileAsData (x) && b.loadFileAsData (y) && x == y;
}

juce::ValueTree readTree (const juce::File& f) { return varToTree (juce::JSON::parse (f)); }

void pump (App& app)
{
    for (int i = 0; i < 20000 && app.hasBackgroundWork(); ++i)
        app.pumpBackgroundWork();
}

// Every path the tree holds, with what it's for.
void eachPath (const juce::ValueTree& n, const std::function<void (const juce::Identifier&, const juce::String&)>& f)
{
    for (const auto& id : { ids::file, ids::sample, ids::videoFile, ids::pluginState })
        if (n.hasProperty (id))
            f (id, n[id].toString());

    for (const auto& c : n)
        eachPath (c, f);
}

juce::ValueTree clipTrack (const juce::String& name, std::initializer_list<juce::String> files)
{
    juce::ValueTree t (ids::TRACK);
    t.setProperty (ids::name, name, nullptr);
    juce::int64 at = 0;

    for (const auto& f : files)
    {
        t.appendChild (Session::makeClip (f, at, 0, 1000), nullptr);
        at += 2000;
    }

    return t;
}
} // namespace

//==============================================================================
int copySessionTest (const juce::File& scratch)
{
    Checker check;
    scratch.deleteRecursively();
    scratch.createDirectory();
    const auto dir = scratch.getChildFile ("song");
    const auto outside = scratch.getChildFile ("outside").getChildFile ("ext.wav");

    {
        juce::String error;

        if (Session::create (dir, {}, 44100.0, error) == nullptr)
        {
            std::cout << "couldn't make a session: " << error << std::endl;
            return 1;
        }
    }

    writeWav (dir.getChildFile ("audio/a.wav"), 4410, 0.5f);
    writeWav (outside, 4410, 0.25f);
    writeWav (dir.getChildFile ("samples/kick.wav"), 2000, 0.9f);
    dir.getChildFile ("cams").createDirectory();
    dir.getChildFile ("cams/20260101-120000.mkv").replaceWithText ("a cam");
    dir.getChildFile ("cams/a.json").replaceWithText ("{}");
    dir.getChildFile ("video").createDirectory();
    dir.getChildFile ("video/pic.mp4").replaceWithText ("a picture");
    dir.getChildFile ("plugins").createDirectory();
    dir.getChildFile ("plugins/synth.state").replaceWithText ("saved state");
    dir.getChildFile ("credits.txt").replaceWithText ("credits");
    dir.getChildFile ("history.log").replaceWithText ("earlier history\n");
    dir.getChildFile ("bounces").createDirectory();
    dir.getChildFile ("bounces/song-last-saved.mp3").replaceWithText ("mp3");
    dir.getChildFile ("backups").createDirectory();
    dir.getChildFile ("backups/session-1.json").replaceWithText ("{}");

    // The session: a clip in the folder, one outside it (by its full path), a sample, a video
    // by a full path inside the folder.
    {
        auto tree = readTree (dir.getChildFile ("session.json"));
        tree.appendChild (clipTrack ("Vox", { "audio/a.wav", outside.getFullPathName() }), nullptr);
        juce::ValueTree kick (ids::TRACK);
        kick.setProperty (ids::name, "Kick", nullptr).setProperty (ids::kind, "sample", nullptr).setProperty (ids::sample, "samples/kick.wav", nullptr);
        tree.appendChild (kick, nullptr);
        tree.setProperty (ids::videoFile, dir.getChildFile ("video/pic.mp4").getFullPathName(), nullptr);
        dir.getChildFile ("session.json").replaceWithText (juce::JSON::toString (treeToVar (tree)));
    }

    // Another session file in the folder, with its own plugin state: not the copy's.
    {
        auto tree = readTree (dir.getChildFile ("session.json"));
        tree.setProperty (ids::name, "alt", nullptr);
        juce::ValueTree synth (ids::TRACK);
        synth.setProperty (ids::name, "Synth", nullptr).setProperty (ids::kind, "instrument", nullptr).setProperty (ids::pluginState, "plugins/alt.state", nullptr);
        tree.appendChild (synth, nullptr);
        dir.getChildFile ("alt.session.json").replaceWithText (juce::JSON::toString (treeToVar (tree)));
        dir.getChildFile ("alt.session/plugins").createDirectory();
        dir.getChildFile ("alt.session/plugins/alt.state").replaceWithText ("alt's own state");
    }

    const auto savedJson = dir.getChildFile ("session.json").loadFileAsString();

    auto app = std::make_unique<App> (dir, juce::File(), juce::String(), juce::String());
    app->interactive = true;
    pump (*app);

    if (app->session == nullptr)
    {
        std::cout << "couldn't open the session: " << app->message << std::endl;
        return 1;
    }

    auto run = [&] (const juce::String& line)
    {
        const auto r = app->execute (line);
        std::cout << "        " << line << " -> " << r.message << std::endl;
        return r;
    };

    run ("bpm 99");
    app->pumpBackgroundWork();
    dir.getChildFile ("unsaved/plugins").createDirectory();
    dir.getChildFile ("unsaved/plugins/removed.state").replaceWithText ("written while editing");
    check ("an edit, not saved", app->unsaved);

    check ("copy session alone: says how", ! run ("copy session").ok && app->copyJob == nullptr);
    check ("copy session song: taken, refused", ! run ("copy session song").ok && app->copyJob == nullptr);
    check ("copy session a/b: part of a path, refused", ! run ("copy session a/b").ok);
    check ("copy session bad:name: refused", ! run ("copy session bad:name").ok);
    check ("copy session into its own folder: refused", ! run ("copy session " + dir.getChildFile ("inside").getFullPathName()).ok);
    check ("...and nothing started", app->copyJob == nullptr && ! scratch.getChildFile ("bad").exists());

    const auto copy = scratch.getChildFile ("song copy");
    check ("copy session song copy: starts", run ("copy session song copy").ok && app->copyJob != nullptr && ! app->copyJob->zip);

    // A take recorded while it copies (here, a file that turns up): it goes over too.
    writeWav (dir.getChildFile ("audio/b.wav"), 4410, 0.3f);
    check ("...in the background: still in the original meanwhile", app->session->location() == dir);
    pump (*app);
    std::cout << "        " << app->message << std::endl;

    check ("done: taw works in the copy", app->copyJob == nullptr && app->session->location() == copy && app->session->name() == "song copy");
    check ("...nothing unsaved", ! app->unsaved && ! app->hasUnsavedChanges());
    check ("its session.json has the edit and its name", juce::exactlyEqual ((double) readTree (copy.getChildFile ("session.json"))[ids::bpm], 99.0)
                                                             && readTree (copy.getChildFile ("session.json"))[ids::name].toString() == "song copy");
    check ("audio, samples and cams copied", sameBytes (dir.getChildFile ("audio/a.wav"), copy.getChildFile ("audio/a.wav"))
                                                 && sameBytes (dir.getChildFile ("samples/kick.wav"), copy.getChildFile ("samples/kick.wav"))
                                                 && sameBytes (dir.getChildFile ("cams/20260101-120000.mkv"), copy.getChildFile ("cams/20260101-120000.mkv"))
                                                 && copy.getChildFile ("cams/a.json").existsAsFile());
    check ("...the take that came while it copied too", sameBytes (dir.getChildFile ("audio/b.wav"), copy.getChildFile ("audio/b.wav")));
    check ("plugin states, credits and history copied", copy.getChildFile ("plugins/synth.state").loadFileAsString() == "saved state"
                                                            && copy.getChildFile ("plugins/removed.state").loadFileAsString() == "written while editing"
                                                            && copy.getChildFile ("credits.txt").loadFileAsString() == "credits"
                                                            && copy.getChildFile ("history.log").loadFileAsString().startsWith ("earlier history")
                                                            && copy.getChildFile ("history.log").loadFileAsString().contains ("copied from song"));
    check ("not the folder's own: bounces, backups, unsaved, the other session file", ! copy.getChildFile ("bounces").exists() && ! copy.getChildFile ("backups").exists()
                                                                                         && ! copy.getChildFile ("unsaved").exists() && ! copy.getChildFile ("alt.session.json").exists()
                                                                                         && ! copy.getChildFile ("alt.session").exists());
    check ("real copies: a change to the copy's audio leaves the original's", [&]
           {
               writeWav (copy.getChildFile ("audio/a.wav"), 100, 0.1f);
               return ! sameBytes (dir.getChildFile ("audio/a.wav"), copy.getChildFile ("audio/a.wav"));
           }());

    {
        const auto t = readTree (copy.getChildFile ("session.json"));
        check ("the video's full path inside the folder: relative now", t[ids::videoFile].toString() == "video/pic.mp4");
        bool outsideKept = false;
        eachPath (t, [&] (const juce::Identifier&, const juce::String& p) { outsideKept = outsideKept || p == outside.getFullPathName(); });
        check ("a file outside the folder: still read from where it is (same machine)", outsideKept);
    }

    check ("the lock is the copy's, the original's gone", (juce::uint32) (juce::int64) juce::JSON::parse (copy.getChildFile (".taw-lock"))["pid"] == safety::thisProcess()
                                                              && ! dir.getChildFile (".taw-lock").exists());
    check ("the original as it was saved, its unsaved\\ gone", dir.getChildFile ("session.json").loadFileAsString() == savedJson && ! dir.getChildFile ("unsaved").exists());
    check ("copy session song copy again: taken now", ! run ("copy session song copy").ok);

    // Cancelled: nothing left half made, taw where it was.
    {
        juce::MemoryBlock big ((size_t) 96 << 20, true);
        copy.getChildFile ("audio/big.raw").replaceWithData (big.getData(), big.getSize());
        const auto gone = scratch.getChildFile ("cancelled");
        run ("copy session cancelled");
        check ("a copy started", app->copyJob != nullptr);

        if (app->copyJob != nullptr)
            app->copyJob->cancel();

        pump (*app);
        check ("cancelled: no folder left, taw still in song copy", ! gone.exists() && app->session->location() == copy);
        copy.getChildFile ("audio/big.raw").deleteFile();
    }

    app.reset();

    // A named session file's copy: its own plugin states, not session.json's.
    {
        auto alt = std::make_unique<App> (dir.getChildFile ("alt.session.json"), juce::File(), juce::String(), juce::String());
        alt->interactive = true;
        pump (*alt);
        check ("alt opens", alt->session != nullptr && alt->session->name() == "alt");

        if (alt->session != nullptr)
        {
            alt->execute ("copy session alt copy");
            pump (*alt);
            const auto altCopy = scratch.getChildFile ("alt copy");
            check ("alt copy: its own plugin state, not session.json's", altCopy.getChildFile ("plugins/alt.state").loadFileAsString() == "alt's own state"
                                                                              && ! altCopy.getChildFile ("plugins/synth.state").exists());
            check ("...its audio, a session.json of its own, taw in it", altCopy.getChildFile ("audio/a.wav").existsAsFile() && Session::existsIn (altCopy)
                                                                             && alt->session->location() == altCopy);
            check ("...and the named file it came from is as it was", Session::existsIn (dir.getChildFile ("alt.session.json")) && ! dir.getChildFile ("alt.session/.taw-lock").exists());
        }
    }

    std::cout << (check.failures == 0 ? "all ok" : "FAILURES") << std::endl;
    return check.failures;
}

//==============================================================================
int zipTest (const juce::File& scratch)
{
    Checker check;
    scratch.deleteRecursively();
    scratch.createDirectory();
    const auto dir = scratch.getChildFile ("zipsong");
    const auto elsewhere = scratch.getChildFile ("elsewhere");

    {
        juce::String error;

        if (Session::create (dir, {}, 44100.0, error) == nullptr)
        {
            std::cout << "couldn't make a session: " << error << std::endl;
            return 1;
        }
    }

    writeWav (dir.getChildFile ("audio/a.wav"), 4410, 0.5f);
    writeWav (dir.getChildFile ("samples/kick.wav"), 2000, 0.9f);
    dir.getChildFile ("cams").createDirectory();
    dir.getChildFile ("cams/20260101-120000.mkv").replaceWithText ("a cam, not really");
    dir.getChildFile ("cams/a.json").replaceWithText ("{\"audio\": \"a.wav\"}");
    dir.getChildFile ("plugins").createDirectory();
    dir.getChildFile ("plugins/synth.state").replaceWithText ("a synth's state");
    dir.getChildFile ("plugins/nowhere.state").replaceWithText ("a plugin this machine doesn't have");

    // What it uses from outside its folder: a library sample, a scoring video, imported audio,
    // two files of one name.
    const auto snare = elsewhere.getChildFile ("library/snare.wav");
    const auto film = elsewhere.getChildFile ("film/pic.mp4");
    const auto imported = elsewhere.getChildFile ("imported/c.wav");
    const auto dupX = elsewhere.getChildFile ("x/dup.wav"), dupY = elsewhere.getChildFile ("y/dup.wav");
    writeWav (snare, 3000, 0.7f);
    film.getParentDirectory().createDirectory();
    film.replaceWithText ("a film, not really");
    writeWav (imported, 4000, 0.2f);
    writeWav (dupX, 1000, 0.1f);
    writeWav (dupY, 1100, 0.15f);

    {
        auto tree = readTree (dir.getChildFile ("session.json"));
        // A session written on Windows somewhere else: its own take by a full path there
        // (Q:\...), and one by a relative path with backslashes.
        tree.appendChild (clipTrack ("Vox", { "audio/a.wav", "Q:\\Old Projects\\zipsong\\audio\\a.wav", "audio\\a.wav", imported.getFullPathName(),
                                              dupX.getFullPathName(), dupY.getFullPathName() }),
                          nullptr);
        juce::ValueTree s1 (ids::TRACK), s2 (ids::TRACK);
        s1.setProperty (ids::name, "Kick", nullptr).setProperty (ids::kind, "sample", nullptr).setProperty (ids::sample, "samples/kick.wav", nullptr);
        s2.setProperty (ids::name, "Snare", nullptr).setProperty (ids::kind, "sample", nullptr).setProperty (ids::sample, snare.getFullPathName(), nullptr)
            .setProperty (ids::sampleFrom, snare.getFullPathName(), nullptr);
        juce::ValueTree inst (ids::TRACK);
        inst.setProperty (ids::name, "Nowhere", nullptr).setProperty (ids::kind, "instrument", nullptr)
            .setProperty (ids::plugin, "VST3-Nowhere Synth-0-0", nullptr).setProperty (ids::pluginName, "Nowhere Synth", nullptr)
            .setProperty (ids::pluginState, "plugins/nowhere.state", nullptr);
        tree.appendChild (s1, nullptr);
        tree.appendChild (s2, nullptr);
        tree.appendChild (inst, nullptr);
        tree.setProperty (ids::videoFile, film.getFullPathName(), nullptr);
        tree.setProperty (ids::bounceFolder, elsewhere.getChildFile ("my bounces").getFullPathName(), nullptr);
        dir.getChildFile ("session.json").replaceWithText (juce::JSON::toString (treeToVar (tree)));
    }

    const auto savedJson = dir.getChildFile ("session.json").loadFileAsString();
    const auto zip = scratch.getChildFile ("zipsong.zip");

    {
        auto app = std::make_unique<App> (dir, juce::File(), juce::String(), juce::String());
        app->interactive = true;
        pump (*app);

        if (app->session == nullptr)
        {
            std::cout << "couldn't open the session: " << app->message << std::endl;
            return 1;
        }

        app->execute ("bpm 101");
        app->pumpBackgroundWork();
        const auto r = app->execute ("copy session zip");
        std::cout << "        copy session zip -> " << r.message << std::endl;
        check ("copy session zip: starts", r.ok && app->copyJob != nullptr && app->copyJob->zip);
        pump (*app);
        std::cout << "        " << app->message << std::endl;
        check ("zipped: zipsong.zip beside the session", zip.existsAsFile() && ! scratch.getChildFile ("zipsong.zip.part").exists());
        check ("taw stays in the session, its edit still unsaved", app->session->location() == dir && app->unsaved);
        check ("the live session's paths unchanged", app->session->tree()[ids::videoFile].toString() == film.getFullPathName()
                                                         && dir.getChildFile ("session.json").loadFileAsString() == savedJson);
        check ("copy session zip again: taken, refused", ! app->execute ("copy session zip").ok);
        check ("copy session other name zip: a .zip of that name", app->execute ("copy session other name zip").ok);
        pump (*app);
        check ("...other name.zip", scratch.getChildFile ("other name.zip").existsAsFile());
    }

    // What's in it: one folder, forward slashes, what it needs and nothing of the folder's own.
    {
        juce::ZipFile z (zip);
        juce::StringArray names;

        for (int i = 0; i < z.getNumEntries(); ++i)
            names.add (z.getEntry (i)->filename);

        bool oneFolder = true, slashes = true;

        for (const auto& n : names)
        {
            oneFolder = oneFolder && n.startsWith ("zipsong/");
            slashes = slashes && ! n.containsChar ('\\');
        }

        check ("every entry in zipsong/ (" + juce::String (names.size()) + ")", oneFolder && names.size() > 0);
        check ("forward slashes only", slashes);

        bool has = true;

        for (const auto* n : { "session.json", "audio/a.wav", "samples/kick.wav", "cams/20260101-120000.mkv", "cams/a.json", "plugins/synth.state",
                               "plugins/nowhere.state", "external/snare.wav", "external/pic.mp4", "external/c.wav", "external/dup.wav", "external/2/dup.wav" })
        {
            const bool there = names.contains ("zipsong/" + juce::String (n));
            has = has && there;

            if (! there)
                std::cout << "        missing from the zip: " << n << std::endl;
        }

        check ("audio, samples, cams, plugin states and what was outside the folder are in it", has);
        check ("no lock, unsaved or backups", ! names.joinIntoString ("|").contains (".taw-lock") && ! names.joinIntoString ("|").contains ("unsaved/")
                                                  && ! names.joinIntoString ("|").contains ("backups/"));

        std::unique_ptr<juce::InputStream> in (z.createStreamForEntry (names.indexOf ("zipsong/session.json")));
        const auto t = varToTree (juce::JSON::parse (in != nullptr ? in->readEntireStreamAsString() : juce::String()));
        bool relative = true;
        eachPath (t, [&] (const juce::Identifier& id, const juce::String& p)
                  {
                      const bool ok = ! sessioncopy::looksAbsolute (p) && ! p.containsChar ('\\');
                      relative = relative && ok;

                      if (! ok)
                          std::cout << "        not relative: " << id.toString() << " " << p << std::endl;
                  });
        check ("every path in its session.json relative, forward slashes", relative && t.isValid());
        check ("...the Windows path from another machine found in the folder: audio/a.wav", Session::clips (t.getChild (0)).size() == 6
                                                                                              && Session::clips (t.getChild (0))[1][ids::file].toString() == "audio/a.wav"
                                                                                              && Session::clips (t.getChild (0))[2][ids::file].toString() == "audio/a.wav");
        check ("...the zip's own unsaved edit in it", juce::exactlyEqual ((double) t[ids::bpm], 101.0));
        check ("...a bounce folder elsewhere: bounces", t[ids::bounceFolder].toString() == "bounces");
        check ("...where a sample came from (the browser's) left as it was", t.getChild (2)[ids::sampleFrom].toString() == snare.getFullPathName());
    }

    // Another machine: nothing of the original there. Unpacked fresh, it opens with everything.
    const auto originals = scratch.getChildFile ("originals");
    originals.createDirectory();
    dir.moveFileTo (originals.getChildFile ("zipsong"));
    elsewhere.moveFileTo (originals.getChildFile ("elsewhere"));
    const auto there = scratch.getChildFile ("other machine");
    there.createDirectory();

    {
        const auto u = unpackSessionZip (zip, there);
        check ("unpacked: " + u.location.getFullPathName(), u.error.isEmpty() && u.location == there.getChildFile ("zipsong") && Session::existsIn (u.location));
        const auto from = originals.getChildFile ("zipsong");
        const auto ext = originals.getChildFile ("elsewhere");
        check ("audio, samples and cams intact", sameBytes (from.getChildFile ("audio/a.wav"), u.location.getChildFile ("audio/a.wav"))
                                                     && sameBytes (from.getChildFile ("samples/kick.wav"), u.location.getChildFile ("samples/kick.wav"))
                                                     && sameBytes (from.getChildFile ("cams/20260101-120000.mkv"), u.location.getChildFile ("cams/20260101-120000.mkv")));
        check ("what was outside intact", sameBytes (ext.getChildFile ("library/snare.wav"), u.location.getChildFile ("external/snare.wav"))
                                              && sameBytes (ext.getChildFile ("x/dup.wav"), u.location.getChildFile ("external/dup.wav"))
                                              && sameBytes (ext.getChildFile ("y/dup.wav"), u.location.getChildFile ("external/2/dup.wav"))
                                              && sameBytes (ext.getChildFile ("film/pic.mp4"), u.location.getChildFile ("external/pic.mp4")));

        auto app = std::make_unique<App> (u.location, juce::File(), juce::String(), juce::String());
        app->interactive = true;
        pump (*app);
        check ("it opens", app->session != nullptr);

        if (app->session != nullptr)
        {
            bool resolves = true;
            eachPath (app->session->tree(), [&] (const juce::Identifier& id, const juce::String& p)
                      {
                          const auto base = id == ids::pluginState ? app->session->ownFolder() : app->session->folder();
                          resolves = resolves && base.getChildFile (p).existsAsFile();
                      });
            check ("every path in it resolves there", resolves);
            check ("...the video too", app->videoFile().existsAsFile());

            // The plugin isn't on this machine: listed as missing, its state kept as it was.
            app->buildPlayback();
            pump (*app);
            const auto problem = app->instrumentProblem (3);
            check ("a plugin this machine doesn't have: " + problem, problem.contains ("Nowhere Synth") && (problem.contains ("isn't installed") || problem.contains ("not found")));
            app->execute ("bpm 102");
            app->pumpBackgroundWork();
            app->saveSession();
            check ("...saved, its state is as it was", u.location.getChildFile ("plugins/nowhere.state").loadFileAsString() == "a plugin this machine doesn't have"
                                                           && readTree (u.location.getChildFile ("session.json")).getChild (3)[ids::pluginName].toString() == "Nowhere Synth");
        }
    }

    // The same zip again: the name's taken, so <name> 2.
    {
        const auto u = unpackSessionZip (zip, there);
        check ("again: as zipsong 2 (" + u.note + ")", u.error.isEmpty() && u.location == there.getChildFile ("zipsong 2") && u.note.contains ("zipsong 2"));
    }

    // From the session screen: open <zip> on the : line unpacks it into the sessions folder and opens it.
    {
        const auto sessions = scratch.getChildFile ("sessions");
        sessions.createDirectory();
        auto app = std::make_unique<App> (juce::File(), sessions, juce::String(), juce::String());
        app->sessionsFolder = sessions;
        check ("a session zip is one: isSessionZip", isSessionZip (zip) && ! isSessionZip (originals.getChildFile ("zipsong/audio/a.wav")));
        const auto r = app->executeAppLevel ("open " + zip.getFullPathName());
        std::cout << "        open " << zip.getFileName() << " -> " << r.message << std::endl;
        check ("open x.zip on the session screen: unpacked into the sessions folder and open", r.ok && app->session != nullptr
                                                                                                    && app->session->location() == sessions.getChildFile ("zipsong"));
    }

    // A zip made by hand on Windows (Explorer, say) of a session saved there: backslashes and
    // full paths of that machine. Opened here, its paths are this folder's.
    {
        const auto hand = scratch.getChildFile ("handmade.zip");
        juce::ValueTree t (ids::SESSION);
        t.setProperty (ids::name, "Old Song", nullptr).setProperty (ids::sampleRate, 44100.0, nullptr)
            .setProperty (ids::videoFile, "/Users/someone/Movies/Old Song/pic.mp4", nullptr)
            .setProperty (ids::bounceFolder, "Q:\\Users\\someone\\Music", nullptr);
        t.appendChild (clipTrack ("Take", { "Q:\\Projects\\Old Song\\audio\\take 1.wav", "audio\\take 1.wav" }), nullptr);
        juce::ValueTree kick (ids::TRACK);
        kick.setProperty (ids::kind, "sample", nullptr).setProperty (ids::sample, "samples\\kick.wav", nullptr).setProperty (ids::pluginState, "plugins\\x.state", nullptr);
        t.appendChild (kick, nullptr);
        const auto json = juce::JSON::toString (treeToVar (t));

        writeWav (scratch.getChildFile ("hand/take.wav"), 2000, 0.4f);
        juce::ZipFile::Builder b;
        b.addEntry (std::make_unique<juce::MemoryInputStream> (json.toRawUTF8(), json.getNumBytesAsUTF8(), true), 6, "Old Song\\session.json", juce::Time::getCurrentTime());
        b.addFile (scratch.getChildFile ("hand/take.wav"), 6, "Old Song\\audio\\take 1.wav");
        b.addEntry (std::make_unique<juce::MemoryInputStream> ("kick", 4, true), 0, "Old Song/samples/kick.wav", juce::Time::getCurrentTime());
        b.addEntry (std::make_unique<juce::MemoryInputStream> ("state", 5, true), 0, "Old Song/plugins/x.state", juce::Time::getCurrentTime());
        b.addEntry (std::make_unique<juce::MemoryInputStream> ("pic", 3, true), 0, "Old Song/pic.mp4", juce::Time::getCurrentTime());
        b.addEntry (std::make_unique<juce::MemoryInputStream> ("mac", 3, true), 0, "__MACOSX/Old Song/._pic.mp4", juce::Time::getCurrentTime());

        {
            juce::FileOutputStream os (hand);
            b.writeToStream (os, nullptr);
        }

        const auto u = unpackSessionZip (hand, there);
        check ("a zip made on Windows unpacks", u.error.isEmpty() && Session::existsIn (u.location) && u.location.getFileName() == "Old Song");
        const auto tree = readTree (Session::fileOf (u.location));
        const auto clips = Session::clips (tree.getChild (0));
        check ("its Windows full path, found here: audio/take 1.wav", clips.size() == 2 && clips[0][ids::file].toString() == "audio/take 1.wav");
        check ("its backslashes: forward slashes", clips.size() == 2 && clips[1][ids::file].toString() == "audio/take 1.wav"
                                                       && tree.getChild (1)[ids::sample].toString() == "samples/kick.wav"
                                                       && tree.getChild (1)[ids::pluginState].toString() == "plugins/x.state");
        check ("a Mac full path, found here: pic.mp4", tree[ids::videoFile].toString() == "pic.mp4");
        check ("a bounce folder of that machine: bounces", tree[ids::bounceFolder].toString() == "bounces");
        check ("each resolves", u.location.getChildFile (clips[0][ids::file].toString()).existsAsFile() && u.location.getChildFile ("samples/kick.wav").existsAsFile());
        check ("__MACOSX left out", ! there.getChildFile ("__MACOSX").exists() && ! u.location.getChildFile ("__MACOSX").exists());
    }

    // Zip-slip: an entry that would land outside the folder: nothing unpacked at all.
    {
        int n = 0;

        for (const auto* bad : { "../evil.txt", "Slip/../../evil.txt", "..\\evil.txt", "/evil.txt", "C:/evil.txt", "Slip/evil.txt:stream" })
        {
            const auto z = scratch.getChildFile ("slip" + juce::String (++n) + ".zip");
            juce::ZipFile::Builder b;
            const juce::String json ("{\"type\": \"SESSION\"}");
            b.addEntry (std::make_unique<juce::MemoryInputStream> (json.toRawUTF8(), json.getNumBytesAsUTF8(), true), 0, "Slip/session.json", juce::Time::getCurrentTime());
            b.addEntry (std::make_unique<juce::MemoryInputStream> ("evil", 4, true), 0, bad, juce::Time::getCurrentTime());

            {
                juce::FileOutputStream os (z);
                b.writeToStream (os, nullptr);
            }

            const auto into = scratch.getChildFile ("slip into").getChildFile ("deep");
            into.createDirectory();
            const auto u = unpackSessionZip (z, into);
            check ("zip-slip " + juce::String (bad) + ": refused (" + u.error + ")", u.error.isNotEmpty() && u.location == juce::File()
                                                                                        && ! into.getChildFile ("Slip").exists() && ! into.getChildFile ("evil.txt").exists()
                                                                                        && ! into.getParentDirectory().getChildFile ("evil.txt").exists()
                                                                                        && ! scratch.getChildFile ("evil.txt").exists());
        }
    }

    std::cout << (check.failures == 0 ? "all ok" : "FAILURES") << std::endl;
    return check.failures;
}
} // namespace taw
