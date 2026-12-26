#include "App.h"
#include "AlsImport.h"
#include "Safety.h"
#include "Timing.h"

#if TAW_HUB
 #include "HubDevice.h"
#endif

namespace taw
{
static juce::File deviceStateFile() { return configFolder().getChildFile ("audio-device.xml"); }
static juce::File settingsFile() { return configFolder().getChildFile ("settings.json"); }

static const double sessionRates[] = { 44100.0, 48000.0, 88200.0, 96000.0 };

double newSessionRate()
{
    const auto rate = (double) juce::JSON::parse (settingsFile()).getProperty ("newRate", 44100.0);
    return std::find (std::begin (sessionRates), std::end (sessionRates), rate) != std::end (sessionRates) ? rate : 44100.0;
}

void App::showWaiting (const juce::String& title, const juce::String& what, const juce::String& why)
{
    loadingTitle = title;
    loadingPlugin = what;
    loadingWhy = why;

    if (console.isOpen())
        ui.render (*this);
}

static juce::String kHz (double rate) { return juce::String (rate / 1000.0, juce::exactlyEqual (rate, std::floor (rate / 1000.0) * 1000.0) ? 0 : 1) + " kHz"; }

//==============================================================================
void MeterState::update (float peak, double now, double dt)
{
    constexpr double fallDbPerSecond = 24.0, holdSeconds = 2.0;

    level = juce::jmax (peak, level * (float) std::pow (10.0, -fallDbPerSecond * dt / 20.0));

    if (peak >= hold || now - holdTime > holdSeconds)
    {
        hold = juce::jmax (peak, level);
        holdTime = now;
    }

    if (peak >= 0.999f)
        clipped = true;
}

//==============================================================================
App::App (juce::File openDir, juce::File newParent, juce::String newName, juce::String templateName, bool inBackground)
    : newSessionName (std::move (newName)),
      newSessionParent (std::move (newParent)),
      pendingTemplate (std::move (templateName))
{
    // A closed session an agent edits: everything it writes goes to unsaved\, from the first
    // write (taking a recovered take on load included).
    background = inBackground;
    interactive = inBackground;

    if (background)
    {
        loadSettings();
        lastInputAt = -1.0e12; // nobody at its keys

        if (openDir != juce::File())
        {
            juce::String error;

            if (auto s = Session::load (openDir, error))
                attachSession (std::move (s));
            else
                say (Result::fail (error));
        }

        return;
    }

    configFolder().createDirectory();
    timing::mark ("taw starting");
    loadSettings();
    timing::mark ("settings read");

    // Started plainly (not at a session or a new one by name): new sessions go in the folder
    // you chose, if it's there (a drive that's been unplugged isn't).
    if (openDir == juce::File() && newSessionName.isEmpty() && sessionsFolder != juce::File())
    {
        if (sessionsFolder.isDirectory())
            newSessionParent = sessionsFolder;
        else
            say (Result::fail ("the sessions folder " + sessionsFolder.getFullPathName() + L" isn't there (a drive unplugged?) \x00b7 ctrl+o picks another"));
    }

    // If taw crashes, keep what's open on the way down (as unsaved changes, with a person
    // driving: the next open offers them).
    safety::setEmergencySave ([] (void* app)
                              {
                                  auto* a = static_cast<App*> (app);

                                  if (auto& s = a->session; s != nullptr)
                                      a->interactive ? s->saveWork() : s->save();
                              },
                              this);

    if (openDir != juce::File())
    {
        juce::String error;

        timing::Scope t ("session read: " + openDir.getFileName());

        if (auto s = Session::load (openDir, error))
            attachSession (std::move (s));
        else
            say (Result::fail (error));
    }
}

App::~App()
{
    backgroundSessions.clear(); // closed sessions agents were editing: their edits stay in unsaved\ (the folder)

    if (indexThread.joinable())
        indexThread.join(); // an index half written would be measured again anyway

    midiInputs.reset(); // its callbacks feed the engine's queues
    browserWindow.reset(); // while the console it hands the keys back to is still here
    stopBounce();
    backgroundBounces.clear(); // quitting anyway: an unfinished last-saved is dropped (the old one stays)
    releaseSession();

    if (background)
        return; // the emergency save and the settings are the live taw's

    safety::setEmergencySave (nullptr, nullptr);

    if (keycast.wasShown() || cam.wasShown())
        saveSettings(); // where its window was, for next time
}

// Stops the transport (keeping any take), saves (unless the close decided already), and lets
// go of the session.
void App::releaseSession (bool decided)
{
    if (session != nullptr)
    {
        if (recording || engine.isRolling())
        {
            stop();

            // Give the audio thread a moment to let go of the recorders so takes get saved.
            for (int i = 0; i < 50 && ! live.empty(); ++i)
            {
                juce::Thread::sleep (10);
                collectFinishedTakes();
            }
        }

        // Plugins: their state to disk, their windows closed. The instances themselves go with
        // the last graph that plays them.
        pluginQueue.clear();

        // Headless: saved, as it always was. Window closed on unsaved changes: kept in
        // unsaved\, offered on the next open.
        const bool keep = ! decided && (! interactive || hasUnsavedChanges());

        if (keep)
            savePluginStates();

        midiEditor.reset();
        audioEditor.reset();
        autoEditor.reset();
        hitEditor.reset();

        for (auto& in : hosted)
            if (in.slot != nullptr)
                in.slot->closeEditor();

        hosted.clear();
        heldNotes.clear();
        midiRecordTracks.clear();
        midiPassClips.clear();
        fillView = pluginPickerVisible = false;

        // The video window's place, for next time (not an edit).
        if (video != nullptr)
        {
            session->tree().setProperty (ids::videoWindow, video->windowState(), nullptr);
            video.reset();
        }

        videoFailed.clear();
        videoClosed = false;
        session->tree().removeListener (this);

        if (keep)
            persist();

        credits.watch ({}, {}, nullptr);
        session.reset();
        unsaved = savedThisVisit = false;
    }
}

void App::persist()
{
    if (session != nullptr)
    {
        if (! agentEditing)
            credits.flush (Credits::human()); // anything not credited yet is the person's
        interactive ? session->saveWork() : session->save();
    }
}

juce::File App::pluginStateFile (const juce::String& path, bool forWriting) const
{
    const auto work = session->workFolder().getChildFile (path);

    if (! interactive)
        return session->ownFolder().getChildFile (path);

    return forWriting || work.existsAsFile() ? work : session->ownFolder().getChildFile (path);
}

// A name for a new plugin's state, free in the session and in its unsaved changes.
juce::File App::newPluginStateFile (const juce::String& base) const
{
    const auto folder = session->ownFolder().getChildFile ("plugins");

    for (int i = 1;; ++i)
    {
        const auto name = base + (i > 1 ? "_" + juce::String (i) : juce::String()) + ".state";
        const auto rel = "plugins/" + name;

        if (! folder.getChildFile (name).exists() && ! session->workFolder().getChildFile (rel).exists())
            return folder.getChildFile (name);
    }
}

bool App::hasUnsavedChanges()
{
    if (session == nullptr)
        return false;

    if (unsaved)
        return true;

    // A tweak in a plugin's window doesn't touch the session: compare with what's saved.
    for (auto& in : hosted)
        if (in.touched && in.slot != nullptr)
        {
            const auto path = in.node[ids::pluginState].toString();
            juce::MemoryBlock saved;

            if (path.isNotEmpty())
                session->ownFolder().getChildFile (path).loadFileAsData (saved);

            if (in.slot->getState() != saved)
                return true;
        }

    return false;
}

// Everything to session.json and the plugins\ folder; the unsaved changes folder goes.
Result App::saveSession()
{
    if (session == nullptr)
        return Result::fail ("no session open");

    const auto work = session->workFolder();

    // Plugin states written while editing (a plugin removed, its window closed): theirs to keep,
    // undo can bring the plugin back from them.
    for (const auto& f : work.findChildFiles (juce::File::findFiles, true))
        if (f.getParentDirectory() != work)
        {
            const auto target = session->ownFolder().getChildFile (f.getRelativePathFrom (work));
            target.getParentDirectory().createDirectory();
            f.copyFileTo (target);
        }

    for (auto& in : hosted)
    {
        const auto path = in.node[ids::pluginState].toString();

        if (in.slot == nullptr || path.isEmpty())
            continue;

        auto state = in.slot->getState();
        const auto file = session->ownFolder().getChildFile (path);
        file.getParentDirectory().createDirectory();

        if (! file.replaceWithData (state.getData(), state.getSize()))
            return Result::fail ("couldn't write " + file.getFullPathName());

        in.savedState = std::move (state);
        in.touched = false;
    }

    if (! session->save())
        return Result::fail ("couldn't write " + session->file().getFileName());

    session->discardWork();
    unsaved = false;
    savedThisVisit = true;
    return Result::good ("saved " + session->location().getFullPathName());
}

// Why a folder can't be called this (on any of the systems taw runs on), or "" when it can.
static juce::String badFolderName (const juce::String& name)
{
    if (name.isEmpty() || name == "." || name == "..")
        return "a session needs a name";

    bool control = false;

    for (auto c : name)
        control = control || c < 32 || c == 0x7f;

    if (control || name.containsAnyOf ("\\/:*?\"<>|"))
        return name.quoted() + L" can't be a folder's name \x00b7 no \\ / : * ? \" < > |";

    if (name.endsWithChar ('.') || name.endsWithChar (' '))
        return name.quoted() + L" can't end in a dot or a space";

    const auto stem = name.upToFirstOccurrenceOf (".", false, false).trim().toUpperCase();
    const juce::StringArray reserved { "CON", "PRN", "AUX", "NUL" };

    if (reserved.contains (stem) || (stem.length() == 4 && (stem.startsWith ("COM") || stem.startsWith ("LPT")) && juce::CharacterFunctions::isDigit (stem[3])))
        return name.quoted() + " is a name Windows keeps for itself";

    return {};
}

Result App::saveSessionAs (const juce::String& arg)
{
    if (session == nullptr)
        return Result::fail ("no session open");

    const auto name = arg.trim().unquoted().trim();

    if (name.isEmpty())
        return Result::fail ("save as what? e.g. save as " + session->name() + " 2");

    if (recording)
        return Result::fail ("stop recording first (its takes are going into this session's audio\\)");

    if (bounce != nullptr || import != nullptr)
        return Result::fail (L"wait for the bounce or import to finish (esc cancels it)");

    if (opening != nullptr || closing != nullptr)
        return Result::fail ("wait for the session to finish opening or closing");

    if (copyJob != nullptr && ! copyJob->zip)
        return Result::fail (L"wait for the copy to finish (taw moves into it then)");

    // A new session file beside this one: a name, not a place. copy session makes a new folder.
    if (juce::File::isAbsolutePath (name) || name.containsAnyOf ("\\/"))
        return Result::fail (L"save as takes a name: a new session file beside this one, sharing its audio \x00b7 copy session "
                             + name + L" makes a new folder with copies of everything");

    if (const auto why = badFolderName (name); why.isNotEmpty())
        return Result::fail (why);

    const auto folder = session->folder();
    const auto from = session->location(), fromOwn = session->ownFolder();
    const auto to = Session::locationIn (folder, name);
    const auto toOwn = Session::ownFolderOf (to);
    const bool named = Session::isNamedFile (to);

    if (to == from || name.equalsIgnoreCase (session->name()))
        return Result::fail ("that's this session's name");

    if (Session::existsIn (to) || (named && toOwn.exists()))
        return Result::fail (name.quoted() + L" is a session here already \x00b7 pick another name");

    // What's credited so far goes into the history now, so the new file has all of it. The
    // credits look away while the name changes: that's not an edit.
    credits.flush (Credits::human());
    credits.watch ({}, {}, nullptr);

    auto failWith = [&] (const juce::String& why)
    {
        if (named)
        {
            toOwn.deleteRecursively();
            Session::fileOf (to).deleteFile();
        }

        credits.watch (session->tree(), session->ownFolder(), session->undo());
        return Result::fail (why);
    };

    // Its own things in its own folder: the plugin states (as saved, then those written while
    // editing, then the plugins as they are now), credits.txt and history.log. Its audio, cams
    // and samples are the folder's, shared: nothing big is copied.
    if (! toOwn.createDirectory())
        return failWith ("couldn't make " + toOwn.getFullPathName());

    if (const auto states = fromOwn.getChildFile ("plugins"); states.isDirectory() && ! states.copyDirectoryTo (toOwn.getChildFile ("plugins")))
        return failWith ("couldn't copy " + states.getFullPathName());

    // A state kept anywhere else in the own folder (by an older taw, say).
    std::function<void (const juce::ValueTree&)> copyStates = [&] (const juce::ValueTree& n)
    {
        if (const auto path = n[ids::pluginState].toString(); path.isNotEmpty() && ! juce::File::isAbsolutePath (path))
            if (const auto f = fromOwn.getChildFile (path); f.existsAsFile() && ! toOwn.getChildFile (path).exists())
            {
                toOwn.getChildFile (path).getParentDirectory().createDirectory();
                f.copyFileTo (toOwn.getChildFile (path));
            }

        for (const auto& c : n)
            copyStates (c);
    };
    copyStates (session->tree());

    for (const auto* n : { "credits.txt", "history.log" })
        if (const auto f = fromOwn.getChildFile (n); f.existsAsFile() && ! f.copyFileTo (toOwn.getChildFile (n)))
            return failWith ("couldn't copy " + f.getFullPathName());

    // Plugin states written while editing (a plugin removed, its window closed), over the saved ones.
    if (const auto work = session->workFolder(); interactive && work.isDirectory())
        for (const auto& f : work.findChildFiles (juce::File::findFiles, true))
            if (f.getParentDirectory() != work)
            {
                const auto target = toOwn.getChildFile (f.getRelativePathFrom (work));
                target.getParentDirectory().createDirectory();

                if (! f.copyFileTo (target))
                    return failWith ("couldn't copy " + f.getFullPathName());
            }

    // The plugins as they are now.
    std::vector<std::pair<size_t, juce::MemoryBlock>> states;

    for (size_t i = 0; i < hosted.size(); ++i)
    {
        const auto path = hosted[i].node[ids::pluginState].toString();

        if (hosted[i].slot == nullptr || path.isEmpty())
            continue;

        auto state = hosted[i].slot->getState();
        const auto file = toOwn.getChildFile (path);
        file.getParentDirectory().createDirectory();

        if (! file.replaceWithData (state.getData(), state.getSize()))
            return failWith ("couldn't write " + file.getFullPathName());

        states.emplace_back (i, std::move (state));
    }

    // The session moves to the new file: its name is the file's, its lock is in its folder now.
    const auto oldName = session->tree()[ids::name];
    const auto oldShown = session->name();
    auto rename = [&] (const juce::var& n)
    {
        session->tree().removeListener (this);
        session->tree().setProperty (ids::name, n, nullptr);
        session->tree().addListener (this);
    };

    rename (name);
    juce::String error;

    if (! session->moveTo (to, error))
    {
        rename (oldName);
        return failWith (error);
    }

    if (! session->save())
    {
        session->moveTo (from, error);
        rename (oldName);
        return failWith ("couldn't write " + Session::fileOf (to).getFullPathName());
    }

    // The original as it was last saved: the edits it was holding are the new file's now.
    Session::ownFolderOf (from).getChildFile ("unsaved").deleteRecursively();

    for (auto& [i, state] : states)
    {
        hosted[i].savedState = std::move (state);
        hosted[i].touched = false;
    }

    credits.watch (session->tree(), toOwn, session->undo());
    credits.note (Credits::human(), "saved as " + name + " (from " + oldShown + ", " + Session::fileOf (from).getFileName() + ")");
    unsaved = false;
    savedThisVisit = true; // closing bounces last-saved, under the new name

    if (! background)
    {
        rememberSession (to);
        safety::markRunning (to);
#if TAW_HUB
        hub::setClientName (session->name(), to.getFullPathName());
#endif
    }

    return Result::good ("saved as " + name + L" \x00b7 " + Session::fileOf (to).getFileName() + " beside " + oldShown
                         + L"'s, sharing its audio \x00b7 working in it now \x00b7 " + oldShown + " stays as it was last saved");
}

Result App::closeSession()
{
    if (session == nullptr)
        return Result::fail ("no session open");

    if (bounce != nullptr || import != nullptr)
        return Result::fail (L"wait for the bounce or import to finish (esc cancels it)");

    // On screen: in steps, with the closing box (plugins can take a while to save and unload).
    if (console.isOpen())
    {
        requestClose (false);
        return Result::good();
    }

    return finishClosing();
}

// Unsaved changes: ask first. Otherwise straight to closing.
void App::requestClose (bool thenQuit)
{
    if (bounce != nullptr || import != nullptr)
    {
        say (Result::fail (L"wait for the bounce or import to finish (esc cancels it)"));
        return;
    }

    if (hasUnsavedChanges())
        closePrompt = ClosePrompt { thenQuit };
    else
        startClosing (thenQuit, false);
}

bool App::handleClosePromptKey (const Key& k)
{
    if (! closePrompt.has_value())
        return false;

    const auto thenQuit = closePrompt->thenQuit;
    const auto c = k.code == Key::Char ? juce::CharacterFunctions::toLowerCase ((juce::juce_wchar) k.ch) : 0;

    if (k.code == Key::Enter || c == 's' || c == 'y')
    {
        closePrompt.reset();
        startClosing (thenQuit, true);
    }
    else if (c == 'o')
    {
        closePrompt.reset();
        startClosing (thenQuit, true, false); // save only: no last-saved this time
    }
    else if (c == 'd' || c == 'n')
    {
        closePrompt.reset();
        startClosing (thenQuit, false);
    }
    else if (k.code == Key::Escape || c == 'c')
    {
        closePrompt.reset();
        openAfterClose = juce::File(); // an imported set waiting to open: not now
        openAfterCloseNote.clear();
        say (Result::good ("still open"));
    }

    return true;
}

// Closing (close, or quitting): recording stopped and the engine silent at once, then each
// plugin's state saved and the plugin let go of, a few per frame, under the closing box.
// save: the changes kept, and <session>-last-saved.mp3 bounced from the session's own plugins once
// it's closed. Otherwise they're dropped (and it bounces only if it was saved this visit with
// nothing changed since, so the file is always what's saved).
void App::startClosing (bool thenQuit, bool save, bool bounceAsked)
{
    if (recording || engine.isRolling())
    {
        stop();

        // Give the audio thread a moment to let go of the recorders so takes get saved.
        for (int i = 0; i < 50 && ! live.empty(); ++i)
        {
            juce::Thread::sleep (10);
            collectFinishedTakes();
        }
    }

    const bool bounceIt = save ? bounceAsked : savedThisVisit && ! hasUnsavedChanges();

    // The video window's place, for next time (not an edit worth asking about).
    if (save && video != nullptr)
        session->tree().setProperty (ids::videoWindow, video->windowState(), nullptr);

    engine.setGraph (std::make_unique<Graph>()); // silence: nothing of the session plays on
    closing = std::make_unique<Closing>();
    closing->thenQuit = thenQuit;
    closing->save = save;
    closing->total = hosted.size() + 2; // and the session file, and letting its audio go
    closing->began = juce::Time::getMillisecondCounterHiRes();
    helpVisible = settingsVisible = pluginPickerVisible = busPickerVisible = sendFaderVisible = trackMenuVisible = false;
    ioCell = -1;
    showClosing (save ? "saving your changes" : "stopping"); // the box up before anything that takes a while

    if (save)
    {
        // States written while editing first; the plugins' current ones go over them below.
        const auto work = session->workFolder();

        for (const auto& f : work.findChildFiles (juce::File::findFiles, true))
            if (f.getParentDirectory() != work)
            {
                const auto target = session->ownFolder().getChildFile (f.getRelativePathFrom (work));
                target.getParentDirectory().createDirectory();
                f.copyFileTo (target);
            }
    }

    // <session>-last-saved.mp3, from bar 1 to the end plus a couple of seconds to ring out. The graph
    // takes the session's own plugins (they'd be unloaded now anyway), so nothing reloads.
    if (const auto end = session->contentEnd(); bounceIt && end > 0)
    {
        for (auto& in : hosted)
            if (in.slot != nullptr)
            {
                in.slot->closeEditor();
                in.slot->prepare (sampleRate(), 8192);
                in.slot->setNonRealtime (true);
            }

        handOffPlugins = true;
        closing->bounceGraph = buildGraph (true);
        handOffPlugins = false;
        closing->bounceEnd = end + (juce::int64) (2.0 * sampleRate());

        const auto rate = juce::roundToInt (sampleRate());
        const bool mp3 = rate == 32000 || rate == 44100 || rate == 48000;
        closing->bounceFile = session->folder().getChildFile (session->tree()[ids::bounceFolder].toString())
                                  .getChildFile (juce::File::createLegalFileName (session->name() + "-last-saved") + (mp3 ? ".mp3" : ".wav"));
    }
}

void App::showClosing (const juce::String& doing)
{
    closing->doing = doing;

    if (console.isOpen())
        ui.render (*this);
}

void App::stepClosing()
{
    // The plugins are unloaded here one at a time, each counted on the bar: so not until the
    // silent graph plays and the session's own is freed, or they'd all go at once with it, the
    // screen stuck meanwhile. (A device that isn't answering: on with it after a second.)
    if (! engine.graphIsLive() && juce::Time::getMillisecondCounterHiRes() - closing->began < 1000.0)
        return;

    collectFinishedTakes(); // frees the graph that played

    const auto until = juce::Time::getMillisecondCounterHiRes() + 40.0;

    while (! hosted.empty() && juce::Time::getMillisecondCounterHiRes() < until)
    {
        auto& in = hosted.back();
        closing->current = in.node[ids::pluginName].toString();
        showClosing ({}); // named before it's saved and unloaded: a big one takes a moment

        if (const auto path = in.node[ids::pluginState].toString(); closing->save && in.slot != nullptr && path.isNotEmpty())
        {
            const auto state = in.slot->getState();
            const auto file = session->ownFolder().getChildFile (path);
            file.getParentDirectory().createDirectory();
            file.replaceWithData (state.getData(), state.getSize());
        }

        if (in.slot != nullptr)
            in.slot->closeEditor();

        hosted.pop_back(); // the plugin goes once the silent graph has replaced the old one
        ++closing->done;
    }

    if (! hosted.empty())
        return;

    const bool thenQuit = closing->thenQuit;
    showClosing (closing->save ? "writing the session" : "dropping the changes");

    if (closing->save && ! session->save())
    {
        say (Result::fail (L"couldn't write " + session->file().getFileName() + L" \x00b7 your changes are kept in " + session->workFolder().getFullPathName()));
        closing->save = false;
        session->saveWork();
    }
    else
    {
        session->discardWork(); // saved, or the changes dropped
    }

    const auto saved = closing->save;

    // The last frame until the session's audio is let go and the session screen is up.
    ++closing->done;
    showClosing ("letting its audio go");

    // Off it goes in the background; the session screen comes up meanwhile.
    if (closing->bounceGraph != nullptr)
    {
        // A save-and-close of this session still bouncing: the newer one wins.
        for (auto& b : backgroundBounces)
            if (b->file() == closing->bounceFile)
                b->cancel();

        auto b = std::make_unique<Bounce> (std::move (closing->bounceGraph), juce::Range<juce::int64> (0, closing->bounceEnd), sampleRate(),
                                           closing->bounceFile.hasFileExtension ("mp3") ? Bounce::Format::mp3 : Bounce::Format::wav,
                                           closing->bounceFile);
        b->start();
        backgroundBounces.push_back (std::move (b));
        backgroundBounceNames.push_back (session->name());
        backgroundBounceSessions.push_back (session->location());
    }

    closing.reset();

    // Quitting waits for the bounce, on the session screen (any key stays in taw).
    if (thenQuit && ! backgroundBounces.empty())
        quitAfterBounces = true;
    else if (thenQuit)
    {
        releaseSession (true);
        quitRequested = true;
        return;
    }

    say (finishClosing (saved));
}

Result App::finishClosing (std::optional<bool> saved)
{
    const auto name = session->name();
    const bool bouncing = saved.has_value() && ! backgroundBounces.empty() && backgroundBounceNames.back() == name;

    // Opened by folder, the start screen still lists the sessions next to this one.
    if (newSessionParent == juce::File())
        newSessionParent = session->folder().getParentDirectory();

    releaseSession (saved.has_value());
    engine.setGraph (std::make_unique<Graph>()); // silence: nothing of the old session plays on

    clips.clear();
    clipboard = {};
    clearSelection();
    commandLine.clear();
    helpVisible = settingsVisible = false;
    newSessionName.clear();
    pendingTemplate.clear();
    safety::markRunning ({});
#if TAW_HUB
    hub::setClientName ("taw"); // no session: the hub gives it no routes
#endif

    // Closed to open another (an imported Live set).
    if (const auto next = std::exchange (openAfterClose, juce::File{}); next != juce::File())
    {
        startOpening (next);
        return Result::good (std::exchange (openAfterCloseNote, juce::String{}));
    }

    proceedToSession(); // no session, so: the recent sessions and templates

    if (! saved.has_value())
        return Result::good ("closed " + name + " (saved)");

    return Result::good ("closed " + name + (*saved ? juce::String (" (saved)") : juce::String (L" \x00b7 changes not saved"))
                         + (bouncing ? juce::String (L" \x00b7 bouncing last-saved in the background") : juce::String()));
}

int App::run()
{
    if (! console.open())
    {
#if JUCE_WINDOWS
        std::fputs ("taw needs an interactive console (cmd, Windows Terminal).\n", stderr);
#else
        std::fputs ("taw needs an interactive terminal (Terminal, iTerm2).\n", stderr);
#endif
        return 1;
    }

    timing::mark ("console open");
    interactive = true;
    startupDevice();
    startAgents(); // agents can reach the session once one is open

    // MIDI controllers, all of them, for armed instrument tracks. Only the interactive app opens
    // them (Windows MIDI inputs can't be shared).
    {
        timing::Scope t ("MIDI inputs opened");
        midiInputs = std::make_unique<MidiInputs> (engine.midiInputQueues(), midiOff);
    }

    auto last = juce::Time::getMillisecondCounterHiRes();
    bool firstFrame = true;
    bool openingShown = false; // the first frame of the session once an open finishes

    // Closing the window (or Ctrl+Break) quits like q does: recording stops and takes are kept.
    safety::startHangWatch(); // a frame that never ends leaves a line in timing.log and a dump of where

    while (! quitRequested && ! safety::closeRequested())
    {
        safety::doing ("the keys");
        {
            const auto polledAt = juce::Time::getMillisecondCounterHiRes();
            const auto keys = console.poll();
            takeKeys (keys, polledAt - std::exchange (lastPollAt, polledAt));
        }

        // Keys the MIDI editor passed on (space, ctrl+z, ...).
        for (const auto& k : std::exchange (deferredKeys, {}))
            handleKey (k);

        // Keys mode: notes end when their keys come up; it ends with the session.
        if (liveKeys.on() && session == nullptr)
            liveKeys.setOn (false);

        liveKeys.poll (juce::Time::getMillisecondCounterHiRes());

        safety::doing ("takes, recorded MIDI, controllers");
        collectFinishedTakes();
        drainLiveOverviews();
        drainRecordedMidi();
        pollLoopPasses(); // loop recording: a finished pass's MIDI and hits to a playlist
        pollControls(); // controllers mapped to automation
        safety::doing ("plugin windows and their messages");
        { timing::Scope t ("slow: plugin messages", 150.0); pollPlugins(); }
        safety::doing ("bounces, agents, imports, the phone, the library");
        pollBounce();
        pollAnalysis();
        pollBackgroundBounces();
        pollCopySession();
        pollAgents(); // before pollImport: an agent's import finishes inside its guard

        // The machine's load, for the stats panel: once a second is plenty.
        if (const auto now = juce::Time::getMillisecondCounterHiRes(); statsVisible && now - systemSampledAt > 1000.0)
        {
            system.sample();
            systemSampledAt = now;
        }
        pollImport();
        pollPhone(); // after pollImport: what the phone sent goes in when no import is under way
        { timing::Scope t ("slow: library", 150.0); pollIndexing(); }

        safety::doing ("opening or closing a session, or between two plugins loading");

        if (opening != nullptr)
        {
            stepOpening();
            openingShown = opening == nullptr;
        }

        if (opening == nullptr && closing == nullptr && ! firstFrame) // the screen first, then plugins
            loadNextPlugin();

        if (closing != nullptr)
        {
            stepClosing();

            if (closing == nullptr && quitRequested)
                break;
        }

        if (treeDirty && session != nullptr && opening == nullptr && closing == nullptr)
        {
            credits.flush (Credits::human()); // what a person just did is theirs (an agent's call credited its own)
            treeDirty = false;

            // Undo can remove tracks out from under the focus or a selection.
            focused = juce::jlimit (0, session->numTracks(), focused);
            if (trackAnchor >= session->numTracks())
                trackAnchor = -1;

            safety::doing ("rebuilding the playback graph and writing the unsaved changes");
            timing::Scope t ("slow: rebuild and save", 150.0);
            rebuildGraph();
            persist();
        }

        safety::doing ("video, keycast, cam, the hub, meters");

        syncVideo();
        watchVideo();
        syncKeycast();
        syncCam();
        credits.tick();

        if (mode == Mode::Hub)
            refreshHub (false); // the sessions coming and going, their late blocks

        if (engine.isRolling())
        {
            if (juce::Time::getMillisecondCounterHiRes() - cursorMovedAt > 3000.0)
                keepInView (heardPlayhead());
        }

        const auto now = juce::Time::getMillisecondCounterHiRes();
        updateMeters ((now - last) / 1000.0);
        last = now;

        {
            safety::doing ("drawing the screen");
            timing::Scope t ("slow: drawing", 150.0);
            ui.render (*this);
        }

        if (std::exchange (firstFrame, false))
            timing::mark ("first screen drawn");

        if (std::exchange (openingShown, false))
            timing::mark ("session on screen");

        // Pumps JUCE's message queue (device notifications, driver panels) between frames.
        {
            safety::doing ("the message pump (what plugins and the audio driver post to this thread)" + (loadedLast.isNotEmpty() ? ", after loading " + loadedLast : juce::String()));
            const auto before = juce::Time::getMillisecondCounterHiRes();
            timing::Scope t ("slow: device messages", 150.0);
            juce::MessageManager::getInstance()->runDispatchLoopUntil (15);
            const auto after = juce::Time::getMillisecondCounterHiRes();

            // The driver's restart after a rate change came and went (or never came): done.
            if (deviceSettleUntil > 0.0 && (after - before > 1000.0 || after > deviceSettleUntil))
            {
                deviceSettleUntil = 0.0;
                doneWaiting();
            }
        }
    }

    safety::stopHangWatch();
    return 0;
}

//==============================================================================
// Startup: device first (the session needs its sample rate), then the session.

void App::startupDevice()
{
    auto& dm = engine.devices();
    std::unique_ptr<juce::XmlElement> saved;

#if TAW_HUB
    // The hub, next to the system's own types (made first: JUCE only makes them if there are none).
    dm.getAvailableDeviceTypes();
    dm.addAudioDeviceType (hub::makeDeviceType());
#endif

    if (deviceStateFile().existsAsFile())
        saved = juce::parseXML (deviceStateFile());

    timing::mark ("audio device opening");

    // Drivers can take seconds to open (more if the hardware has to change rate): say so first.
    if (saved != nullptr)
        showWaiting ("OPENING", saved->getStringAttribute ("audioOutputDeviceName", "the audio device"),
                     L"the audio device \x00b7 some drivers take a few seconds");

    const auto error = dm.initialise (AudioEngine::maxInputs, 2, saved.get(), false);
    doneWaiting();
    timing::mark ("audio device open: " + (dm.getCurrentAudioDevice() != nullptr ? dm.getCurrentAudioDevice()->getName() : juce::String ("none")));

    if (saved == nullptr || error.isNotEmpty() || dm.getCurrentAudioDevice() == nullptr)
    {
        if (saved != nullptr)
            say (Result::fail ("couldn't open the saved audio device" + (error.isNotEmpty() ? ": " + error : juce::String())));

        openDevicePicker();
        return;
    }

    if (const auto headset = headsetWarning(); headset.isNotEmpty())
        say (Result::fail (headset));

    proceedToSession();
}

void App::proceedToSession()
{
    mode = Mode::Main;

    if (session != nullptr)
    {
        { timing::Scope t ("sample rate matched"); matchDeviceSampleRate(); }
        { timing::Scope t ("playback graph built"); rebuildGraph(); }

        if (std::exchange (phoneAtStart, false))
            say (phoneCommand ("on"));

        return;
    }

    timing::Scope t ("session list read");
    templates = loadTemplates();

    if (pendingTemplate.isNotEmpty())
    {
        for (const auto& tmpl : templates)
            if (tmpl.name.equalsIgnoreCase (pendingTemplate))
            {
                say (createSession (tmpl));

                if (session != nullptr && std::exchange (phoneAtStart, false))
                    say (phoneCommand ("on"));

                return;
            }

        say (Result::fail ("no template called " + pendingTemplate));
    }

    // taw --phone: a new session with the phone link on.
    if (std::exchange (phoneAtStart, false))
    {
        say (startPhoneSession());

        if (session != nullptr)
            return;
    }

    // One list: recent sessions first (the newest is selected, so Enter reopens it), then
    // templates for a new session.
    recent = loadRecentSessions();

    // Sessions sitting in the launch folder count too, even if never opened from this machine:
    // every session file in each folder (save as puts several in one), and zips of sessions.
    for (const auto& dir : newSessionParent.findChildFiles (juce::File::findDirectories, false))
        for (const auto& where : Session::allIn (dir))
            if (std::find (recent.begin(), recent.end(), where) == recent.end())
                recent.push_back (where);

    for (const auto& zip : newSessionParent.findChildFiles (juce::File::findFiles, false, "*.zip"))
        if (isSessionZip (zip))
            recent.push_back (zip);

    std::stable_sort (recent.begin(), recent.end(), [] (const auto& a, const auto& b) { return Session::savedAt (a) > Session::savedAt (b); });

    if (recent.size() > 12)
        recent.resize (12);

    recentSummaries.clear();

    for (const auto& dir : recent)
        recentSummaries.push_back (Session::summarise (dir));

    sessionIndex = 0;
    templateIndex = defaultTemplateRow();
    pickArea = recent.empty() ? PickArea::templates : PickArea::sessions; // enter reopens the newest
    mode = Mode::TemplatePicker;
    loadRecentBounces();

    if (std::exchange (openHubFirst, false)) // taw hub
        openHubPage();

    if (const auto zip = std::exchange (zipToOpen, juce::File()); zip != juce::File()) // taw x.zip
        say (openSessionZip (zip));
}

int App::defaultTemplateRow() const
{
    for (int i = 0; i < (int) templates.size(); ++i)
        if (templates[(size_t) i].name == "1mic")
            return i;

    return 0;
}

juce::String App::datedName (const juce::String& name)
{
    const auto last = name.fromLastOccurrenceOf (" ", false, false);
    const bool dated = last.length() == 8 && last[2] == '.' && last[5] == '.'
                       && last.removeCharacters (".").containsOnly ("0123456789");

    return dated ? name : name + juce::Time::getCurrentTime().formatted (" %m.%d.%y");
}

Result App::createSession (const Template& t)
{
    const auto folderFor = [this] (const juce::String& name) { return newSessionParent.getChildFile (juce::File::createLegalFileName (name.trim())); };

    // A path typed or pasted for the name: a session's zip, or a session (its folder or file), opens.
    if (const auto typed = newSessionName.trim().unquoted(); juce::File::isAbsolutePath (typed))
    {
        const juce::File f (typed);

        if (f.hasFileExtension ("zip") && f.existsAsFile())
        {
            newSessionName.clear();
            return openSessionZip (f);
        }

        if (Session::existsIn (f))
        {
            newSessionName.clear();
            startOpening (Session::locate (f));
            return Result::good();
        }
    }

    if (newSessionName.trim().isEmpty())
        newSessionName = dateSessionNames ? juce::String ("session") : "session-" + juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M");

    // A name you typed that's already a session opens it; a new one gets today's date (setting).
    if (dateSessionNames && ! Session::existsIn (folderFor (newSessionName)))
    {
        const auto base = datedName (newSessionName.trim());
        newSessionName = base;

        for (int n = 2; folderFor (newSessionName).exists(); ++n) // a second "session" today: never open or reuse it
            newSessionName = base + " " + juce::String (n);
    }

    const auto dir = folderFor (newSessionName);
    juce::String error;
    std::unique_ptr<Session> s;

    if (Session::existsIn (dir) && backgroundBusy (dir))
        return Result::fail (L"an agent is mid-edit in " + dir.getFileName() + L" \x00b7 try again in a moment");

    if (Session::existsIn (dir))
        s = loadSession (dir, error);
    else
        s = Session::create (dir, t.tree, newRate, error); // the device follows when it opens

    if (s == nullptr)
        return Result::fail (error);

    attachSession (std::move (s));
    mode = Mode::Main;
    matchDeviceSampleRate();
    rebuildGraph();
    return Result::good ("session " + session->name() + L" \x00b7 " + juce::String (session->numTracks()) + L" tracks \x00b7 "
                         + dir.getFullPathName());
}

void App::attachSession (std::unique_ptr<Session> s)
{
    session = std::move (s);
    credits.watch (session->tree(), session->ownFolder(), session->undo()); // before we listen: marking what's old isn't a change
    session->tree().addListener (this);
    session->applyPluginChange = [this] (const PluginChange& c, bool forward) { applyPluginChange (c, forward); };

    // A background copy isn't open as far as the user, the crash report or the hub know.
    if (! background)
    {
        rememberSession (session->location());
        safety::markRunning (session->location());
#if TAW_HUB
        hub::setClientName (session->name(), session->location().getFullPathName()); // who this taw is to the hub
#endif

        // An agent asked for a new tempo while it was closed: the box asks now.
        for (auto it = pendingTempo.begin(); it != pendingTempo.end(); ++it)
            if (it->folder == session->location())
            {
                if (! juce::approximatelyEqual (it->ask.to, session->bpm())) // not there already
                    tempoAsk = it->ask;

                pendingTempo.erase (it);
                break;
            }
    }

    focused = 0;
    topLane = TopLane::none;
    selectedMarker = {};
    cursor = playStart = viewStart = 0;
    stopBounce(); // the session screen's player
    unsaved = session->recovered; // changes left from last time, not saved yet
    savedThisVisit = false;
    closePrompt.reset();

    if (session->loadNote.isNotEmpty())
        say (Result::fail (session->loadNote));

    recoverTakes();
}

void App::matchDeviceSampleRate()
{
    auto* device = engine.devices().getCurrentAudioDevice();

    if (device == nullptr || session == nullptr || juce::exactlyEqual (device->getCurrentSampleRate(), session->sampleRate()))
        return;

    // Changing rate can take the driver several seconds (and the interface's MIDI ports wait
    // with it): a box says what's going on, and stays up while the driver settles.
    const auto from = device->getCurrentSampleRate();
    showWaiting ("SWITCHING", device->getName() + " to " + kHz (session->sampleRate()),
                 "this session is " + kHz (session->sampleRate()) + ", the device was at " + kHz (from)
                     + L" \x00b7 the driver takes a few seconds");

    auto setup = engine.devices().getAudioDeviceSetup();
    setup.sampleRate = session->sampleRate();
    engine.devices().setAudioDeviceSetup (setup, true);
    deviceSettleUntil = juce::Time::getMillisecondCounterHiRes() + 4000.0;

    // Remembered at the new rate: the next start opens the hardware as it is, without a change.
    if (auto xml = engine.devices().createStateXml())
        xml->writeTo (deviceStateFile());

    if (const auto headset = headsetWarning(); headset.isNotEmpty())
        say (Result::fail (headset));
    else if (device = engine.devices().getCurrentAudioDevice(); device != nullptr && ! juce::exactlyEqual (device->getCurrentSampleRate(), session->sampleRate()))
        say (Result::fail ("device runs at " + juce::String (device->getCurrentSampleRate()) + " Hz but the session is "
                           + juce::String (session->sampleRate()) + L" Hz \x2014 playback will be off-speed"));
}

juce::String App::headsetWarning()
{
    auto* device = engine.devices().getCurrentAudioDevice();
    const auto setup = engine.devices().getAudioDeviceSetup();

    if (device == nullptr || device->getCurrentSampleRate() >= 44100.0 || setup.inputDeviceName != setup.outputDeviceName)
        return {};

    return setup.outputDeviceName + " is at " + kHz (device->getCurrentSampleRate())
           + L" with its own mic open (a Bluetooth headset does that) \x00b7 instruments may be silent \x00b7 dev, \x2190\x2192 another input";
}

//==============================================================================
// Devices

void App::openDevicePicker()
{
    auto& dm = engine.devices();
    deviceChoices.clear();
    pickIndex = 0;

    const auto* current = dm.getCurrentAudioDevice();
    const auto currentInput = dm.getAudioDeviceSetup().inputDeviceName;

    // taw's driver's app devices ("taw 1" to "taw 4") are for other apps, the system and
    // sessions to reach the hub through, never a session's own device: they aren't offered.
    const auto withoutAppDevices = [] (juce::StringArray names)
    {
        for (int i = names.size(); --i >= 0;)
            if (names[i].length() == 5 && names[i].startsWith ("taw ") && juce::CharacterFunctions::isDigit (names[i][4]))
                names.remove (i);

        return names;
    };

    for (auto* type : dm.getAvailableDeviceTypes())
    {
        type->scanForDevices();
        const auto outputs = withoutAppDevices (type->getDeviceNames (false));
        const auto inputs = withoutAppDevices (type->getDeviceNames (true));
        const auto defaultInput = inputs[juce::jmax (0, type->getDefaultDeviceIndex (true))];

        // Where outputs and inputs are separate devices (CoreAudio), ←→ picks the input: a
        // Bluetooth headset's own mic drops it to 16 kHz, so it's worth another one.
        juce::StringArray choosable;

        if (type->hasSeparateInputsAndOutputs())
        {
            choosable = inputs;
            choosable.add ({}); // none
        }

        for (const auto& o : outputs)
        {
            auto in = inputs.contains (o) ? o : defaultInput;

            if (current != nullptr && current->getTypeName() == type->getTypeName() && current->getName() == o)
            {
                pickIndex = (int) deviceChoices.size();

                if (choosable.contains (currentInput))
                    in = currentInput; // as it is now
            }

            deviceChoices.push_back ({ type->getTypeName(), o, in, choosable });
        }
    }

    // The hub first, then ASIO: it's what a dedicated interface should be using. (macOS has only CoreAudio.)
    std::stable_partition (deviceChoices.begin(), deviceChoices.end(), [] (const auto& c) { return c.type == "ASIO"; });
    std::stable_partition (deviceChoices.begin(), deviceChoices.end(), [] (const auto& c) { return c.type == "taw hub"; });

    if (current != nullptr)
        for (int i = 0; i < (int) deviceChoices.size(); ++i)
            if (deviceChoices[(size_t) i].type == current->getTypeName() && deviceChoices[(size_t) i].output == current->getName())
                pickIndex = i;

    mode = Mode::DevicePicker;
}

Result App::chooseDevice (const DeviceChoice& c)
{
    if (recording || engine.isRolling())
        stop();

    auto& dm = engine.devices();
    dm.setCurrentAudioDeviceType (c.type, true);

    auto setup = dm.getAudioDeviceSetup();
    setup.outputDeviceName = c.output;
    setup.inputDeviceName = c.input;
    setup.useDefaultInputChannels = true;
    setup.useDefaultOutputChannels = true;
    setup.sampleRate = session != nullptr ? session->sampleRate() : 0.0;

    auto error = dm.setAudioDeviceSetup (setup, true);

    if (error.isNotEmpty() && setup.sampleRate > 0)
    {
        setup.sampleRate = 0; // fall back to whatever the device wants
        error = dm.setAudioDeviceSetup (setup, true);
    }

    auto* device = dm.getCurrentAudioDevice();

    if (error.isNotEmpty() || device == nullptr)
        return Result::fail ("couldn't open " + c.output + (error.isNotEmpty() ? ": " + error : juce::String()));

    // Open every input so all of them can be metered and recorded; outputs 1-2 are the mix.
    setup = dm.getAudioDeviceSetup();
    setup.useDefaultInputChannels = false;
    setup.useDefaultOutputChannels = false;
    setup.inputChannels.clear();
    setup.inputChannels.setRange (0, juce::jmin (AudioEngine::maxInputs, device->getInputChannelNames().size()), true);
    setup.outputChannels.clear();
    setup.outputChannels.setRange (0, juce::jmin (2, device->getOutputChannelNames().size()), true);
    error = dm.setAudioDeviceSetup (setup, true);

    if (error.isNotEmpty())
        return Result::fail (error);

    if (auto xml = dm.createStateXml())
        xml->writeTo (deviceStateFile());

    device = dm.getCurrentAudioDevice();

    // Opened, but say so and stay in the picker: ←→ there gives it another input.
    if (const auto headset = headsetWarning(); headset.isNotEmpty())
        return Result::fail (headset);

    return Result::good (c.output + L" \x00b7 " + juce::String (device->getActiveInputChannels().countNumberOfSetBits()) + " in / "
                         + juce::String (device->getActiveOutputChannels().countNumberOfSetBits()) + L" out \x00b7 "
                         + juce::String (device->getCurrentSampleRate() / 1000.0, 1) + L" kHz \x00b7 "
                         + juce::String (device->getCurrentBufferSizeSamples()) + " samples");
}

Result App::showControlPanel()
{
    auto* device = engine.devices().getCurrentAudioDevice();

    if (device == nullptr)
        return Result::fail (L"no audio device \x2014 type dev");

#if JUCE_MAC
    // CoreAudio devices have no driver panel; their settings live in Audio MIDI Setup.
    if (! device->hasControlPanel())
    {
        juce::ChildProcess open;
        return open.start (juce::StringArray { "open", "-a", "Audio MIDI Setup" }, 0)
                   ? Result::good ("opened Audio MIDI Setup")
                   : Result::fail ("couldn't open Audio MIDI Setup");
    }
#endif

    if (! device->hasControlPanel())
        return Result::fail (device->getTypeName() + " has no driver panel");

    // Buffer size / clock source may change underneath us; JUCE reopens the device.
    if (device->showControlPanel())
        engine.devices().restartLastAudioDevice();

    return Result::good ("driver panel closed");
}

juce::Array<int> App::bufferSizes()
{
    auto* device = engine.devices().getCurrentAudioDevice();
    return device != nullptr ? device->getAvailableBufferSizes() : juce::Array<int>();
}

juce::String App::bufferText() const
{
    auto* device = engine.devices().getCurrentAudioDevice(); // its getters aren't const

    if (device == nullptr)
        return "no audio device";

    const int samples = device->getCurrentBufferSizeSamples();
    return juce::String (samples) + " samples (" + juce::String (samples * 1000.0 / juce::jmax (1.0, device->getCurrentSampleRate()), 1) + " ms)"
           + (device->getAvailableBufferSizes().size() <= 1 ? "  (fixed by " + device->getName() + ")" : juce::String());
}

// buffer (what it is, and what the driver offers) | buffer 128
Result App::setBufferSize (const juce::String& argIn)
{
    auto& dm = engine.devices();
    auto* device = dm.getCurrentAudioDevice();

    if (device == nullptr)
        return Result::fail (L"no audio device \x2014 type dev");

    const auto ms = [] (int samples, double rate) { return juce::String (samples * 1000.0 / juce::jmax (1.0, rate), 1) + " ms"; };
    const auto sizes = device->getAvailableBufferSizes();
    const auto arg = argIn.trim();

    if (arg.isEmpty())
    {
        juce::StringArray offered;

        for (const auto size : sizes)
            offered.add (juce::String (size));

        const int now = device->getCurrentBufferSizeSamples();
        return Result::good ("buffer " + juce::String (now) + " samples (" + ms (now, device->getCurrentSampleRate()) + L") \x00b7 "
                             + device->getName() + " offers " + offered.joinIntoString (" ") + L" \x00b7 buffer 128 sets it");
    }

    if (! arg.containsOnly ("0123456789"))
        return Result::fail ("buffer [128]");

    // A driver with one size sets it itself: a virtual device (Voicemeeter) follows the hardware
    // behind it, and some interfaces only change it from their own panel.
    if (sizes.size() <= 1 && arg.getIntValue() != device->getCurrentBufferSizeSamples())
        return Result::fail (device->getName() + " only offers " + juce::String (device->getCurrentBufferSizeSamples())
                             + L" samples \x00b7 its buffer is set outside taw: " + (device->hasControlPanel() ? "panel, or the app that owns it" : "in the app that owns it"));

    if (recording || engine.isRolling())
        return Result::fail ("stop playback before changing the buffer size");

    // The nearest size the driver offers: 100 becomes 96 or 128, whichever it has.
    int wanted = arg.getIntValue();

    if (! sizes.isEmpty())
    {
        int nearest = sizes[0];

        for (const auto size : sizes)
            if (std::abs (size - wanted) < std::abs (nearest - wanted))
                nearest = size;

        wanted = nearest;
    }

    const int before = device->getCurrentBufferSizeSamples();

    if (wanted == before)
        return Result::good ("buffer is " + juce::String (before) + " samples (" + ms (before, device->getCurrentSampleRate()) + ")");

    auto setup = dm.getAudioDeviceSetup();
    setup.bufferSize = wanted;
    const auto error = dm.setAudioDeviceSetup (setup, true);
    device = dm.getCurrentAudioDevice();

    if (error.isNotEmpty() || device == nullptr)
        return Result::fail ("couldn't set the buffer to " + juce::String (wanted) + (error.isNotEmpty() ? ": " + error : juce::String()));

    // Remembered with the device, for every session.
    if (auto xml = dm.createStateXml())
        xml->writeTo (deviceStateFile());

    const int now = device->getCurrentBufferSizeSamples();

    // Some ASIO drivers keep the size set in their own panel whatever the host asks for.
    if (now != wanted)
        return Result::fail (device->getName() + " stayed at " + juce::String (now) + L" samples \x00b7 its driver sets the buffer itself: panel");

    return Result::good ("buffer " + juce::String (now) + " samples (" + ms (now, device->getCurrentSampleRate()) + ")");
}

//==============================================================================
// Transport and recording

Result App::play()
{
    if (engine.devices().getCurrentAudioDevice() == nullptr)
        return Result::fail (L"no audio device \x2014 type dev");

    if (engine.isRolling())
        return Result::good();

    // With the loop on, play always starts at the loop; the cursor stays where you left it.
    playStart = cursor;
    cursorMovedWhileRolling = false;
    const auto from = loopActive() ? (juce::int64) session->tree()[ids::loopStart] : cursor;
    playFrom = from;
    engine.play (from, countInSamples (from, false));
    return Result::good();
}

// The count-in before the transport moves: the session's clicks on the beats just before
// from, so they lead in on the grid even from mid-beat. Recording counts in unless it's off;
// plain playback only with "count always".
juce::int64 App::countInSamples (juce::int64 from, bool forRecording) const
{
    const auto& s = session->tree();
    const int clicks = juce::jlimit (0, 16, (int) s[ids::countIn]);

    if (clicks == 0 || (! forRecording && s[ids::countInWhen].toString() != "always"))
        return 0;

    const auto spb = session->samplesPerBeat();
    const auto firstBeat = std::ceil ((double) from / spb - 1e-9) - clicks;
    return from - (juce::int64) std::llround (firstBeat * spb);
}

juce::String App::countInStatus() const
{
    const auto& s = session->tree();
    const int clicks = s[ids::countIn];
    return clicks <= 0 ? juce::String ("count-in off")
                       : "count-in " + juce::String (clicks) + (clicks == 1 ? " click" : " clicks")
                             + (s[ids::countInWhen].toString() == "always" ? " (recording and playback)" : " (recording)");
}

bool App::loopActive() const
{
    if (session == nullptr || ! (bool) session->tree()[ids::loop])
        return false;

    return (juce::int64) session->tree()[ids::loopEnd] > (juce::int64) session->tree()[ids::loopStart];
}

// Enter on an empty line: back to where play started. Stopped and already there, back to the
// session start. While rolling it keeps playing from there.
Result App::returnPlayhead()
{
    if (session == nullptr)
        return Result::good();

    if (recording)
        return Result::fail ("can't move while recording");

    if (engine.isRolling())
    {
        engine.seek (loopActive() ? (juce::int64) session->tree()[ids::loopStart] : playStart);
        return Result::good();
    }

    moveTo (cursor != playStart ? playStart : 0, false);
    return Result::good();
}

Result App::stop()
{
    const bool wasRecording = recording;

    if (recording)
        stopRecorders();

    releaseTouches(); // what a controller wrote this pass goes into its lanes
    engine.stop();
    // Back to where play started, unless you moved the cursor during playback.
    setCursor (cursorMovedWhileRolling ? cursor : playStart);
    cursorMovedWhileRolling = false;

    // Blocks taw rendered too slowly this pass: each was a dropout (a click). None while you
    // heard clicks means they came from further down the chain (the driver, Voicemeeter).
    const auto passes = std::exchange (loopNote, {});

    if (const auto late = engine.lateBlockCount(); late > 0)
        return Result::fail ((wasRecording ? juce::String (L"stopped \x00b7 saving take \x00b7 ") : juce::String ("stopped "))
                             + juce::String (late) + (late == 1 ? " dropout" : " dropouts") + L" \x2014 taw's audio ran late (worst block "
                             + juce::String (juce::roundToInt (engine.worstBlockLoad() * 100.0f))
                             + L"% of its time) \x00b7 a bigger buffer in dev, or fewer plugins, helps");

    return Result::good (wasRecording ? juce::String (L"stopped \x00b7 saving take") + (passes.isNotEmpty() ? L" \x00b7 " + passes : juce::String())
                                      : juce::String());
}

// Ctrl+Space / "rec": record the armed tracks. With tracks given ("1 rec", for scripts and
// agents), arm exactly those first. While playing, this punches in.
Result App::record (const std::vector<int>& tracks)
{
    if (session == nullptr)
        return Result::fail ("no session");

    // Ctrl+space again while recording punches out (and keeps playing).
    if (recording)
        return engine.isRolling() ? punch() : Result::fail ("already recording");

    if (engine.devices().getCurrentAudioDevice() == nullptr)
        return Result::fail (L"no audio device \x2014 type dev");

    if (! tracks.empty())
        for (int i = 0; i < session->numTracks(); ++i)
            session->track (i).setProperty (ids::armed, std::find (tracks.begin(), tracks.end(), i) != tracks.end(), um());

    std::vector<int> armed;

    for (int i = 0; i < session->numTracks(); ++i)
        if ((bool) session->track (i)[ids::armed])
            armed.push_back (i);

    if (armed.empty())
        return Result::fail (L"nothing armed \x2014 shift+R arms the track, then ctrl+space records");

    if (engine.isRolling())
        return punch();

    if (auto r = startRecorders (armed); ! r.ok)
        return r;

    // With the loop on it records from the loop's start, a take each pass (as play starts there).
    const auto from = loopActive() ? (juce::int64) session->tree()[ids::loopStart] : cursor;
    const auto countIn = countInSamples (from, true);

    if (! engine.isRolling())
    {
        playStart = cursor;
        playFrom = from;
        engine.play (from, countIn);
    }

    juce::StringArray names;

    for (auto i : armed)
        names.add (trackLabel (i));

    return Result::good ((countIn > 0 ? "counting in, then recording " : "recording ") + names.joinIntoString (","));
}

Result App::punch()
{
    if (recording)
    {
        stopRecorders();
        const auto passes = std::exchange (loopNote, {});
        return Result::good (L"punched out \x00b7 still playing \x00b7 ctrl+space punches in again" + (passes.isNotEmpty() ? L" \x00b7 " + passes : juce::String()));
    }

    std::vector<int> armed;

    for (int i = 0; i < session->numTracks(); ++i)
        if ((bool) session->track (i)[ids::armed])
            armed.push_back (i);

    if (armed.empty())
        return Result::fail ("nothing armed to punch into");

    auto r = startRecorders (armed);
    return r.ok ? Result::good ("punched in") : r;
}

Result App::startRecorders (const std::vector<int>& armedTracks)
{
    const auto numInputs = engine.numInputChannels();

    // Armed sample tracks record what you play on the pad key (playPads), armed instrument
    // tracks what you play on the controller (drainRecordedMidi); only audio tracks get files.
    std::vector<int> tracks;

    for (auto i : armedTracks)
        if (Session::isAudioTrack (session->track (i)))
            tracks.push_back (i);

    for (auto i : tracks)
    {
        const int input = session->track (i)[ids::input];
        const int last = input + (trackIsStereo (session->track (i)) ? 1 : 0); // a stereo track records a pair

        if (input < 1 || last > numInputs)
            return Result::fail ("track " + trackLabel (i) + " has no valid input (device has " + juce::String (numInputs)
                                 + L") \x2014 try " + trackLabel (i) + " i 1");
    }

    const auto stamp = juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");
    std::vector<LiveTake> started;

    for (auto i : tracks)
    {
        const auto t = session->track (i);
        const auto base = juce::String (i + 1).paddedLeft ('0', 2) + "-"
                          + juce::File::createLegalFileName (t[ids::name].toString()).replaceCharacter (' ', '_') + "-" + stamp;
        const auto file = session->audioFolder().getNonexistentChildFile (base, ".wav", false);

        juce::String error;
        auto rec = engine.createRecorder (i, (int) t[ids::input] - 1, trackIsStereo (t) ? 2 : 1, file, sampleRate(), error);

        if (rec == nullptr)
        {
            for (auto& s : started)
                s.recorder->file.deleteFile();

            return Result::fail (error);
        }

        started.push_back ({ std::move (rec), {}, -1, false });
    }

    for (auto& s : started)
        live.push_back (std::move (s));

    midiRecordTracks.clear();
    heldNotes.clear();
    midiPassClips.clear();

    for (auto i : armedTracks)
        if (Session::isInstrumentTrack (session->track (i)))
            midiRecordTracks.push_back (i);

    // A punch starts where you are hearing; from a stop, at the cursor (after any count-in).
    midiPassStart = juce::jmax (0.0, (double) (engine.isRolling() ? heardPosition (engine.playhead()) : cursor) / session->samplesPerBeat());
    loopRecording = false;

    if (loopActive())
        startLoopRecording();

    recording = true;
    rebuildGraph();
    writeTakeJournal();
    return Result::good();
}

void App::stopRecorders()
{
    std::vector<std::shared_ptr<Recorder>> recs;

    for (auto& l : live)
        if (! l.finishing)
        {
            l.finishing = true;
            recs.push_back (l.recorder);
        }

    if (loopRecording)
        loopNote = finishLoopRecording(); // each pass a take: the last on the main, the others playlists
    else
        finishHeldNotes (engine.playhead());

    loopRecording = false;
    midiRecordTracks.clear();
    recording = false;
    rebuildGraph(); // a graph without the recorders; once it's live they get closed
    engine.finishRecorders (std::move (recs));
}

void App::drainLiveOverviews()
{
    bool started = false;

    for (auto& l : live)
    {
        for (WavePoint v; l.recorder->overview.pop (v);)
            l.overview.push_back (v);

        if (l.start < 0)
        {
            l.start = l.recorder->startSample.load();
            started = started || l.start >= 0;
        }
    }

    if (started)
        writeTakeJournal(); // now it knows where the take goes
}

juce::int64 App::latencyCompensation()
{
    // What was captured at playhead P was played against audio heard (in + out latency) earlier,
    // and the mix you heard was the timeline's mixLatency before P (delay compensation always
    // counts: it's what the plugins did, not the interface).
    if (session != nullptr && (bool) session->tree()[ids::latencyComp])
        if (auto* d = engine.devices().getCurrentAudioDevice())
            return d->getInputLatencyInSamples() + d->getOutputLatencyInSamples() + mixLatency;

    return mixLatency;
}

void App::writeTakeJournal()
{
    if (session == nullptr)
        return;

    const auto journal = session->ownFolder().getChildFile ("recording.json"); // its own: two session files can record at once

    if (live.empty())
    {
        journal.deleteFile();
        return;
    }

    juce::Array<juce::var> takes;
    const auto comp = latencyCompensation();

    for (const auto& l : live)
    {
        auto* t = new juce::DynamicObject();
        t->setProperty ("file", l.recorder->file.getRelativePathFrom (session->folder()).replaceCharacter ('\\', '/'));
        t->setProperty ("track", l.recorder->trackIndex);
        t->setProperty ("start", l.start);
        t->setProperty ("comp", comp);
        takes.add (juce::var (t));
    }

    auto* o = new juce::DynamicObject();
    o->setProperty ("takes", takes);
    journal.replaceWithText (juce::JSON::toString (juce::var (o)));
}

void App::recoverTakes()
{
    const auto journal = session->ownFolder().getChildFile ("recording.json"); // its own: two session files can record at once

    if (! journal.existsAsFile())
        return;

    const auto parsed = juce::JSON::parse (journal);
    juce::StringArray recovered;
    int lost = 0;

    if (const auto* takes = parsed["takes"].getArray())
    {
        for (const auto& t : *takes)
        {
            const auto rel = t["file"].toString();
            const auto file = session->folder().getChildFile (rel);
            const int track = t["track"];
            const auto start = (juce::int64) t["start"];

            if (! file.existsAsFile() || track < 0 || track >= session->numTracks())
            {
                ++lost;
                continue;
            }

            // The crash came after this take was already placed.
            bool placed = false;

            for (const auto& c : Session::clips (session->track (track)))
                placed = placed || c[ids::file].toString() == rel;

            if (placed)
                continue;

            juce::int64 length = 0;

            if (safety::repairWavHeader (file))
                if (std::unique_ptr<juce::AudioFormatReader> r (engine.formats().createReaderFor (file)); r != nullptr)
                    length = r->lengthInSamples;

            if (length <= 0 || start < 0)
            {
                ++lost; // nothing was captured; the file stays in audio\ in case
                continue;
            }

            beginEdit ("recover take");
            placeTake (track, file, start, length, (juce::int64) t["comp"]);
            recovered.add ("track " + trackLabel (track) + " (" + juce::String ((double) length / sampleRate(), 1) + " s)");
        }
    }

    journal.deleteFile();
    persist();

    if (! recovered.isEmpty())
        say (Result::good (L"recovered the take that was recording: " + recovered.joinIntoString (", ")));
    else if (lost > 0)
        say (Result::fail ("a take was recording when taw stopped, but nothing in it could be recovered"));
}

void App::collectFinishedTakes()
{
    for (const auto& f : engine.poll())
    {
        // A take that finished after its session was closed: its journal stays behind, so the
        // next open of that session recovers it.
        if (session == nullptr)
        {
            live.clear();
            continue;
        }

        live.erase (std::remove_if (live.begin(), live.end(), [&] (const auto& l) { return l.recorder->file == f.file; }),
                    live.end());

        if (f.length <= 0 || f.start < 0)
        {
            f.file.deleteFile();
            writeTakeJournal();
            continue;
        }

        beginEdit ("record track " + trackLabel (f.trackIndex));
        const auto passes = placeTake (f.trackIndex, f.file, f.start, f.length, latencyCompensation());

        // Saved before the journal forgets the take, so a crash between the two can't lose it.
        persist();
        writeTakeJournal();

        auto msg = L"take saved \x00b7 track " + trackLabel (f.trackIndex) + L" \x00b7 " + juce::String ((double) f.length / sampleRate(), 1) + " s"
                   + (passes.isNotEmpty() ? L" \x00b7 " + passes : juce::String());

        if (f.droppedBlocks > 0)
            say (Result::fail (msg + L" \x00b7 disk too slow, " + juce::String (f.droppedBlocks) + " blocks dropped"));
        else
            say (Result::good (msg));
    }
}

juce::String App::placeTake (int trackIndex, const juce::File& file, juce::int64 start, juce::int64 length, juce::int64 comp)
{
    start -= comp;
    const auto rel = file.getRelativePathFrom (session->folder()).replaceCharacter ('\\', '/');

    // Recorded looping: a clip per pass, the earlier passes on playlists (Playlists.cpp).
    if (const auto loop = loopTakes.find (rel); loop != loopTakes.end())
    {
        const auto info = loop->second;
        loopTakes.erase (loop);
        return placeLoopTake (trackIndex, rel, start, length, info);
    }

    // A take recorded from the very start can land before zero once compensated: start the
    // clip at zero and skip into the file instead.
    const auto offset = start < 0 ? -start : (juce::int64) 0;
    auto clip = Session::makeClip (rel, start + offset, offset, length - offset);
    session->track (trackIndex).appendChild (clip, um());
    layOver (clip); // the take replaces what it was recorded over
    return {};
}

void App::beginEdit (const juce::String& name, const juce::String& coalesceKey)
{
    if (session == nullptr || agentEditing) // an agent's call is one step, already begun
        return;

    const auto now = juce::Time::getMillisecondCounterHiRes() / 1000.0;
    const bool merge = coalesceKey.isNotEmpty() && coalesceKey == lastEditKey && now - lastEditTime < 2.0;

    if (! merge)
        session->undo()->beginNewTransaction (name);

    lastEditKey = coalesceKey;
    lastEditTime = now;
}

Result App::undoEdit()
{
    if (session == nullptr)
        return Result::fail ("no session");

    if (recording)
        return Result::fail ("stop recording first");

    auto* u = session->undo();
    const auto what = u->getUndoDescription();

    if (! u->undo())
        return Result::fail ("nothing to undo");

    lastEditKey.clear(); // never merge into an undone step
    credits.note (Credits::human(), "undo: " + what);
    return Result::good ("undid " + (what.isNotEmpty() ? what : juce::String ("last edit")) + L" \x00b7 ctrl+y redoes");
}

Result App::redoEdit()
{
    if (session == nullptr)
        return Result::fail ("no session");

    if (recording)
        return Result::fail ("stop recording first");

    auto* u = session->undo();
    const auto what = u->getRedoDescription();

    if (! u->redo())
        return Result::fail ("nothing to redo");

    lastEditKey.clear();
    credits.note (Credits::human(), "redo: " + what);
    return Result::good ("redid " + (what.isNotEmpty() ? what : juce::String ("last edit")));
}

void App::pumpBackgroundWork()
{
    while (loadNextPlugin()) {}

    collectFinishedTakes();
    pollPlugins();
    pollBounce();
    pollAnalysis();
    pollImport();
    pollPhone();
    pollIndexing();
    pollCopySession();

    if (treeDirty && session != nullptr)
    {
        treeDirty = false;
        rebuildGraph();
        persist();
    }

    if (copyJob != nullptr && ! copyJob->isDone())
        juce::Thread::sleep (5); // headless: let the copy get on
}

Result App::addMarker (juce::int64 position, const juce::String& name)
{
    juce::ValueTree m (ids::MARKER);
    int n = 1;

    for (const auto& c : session->tree())
        n += c.hasType (ids::MARKER) ? 1 : 0;

    const auto label = name.isNotEmpty() ? name : juce::String (n);
    m.setProperty (ids::position, position, um()).setProperty (ids::name, label, um());
    session->tree().appendChild (m, um());

    if (name.isNotEmpty())
        return Result::good ("marker " + label + " at " + formatBars (position));

    namingMarker = m; // the command line asks for a name next
    commandLine.clear();
    return Result::good ("marker " + label + " at " + formatBars (position) + L" \x00b7 type a name + enter \x00b7 esc keeps " + label);
}

Result App::discardTake (int trackIndex)
{
    auto t = session->track (trackIndex);

    if (Session::isSampleTrack (t))
        return Result::fail ("track " + trackLabel (trackIndex) + L" is a sample track \x00b7 pat or enter edit its hits");

    if (Session::isInstrumentTrack (t))
    {
        const auto midi = Session::lastMidiClip (t);

        if (! midi.isValid())
            return Result::fail ("track " + trackLabel (trackIndex) + " has no clips");

        t.removeChild (midi, um());
        return Result::good ("dropped the latest clip on track " + trackLabel (trackIndex) + L" \x00b7 ctrl+z brings it back");
    }

    auto clip = Session::lastClip (t);

    if (! clip.isValid())
        return Result::fail ("track " + trackLabel (trackIndex) + " has no clips");

    // Non-destructive: the file stays in audio/, only the clip goes, uncovering anything under it.
    t.removeChild (clip, um());
    return Result::good ("dropped the latest clip on track " + trackLabel (trackIndex) + " (file kept in audio/)");
}

//==============================================================================
// Graph

const ClipData* App::clipFor (const juce::ValueTree& clip)
{
    return audioFor (clip[ids::file].toString());
}

const ClipData* App::audioFor (const juce::String& path)
{
    if (path.isEmpty())
        return nullptr;

    if (auto it = clips.find (path); it != clips.end())
        return &it->second;

    const auto file = session->folder().getChildFile (path);
    std::unique_ptr<juce::AudioFormatReader> reader (engine.formats().createReaderFor (file));

    if (reader == nullptr)
    {
        say (Result::fail ("missing audio " + path));
        return nullptr;
    }

    // POC: takes live in memory. Streaming from disk comes with longer sessions.
    const auto channels = juce::jlimit (1, 2, (int) reader->numChannels); // tracks are mono or stereo
    auto buffer = std::make_shared<juce::AudioBuffer<float>> (channels, (int) reader->lengthInSamples);
    reader->read (buffer.get(), 0, (int) reader->lengthInSamples, 0, true, channels > 1);

    ClipData data;

    for (int i = 0; i < buffer->getNumSamples(); i += Recorder::overviewBlock)
    {
        const auto n = juce::jmin (Recorder::overviewBlock, buffer->getNumSamples() - i);
        WavePoint p;

        for (int ch = 0; ch < channels; ++ch)
        {
            const auto r = buffer->findMinMax (ch, i, n);
            p.lo = juce::jmin (p.lo, r.getStart());
            p.hi = juce::jmax (p.hi, r.getEnd());
        }

        data.overview.push_back (p);
    }

    data.audio = std::move (buffer);
    return &clips.emplace (path, std::move (data)).first->second;
}

void App::rebuildGraph()
{
    if (session == nullptr)
        return;

    engine.setGraph (buildGraph());
    syncControlMap();
}

Curve App::automationCurve (const juce::ValueTree& owner, const juce::String& param, bool evenIfOff) const
{
    Curve c;
    const auto lane = Session::automation (owner, param);

    if (! lane.isValid())
        return c;

    const auto target = AutomationTarget::parse (param);
    const auto spb = session->samplesPerBeat();
    c.steps = target.kind == AutomationTarget::Kind::mute;

    // A mapped controller can take it over while it moves; with no points, it otherwise plays
    // the mixer's setting.
    if (lane.hasProperty (ids::num))
    {
        c.live = liveValueFor (lane);

        switch (target.kind)
        {
            case AutomationTarget::Kind::volume: c.base = (float) (double) owner[owner.hasType (ids::SESSION) ? ids::mixDb : ids::gainDb]; break;
            case AutomationTarget::Kind::pan:    c.base = (float) (double) owner[ids::pan]; break;
            case AutomationTarget::Kind::mute:   c.base = (bool) owner[ids::mute] ? 1.0f : 0.0f; break;
            case AutomationTarget::Kind::send:
                if (const auto send = Session::send (owner, target.slot); send.isValid())
                    c.base = (float) (double) send[ids::db];
                break;
            default: break;
        }
    }

    // Off (shift+O): the setting plays, as if it had no points; a mapped knob still moves it.
    if (laneOff (lane) && ! evenIfOff)
    {
        c.live = liveValueFor (lane);
        c.base = (float) const_cast<App*> (this)->staticValue (owner, param, false);
        return c;
    }

    for (const auto& p : Session::points (lane))
    {
        c.pos.push_back (std::llround ((double) p[ids::beat] * spb));
        c.val.push_back (target.clamp ((float) (double) p[ids::val]));
    }

    return c;
}

void App::addParameterCurves (TrackPlay& tp, const juce::ValueTree& track, const std::shared_ptr<PluginSlot>& plugin, const juce::String& prefix) const
{
    if (plugin == nullptr)
        return;

    for (const auto& lane : Session::automations (track))
    {
        const auto param = lane[ids::param].toString();

        if (! param.startsWith (prefix))
            continue;

        if (const auto index = plugin->findParameter (param.substring (prefix.length())); index >= 0)
            if (auto curve = automationCurve (track, param); ! curve.empty())
                tp.parameterCurves.push_back ({ plugin, index, std::move (curve) });
    }
}

std::unique_ptr<Graph> App::buildGraph (bool offline)
{
    auto g = std::make_unique<Graph>();
    const auto n = session->numTracks();
    bool anySolo = false;

    for (int i = 0; i < n; ++i)
        anySolo = anySolo || heardAlone >= 0 || (bool) session->track (i)[ids::solo];

    for (int i = 0; i < n; ++i)
    {
        const auto t = session->track (i);
        TrackPlay tp;
        tp.inputChannel = (int) t[ids::input] - 1;
        tp.armed = t[ids::armed];
        tp.inputOnly = t[ids::monitor]; // "mon": hear the input during playback too
        tp.soloAudible = ! anySolo || (heardAlone >= 0 ? i == heardAlone : (bool) t[ids::solo]);
        tp.audible = (i == heardAlone || ! (bool) t[ids::mute]) && tp.soloAudible;
        tp.gain = juce::Decibels::decibelsToGain ((float) (double) t[ids::gainDb], -96.0f);
        tp.volumeCurve = automationCurve (t, "vol");
        tp.panCurve = automationCurve (t, "pan");
        tp.muteCurve = automationCurve (t, "mute");

        // What plays: the main playlist, or the playlist lane soloed in its place.
        const auto soloed = Session::soloedPlaylist (t);
        const auto source = soloed.isValid() ? soloed : t;

        if (Session::isInstrumentTrack (t))
        {
            // Armed means "listening to the MIDI controller", not to an audio input.
            tp.midiLive = tp.armed && ! offline;
            tp.armed = false;
            tp.stereo = true;
            tp.sequence = buildSequence (source, session->samplesPerBeat());

            // Live: a plugin not loaded yet is queued and the track is silent until it is.
            if (auto* in = offline ? hostedEntry (t) : liveEntry (t); in != nullptr && in->slot != nullptr)
            {
                if (offline && handOffPlugins)
                {
                    tp.plugin = in->slot; // closing: the session's own instance plays the bounce
                }
                else if (offline)
                {
                    // A bounce plays its own copy, so the live one keeps playing meanwhile.
                    juce::String problem;
                    tp.plugin = createPlugin (t, sampleRate(), 8192, problem);

                    if (tp.plugin != nullptr)
                    {
                        tp.plugin->setState (in->slot->getState());
                        tp.plugin->setNonRealtime (true);
                    }
                }
                else
                {
                    tp.plugin = in->slot;
                }
            }

            addParameterCurves (tp, t, tp.plugin, "inst/");
            g->tracks.push_back (std::move (tp));
            continue;
        }

        // A bus plays what's sent to it (applyRouting, below): no input, no clips, never armed.
        if (Session::isBusTrack (t))
        {
            tp.inputChannel = -1;
            tp.armed = tp.inputOnly = false;
            tp.stereo = true;
            g->tracks.push_back (std::move (tp));
            continue;
        }

        if (Session::isSampleTrack (t))
        {
            // Armed means "listening to the pad key", not to an input: its hits keep playing.
            tp.armed = false;

            // One sample, triggered by hits. Hits are in beats, so they follow the tempo.
            if (const auto* data = audioFor (t[ids::sample].toString()))
            {
                const auto fileLength = (juce::int64) data->audio->getNumSamples();
                tp.sample = data->audio;
                tp.sampleOffset = juce::jlimit<juce::int64> (0, fileLength, (juce::int64) t[ids::sampleOffset]);
                const auto wanted = (juce::int64) t[ids::sampleLength];
                tp.sampleLength = wanted > 0 ? juce::jmin (wanted, fileLength - tp.sampleOffset) : fileLength - tp.sampleOffset;
                tp.stereo = data->audio->getNumChannels() > 1;

                for (const auto& h : Session::placedHits (source))
                    tp.hits.push_back ({ std::llround (h.beat * session->samplesPerBeat()), h.vel });

                std::sort (tp.hits.begin(), tp.hits.end(), [] (const auto& a, const auto& b) { return a.pos < b.pos; });
            }

            // In a kit: its note plays it while the kit is armed; its choke group (numbered per
            // kit, so two kits' groups never meet) cuts the others in it.
            if (const auto kit = kitOf (t); kit >= 0)
            {
                const auto k = session->track (kit);

                if ((bool) k[ids::armed] && ! offline && t.hasProperty (ids::note))
                    tp.padNote = juce::jlimit (0, 127, (int) t[ids::note]);

                if (const int choke = t[ids::choke]; choke > 0)
                    tp.chokeGroup = (int) k[ids::busId] * 32 + choke;

                tp.chokeFade = juce::roundToInt (0.005 * sampleRate()); // 5 ms
            }

            for (const auto& l : live)
                if (! l.finishing && l.recorder->trackIndex == i)
                    tp.recorder = l.recorder;

            g->tracks.push_back (std::move (tp));
            continue;
        }

        // Declick: an edge without a fade gets a short one, unless another clip butts against it
        // there (a cut in one take carries straight on; a crossfade is ctrl+f's).
        const auto clipList = Session::clips (source);

        // Only what plays is loaded, so a track showing its playlists has theirs loaded here
        // too: the lanes draw what's loaded (shift+P and a session opened with them open both
        // come through here).
        if ((bool) t[ids::playlists])
            loadPlaylistAudio (t);

        const auto declick = (juce::int64) std::llround ((double) session->tree().getProperty (ids::declickMs, 2.0) * 0.001 * sampleRate());
        std::set<juce::int64> starts, ends;

        for (const auto& c : clipList)
        {
            if ((bool) c[ids::clipMute])
                continue; // it doesn't play: an edge against it is an edge into silence

            starts.insert ((juce::int64) c[ids::start]);
            ends.insert ((juce::int64) c[ids::start] + (juce::int64) c[ids::length]);
        }

        for (const auto& c : clipList)
        {
            const auto* data = clipFor (c); // loaded even when muted: it's still drawn

            if (data == nullptr)
                continue;

            // A muted clip plays as silence, and still covers what's under it: muting the top
            // take mustn't bring up the take beneath.
            const bool muted = c[ids::clipMute];

            // Clamp to the file, in case session.json was edited by hand.
            const auto fileLength = (juce::int64) data->audio->getNumSamples();
            const auto offset = juce::jlimit<juce::int64> (0, fileLength, (juce::int64) c[ids::offset]);
            const auto length = juce::jlimit<juce::int64> (0, fileLength - offset, (juce::int64) c[ids::length]);
            const auto start = (juce::int64) c[ids::start];

            if (length > 0)
            {
                ClipPlay play { data->audio, start, offset, length };
                play.fadeIn = std::max ((juce::int64) c[ids::fadeIn], ends.count (start) > 0 ? 0 : declick);
                play.fadeOut = std::max ((juce::int64) c[ids::fadeOut], starts.count (start + length) > 0 ? 0 : declick);
                play.fadeInShape = fadeShapeFromName (c[ids::fadeInShape]);
                play.fadeOutShape = fadeShapeFromName (c[ids::fadeOutShape]);
                play.gain = muted ? 0.0f : juce::Decibels::decibelsToGain ((float) (double) c.getProperty (ids::clipDb, 0.0), -96.0f);
                tp.clips.push_back (std::move (play));
                tp.stereo = tp.stereo || data->audio->getNumChannels() > 1;
            }
        }

        for (const auto& l : live)
            if (! l.finishing && l.recorder->trackIndex == i)
                tp.recorder = l.recorder;

        g->tracks.push_back (std::move (tp));
    }

    chokeHits (g->tracks);

    for (int i = 0; i < n; ++i)
        addInserts (g->tracks[(size_t) i], session->track (i), offline);

    // Width, pan and latency: once the inserts are known (a mono-to-stereo effect makes the
    // rest of the track stereo).
    for (int i = 0; i < n; ++i)
    {
        auto& tp = g->tracks[(size_t) i];
        const auto t = session->track (i);
        tp.stereo = trackIsStereo (t);
        tp.monoAtPan = ! tp.stereo;
        tp.latency = tp.plugin != nullptr ? tp.plugin->latency() : 0;

        for (const auto& fx : tp.inserts)
        {
            tp.monoAtPan = tp.monoAtPan && fx->numOutputs() < 2;
            tp.latency += fx->latency();
        }

        taw::setPan (tp, (float) (double) t[ids::pan]);
    }

    // The mix bus's inserts (their latency joins delay compensation's in applyRouting).
    if (heardAlone < 0)
        addInserts (g->mixBus, session->tree(), offline);

    for (const auto& fx : g->mixBus.inserts)
        g->mixBus.latency += fx->latency();

    applyRouting (*g, offline);

    // Plugins that are gone (undo, a removed insert, a track no longer an instrument): state
    // saved, window closed. Undoing back brings the plugin back from that state.
    if (! offline)
        for (auto it = hosted.begin(); it != hosted.end();)
        {
            const auto owner = it->node.getParent(); // an insert's track, or the session (the mix's)
            const bool gone = it->node.hasType (ids::INSERT)
                                  ? ! owner.isValid() || (! owner.hasType (ids::SESSION) && ! owner.getParent().isValid())
                                  : ! it->node.getParent().isValid() || ! Session::isInstrumentTrack (it->node);

            if (gone)
            {
                writePluginState (*it);

                if (it->slot != nullptr)
                    it->slot->closeEditor();

                it = hosted.erase (it);
            }
            else
            {
                ++it;
            }
        }

    const auto& s = session->tree();
    g->mixGain = juce::Decibels::decibelsToGain ((float) (double) s[ids::mixDb], -96.0f);
    // Mix mute is for your ears: a bounce plays the mix as it is, muted or not.
    g->mixMuted = ! offline && (bool) s[ids::mixMute];
    g->mixCurve = automationCurve (s, "vol");

    if (heardAlone >= 0)
    {
        g->mixGain = 1.0f;
        g->mixCurve = {};
    }

    g->bpm = session->bpm();
    g->timeSigNum = session->beatsPerBar();
    g->timeSigDen = juce::jmax (1, (int) s[ids::timeSigDen]);
    g->recording = recording;
    g->loop = s[ids::loop];
    g->loopStart = (juce::int64) s[ids::loopStart];
    g->loopEnd = (juce::int64) s[ids::loopEnd];
    g->click.enabled = s[ids::click];
    g->click.recordOnly = s[ids::clickWhen].toString() == "rec";
    g->click.gain = juce::Decibels::decibelsToGain ((float) (double) s[ids::clickDb]);
    g->click.samplesPerBeat = session->samplesPerBeat();
    g->click.beatsPerBar = session->beatsPerBar();
    return g;
}

//==============================================================================
// Import

juce::String App::expandHome (const juce::String& path)
{
#if JUCE_WINDOWS
    return path;
#else
    if (path == "~" || path.startsWith ("~/"))
        return juce::File::getSpecialLocation (juce::File::userHomeDirectory).getFullPathName() + path.substring (1);

    return path;
#endif
}

juce::StringArray App::splitPaths (const juce::String& text)
{
    const auto t = text.trim();
    juce::StringArray out;

#if ! JUCE_WINDOWS
    // macOS terminals drop files shell-style: My\ Song.wav, or 'quoted'. Split the way a shell
    // would, then expand ~.
    if (t.containsAnyOf ("\\'~"))
    {
        juce::String current;
        bool inToken = false;
        juce::juce_wchar quote = 0;

        for (auto p = t.getCharPointer(); ! p.isEmpty();)
        {
            const auto c = p.getAndAdvance();

            if (quote != 0)
            {
                if (c == quote)
                    quote = 0;
                else if (c == '\\' && quote == '"' && ! p.isEmpty())
                    current += juce::String::charToString (p.getAndAdvance());
                else
                    current += juce::String::charToString (c);
            }
            else if (c == '\\' && ! p.isEmpty())
            {
                current += juce::String::charToString (p.getAndAdvance());
                inToken = true;
            }
            else if (c == '\'' || c == '"')
            {
                quote = c;
                inToken = true;
            }
            else if (c == ' ' || c == '\t')
            {
                if (inToken)
                    out.add (expandHome (current));

                current.clear();
                inToken = false;
            }
            else
            {
                current += juce::String::charToString (c);
                inToken = true;
            }
        }

        if (inToken)
            out.add (expandHome (current));

        out.removeEmptyStrings();
        return out;
    }
#endif

    if (t.containsChar ('"'))
    {
        out = juce::StringArray::fromTokens (t, " ", "\"");

        for (auto& s : out)
            s = s.unquoted().trim();
    }
    else if (juce::File::isAbsolutePath (t) && juce::File (t).exists())
    {
        out.add (t); // one unquoted path with spaces in it
    }
    else
    {
        out = juce::StringArray::fromTokens (t, " ", {});
    }

    out.removeEmptyStrings();
    return out;
}

// import set.als: the set read (never changed), a new session made from it beside the open one
// (named after the set), then this one closed and that one opened. What didn't come across is
// in its import-report.txt.
Result App::importAbletonSet (const juce::File& als)
{
    if (! als.existsAsFile())
        return Result::fail ("no such file: " + als.getFullPathName());

    if (bounce != nullptr || recording)
        return Result::fail ("stop recording or bouncing first");

    const auto rate = newSessionRate();
    const auto set = readAbletonSet (als, rate);

    if (set.error.isNotEmpty())
        return Result::fail (set.error);

    const auto parent = session != nullptr ? session->folder().getParentDirectory() : newSessionParent;
    const auto base = juce::File::createLegalFileName (als.getFileNameWithoutExtension());
    auto dir = parent.getChildFile (base);

    for (int n = 2; dir.exists(); ++n)
        dir = parent.getChildFile (base + " " + juce::String (n));

    juce::String error;

    if (! writeAbletonSession (set, dir, rate, error))
        return Result::fail (error);

    const auto summary = "imported " + als.getFileName() + " as " + dir.getFileName()
                         + (set.report.isEmpty() ? juce::String (L" \x00b7 everything came across")
                                                 : L" \x00b7 " + juce::String (set.report.size()) + L" notes in import-report.txt (what didn't come across)");

    if (session == nullptr)
    {
        startOpening (dir);
        return Result::good (summary);
    }

    openAfterClose = dir;
    openAfterCloseNote = summary;

    if (auto r = closeSession(); ! r.ok)
    {
        openAfterClose = juce::File();
        openAfterCloseNote.clear();
        return Result::fail (summary + L" \x00b7 couldn't close this session to open it: " + r.message);
    }

    return Result::good (summary);
}

Result App::startImport (const juce::StringArray& paths, int targetTrack, ImportAs as)
{
    if (import != nullptr)
        return Result::fail (L"already importing \x00b7 esc cancels");

    if (recording)
        return Result::fail ("stop recording first");

    if (paths.isEmpty())
#if JUCE_WINDOWS
        return Result::fail (L"import what? import D:\\stems\\kick.wav \x00b7 or drop files here");
#else
        return Result::fail (L"import what? import ~/stems/kick.wav \x00b7 or drop files here");
#endif

    if (targetTrack >= 0 && targetTrack < session->numTracks() && Session::isBusTrack (session->track (targetTrack)))
        return Result::fail ("track " + trackLabel (targetTrack) + L" is a bus \x2014 import alone makes new tracks");

    // A Live set is a whole session of its own.
    for (const auto& path : paths)
        if (const auto f = juce::File::getCurrentWorkingDirectory().getChildFile (path.unquoted()); f.hasFileExtension (".als"))
            return paths.size() == 1 ? importAbletonSet (f) : Result::fail ("import a Live set on its own: it makes a new session");

    // MIDI files become instrument tracks straight away; the rest is audio for the importer.
    juce::StringArray audioPaths;
    Result midiResult;
    bool anyMidi = false;

    for (const auto& path : paths)
    {
        const auto f = juce::File::getCurrentWorkingDirectory().getChildFile (path.unquoted());

        if (f.hasFileExtension (".mid;.midi") && f.existsAsFile())
        {
            midiResult = importMidiFile (f, anyMidi ? -1 : targetTrack);
            anyMidi = true;
        }
        else
        {
            audioPaths.add (path);
        }
    }

    if (anyMidi && audioPaths.isEmpty())
        return midiResult;

    juce::StringArray notFound;
    auto files = Import::expand (audioPaths, juce::File::getCurrentWorkingDirectory(), notFound);

    if (files.empty())
        return Result::fail ("nothing to import" + (notFound.isEmpty() ? juce::String() : ": not found " + notFound.joinIntoString (", ")));

    importAt = cursor;
    importTarget = targetTrack;
    importAs = as;
    importKitBus = 0; // loadPad sets these after
    importNote = -1;
    import = std::make_unique<Import> (std::move (files), session->audioFolder(), sampleRate());
    import->start();

    auto msg = "importing " + juce::String (import->total()) + (import->total() == 1 ? " file" : " files");
    return notFound.isEmpty() ? Result::good (msg) : Result::fail (msg + L" \x00b7 not found: " + notFound.joinIntoString (", "));
}

void App::pollImport()
{
    if (import == nullptr)
        return;

    if (! import->isDone())
    {
        message = "importing " + juce::String (juce::roundToInt (import->progress() * 100.0f)) + L"% \x00b7 esc cancels";
        messageIsError = false;
        return;
    }

    if (agentWaiting.has_value() && ! agentEditing)
        return; // an agent's import: pollAgents puts it in, inside the agent's guard

    juce::StringArray placed, failed, replaced;
    // The whole import is one undo step; pad loads in a row (auditioning onto a pad) merge.
    if (importKitBus > 0)
        beginEdit ("load pad", "pad " + juce::String (importNote));
    else
        beginEdit ("import");

    for (const auto& item : import->results())
    {
        if (item.copy == juce::File())
        {
            if (item.error.isNotEmpty())
                failed.add (item.error);

            continue;
        }

        // Drops: one-shots (under 2 s) become sample tracks, anything longer stays audio.
        const bool asSample = importAs == ImportAs::sample
                              || (importAs == ImportAs::autoByLength && (double) item.length < 2.0 * sampleRate());

        auto track = importTarget >= 0 ? session->track (importTarget) : juce::ValueTree();

        // A pad load with no member on its note yet: a new one, under the kit.
        if (! track.isValid() && importKitBus > 0)
            track = newKitMember (item.source.getFileNameWithoutExtension().substring (0, 24));

        if (! track.isValid())
            track = session->addTrack (item.source.getFileNameWithoutExtension().substring (0, 24), 0, um());

        const auto file = item.copy.getRelativePathFrom (session->folder()).replaceCharacter ('\\', '/');

        if (asSample)
        {
            if (const auto note = giveSample (track, file, item.source); note.isNotEmpty())
                replaced.add (note);
        }
        else
        {
            auto clip = Session::makeClip (file, importAt, 0, item.length);
            track.appendChild (clip, um());
            layOver (clip);
        }

        const auto index = session->tree().indexOf (track); // tracks come first in the tree

        if (importKitBus > 0)
            placed.add ("pad " + trackLabel (index) + " " + track[ids::name].toString());
        else
            placed.add (trackLabel (index) + " " + track[ids::name].toString() + (asSample ? " (sample)" : "")
                    + (item.channels > 1 ? " (stereo)" : ""));
        focusTrack (index);
    }

    if (import->wasCancelled())
        say (Result::fail ("import cancelled" + (placed.isEmpty() ? juce::String() : L" \x00b7 kept " + placed.joinIntoString (", "))));
    else if (! failed.isEmpty())
        say (Result::fail ((placed.isEmpty() ? juce::String() : "imported " + placed.joinIntoString (", ") + L" \x00b7 ")
                           + failed.joinIntoString (juce::String (L" \x00b7 "))));
    else if (importKitBus > 0)
        say (Result::good (placed.joinIntoString (", ") + L" \x00b7 ctrl+z undoes"));
    else if (! replaced.isEmpty() && replaced.size() == placed.size())
        say (Result::good (replaced.joinIntoString (juce::String (L" \x00b7 ")) + L" \x00b7 ctrl+z undoes"));
    else
        say (Result::good ("imported " + placed.joinIntoString (", ") + " at " + formatBars (importAt)));

    import.reset();

    // A pad pick that came while this one was copying goes on now.
    if (const auto queued = std::exchange (queuedPad, {}); queued.kitBus > 0)
        say (loadPad (session->findBus (queued.kitBus), queued.note, queued.path));
}

// A track's sample (file: its copy in the session, source: where it came from). A new sample
// track starts with no hits; giving an existing one a new sample keeps its hits, so a pattern can
// swap its sound. That says so (returned), and the track's header flashes; a track still named
// after its old sample takes the new one's name.
juce::String App::giveSample (juce::ValueTree track, const juce::String& file, const juce::File& source)
{
    juce::String note;

    if (Session::isSampleTrack (track) && track[ids::sample].toString().isNotEmpty())
    {
        // Named after the file it came from, or (older sessions) its copy, imp-<name><n>.
        auto oldName = track[ids::sampleFrom].toString().isNotEmpty() ? juce::File (track[ids::sampleFrom].toString()).getFileNameWithoutExtension()
                                                                     : juce::File (track[ids::sample].toString()).getFileNameWithoutExtension().fromFirstOccurrenceOf ("imp-", false, false);
        if (oldName.isEmpty())
            oldName = juce::File (track[ids::sample].toString()).getFileNameWithoutExtension();

        const auto newName = source.getFileNameWithoutExtension();
        const auto name = track[ids::name].toString();
        const bool namedAfterIt = name.isNotEmpty() && (oldName.startsWithIgnoreCase (name) || name.startsWithIgnoreCase (oldName));

        if (namedAfterIt)
            track.setProperty (ids::name, newName.substring (0, 24), um());

        note = "track " + juce::String (session->tree().indexOf (track) + 1) + " " + track[ids::name].toString() + " now plays "
               + newName + " (was " + oldName + ")";
        flashTrack (track);
    }

    copies[session->folder().getFullPathName() + "|" + source.getFullPathName()] = file;
    track.setProperty (ids::kind, "sample", um())
        .setProperty (ids::sample, file, um())
        .setProperty (ids::sampleFrom, source.getFullPathName(), um())
        .setProperty (ids::sampleOffset, 0, um())
        .setProperty (ids::sampleLength, 0, um());
    return note;
}

void App::pasteFromKey()
{
    const auto targets = defaultTargets();
    beginEdit ("paste");
    say (paste (targets.empty() ? -1 : targets.front()));
}

//==============================================================================
// Pasting text. A terminal pastes by typing the text: a burst of characters, faster than anyone
// types, collected here instead of run as keys (it must never fire hotkeys) and put on the line
// once it has finished arriving. Where the terminal sends ctrl+v as a key instead (conhost, or
// Windows Terminal with its binding off), taw reads the system clipboard itself.

void App::takeKeys (const std::vector<Key>& keys, double msSinceLastPoll)
{
    if (dropPending && keys.empty())
    {
        finishDrop();
        return;
    }

    if (dropPending || (takesPastes() && looksPasted (keys, msSinceLastPoll)))
    {
        // Its line breaks arrive as Enter: kept as text (cleanPaste makes them spaces), never run.
        for (const auto& k : keys)
            if (k.code == Key::Char && ! k.ctrl && ! k.alt)
                dropBuffer += juce::String::charToString ((juce::juce_wchar) k.ch);
            else if (k.code == Key::Enter)
                dropBuffer += "\n";
            else if (k.code == Key::Tab)
                dropBuffer += "\t";

        dropPending = true;
        lastInputAt = juce::Time::getMillisecondCounterHiRes(); // the user's at it
        return;
    }

    for (const auto& k : keys)
        handleKey (k);
}

bool App::looksPasted (const std::vector<Key>& keys, double msSinceLastPoll)
{
    int chars = 0;
    bool fresh = false, different = false;
    wchar_t first = 0;

    for (const auto& k : keys)
    {
        if (k.code == Key::Char && ! k.ctrl && ! k.alt && k.ch >= 32)
        {
            fresh = fresh || ! k.repeat;
            different = different || (first != 0 && k.ch != first);
            first = first == 0 ? k.ch : first;
            ++chars;
        }
        else if ((k.code == Key::Enter || k.code == Key::Tab) && ! k.ctrl && ! k.alt)
            continue; // a pasted line break or tab
        else if (k.code != Key::Mouse) // (a drop can bring the mouse's last move along)
            return false; // arrows, ctrl keys: someone typing during a slow frame
    }

    // A key held down (Windows marks its repeats; one character over and over anywhere).
    if (! fresh || ! different)
        return false;

    return chars >= 4 || (chars >= 2 && msSinceLastPoll <= quickPollMs);
}

juce::String App::cleanPaste (const juce::String& raw)
{
    auto text = raw.replace ("\r\n", "\n").trimCharactersAtStart ("\r\n").trimCharactersAtEnd ("\r\n");
    juce::String out;
    out.preallocateBytes ((size_t) text.getNumBytesAsUTF8());

    for (auto p = text.getCharPointer(); ! p.isEmpty();)
    {
        const auto c = p.getAndAdvance();

        if (c == '\n' || c == '\r' || c == '\t')
            out << ' ';
        else if (c >= 32 && c != 0x7f)
            out << juce::String::charToString (c);
    }

    return out;
}

bool App::ctrlVPastesClip (const juce::String& systemText, bool haveClip, bool lineEmpty)
{
    if (systemText.trim() == pasteMarker || cleanPaste (systemText).trim().isEmpty())
        return true;

    return haveClip && lineEmpty;
}

bool App::takesPastes() const
{
    if (opening != nullptr || closing != nullptr || closePrompt.has_value() || sessionAsk.has_value() || tempoAsk.has_value())
        return false; // keys answer these (or wait)

    switch (mode)
    {
        case Mode::Main:           return ! liveKeys.on(); // a chord in keys mode isn't a paste
        case Mode::TemplatePicker: return true;
        case Mode::Hub:            return ! hubPicker.open;
        case Mode::DevicePicker:   return false;
    }

    return false;
}

bool App::typingALine() const
{
    return commandLine.isNotEmpty() || namingMarker.isValid() || pluginPickerVisible || busPickerVisible || autoPanelVisible;
}

bool App::isPasteKey (const Key& k, bool& textOnly)
{
    textOnly = false;

    if (k.code == Key::Insert && k.shift && ! k.ctrl && ! k.alt)
    {
        textOnly = true;
        return true;
    }

    if (k.code == Key::Char && k.ctrl && ! k.alt && (k.ch == 'v' || k.ch == 'V'))
    {
        textOnly = k.shift;
        return true;
    }

    return false;
}

void App::insertText (const juce::String& raw)
{
    const auto text = cleanPaste (raw);

    if (text.isEmpty())
        return;

    // Each character as typed, into a picker's filter (typing there only filters).
    auto typeInto = [&text] (auto&& handler)
    {
        for (auto p = text.getCharPointer(); ! p.isEmpty();)
        {
            Key k;
            k.code = Key::Char;
            k.ch = (wchar_t) p.getAndAdvance();
            handler (k);
        }
    };

    // Onto the end of a line. A path onto a typed command ("video", "index"): a space between them.
    auto appendTo = [&text] (juce::String& line)
    {
        const auto first = splitPaths (text)[0];
        const bool path = first.isNotEmpty() && juce::File::isAbsolutePath (first.unquoted());

        if (path && line.isNotEmpty() && ! line.endsWithChar (' ') && ! text.startsWithChar (' '))
            line << ' ';

        line << text;
    };

    switch (mode)
    {
        case Mode::Main:
            if (pluginPickerVisible)
                typeInto ([this] (const Key& k) { handlePluginPickerKey (k); });
            else if (busPickerVisible)
                typeInto ([this] (const Key& k) { handleBusPickerKey (k); });
            else if (autoPanelVisible)
                typeInto ([this] (const Key& k) { handleAutoPanelKey (k); });
            else
                appendTo (commandLine);
            return;

        case Mode::TemplatePicker:
            if (helpVisible)
                return;

            if (editingFolder)
            {
                folderEdit = (std::exchange (folderEditFresh, false) ? juce::String() : folderEdit) + text;
            }
            else if (screenCommandOpen)
            {
                appendTo (screenCommand);
            }
            else if (text.startsWithChar (':'))
            {
                screenCommandOpen = true; // as typing ":" does
                screenCommand = text.substring (1);
            }
            else
            {
                typeIntoName (text);
            }
            return;

        case Mode::Hub:
            if (! hubPicker.open)
                appendTo (hubLine);
            return;

        case Mode::DevicePicker:
            return;
    }
}

// ctrl+v, ctrl+shift+v, shift+insert as keys (a terminal that pastes sends the text instead).
void App::pasteKey (bool textOnly)
{
    const auto text = readClipboard != nullptr ? readClipboard() : juce::String();

    if (mode == Mode::Main && ! textOnly && ctrlVPastesClip (text, ! clipboard.lanes.empty(), ! typingALine()))
    {
        pasteFromKey();
        return;
    }

    if (text.trim() == pasteMarker)
    {
        say (Result::fail (L"the clipboard holds a taw clip \x00b7 ctrl+v pastes it"));
        return;
    }

    if (cleanPaste (text).trim().isEmpty())
    {
        say (Result::fail ("no text on the clipboard"));
        return;
    }

    insertText (text);
}

// The burst has finished arriving. Ctrl+C's marker: the terminal's paste of taw's clip. Files
// dropped on the console arrive as text too, one or more (quoted) absolute paths: with nothing
// typed, that's a drop and they import straight away. Anything else is text for the line.
void App::finishDrop()
{
    dropPending = false;
    const auto text = std::exchange (dropBuffer, juce::String());

    if (text.trim() == pasteMarker)
    {
        if (mode == Mode::Main)
            pasteFromKey();

        return;
    }

    const auto clean = cleanPaste (text);

    // On the session screen: a session's zip (or a session) dropped opens.
    if (mode == Mode::TemplatePicker && session == nullptr && ! screenCommandOpen && opening == nullptr)
        if (const auto paths = splitPaths (clean); paths.size() == 1 && juce::File::isAbsolutePath (paths[0].unquoted()))
        {
            const juce::File f (paths[0].unquoted());

            if (f.hasFileExtension ("zip") && f.existsAsFile())
            {
                say (openSessionZip (f));
                return;
            }

            if (Session::existsIn (f))
            {
                startOpening (Session::locate (f));
                return;
            }
        }

    if (mode == Mode::Main && session != nullptr && ! typingALine())
    {
        const auto paths = splitPaths (clean);
        juce::StringArray resolved;

        for (const auto& p : paths)
            if (juce::File::isAbsolutePath (p.unquoted()))
                if (const auto f = Import::resolve (p, {}); f.exists())
                    resolved.add (f.getFullPathName());

        if (! resolved.isEmpty() && resolved.size() == paths.size())
        {
            say (startImport (resolved, -1, ImportAs::autoByLength));
            return;
        }
    }

    insertText (clean);
}

//==============================================================================
// Bounce

Result App::startBounce (const juce::StringArray& args, bool withVideo)
{
    if (bounce != nullptr)
        return Result::fail (L"already bouncing \x00b7 esc cancels");

    if (recording)
        return Result::fail ("stop recording first");

    auto s = session->tree();
    Bounce::Picture picture;
    juce::Range<juce::int64> range;

    if (withVideo)
    {
        // bv: the selection, else the whole video (from the session start, if it starts before).
        picture.file = videoFile();
        VideoDecoder probe;
        juce::String error;

        if (picture.file == juce::File())
            return Result::fail (L"no video \x00b7 video <file> adds one, then bv");

        if (! probe.open (picture.file, error))
            return Result::fail (error);

        const auto start = (juce::int64) s[ids::videoStart];
        range = hasTimeSelection() ? timeSelection()
                                   : juce::Range<juce::int64> (juce::jmax<juce::int64> (0, start), start + std::llround (probe.info().duration * sampleRate()));

        if (range.isEmpty())
            return Result::fail ("the video ends before the session starts");

        picture.from = (double) (range.getStart() - start) / sampleRate();
    }
    else if (! hasTimeSelection())
    {
        return Result::fail (L"select a time range first (shift + \x2190 \x2192), then b");
    }
    else
    {
        range = timeSelection();
    }

    juce::StringArray nameParts;

    // b | b mp3 | b wav D:\mixes | b mp3 "rough mix 3"  (format and folder are remembered)
    for (const auto& a : args)
    {
        if (! withVideo && (a.equalsIgnoreCase ("wav") || a.equalsIgnoreCase ("mp3")))
            s.setProperty (ids::bounceFormat, a.toLowerCase(), nullptr);
        else if (a.containsAnyOf ("\\/:"))
            s.setProperty (ids::bounceFolder, expandHome (a.unquoted()), nullptr);
        else
            nameParts.add (a.unquoted());
    }

    const auto format = withVideo ? Bounce::Format::video
                        : s[ids::bounceFormat].toString() == "mp3" ? Bounce::Format::mp3
                                                                   : Bounce::Format::wav;
    const auto folder = session->folder().getChildFile (s[ids::bounceFolder].toString());
    const auto name = nameParts.isEmpty() ? session->name() + "-" + juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S")
                                          : nameParts.joinIntoString (" ");
    auto file = folder.getChildFile (juce::File::createLegalFileName (name) + Bounce::extension (format));

    if (file.exists())
        file = file.getNonexistentSibling (false);

    bounce = std::make_unique<Bounce> (buildGraph (true), range, sampleRate(), format, file, picture);
    bounce->start();
    return Result::good ("bouncing " + juce::String (withVideo ? "with picture " : "") + formatBars (range.getStart()) + L" \x2192 "
                         + formatBars (range.getEnd()));
}

void App::pollBounce()
{
    if (bounce == nullptr)
        return;

    if (! bounce->isDone())
    {
        message = "bouncing " + juce::String (juce::roundToInt (bounce->progress() * 100.0f)) + L"% \x00b7 esc cancels";
        messageIsError = false;
        return;
    }

    if (bounce->wasCancelled())
        say (Result::good ("bounce cancelled"));
    else if (! bounce->succeeded())
        say (Result::fail ("bounce failed: " + bounce->errorMessage()));
    else
    {
        const auto peakDb = juce::Decibels::gainToDecibels (bounce->peak(), -100.0f);
        const auto summary = juce::String (bounce->seconds(), 1) + L" s \x2192 " + bounce->file().getFullPathName()
                             + L" \x00b7 peak " + formatDb (peakDb) + " dB";

        // Over 0 dBFS means the file is clipped (WAV and MP3 both store fixed point here).
        if (peakDb > 0.0f)
            say (Result::fail ("bounced, but it clips! " + summary));
        else
            say (Result::good ("bounced " + summary));

        lastBounce = bounce->file();

        // Who made what's in it, beside it: the song as it stood when this was bounced.
        if (session != nullptr)
        {
            credits.flush (Credits::human());
            lastBounce.getSiblingFile (lastBounce.getFileNameWithoutExtension() + ".credits.txt")
                .replaceWithText (Credits::report (session->tree(), session->name()));
            credits.note (Credits::human(), "bounced " + lastBounce.getFileName());
        }

        if (session != nullptr)
            rememberBounce (lastBounce, session->name(), session->location());

        if (interactive && session != nullptr && (bool) session->tree()[ids::bounceReveal])
            lastBounce.revealToUser();
    }

    bounce.reset();
}

//==============================================================================
// Analysis (Analysis.h): what the mix, a track or a file sounds like, measured and drawn

Result App::analyseCommand (const juce::String& rest, int track)
{
    AnalysisAsk ask;
    ask.track = track;
    ask.range = timeSelection();

    if (rest.isNotEmpty())
    {
        if (track >= 0)
            return Result::fail ("analyse a track or a file, not both");

        ask.file = Import::resolve (rest.unquoted(), session->folder());

        if (! ask.file.existsAsFile())
            return Result::fail ("no file " + rest.quoted());
    }

    return startAnalysis (std::move (ask));
}

Result App::startAnalysis (AnalysisAsk ask)
{
    if (analysing != nullptr)
        return Result::fail (L"already analysing \x00b7 try again in a moment");

    if (recording)
        return Result::fail ("stop recording first");

    auto a = std::make_unique<Analysing>();
    const bool ofFile = ask.file != juce::File();
    a->title = ofFile ? ask.file.getFileNameWithoutExtension() : ask.track >= 0 ? session->track (ask.track)[ids::name].toString() : session->name();
    const auto name = ofFile ? a->title : ask.track >= 0 ? juce::String (ask.track + 1) + " " + a->title : juce::String ("mix");
    a->picture = session->folder().getChildFile ("analysis").getChildFile (juce::File::createLegalFileName (name) + ".png");

    if (ofFile)
    {
        a->job = std::make_unique<AnalysisJob> (ask.file, a->title, std::vector<Analysis::Section>(), a->picture);
        a->job->startThread();
    }
    else
    {
        auto range = ask.range;

        if (range.isEmpty())
        {
            const auto end = session->contentEnd();

            if (end <= 0)
                return Result::fail ("nothing to analyse yet");

            range = { 0, end + (juce::int64) (2.0 * sampleRate()) }; // and what rings on
        }

        // Its sections: from marker to marker. With no markers in it, eight bars at a time.
        std::vector<std::pair<juce::int64, juce::String>> starts;

        for (const auto& m : session->tree())
            if (m.hasType (ids::MARKER) && (juce::int64) m[ids::position] < range.getEnd())
                starts.push_back ({ (juce::int64) m[ids::position], m[ids::name].toString() });

        std::stable_sort (starts.begin(), starts.end(), [] (const auto& x, const auto& y) { return x.first < y.first; });

        // The last marker before it names what it starts in.
        while (starts.size() > 1 && starts[1].first <= range.getStart())
            starts.erase (starts.begin());

        if (starts.empty())
            for (int bar = 0; (juce::int64) (bar * session->samplesPerBar()) < range.getEnd() && starts.size() < 100; bar += 8)
                if ((juce::int64) ((bar + 8) * session->samplesPerBar()) > range.getStart())
                    starts.push_back ({ (juce::int64) std::llround (bar * session->samplesPerBar()), "bar " + juce::String (bar + 1) });

        for (size_t i = 0; i < starts.size(); ++i)
        {
            const auto from = juce::jmax (range.getStart(), starts[i].first), to = i + 1 < starts.size() ? starts[i + 1].first : range.getEnd();

            if (to > from)
                a->sections.push_back ({ starts[i].second, (double) (from - range.getStart()) / sampleRate(), (double) (to - range.getStart()) / sampleRate(),
                                         (double) from / session->samplesPerBeat() });
        }

        a->temp = std::make_unique<juce::TemporaryFile> (".wav");
        const juce::ScopedValueSetter<int> alone (heardAlone, ask.track);
        a->render = std::make_unique<Bounce> (buildGraph (true), range, sampleRate(), Bounce::Format::exact, a->temp->getFile());
        a->render->start();
    }

    a->ask = std::move (ask);
    const auto title = a->title;
    analysing = std::move (a);
    return Result::good ("analysing " + title);
}

void App::pollAnalysis()
{
    if (analysing == nullptr)
        return;

    auto& a = *analysing;
    juce::String error;

    if (a.job == nullptr)
    {
        if (! a.render->isDone())
        {
            if (! a.ask.call.has_value())
            {
                message = "analysing " + a.title + " " + juce::String (juce::roundToInt (a.render->progress() * 100.0f)) + L"% \x00b7 esc cancels";
                messageIsError = false;
            }

            return;
        }

        if (a.render->succeeded())
        {
            a.job = std::make_unique<AnalysisJob> (a.temp->getFile(), a.title, a.sections, a.picture);
            a.job->startThread();
            return;
        }

        error = a.render->errorMessage();
    }
    else if (! a.job->isDone())
        return;
    else
        error = a.job->errorMessage();

    const auto done = std::exchange (analysing, nullptr);

    if (error.isEmpty())
        lastAnalysis = done->job->result();

    if (! done->ask.call.has_value())
    {
        if (error.isNotEmpty())
        {
            say (Result::fail ("couldn't analyse: " + error));
            return;
        }

        say (Result::good (lastAnalysis->summary() + L" \x00b7 " + done->picture.getFullPathName()));

        if (interactive)
            done->picture.startAsProcess(); // in whatever shows pictures

        return;
    }

    // An agent's, maybe in a closed session's copy: the taw it asked answers.
    auto answer = agents::Answer::fail ("failed", "couldn't analyse: " + error);

    if (error.isEmpty())
    {
        answer = agents::Answer::good (lastAnalysis->summary(), lastAnalysis->json());
        answer.data.getDynamicObject()->setProperty ("picture", done->picture.getFullPathName());
    }

    auto& host = liveApp != nullptr ? *liveApp : *this;
    host.noteAgentCall (*done->ask.call, answer);

    if (host.agentServer != nullptr)
        host.agentServer->answer (*done->ask.call, answer);
}

Result App::revealBounces (const juce::String& arg)
{
    if (session == nullptr)
        return Result::fail ("no session open");

    auto s = session->tree();

    if (arg == "on" || arg == "off")
    {
        beginEdit ("bounce reveal");
        s.setProperty (ids::bounceReveal, arg == "on", um());
        return Result::good (arg == "on" ? L"each bounce opens in the file explorer \x00b7 bounces off stops it"
                                         : L"bounces stay put \x00b7 bounces opens the folder");
    }

    if (arg.isNotEmpty())
        return Result::fail ("bounces [on|off]");

    const auto folder = session->folder().getChildFile (s[ids::bounceFolder].toString());

    // The latest bounce, picked out in its folder; else just the folder.
    if (lastBounce.existsAsFile() && lastBounce.getParentDirectory() == folder)
        lastBounce.revealToUser();
    else if (folder.isDirectory())
        folder.startAsProcess();
    else
        return Result::fail ("nothing bounced yet \x00b7 select a range, then b");

    return Result::good ("opened " + folder.getFullPathName());
}

//==============================================================================
// Video: the picture, in its own window, following the playhead

juce::File App::videoFile() const
{
    if (session == nullptr)
        return {};

    const auto path = session->tree()[ids::videoFile].toString();
    return path.isEmpty() ? juce::File() : session->folder().getChildFile (path);
}

// Runs on the video's decoder thread: reads only the engine's atomics and videoClock. Rolling,
// it's what you hear (the playhead less the mix's delay compensation and the device's output
// latency); stopped, the cursor.
double App::videoSeconds()
{
    const auto& c = videoClock;
    const auto pos = engine.isRolling() ? juce::jmax (c.playFrom.load(), engine.playhead() - c.lateBy.load())
                                        : engine.targetPosition();
    return (double) (pos - c.start.load()) / c.rate.load() - c.offset.load();
}

void App::syncVideo()
{
    const auto want = opening == nullptr && closing == nullptr ? videoFile() : juce::File();

    if (want == juce::File())
    {
        video.reset();
        videoFailed.clear();

        if (topLane == TopLane::video) // its row went with it
            topLane = TopLane::ruler;

        return;
    }

    auto s = session->tree();

    if (video == nullptr || video->file() != want)
    {
        if (videoFailed == want.getFullPathName())
            return;

        // Another file in a window that's open (a new version, undo): the same window, where it is.
        const bool reuse = video != nullptr;
        auto player = reuse ? std::move (video) : std::make_unique<VideoPlayer> ([this] { return videoSeconds(); });
        juce::String error;

        if (! player->open (want, error))
        {
            videoFailed = want.getFullPathName();
            video.reset();
            say (Result::fail (error));
            return;
        }

        if (! reuse)
            player->restoreWindowState (s[ids::videoWindow].toString());

        video = std::move (player);
        videoFailed.clear();
    }

    auto& c = videoClock;
    const auto fps = juce::jmax (1.0, video->info().fps);
    int outputLatency = 0;

    if (auto* d = engine.devices().getCurrentAudioDevice())
        outputLatency = d->getOutputLatencyInSamples();

    c.rate = sampleRate();
    c.start = (juce::int64) s[ids::videoStart];
    c.offset = (int) s[ids::videoOffset] / fps;
    c.lateBy = mixLatency + outputLatency;
    c.playFrom = playFrom;

    // Its close button hides it until "video" or the next open. Not saved: Windows closes every
    // window this way on shutdown (and taskkill), which mustn't turn the picture off for good.
    if (video->takeCloseRequest())
        videoClosed = true;

    if (const bool shown = (bool) s[ids::videoShown] && ! videoClosed; video->isVisible() != shown)
        video->setVisible (shown);

    // It's only a view: the keyboard stays with taw.
    if (video->hasKeyboard())
        console.focusTerminal();
}

juce::int64 App::videoStartPos() const
{
    return session != nullptr ? (juce::int64) session->tree()[ids::videoStart] : 0;
}

juce::int64 App::videoLength() const
{
    return video != nullptr ? (juce::int64) std::llround (video->info().duration * sampleRate()) : 0;
}

double App::samplesPerFrame() const
{
    return sampleRate() / (video != nullptr && video->info().fps > 0.0 ? video->info().fps : 30.0);
}

// Frame k starts at start + k frames; its first sample is the one at or after that (the decoder
// shows a frame from its timestamp on, so that sample shows it).
juce::int64 App::frameStart (juce::int64 pos) const
{
    const auto spf = samplesPerFrame();
    const auto start = videoStartPos();
    auto k = std::floor ((double) (pos - start) / spf + 1.0e-9);

    // pos can sit before its frame's first sample when frames don't fall on whole samples.
    if (start + (juce::int64) std::ceil (k * spf - 1.0e-6) > pos)
        k -= 1.0;

    return start + (juce::int64) std::ceil (k * spf - 1.0e-6);
}

juce::String App::videoTimecode (juce::int64 pos) const
{
    if (video == nullptr)
        return {};

    const auto fps = video->info().fps;
    const auto nominal = juce::jmax (1, juce::roundToInt (fps)); // non-drop: 29.97 counts in 30s
    const auto frames = (juce::int64) std::floor ((double) (frameStart (pos) - videoStartPos()) / samplesPerFrame() + 0.5);
    const auto a = std::abs (frames);
    const auto secs = a / nominal;
    auto tc = juce::String (secs / 60) + ":" + juce::String (secs % 60).paddedLeft ('0', 2) + ":" + juce::String (a % nominal).paddedLeft ('0', 2);

    if (secs >= 3600)
        tc = juce::String (secs / 3600) + ":" + juce::String ((secs / 60) % 60).paddedLeft ('0', 2) + ":" + juce::String (secs % 60).paddedLeft ('0', 2) + ":"
             + juce::String (a % nominal).paddedLeft ('0', 2);

    return frames < 0 ? "-" + tc : tc;
}

// The video row: a frame at a time (a second with ctrl), from the cursor or the selection's
// moving end. Left from inside a frame goes to its start first.
Result App::stepFrame (int direction, bool second, bool extendSelection)
{
    if (video == nullptr)
        return Result::fail ("no video");

    const auto spf = samplesPerFrame();
    const auto start = videoStartPos();
    const auto from = extendSelection && timeAnchor >= 0 ? timeHead : cursor;
    const auto here = frameStart (from);
    const auto k = std::llround ((double) (here - start) / spf);
    const auto step = second ? (juce::int64) juce::jmax (1, juce::roundToInt (video->info().fps)) : (juce::int64) 1;
    const auto target = direction > 0 ? k + step : (from > here ? k - (step - 1) : k - step);
    const auto pos = start + (juce::int64) std::ceil ((double) target * spf - 1.0e-6);

    moveTo (juce::jmax<juce::int64> (0, frameStart (juce::jmax<juce::int64> (0, pos))), extendSelection); // not before the session
    return Result::good();
}

juce::String App::videoStartText() const
{
    const auto start = (juce::int64) session->tree()[ids::videoStart];

    if (start == 0)
        return "the session start";

    if (start < 0)
        return "-" + formatTime (-start) + " (before the session start)";

    return formatTime (start) + " (bar " + formatBars (start) + ")";
}

static juce::String videoSecondsText (const VideoInfo& info)
{
    return juce::String (info.duration, 1) + " s";
}

// "video refresh", or a change on disk that has settled: the same file opened again, in the same
// window, with the same start and offset; the clock puts it where the playhead is. It's opened
// on the side first, so a file that won't open (still being written) leaves the picture alone.
Result App::reloadVideo (bool automatic)
{
    const auto file = videoFile();

    if (file == juce::File())
        return Result::fail (L"no video \x00b7 video <file> adds one (mp4)");

    if (! file.existsAsFile())
        return Result::fail ("the video's file is missing: " + file.getFullPathName());

    VideoDecoder probe;
    juce::String error;

    if (! probe.open (file, error))
        return Result::fail ("can't reload the video (" + error + L")"
                             + (automatic ? juce::String() : juce::String (L" \x00b7 still being written? video refresh again when it's done")));

    videoWatch.path = file.getFullPathName();
    videoWatch.file.reset (FileSettle::stampOf (file));
    videoWatch.toldWaiting = false;
    videoFailed.clear(); // one that wouldn't open is tried again

    if (video != nullptr && video->file() == file && ! video->open (file, error))
    {
        video.reset();
        videoFailed = file.getFullPathName();
        return Result::fail (error);
    }

    // No player yet (it wouldn't open before): syncVideo opens it this frame.
    return Result::good ("video reloaded: " + file.getFileName() + " (" + videoSecondsText (probe.info()) + ")");
}

// "video latest", or follow: the session's video is another file now, start and offset kept.
// to by value: it may be videoWatch.newer, which is cleared here.
Result App::switchVideo (juce::File to, bool automatic)
{
    VideoDecoder probe;
    juce::String error;

    if (! probe.open (to, error))
        return Result::fail ("not ready yet (" + error + ")");

    if (automatic)
        beginEdit ("video follow"); // typed, it's the command line's own step

    const auto path = to.isAChildOf (session->folder()) ? to.getRelativePathFrom (session->folder()).replaceCharacter (juce::File::getSeparatorChar(), '/') : to.getFullPathName();
    session->tree().setProperty (ids::videoFile, path, um());
    videoFailed.clear();
    videoWatch.path = to.getFullPathName();
    videoWatch.file.reset (FileSettle::stampOf (to));
    videoWatch.newer = juce::File();
    videoWatch.toldWaiting = false;

    if (automatic)
        videoWatch.followedTo = to.getFullPathName();

    return Result::good (L"video \x2192 " + to.getFileName() + " (" + videoSecondsText (probe.info()) + L") \x00b7 undo goes back"
                         + (automatic ? juce::String (L" \x00b7 video follow off stops this") : juce::String()));
}

// Every frame, cheaply: the file's size and time twice a second, its folder every two seconds
// (follow). A render is written a bit at a time and may be locked meanwhile, so a change counts
// once the file has held still for 1.5 s and opens. Never while taw plays or records: it waits
// for the stop (the audio is never touched either way; this keeps the screen smooth).
void App::watchVideo (juce::int64 nowMs)
{
    if (session == nullptr || opening != nullptr || closing != nullptr)
        return;

    if (nowMs < 0)
        nowMs = (juce::int64) juce::Time::getMillisecondCounterHiRes();

    auto& w = videoWatch;

    if (nowMs < w.nextCheck)
        return;

    w.nextCheck = nowMs + 500;
    const auto file = videoFile();

    if (file == juce::File())
    {
        w.path.clear();
        w.newer = juce::File();
        return;
    }

    // Another file (added, undo, a session opened): as it is now is what's loaded.
    if (w.path != file.getFullPathName())
    {
        w.path = file.getFullPathName();
        w.file.reset (FileSettle::stampOf (file));
        w.newer = juce::File();
        w.toldWaiting = false;
        return;
    }

    const bool busy = engine.isRolling() || recording;

    auto waitForStop = [&] (const juce::String& what)
    {
        if (! w.toldWaiting)
            say (Result::good (what + " when taw stops"));

        w.toldWaiting = true;
    };

    // Given up on after 20 s held still and not opening (a broken file): until it changes again.
    auto failed = [&] (FileSettle& f, const Result& r)
    {
        if (nowMs - f.since > 20000)
        {
            f.accept();
            say (r);
        }
        else
            w.nextCheck = nowMs + 2000; // still being written: try again in a moment
    };

    // The file itself, rendered again.
    if (w.file.settled (FileSettle::stampOf (file), nowMs))
    {
        if (busy)
            waitForStop ("the video changed on disk: it reloads");
        else if (auto r = reloadVideo (true); r.ok)
            say (r);
        else
            failed (w.file, r);

        return;
    }

    if (! (bool) session->tree()[ids::videoFollow])
    {
        w.newer = juce::File();
        return;
    }

    // Follow: a higher version beside it.
    if (nowMs >= w.nextScan)
    {
        w.nextScan = nowMs + 2000;
        const auto latest = latestVideoVersion (file);

        if (latest == file || latest.getFullPathName() == w.followedTo)
            w.newer = juce::File();
        else if (latest != w.newer)
        {
            w.newer = latest;
            w.newerFile.reset ({}); // whatever's there is a change, to settle
        }
    }

    if (w.newer != juce::File() && w.newerFile.settled (FileSettle::stampOf (w.newer), nowMs))
    {
        if (busy)
            waitForStop (w.newer.getFileName() + " is rendered: video follow switches to it");
        else if (auto r = switchVideo (w.newer, true); r.ok)
            say (r);
        else
            failed (w.newerFile, Result::fail (w.newer.getFileName() + ": " + r.message));
    }
}

// video <file> | video (show/hide) | video at <position> | video offset <frames> | video remove
// | video refresh (r) | video latest | video follow [on|off]
Result App::videoCommand (const juce::StringArray& args, const juce::String& rest)
{
    auto s = session->tree();
    const auto first = args[0].toLowerCase();
    const bool have = videoFile() != juce::File();

    if (rest.isEmpty())
    {
        if (! have)
            return Result::fail (L"no video \x00b7 video <file> adds one (mp4)");

        const bool show = video != nullptr ? ! video->isVisible() : ! (bool) s[ids::videoShown];
        s.setProperty (ids::videoShown, show, nullptr); // a window, not an edit
        videoClosed = false;
        return Result::good (show ? juce::String ("video shown") : juce::String (L"video hidden \x00b7 video shows it"));
    }

    // The file rendered again: "video refresh" opens it again; "video latest" takes its newest
    // version (name_v003.mp4); "video follow" does that by itself when one's rendered.
    if (args.size() == 1 && (first == "refresh" || first == "r" || first == "reload"))
        return reloadVideo();

    if (args.size() == 1 && first == "latest")
    {
        if (! have)
            return Result::fail (L"no video \x00b7 video <file> adds one (mp4)");

        const auto file = videoFile();

        if (videoVersion (file.getFileName()).number < 0)
            return Result::fail (file.getFileName() + L" has no version number \x00b7 video latest needs one, like name_v001.mp4");

        const auto latest = latestVideoVersion (file);

        if (latest == file && ! file.existsAsFile())
            return Result::fail ("the video's file is missing, and no other version is there: " + file.getFullPathName());

        if (latest == file)
            return Result::good (file.getFileName() + L" is the latest version \x00b7 video refresh reloads it");

        return switchVideo (latest);
    }

    if (first == "follow" && args.size() <= 2)
    {
        const auto a = args[1].toLowerCase();

        if (a.isNotEmpty() && a != "on" && a != "off")
            return Result::fail (L"video follow on \x00b7 video follow off");

        const bool on = a.isEmpty() ? ! (bool) s[ids::videoFollow] : a == "on";
        s.setProperty (ids::videoFollow, on, um());
        videoWatch.followedTo.clear();
        videoWatch.newer = juce::File();
        videoWatch.nextScan = 0;

        if (! on)
            return Result::good (L"video follow off \x00b7 video latest switches by hand");

        auto said = juce::String (L"video follow on \x00b7 a newer version (name_v002.mp4) is switched to once it's rendered");

        if (have && videoVersion (videoFile().getFileName()).number < 0)
            said << L" \x00b7 " << videoFile().getFileName() << " has no version number to follow";

        return Result::good (said);
    }

    if (first == "remove" || first == "rm")
    {
        if (! have)
            return Result::fail ("no video");

        const auto name = videoFile().getFileName();
        s.removeProperty (ids::videoFile, um());
        return Result::good (L"removed the video " + name + L" \x00b7 undo puts it back");
    }

    if (first == "at")
    {
        if (! have)
            return Result::fail (L"no video \x00b7 video <file> adds one (mp4)");

        // video at 5 | video at 1:30 | video at -0:05 (before the session: skips a slate)
        auto spec = rest.fromFirstOccurrenceOf (args[0], false, true).trim();
        const bool before = spec.startsWithChar ('-');
        juce::int64 pos = 0;

        if (before)
            spec = spec.substring (1).trim();

        if (auto r = parsePosition (spec, pos); r.failed())
            return Result::fail (L"video at 5 \x00b7 video at 1:30 \x00b7 video at -0:05");

        s.setProperty (ids::videoStart, before ? -pos : pos, um());
        return Result::good ("the video starts at " + videoStartText());
    }

    if (first == "offset")
    {
        if (args[1].isEmpty() || ! args[1].trimCharactersAtStart ("+-").containsOnly ("0123456789"))
            return Result::fail (L"video offset 2 shows the picture 2 frames late \x00b7 -2 early");

        const auto frames = juce::jlimit (-100, 100, args[1].getIntValue());
        s.setProperty (ids::videoOffset, frames, um());
        return Result::good (frames == 0 ? juce::String ("the picture is on time")
                                         : "the picture is shown " + juce::String (std::abs (frames)) + (std::abs (frames) == 1 ? " frame " : " frames ")
                                               + (frames > 0 ? "late" : "early"));
    }

    // A file: it replaces any video, starting at the session start.
    const auto file = Import::resolve (rest, session->folder());
    VideoDecoder probe;
    juce::String error;

    if (! probe.open (file, error))
        return Result::fail (error);

    const auto& info = probe.info();
    const auto path = file.isAChildOf (session->folder()) ? file.getRelativePathFrom (session->folder()).replaceCharacter (juce::File::getSeparatorChar(), '/') : file.getFullPathName();
    s.setProperty (ids::videoFile, path, um());
    s.setProperty (ids::videoStart, (juce::int64) 0, um());
    s.setProperty (ids::videoShown, true, nullptr);
    videoFailed.clear();

    const auto mins = (int) (info.duration / 60.0);
    const auto secs = juce::roundToInt (info.duration - mins * 60.0);
    return Result::good ("video " + file.getFileName() + L" \x00b7 " + juce::String (info.width) + "x" + juce::String (info.height) + " "
                         + juce::String (info.fps, info.fps == std::round (info.fps) ? 0 : 3) + " fps " + juce::String (mins) + ":"
                         + juce::String (secs).paddedLeft ('0', 2) + L" \x00b7 starts at the session start (video at <bar> moves it)");
}

//==============================================================================
// Navigation

double App::sampleRate() const
{
    if (session != nullptr)
        return session->sampleRate();

    if (auto* d = const_cast<App*> (this)->engine.devices().getCurrentAudioDevice())
        return d->getCurrentSampleRate();

    return 44100.0;
}

double App::samplesPerColumn() const
{
    // Grid on: one column per beat. Grid off: half a second. Each zoom step doubles or halves.
    const auto base = (session != nullptr && session->gridOn()) ? session->samplesPerBeat() : sampleRate() * 0.5;
    return base * std::pow (2.0, zoomLevel);
}

void App::nudge (int direction, Step step, bool extendSelection)
{
    if (session == nullptr)
        return;

    const bool selecting = extendSelection && timeAnchor >= 0;

    // Selections grow from their moving end; otherwise the cursor moves. Never the playhead:
    // during playback the arrows place the cursor and select, while the music keeps going.
    const auto from = selecting ? timeHead : cursor;
    // Plain steps follow the grid lines on screen, so they shrink as you zoom in (a bar, a beat,
    // an 8th...). Fine (alt) steps follow the grid division: a beat, or a 16th after "grid 16".
    const bool fine = step == Step::Fine || step == Step::FineLarge;
    const auto times = (step == Step::Large || step == Step::FineLarge) ? 4.0 : 1.0;
    const auto unit = times * (session->gridOn() ? (fine ? session->samplesPerBeat() * hitStepBeats() : gridSpacing().finest())
                                                 : (fine ? 0.1 : 1.0) * sampleRate());
    double to;

    if (session->gridOn())
    {
        // Snap to the grid in the direction of travel.
        const auto units = (double) from / unit;
        // Grid lines can fall between samples (99 bpm: a beat is 26727.27 samples), so a position
        // within half a sample of a line counts as on it.
        const auto slack = 0.5 / unit;
        to = direction > 0 ? (std::floor (units + slack) + 1) * unit : (std::ceil (units - slack) - 1) * unit;
    }
    else
    {
        to = (double) from + direction * unit;
    }

    moveTo (juce::jmax<juce::int64> (0, std::llround (to)), extendSelection);
}

void App::moveTo (juce::int64 pos, bool extendSelection)
{
    // The cursor (and the selection) move; the playhead never does. Stopped, the cursor is where
    // play starts. Rolling, it's where pastes land, and stop leaves you there.
    if (extendSelection)
    {
        if (timeAnchor < 0)
            timeAnchor = cursor;

        timeHead = pos;
    }
    else
    {
        clearTimeSelection();
    }

    if (engine.isRolling())
    {
        cursorMovedWhileRolling = true;
        cursorMovedAt = juce::Time::getMillisecondCounterHiRes();
    }

    setCursor (pos); // rides the selection's moving end so it stays in view
}

void App::setCursor (juce::int64 pos)
{
    cursor = juce::jmax<juce::int64> (0, pos);

    if (! engine.isRolling())
        engine.seek (cursor);

    keepInView (cursor);
}

void App::keepInView (juce::int64 pos)
{
    const auto span = (juce::int64) (samplesPerColumn() * laneColumns());

    if (pos < viewStart || pos >= viewStart + span)
    {
        // Page so the position sits a quarter of the way in, aligned to a column.
        const auto spc = samplesPerColumn();
        viewStart = juce::jmax<juce::int64> (0, (juce::int64) (std::floor (((double) pos - (double) span / 4.0) / spc) * spc));
    }
}

void App::focusTrack (int index, bool extendSelection)
{
    if (session == nullptr)
        return;

    const auto n = session->numTracks();

    if (extendSelection)
    {
        if (n == 0)
            return;

        // Track selections cover tracks only, never the mix.
        if (trackAnchor < 0)
            trackAnchor = juce::jmin (focused, n - 1);

        focused = juce::jlimit (0, n - 1, index);
        focusedLane = -1;
        return;
    }

    trackAnchor = -1;
    topLane = TopLane::none;
    selectedMarker = {};
    focused = juce::jlimit (0, n, index); // n = the mix row
    focusedLane = -1;

    // A member of a folded kit: the kit opens, so you can see where you are.
    if (trackHidden (focused))
        session->track (kitOf (focused)).setProperty (ids::folded, false, nullptr);
}

// The track above or below, past the members of folded kits (-1 / numTracks when there's none).
int App::nextShownTrack (int from, int direction) const
{
    auto t = from + direction;

    while (session != nullptr && t >= 0 && t < session->numTracks() && trackHidden (t))
        t += direction;

    return t;
}

bool App::handleHelpKey (const Key& k)
{
    if (! helpVisible || ! commandLine.isEmpty() || k.ctrl || k.alt)
        return false;

    const bool back = k.code == Key::Left || (k.code == Key::Tab && k.shift);

    if (back || k.code == Key::Right || k.code == Key::Tab)
    {
        helpPage = (helpPage + (back ? helpPages - 1 : 1)) % helpPages;
        return true;
    }

    if (k.code == Key::Char && k.ch >= '1' && k.ch < '1' + helpPages)
    {
        helpPage = (int) (k.ch - '1');
        return true;
    }

    return false;
}

bool App::mixFocused() const
{
    return session != nullptr && ! onTopLane() && focused >= session->numTracks();
}

// Up from the first track: the video row (when there's a video), the bar row, then the markers
// row. Down comes back the same way. Shift only ever selects tracks, so it stops at the first one.
void App::focusUp (bool extendSelection)
{
    // Up through a track's lanes to its own row; from a track, onto the last lane of the one above.
    if (topLane == TopLane::none && focusedLane >= 0 && ! extendSelection)
    {
        --focusedLane;
        return;
    }

    const auto above = nextShownTrack (focused, -1);

    if (topLane == TopLane::none && above >= 0 && ! extendSelection && lanesUnder (above) > 0)
    {
        const auto lanes = lanesUnder (above);
        focusTrack (above);
        focusedLane = lanes - 1;
        return;
    }

    if (topLane == TopLane::ruler)
        topLane = TopLane::markers;
    else if (topLane == TopLane::video)
        topLane = TopLane::ruler;
    else if (topLane == TopLane::none && above < 0 && ! extendSelection)
        topLane = videoLane() ? TopLane::video : TopLane::ruler, trackAnchor = -1;
    else if (topLane == TopLane::none)
        focusTrack (std::max (0, above), extendSelection);
}

void App::focusDown (bool extendSelection)
{
    // Down from a track's row through its open lanes, then on to the next track (the Mix row:
    // through the mix's lanes under it).
    if (topLane == TopLane::none && ! extendSelection && session != nullptr && focused <= session->numTracks()
        && focusedLane + 1 < lanesUnder (ioTrack()))
    {
        ++focusedLane;
        trackAnchor = -1;
        return;
    }

    if (topLane == TopLane::markers)
        topLane = TopLane::ruler, selectedMarker = {};
    else if (topLane == TopLane::ruler && videoLane())
        topLane = TopLane::video;
    else if (topLane == TopLane::ruler || topLane == TopLane::video)
        topLane = TopLane::none, focused = 0;
    else
        focusTrack (nextShownTrack (focused, 1), extendSelection);
}

bool App::tappingTempo() const
{
    if (session == nullptr || ! commandLine.startsWithIgnoreCase ("bpm "))
        return false;

    const auto rest = commandLine.substring (4);
    return rest.isEmpty() || rest.containsOnly ("0123456789.");
}

// Each t is a beat. The tempo is the average gap over the last eight taps; a pause of two seconds
// starts over. It's written into the line ("bpm 121"), so enter sets it, as if typed.
void App::tapTempo()
{
    const auto now = juce::Time::getMillisecondCounterHiRes();

    // A pause, or a line the last tap didn't write (typed over, or a new bpm): start over.
    if (! tapTimes.empty() && (now - tapTimes.back() > 2000.0 || commandLine != tappedLine))
        tapTimes.clear();

    tapTimes.push_back (now);

    if (tapTimes.size() > 8)
        tapTimes.erase (tapTimes.begin());

    if (tapTimes.size() < 2)
    {
        commandLine = tappedLine = "bpm ";
        say (Result::good (L"tap \x00b7 keep tapping t on the beat"));
        return;
    }

    const auto gap = (tapTimes.back() - tapTimes.front()) / (double) (tapTimes.size() - 1);
    const auto bpm = juce::jlimit (20.0, 400.0, std::round (60000.0 / gap));
    commandLine = tappedLine = "bpm " + juce::String ((int) bpm);
    say (Result::good ("tap " + juce::String ((int) tapTimes.size()) + L" \x00b7 " + juce::String ((int) bpm)
                       + L" bpm \x00b7 enter sets it \x00b7 esc leaves it"));
}

bool App::playPads (float velocity, bool repeat)
{
    if (session == nullptr)
        return false;

    std::vector<int> armed;

    for (int i = 0; i < session->numTracks(); ++i)
        if (Session::isSampleTrack (session->track (i)) && (bool) session->track (i)[ids::armed])
            armed.push_back (i);

    if (armed.empty())
        return false;

    if (repeat)
        return true;

    // While recording, the hit goes where you heard the music when you pressed: the playhead
    // is what's being sent out now, which reaches your ears an output latency later.
    const bool rec = recording && engine.isRolling() && engine.countInRemaining() == 0; // not while counting in
    double beat = 0.0;
    bool landsAhead = false;

    if (rec)
    {
        beat = recordedBeat (engine.playhead(), engine.loopWrapCount());

        if ((bool) session->tree()[ids::inputQuantize])
        {
            const auto step = session->fineStepBeats();
            beat = std::round (beat / step) * step;
            // Snapped to a step that hasn't played yet: the timeline will play it on time.
            landsAhead = beat * session->samplesPerBeat() > (double) engine.playhead();
        }

        beginEdit ("record hits", "pads");
    }

    for (auto t : armed)
    {
        if (! landsAhead)
            engine.triggerPad (t, velocity);

        if (rec)
            addHit (t, beat, velocity);
    }

    return true;
}

Result App::quantizeHits (const juce::String& argIn, const std::vector<int>& tracks)
{
    const auto arg = argIn.trim().toLowerCase();

    if (arg == "input" || arg == "in")
    {
        const bool on = ! (bool) session->tree()[ids::inputQuantize];
        session->tree().setProperty (ids::inputQuantize, on, um());
        return Result::good (on ? L"input quantize on \x00b7 recorded hits and notes snap to the grid step" : L"input quantize off \x00b7 hits and notes land as played");
    }

    // quantize [percent]: hits in the time selection (or the whole track) on the selected or
    // focused sample tracks move that far toward the nearest grid step.
    const auto strength = arg.isEmpty() ? 1.0 : juce::jlimit (0.0, 1.0, arg.getDoubleValue() / 100.0);

    if (arg.isNotEmpty() && ! arg.containsOnly ("0123456789."))
        return Result::fail (L"snap, snap 50 (percent) or snap input \x2014 the step is the grid's: grid 16");

    const auto step = session->fineStepBeats();
    const auto spb = session->samplesPerBeat();
    const bool ranged = hasTimeSelection();
    const auto range = timeSelection();
    int moved = 0;

    for (auto t : tracks)
    {
        auto track = session->track (t);

        // Note starts on instrument tracks (a note keeps its length), in the clips they play in;
        // one snapped back past its clip's start takes the clip with it.
        for (const auto& p : Session::placedNotes (track))
        {
            const auto pos = (juce::int64) std::llround (p.start * spb);

            if (ranged && ! range.contains (pos))
                continue;

            const auto target = std::round (p.start / step) * step;

            if (std::abs (target - p.start) > 1e-9)
            {
                const auto to = p.start + (target - p.start) * strength;
                Session::growMidiClip (p.clip, to, to, um());
                auto note = p.node;
                note.setProperty (ids::beat, (double) note[ids::beat] + (to - p.start), um());
                ++moved;
            }
        }

        // Hits on sample tracks.
        if (! Session::isSampleTrack (track))
            continue;

        // In their clips, as notes are: one snapped back past its clip's start takes the clip with it.
        for (const auto& h : Session::placedHits (track))
        {
            const auto pos = (juce::int64) std::llround (h.beat * spb);

            if (ranged && ! range.contains (pos))
                continue;

            const auto target = std::round (h.beat / step) * step;

            if (std::abs (target - h.beat) > 1e-9)
            {
                const auto to = h.beat + (target - h.beat) * strength;
                Session::growMidiClip (h.clip, to, to + 1.0 / 1024.0, um());
                auto node = h.node;
                node.setProperty (ids::beat, (double) node[ids::beat] + (to - h.beat), um());
                ++moved;
            }
        }
    }

    if (moved == 0)
        return Result::good (L"nothing to move \x00b7 already on the grid (or no sample or instrument track here)");

    return Result::good ("quantized " + juce::String (moved) + (moved == 1 ? " hit or note" : " hits and notes") + " to 1/"
                         + session->tree()[ids::gridDiv].toString()
                         + (strength < 1.0 ? " at " + juce::String ((int) std::round (strength * 100)) + "%" : juce::String()));
}

double App::hitStepBeats() const
{
    const auto division = session->fineStepBeats();
    const auto shown = gridSpacing().finest() / session->samplesPerBeat();
    return shown > 0.0 ? juce::jmin (division, shown) : division;
}

App::GridSpacing App::gridSpacing() const
{
    GridSpacing g;

    if (session == nullptr || ! session->gridOn())
        return g;

    // Lines at least this many columns apart, so the view never fills with them.
    constexpr double minColumns = 4.0;
    const auto spc = samplesPerColumn();
    g.bars = session->samplesPerBar();

    while (g.bars < spc * minColumns)
        g.bars *= 2.0; // zoomed far out: every 2, 4, 8 bars

    if (juce::exactlyEqual (g.bars, session->samplesPerBar())) // not zoomed out past a bar
        for (double step = session->samplesPerBeat(); step >= spc * minColumns && step > session->samplesPerBeat() / 16.0; step /= 2.0)
            g.sub = step; // beats, then halves, quarters, eighths of a beat

    return g;
}

juce::Range<juce::int64> App::timeSelection() const
{
    return juce::Range<juce::int64>::between (timeAnchor, timeHead);
}

std::vector<int> App::selectedTracks() const
{
    std::vector<int> out;

    if (trackAnchor >= 0 && session != nullptr)
        for (int i = juce::jmin (trackAnchor, focused); i <= juce::jmax (trackAnchor, focused) && i < session->numTracks(); ++i)
            out.push_back (i);

    return out;
}

std::vector<int> App::defaultTargets() const
{
    if (onTopLane() && session != nullptr)
    {
        std::vector<int> all ((size_t) session->numTracks());
        std::iota (all.begin(), all.end(), 0);
        return all;
    }

    if (auto sel = selectedTracks(); ! sel.empty())
        return sel;

    if (mixFocused())
        return {};

    return { focused };
}

juce::String formatDb (double db)
{
    return db <= -96.0 ? juce::String ("-inf") : (db > 0.0 ? "+" : "") + juce::String (db, 1);
}

Result App::setMixVolume (double db)
{
    db = juce::jlimit (-96.0, 12.0, db);
    session->tree().setProperty (ids::mixDb, db, um());
    flashValue (session->tree(), "vol");
    return Result::good ("mix " + formatDb (db) + " dB");
}

Result App::nudgeVolume (double deltaDb)
{
    if (session == nullptr)
        return Result::fail ("no session");

    const auto targets = defaultTargets();

    if (targets.empty())
        return setMixVolume ((double) session->tree()[ids::mixDb] + deltaDb);

    for (auto t : targets)
    {
        auto track = session->track (t);
        track.setProperty (ids::gainDb, juce::jlimit (-96.0, 12.0, (double) track[ids::gainDb] + deltaDb), um());
        flashValue (track, "vol");
    }

    const auto first = session->track (targets.front());
    return Result::good ((targets.size() == 1 ? first[ids::name].toString() : juce::String ((int) targets.size()) + " tracks") + " "
                         + formatDb (first[ids::gainDb]) + " dB");
}

void App::zoom (int delta)
{
    zoomLevel = juce::jlimit (-6, 8, zoomLevel + delta);
    keepInView (engine.isRolling() ? heardPlayhead() : cursor);
}

void App::loadSettings()
{
    const auto json = juce::JSON::parse (settingsFile());
    settingsSeen = json;

    if (const auto t = json["theme"].toString(); t == "light" || t == "grey")
        theme = t;

    if (json.hasProperty ("io"))
        ioVisible = (bool) json["io"];

    browserHover = (bool) json.getProperty ("browserHover", false);
    browserInTime = (bool) json.getProperty ("browserInTime", true);
    browserAxisX = std::max (0, browserAxisNames().indexOf (json["browserX"].toString()));
    browserAxisY = std::max (0, browserAxisNames().indexOf (json["browserY"].toString()));

    if ((browserAxisX == 0) != (browserAxisY == 0) || (browserAxisX != 0 && browserAxisX == browserAxisY))
        browserAxisX = browserAxisY = 0; // a half-saved pair: the sound-alike map

    dateSessionNames = (bool) json.getProperty ("dateNames", true);
    agentsOn = (bool) json.getProperty ("agents", true);
    editorFollow = (bool) json.getProperty ("editorFollow", true);

    if (const auto folder = json["sessionsFolder"].toString(); folder.isNotEmpty())
        sessionsFolder = juce::File (folder);
    newRate = newSessionRate();

    if (json.hasProperty ("auditionDb"))
        auditionDb = juce::jlimit (-60.0, 6.0, (double) json["auditionDb"]);

    if (const auto* off = json["midiOff"].getArray())
        for (const auto& name : *off)
            midiOff.add (name.toString());

    if (const auto kc = json["keycast"]; kc.isObject())
    {
        KeyCast::Style style;
        style.font = kc["font"].toString();
        KeyCast::parseColour (kc["color"].toString(), style.text);
        KeyCast::parseColour (kc["bg"].toString(), style.background);
        style.size = juce::jlimit (0.25, 4.0, (double) kc.getProperty ("size", 1.0));
        style.fade = juce::jlimit (0.0, 60.0, (double) kc.getProperty ("fade", 2.0));
        keycast.setStyle (style);
        keycast.restoreWindowState (kc["window"].toString());
        keycastShown = (bool) kc["shown"];
    }

    if (const auto c = json["cam"]; c.isObject())
    {
        camDevice = c["device"].toString();
        camMirror = (bool) c.getProperty ("mirror", true);
        camFill = (bool) c.getProperty ("fill", true);
        cam.setMirror (camMirror);
        cam.setFill (camFill);
        cam.restoreWindowState (c["window"].toString());
    }
}

void App::saveSettings() const
{
    if (background)
        return; // a closed session's copy: the settings are the live taw's

    auto* o = new juce::DynamicObject();
    o->setProperty ("theme", theme);
    o->setProperty ("io", ioVisible);
    o->setProperty ("auditionDb", auditionDb);
    o->setProperty ("dateNames", dateSessionNames);
    o->setProperty ("agents", agentsOn);
    o->setProperty ("editorFollow", editorFollow);
    o->setProperty ("sessionsFolder", sessionsFolder != juce::File() ? sessionsFolder.getFullPathName() : juce::String()); // empty: where taw starts
    o->setProperty ("newRate", newRate);
    o->setProperty ("browserHover", browserHover);
    o->setProperty ("browserInTime", browserInTime);
    o->setProperty ("browserX", browserAxisNames()[browserAxisX]);
    o->setProperty ("browserY", browserAxisNames()[browserAxisY]);

    juce::Array<juce::var> off;

    for (const auto& name : midiOff)
        off.add (name);

    o->setProperty ("midiOff", off);

    auto* kc = new juce::DynamicObject();
    const auto& style = keycast.style();
    kc->setProperty ("shown", keycastShown);
    kc->setProperty ("font", style.font);
    kc->setProperty ("color", KeyCast::colourText (style.text));
    kc->setProperty ("bg", KeyCast::colourText (style.background));
    kc->setProperty ("size", style.size);
    kc->setProperty ("fade", style.fade);
    kc->setProperty ("window", keycast.windowState());
    o->setProperty ("keycast", juce::var (kc));

    auto* c = new juce::DynamicObject();
    c->setProperty ("device", camDevice);
    c->setProperty ("mirror", camMirror);
    c->setProperty ("fill", camFill);
    c->setProperty ("window", cam.windowState());
    o->setProperty ("cam", juce::var (c));
    const juce::var mine (o);

    // Other taws share the file: write only what this one changed since it last read or wrote
    // it, over the file as it is now, so a setting changed in another taw meanwhile stays.
    auto merged = juce::JSON::parse (settingsFile());

    if (merged.getDynamicObject() == nullptr)
        merged = new juce::DynamicObject();

    for (const auto& p : o->getProperties())
        if (! settingsSeen.hasProperty (p.name) || juce::JSON::toString (p.value) != juce::JSON::toString (settingsSeen[p.name]))
            merged.getDynamicObject()->setProperty (p.name, p.value);

    settingsFile().replaceWithText (juce::JSON::toString (merged));
    settingsSeen = mine; // what wasn't written is what this taw saw anyway
}

// Keycast: shown when settings.json says so, unless its close button hid it this run. Only on
// screen in an interactive taw (headless runs never make the window).
void App::syncKeycast()
{
    if (keycast.takeCloseRequest())
        keycastClosed = true;

    if (const bool shown = interactive && keycastShown && ! keycastClosed; keycast.isVisible() != shown)
        keycast.setVisible (shown);

    keycast.tick();

    // It's only a view: the keyboard stays with taw.
    if (keycast.hasKeyboard())
        console.focusTerminal();
}

// keycast                 show / hide
// keycast font <name>     its font (alone: the default)
// keycast color <colour>  the keys' colour: #rrggbb or a name (white, yellow)
// keycast bg <colour>     the background
// keycast size 1.5        the text's scale (on top of the window's size)
// keycast fade 2          seconds before keys fade (0: they stay)
// keycast reset           the default look
Result App::keycastCommand (const juce::String& rest)
{
    const auto first = rest.upToFirstOccurrenceOf (" ", false, false).toLowerCase();
    const auto value = rest.fromFirstOccurrenceOf (" ", false, false).trim();
    auto style = keycast.style();
    juce::String said;

    if (first.isEmpty() || first == "on" || first == "off")
    {
        const bool show = first == "on" || (first.isEmpty() && ! (keycastShown && ! keycastClosed));
        keycastShown = show;
        keycastClosed = false;
        saveSettings();
        return Result::good (show ? juce::String (L"keycast shown \x00b7 drag its corner to size the keys")
                                  : juce::String (L"keycast hidden \x00b7 keycast shows it"));
    }

    if (first == "font")
    {
        if (value.isNotEmpty() && ! juce::Font::findAllTypefaceNames().contains (value, true))
            return Result::fail ("no font called " + value);

        // The installed name, as the system spells it.
        const auto names = juce::Font::findAllTypefaceNames();
        style.font = value.isEmpty() ? juce::String() : names[names.indexOf (value, true)];
        said = "keycast font " + (style.font.isEmpty() ? juce::String ("default (") + juce::Font::getDefaultMonospacedFontName() + ")" : style.font);
    }
    else if (first == "color" || first == "colour" || first == "bg" || first == "background")
    {
        const bool bg = first == "bg" || first == "background";
        juce::Colour c;

        if (! KeyCast::parseColour (value, c))
            return Result::fail ("not a colour: " + value + L" \x00b7 #rrggbb or a name (white, yellow, black)");

        (bg ? style.background : style.text) = c;
        said = juce::String (bg ? "keycast background " : "keycast color ") + KeyCast::colourText (c);
    }
    else if (first == "size")
    {
        if (! value.containsOnly ("0123456789.") || value.isEmpty())
            return Result::fail (L"keycast size 1.5 \x00b7 the text's scale, 0.25 to 4");

        style.size = juce::jlimit (0.25, 4.0, value.getDoubleValue());
        said = "keycast size " + juce::String (style.size, 2) + L" \x00b7 drag its corner for more";
    }
    else if (first == "fade")
    {
        if (! value.containsOnly ("0123456789.") || value.isEmpty())
            return Result::fail (L"keycast fade 2 \x00b7 seconds before keys fade (0: they stay)");

        style.fade = juce::jlimit (0.0, 60.0, value.getDoubleValue());
        said = style.fade <= 0.0 ? juce::String ("keycast keys stay") : "keycast keys fade after " + juce::String (style.fade, 1) + " s";
    }
    else if (first == "reset")
    {
        style = {};
        said = "keycast's look back to the default";
    }
    else
        return Result::fail (L"keycast \x00b7 keycast font|color|bg|size|fade|reset");

    // Changing its look shows it: that's what you're looking at.
    keycast.setStyle (style);
    keycastShown = true;
    keycastClosed = false;
    saveSettings();
    return Result::good (said);
}

// credits: who made what's in the session as it stands, written to credits.txt in its folder.
Result App::creditsCommand (bool reveal)
{
    if (session == nullptr)
        return Result::fail ("no session");

    credits.flush (Credits::human());
    const auto file = session->ownFolder().getChildFile ("credits.txt");

    if (! file.replaceWithText (Credits::report (session->tree(), session->name())))
        return Result::fail ("couldn't write " + file.getFullPathName());

    // The session's folder in the file explorer, credits.txt picked out in it.
    if (reveal && interactive)
        file.revealToUser();

    return Result::good (Credits::summary (session->tree()) + L" \x00b7 " + file.getFullPathName());
}

// Cam: its close button lets the camera go; a new picture is drawn once a frame.
void App::syncCam()
{
    if (cam.takeCloseRequest())
    {
        cam.hide();
        saveSettings(); // where its window was
    }

    cam.tick();

    // It's only a view: the keyboard stays with taw.
    if (cam.hasKeyboard())
        console.focusTerminal();
}

// cam               show / hide the camera's window
// cam list          the cameras attached
// cam 2, cam logi   that camera (its number in the list, or part of its name)
// cam mirror        left and right swapped, or not
// cam fill | fit    the picture fills the window (cropped), or all of it shows
Result App::camCommand (const juce::String& rest)
{
    if (! interactive)
        return Result::fail ("cam needs taw's screen");

    const auto first = rest.toLowerCase();
    const auto names = Cam::devices();

    auto show = [this] (const juce::String& said) -> Result
    {
        if (const auto error = cam.show (camDevice); error.isNotEmpty())
            return Result::fail (error);

        saveSettings();
        return Result::good (said.isNotEmpty() ? said : "cam: " + cam.device() + L" \x00b7 drag its corner to size it \x00b7 cam list, mirror, fill|fit");
    };

    if (first.isEmpty() || first == "on" || first == "off")
    {
        if (first == "off" || (first.isEmpty() && cam.isVisible()))
        {
            cam.hide();
            saveSettings();
            return Result::good (L"cam hidden, the camera is off \x00b7 cam shows it");
        }

        return show ({});
    }

    if (first == "list")
    {
        if (names.isEmpty())
            return Result::fail ("no camera found");

        juce::StringArray lines;

        for (int i = 0; i < names.size(); ++i)
            lines.add (juce::String (i + 1) + " " + names[i] + (names[i] == cam.device() ? " (on)" : ""));

        return Result::good ("cameras: " + lines.joinIntoString (juce::String (L" \x00b7 ")));
    }

    if (first == "mirror")
    {
        camMirror = ! camMirror;
        cam.setMirror (camMirror);
        return show (camMirror ? "cam mirrored" : "cam not mirrored");
    }

    if (first == "fill" || first == "fit")
    {
        camFill = first == "fill";
        cam.setFill (camFill);
        return show (camFill ? "cam fills its window (cropped to it)" : "cam shows the whole picture");
    }

    // A camera: its number in the list, or part of its name.
    int index = -1;

    if (rest.containsOnly ("0123456789"))
        index = rest.getIntValue() - 1;
    else
        for (int i = 0; i < names.size() && index < 0; ++i)
            if (names[i].containsIgnoreCase (rest))
                index = i;

    if (! juce::isPositiveAndBelow (index, names.size()))
        return Result::fail ("no camera " + rest + L" \x00b7 cam list shows them \x00b7 cam mirror, fill, fit, off");

    camDevice = names[index];
    return show ({});
}

// The markers row: the arrows (and tab) go marker to marker, selecting the one they land on and
// taking the cursor with them; with shift the time selection stretches to it instead.
Result App::stepMarker (int direction, bool extendSelection)
{
    if (session == nullptr)
        return Result::good();

    const auto from = extendSelection && timeAnchor >= 0 ? timeHead : cursor;
    juce::ValueTree best;

    for (const auto& m : session->tree())
        if (m.hasType (ids::MARKER))
        {
            const auto pos = (juce::int64) m[ids::position];
            const auto bestPos = best.isValid() ? (juce::int64) best[ids::position] : 0;

            if (direction > 0 ? (pos > from && (! best.isValid() || pos < bestPos))
                              : (pos < from && (! best.isValid() || pos > bestPos)))
                best = m;
        }

    if (! best.isValid())
        return Result::fail (direction > 0 ? "no more markers" : "no markers before this");

    moveTo ((juce::int64) best[ids::position], extendSelection);
    selectedMarker = best;
    return Result::good (extendSelection ? juce::String()
                                         : "marker " + best[ids::name].toString() + L" \x00b7 enter renames \x00b7 del deletes \x00b7 \x2193 back to the tracks");
}

// q / w: the cursor to the selection's start or end, centred in the view; the selection stays,
// so you can select, snap, q, and play to hear it. (No selection: centres on the cursor.)
void App::showSelectionEdge (bool end)
{
    const auto pos = hasTimeSelection() ? (end ? timeSelection().getEnd() : timeSelection().getStart()) : cursor;

    if (engine.isRolling())
        cursorMovedWhileRolling = true; // stop leaves you there, as with the arrows

    setCursor (pos);

    const auto spc = samplesPerColumn();
    const auto columns = laneColumns();
    const auto first = std::floor ((double) pos / spc) - columns / 2;
    viewStart = juce::jmax<juce::int64> (0, (juce::int64) (first * spc));
}

// Tab: the cursor to the next clip start or end on the selected (or focused) tracks. With
// shift, the selection stretches to it, so tab then shift+tab selects a whole clip.
Result App::moveToNextClipEdge (bool extendSelection)
{
    if (session == nullptr)
        return Result::good();

    const auto from = cursor;
    juce::int64 next = -1;
    auto consider = [&] (juce::int64 edge) { if (edge > from && (next < 0 || edge < next)) next = edge; };

    // On the markers row it hops marker to marker instead, selecting sections across every track.
    if (topLane == TopLane::markers)
        return stepMarker (+1, extendSelection);

    // On the video row: its start and end.
    if (topLane == TopLane::video && video != nullptr)
    {
        consider (juce::jmax<juce::int64> (0, videoStartPos()));
        consider (videoStartPos() + videoLength());

        if (next < 0)
            return Result::fail ("past the end of the video");

        moveTo (next, extendSelection);
        return Result::good();
    }

    // Clip starts and ends on audio tracks; each hit on sample tracks.
    for (auto t : defaultTargets())
    {
        const auto track = clipHolder (t); // the playlist lane you're on, else the track

        for (const auto& c : Session::clips (track))
        {
            consider ((juce::int64) c[ids::start]);
            consider ((juce::int64) c[ids::start] + (juce::int64) c[ids::length]);
        }

        if (Session::isSampleTrack (session->track (t)))
            for (const auto& h : Session::placedHits (track))
                consider (std::llround (h.beat * session->samplesPerBeat()));

        // MIDI and hit clip edges, and the notes in them.
        for (const auto& c : Session::beatClips (track))
        {
            consider (std::llround ((double) c[ids::beat] * session->samplesPerBeat()));
            consider (std::llround (Session::clipEnd (c) * session->samplesPerBeat()));
        }

        for (const auto& p : Session::placedNotes (track))
        {
            consider (std::llround (p.start * session->samplesPerBeat()));
            consider (std::llround (p.end * session->samplesPerBeat()));
        }
    }

    if (next < 0)
        return Result::fail (onTopLane() ? "no more clips or hits" : "nothing more on this track");

    moveTo (next, extendSelection);
    return Result::good();
}

juce::String App::formatBars (juce::int64 pos) const
{
    if (session == nullptr)
        return {};

    // Half a sample of slack, so a grid line that falls between samples reads as itself
    // (2.1.00, not 1.4.99).
    const auto beats = ((double) pos + 0.5) / session->samplesPerBeat();
    const auto bpb = session->beatsPerBar();
    const auto bar = (int) std::floor (beats / bpb) + 1;
    const auto beat = (int) std::floor (std::fmod (beats, (double) bpb)) + 1;
    const auto hundredths = (int) std::floor ((beats - std::floor (beats)) * 100.0);
    return juce::String (bar) + "." + juce::String (beat) + "." + juce::String (hundredths).paddedLeft ('0', 2);
}

juce::String App::formatTime (juce::int64 pos) const
{
    const auto secs = (double) pos / sampleRate();
    const auto minutes = (int) (secs / 60.0);
    const auto rest = secs - minutes * 60.0;
    return juce::String (minutes).paddedLeft ('0', 2) + ":" + juce::String (rest, 3).paddedLeft ('0', 6);
}

//==============================================================================
// Input

void App::handleKey (const Key& k)
{
    lastInputAt = juce::Time::getMillisecondCounterHiRes(); // the user's at it (agents keep off their cursor)
    dispatchKey (k);

    // After the key's done its job: if the command line has text, the key was typing.
    if (k.code != Key::Mouse)
        keycast.press (k, commandLine.isNotEmpty() || screenCommandOpen);
}

void App::dispatchKey (const Key& k)
{
    if (opening != nullptr || closing != nullptr)
        return; // keys wait until the session is open (or closed)

    // "Save changes?" takes every key until it's answered.
    if (closePrompt.has_value())
    {
        if (k.code != Key::Mouse)
            handleClosePromptKey (k);

        return;
    }

    // And an agent asking to open another session.
    if (sessionAsk.has_value())
    {
        if (k.code != Key::Mouse)
            handleSessionAskKey (k);

        return;
    }

    // So does an agent's tempo change waiting on what to do with the audio.
    if (tempoAsk.has_value())
    {
        if (k.code != Key::Mouse)
            handleTempoAskKey (k);

        return;
    }

    // Anything but more dragging ends a clip's drag (the button let go, or a key, or a press).
    if (! (k.code == Key::Mouse && k.drag))
    {
        finishClipDrag();

        if (k.code == Key::Mouse && k.release)
            return;
    }

    if (k.code == Key::Mouse)
    {
        if (mode == Mode::Main)
            handleMouse (k);

        return;
    }

    // ctrl+v (taw's clip, or the clipboard's text), ctrl+shift+v and shift+insert (always text),
    // wherever a line takes typing.
    if (bool textOnly = false; isPasteKey (k, textOnly) && mode != Mode::DevicePicker)
    {
        pasteKey (textOnly);
        return;
    }

    switch (mode)
    {
        case Mode::Main:           handleMainKey (k); break;
        case Mode::DevicePicker:   handleDevicePickerKey (k); break;
        case Mode::TemplatePicker: handleTemplatePickerKey (k); break;
        case Mode::Hub:            handleHubPageKey (k); break;
    }
}

// The mouse in the terminal. A click on a lane focuses its track and puts the cursor there (as
// in Pro Tools); shift-click stretches the time and track selections to it. A double-click on a
// clip selects it and opens it in its editor (MIDI or audio).
void App::handleMouse (const Key& k)
{
    // The send fader takes the mouse while it's up.
    if (sendFaderVisible)
        return handleSendFaderMouse (k);

    const auto& map = ui.lanes();
    const int track = map.trackAt (k.y);

    // The video row: a click puts the cursor on that frame (the picture goes there); dragging
    // from it scrubs, wherever the mouse goes up or down.
    if (k.drag)
    {
        if (scrubbing && session != nullptr && map.valid)
        {
            const auto x = juce::jlimit (map.laneX, map.laneX + map.laneW - 1, k.x);
            moveTo (juce::jmax<juce::int64> (0, frameStart (juce::jmax<juce::int64> (0, map.positionAt (x)))), k.shift);
        }
        else if (clipDrag.clip.isValid() && session != nullptr && map.valid)
            dragClip (k.x);
        else if (dragSelecting && session != nullptr && map.valid)
            moveTo (juce::jmax<juce::int64> (0, map.positionAt (juce::jlimit (map.laneX, map.laneX + map.laneW, k.x))), true);

        return;
    }

    clipDrag = {};
    dragSelecting = false;
    scrubbing =session != nullptr && ! k.right && map.inLane (k.x) && k.y == map.videoY && videoLane();

    if (scrubbing)
    {
        topLane = TopLane::video;
        trackAnchor = -1;
        selectedMarker = {};
        moveTo (juce::jmax<juce::int64> (0, frameStart (juce::jmax<juce::int64> (0, map.positionAt (k.x)))), k.shift);
        return;
    }

    // The routing column: a click steps onto that insert, send or output (the mix's inserts
    // too); a double-click opens it as | does: an insert's window (empty: the effects picker), a
    // send's or the output's bus picker. A double-click on an instrument track's name: its plugin.
    if (session != nullptr && ! k.right && map.valid)
    {
        const bool onMix = k.y == map.mixY;

        if (const int cell = map.ioCellAt (k.x, k.y); cell >= 0 && (onMix || track >= 0))
        {
            focusTrack (onMix ? session->numTracks() : track);
            ioCell = cell;

            // One click opens it: an insert's window (empty: the effects picker), a send's fader
            // (empty: the bus picker). The output's bus picker takes two, like | from the keys.
            // (The second click of a double-click isn't another: it would close what the first opened.)
            if (cell == ioOutput)
                say (k.doubleClick ? togglePluginHere() : Result::good (describeIoCell (ioTrack(), ioCell)));
            else if (k.doubleClick)
                return;
            else if (cell >= ioFirstSend && Session::send (session->track (track), cell - ioFirstSend).isValid())
                openSendFader (track, cell - ioFirstSend);
            else
                say (togglePluginHere());

            return;
        }

        if (k.doubleClick && track >= 0 && k.x < map.headerW && map.laneAt (k.y) < 0 && Session::isInstrumentTrack (session->track (track)))
        {
            focusTrack (track);
            ioCell = -1;
            say (toggleEditor (track));
            return;
        }
    }

    if (session == nullptr || k.right || ! map.inLane (k.x) || track < 0)
        return;

    ioCell = -1; // out of the routing column

    // An automation lane: onto it, the cursor where it was clicked.
    if (const auto lane = map.laneAt (k.y); lane >= 0)
    {
        focusTrack (track);
        focusedLane = lane;
        moveTo (juce::jmax<juce::int64> (0, map.positionAt (k.x)), k.shift);

        // A double-click: the lane in the automation editor (a playlist's lane has none).
        if (k.doubleClick)
            if (const auto param = focusedLaneParam(); param.isNotEmpty())
                say (openAutoEditor (track, param));

        return;
    }

    if (k.doubleClick)
    {
        const auto [t0, t1] = map.span (k.x);

        if (const auto clip = midiClipAt (track, t0, t1); clip.isValid())
        {
            const auto spb = session->samplesPerBeat();
            focusTrack (track);
            timeAnchor = std::llround ((double) clip[ids::beat] * spb);
            timeHead = std::llround (Session::clipEnd (clip) * spb);

            if (! engine.isRolling())
                setCursor (timeAnchor);

            // A hit clip: selected (for ctrl+c / ctrl+x / ctrl+d), and its track in the hit editor.
            say (clip.hasType (ids::HITCLIP) ? openHitEditor (track) : openMidiEditor (clip));
            return;
        }

        // A kit's lane (every pad's hits, drawn together), or a sample track with nothing there
        // yet: the hit editor, to draw into.
        if (const auto node = session->track (track); Session::isKit (node) || Session::isSampleTrack (node))
        {
            focusTrack (track);
            moveTo (juce::jmax<juce::int64> (0, map.positionAt (k.x)));
            say (openHitEditor (track));
            return;
        }

        // An audio clip: the one on top there (later clips play over earlier ones).
        const auto audio = Session::clips (session->track (track));

        for (auto it = audio.rbegin(); it != audio.rend(); ++it)
        {
            const auto s = (double) (juce::int64) (*it)[ids::start], e = s + (double) (juce::int64) (*it)[ids::length];

            if (s < t1 && e > t0)
            {
                focusTrack (track);
                timeAnchor = (juce::int64) s;
                timeHead = (juce::int64) e;

                if (! engine.isRolling())
                    setCursor (timeAnchor);

                say (openAudioEditor (*it));
                break;
            }
        }

        return;
    }

    focusTrack (track, k.shift);
    moveTo (juce::jmax<juce::int64> (0, map.positionAt (k.x)), k.shift);

    // What a drag from here does: on a clip (the one on top), moves it; on empty lane, selects.
    dragSelecting = true;

    if (k.shift || recording)
        return;

    const auto [t0, t1] = map.span (k.x);
    const auto spb = session->samplesPerBeat();

    if (const auto clip = midiClipAt (track, t0, t1); clip.isValid())
        clipDrag = { clip, k.x, (double) clip[ids::beat] * spb, (double) clip[ids::len] * spb, false };
    else
    {
        const auto audio = Session::clips (clipHolder (track));

        for (auto it = audio.rbegin(); it != audio.rend() && ! clipDrag.clip.isValid(); ++it)
            if (const auto s = (double) (juce::int64) (*it)[ids::start], len = (double) (juce::int64) (*it)[ids::length]; s < t1 && s + len > t0)
                clipDrag = { *it, k.x, s, len, false };
    }

    dragSelecting = ! clipDrag.clip.isValid();
}

void App::dragClip (int x)
{
    auto& d = clipDrag;
    const auto holder = d.clip.getParent();

    if (! holder.isValid() || recording) // gone since it was pressed on (undone, an agent)
    {
        d = {};
        return;
    }

    // As far as the mouse has gone, then onto the grid's step (grid 16: sixteenths; the finest
    // line on screen when zoomed in past it). Zoomed out, a column is the smallest move.
    const auto spb = session->samplesPerBeat();
    auto to = d.from + (x - d.downX) * ui.lanes().spc;

    if (const auto step = session->gridOn() ? hitStepBeats() * spb : 0.0; step > 0.0)
        to = std::round (to / step) * step;

    to = std::max (0.0, to);
    const bool beats = ! d.clip.hasType (ids::CLIP);
    const auto now = beats ? (double) d.clip[ids::beat] * spb : (double) (juce::int64) d.clip[ids::start];

    if (std::abs (to - now) < 0.5)
        return;

    if (! std::exchange (d.moved, true))
        beginEdit ("move clip");

    // A MIDI or hit clip's notes go with it: they're kept from where its content starts.
    if (beats)
        d.clip.setProperty (ids::beat, to / spb, um());
    else
        d.clip.setProperty (ids::start, (juce::int64) std::llround (to), um());

    // Selected as it goes, so it's plain which clip has moved (one under another, say).
    // (The cursor stays where it was pressed: moving it could scroll the view under the mouse.)
    timeAnchor = (juce::int64) std::llround (to);
    timeHead = (juce::int64) std::llround (to + d.length);
    say (Result::good ("clip moved to " + formatBars ((juce::int64) std::llround (to)) + L" \x00b7 ctrl+z puts it back"));
}

void App::finishClipDrag()
{
    const auto d = std::exchange (clipDrag, {});
    dragSelecting = false;

    if (! d.moved || session == nullptr || ! d.clip.getParent().isValid())
        return;

    // Its automation goes with it (in the same undo step); a playlist's clip leaves the track's be.
    const auto spb = session->samplesPerBeat();
    const auto to = d.clip.hasType (ids::CLIP) ? (double) (juce::int64) d.clip[ids::start] : (double) d.clip[ids::beat] * spb;

    if (const auto track = d.clip.getParent(); track.hasType (ids::TRACK))
        moveAutomation (track, d.from / spb, d.length / spb, to / spb);

    // An audio clip dropped over others cuts what it covers out of them.
    if (d.clip.hasType (ids::CLIP))
        layOver (d.clip);
}

Result App::openMidiEditor (const juce::ValueTree& clip)
{
    if (! console.isOpen())
        return Result::fail ("the MIDI editor needs the screen");

    if (! clip.hasType (ids::MIDICLIP))
        return Result::fail ("that isn't a MIDI clip");

    if (midiEditor == nullptr)
        midiEditor = std::make_unique<MidiEditor> (*this);

    if (audioEditor != nullptr)
        audioEditor->close(); // one editor at a time

    if (autoEditor != nullptr)
        autoEditor->close();

    if (hitEditor != nullptr)
        hitEditor->close();

    midiEditor->open (clip);
    return Result::good (L"MIDI editor \x00b7 esc hands the keys back \x00b7 shift+E closes it");
}

Result App::openAudioEditor (const juce::ValueTree& clip)
{
    if (! console.isOpen())
        return Result::fail ("the audio editor needs the screen");

    if (! clip.hasType (ids::CLIP) || ! Session::isAudioTrack (clip.getParent()))
        return Result::fail ("that isn't an audio clip");

    if (audioEditor == nullptr)
        audioEditor = std::make_unique<AudioEditor> (*this);

    if (midiEditor != nullptr)
        midiEditor->close();

    if (autoEditor != nullptr)
        autoEditor->close();

    if (hitEditor != nullptr)
        hitEditor->close();

    audioEditor->open (clip);
    return Result::good (L"audio editor \x00b7 drag to select (taw's keys act on it) \x00b7 esc hands the keys back \x00b7 shift+E closes it");
}

Result App::openAutoEditor (int track, const juce::String& param)
{
    if (! console.isOpen())
        return Result::fail ("the automation editor needs the screen");

    const auto owner = automationOwner (track);

    if (! owner.isValid() || AutomationTarget::parse (param).kind == AutomationTarget::Kind::none)
        return Result::fail ("that isn't an automation lane");

    if (autoEditor == nullptr)
        autoEditor = std::make_unique<AutoEditor> (*this);

    if (midiEditor != nullptr)
        midiEditor->close(); // one editor at a time

    if (audioEditor != nullptr)
        audioEditor->close();

    if (hitEditor != nullptr)
        hitEditor->close();

    autoEditor->open (owner, param);
    return Result::good (automationName (owner, param) + L" in the automation editor \x00b7 double-click makes a point \x00b7 esc hands the keys back \x00b7 shift+E closes it");
}

// A sample track's hits, or a kit's: a row for every pad.
Result App::openHitEditor (int track)
{
    if (! console.isOpen())
        return Result::fail ("the hit editor needs the screen");

    if (session == nullptr || track < 0 || track >= session->numTracks())
        return Result::fail ("that isn't a sample track or a kit");

    const auto node = session->track (track);
    const bool kit = Session::isKit (node);

    if (! kit && ! Session::isSampleTrack (node))
        return Result::fail ("that isn't a sample track or a kit");

    if (hitEditor == nullptr)
        hitEditor = std::make_unique<HitEditor> (*this);

    if (midiEditor != nullptr)
        midiEditor->close(); // one editor at a time

    if (audioEditor != nullptr)
        audioEditor->close();

    if (autoEditor != nullptr)
        autoEditor->close();

    hitEditor->open (node);
    return Result::good ((kit ? "kit " : "track ") + trackLabel (track) + " " + node[ids::name].toString()
                         + (kit ? L" in the hit editor: every pad's hits" : L" in the hit editor")
                         + L" \x00b7 double-click makes a hit \x00b7 esc hands the keys back \x00b7 shift+E closes it");
}

void* App::editorWindow() const
{
    if (autoEditor != nullptr && autoEditor->isOpen())
        return autoEditor->nativeHandle();

    if (hitEditor != nullptr && hitEditor->isOpen())
        return hitEditor->nativeHandle();

    if (midiEditor != nullptr && midiEditor->isOpen())
        return midiEditor->nativeHandle();

    return audioEditor != nullptr ? audioEditor->nativeHandle() : nullptr;
}

// Shift+E / "edit": the editor for the focused track (open: closes it), on its clip at the
// cursor or else the nearest one. MIDI clips on instrument tracks, audio clips on audio tracks,
// the hits of a sample track or a kit (all of them: the hit editor isn't one clip's).
Result App::toggleEditor()
{
    if (midiEditor != nullptr && midiEditor->isOpen())
    {
        midiEditor->close();
        return Result::good ("MIDI editor closed");
    }

    if (audioEditor != nullptr && audioEditor->isOpen())
    {
        audioEditor->close();
        return Result::good ("audio editor closed");
    }

    if (autoEditor != nullptr && autoEditor->isOpen())
    {
        autoEditor->close();
        return Result::good ("automation editor closed");
    }

    if (hitEditor != nullptr && hitEditor->isOpen())
    {
        hitEditor->close();
        return Result::good ("hit editor closed");
    }

    // On an automation lane (a track's, or the mix's): that lane's editor.
    if (session != nullptr && ! onTopLane())
        if (const auto param = focusedLaneParam(); param.isNotEmpty())
            return openAutoEditor (ioTrack(), param);

    if (session == nullptr || focused >= session->numTracks())
        return Result::fail (L"shift+E opens the focused track in an editor \x2014 focus a track (\x2191\x2193)");

    const auto track = session->track (focused);
    const auto label = "track " + trackLabel (focused);

    // The clip at the cursor, else the one nearest it (by its nearer edge).
    auto nearest = [this] (const std::vector<juce::ValueTree>& list, auto startOf, auto endOf)
    {
        juce::ValueTree best;
        double bestD = 0.0;

        for (auto it = list.rbegin(); it != list.rend(); ++it) // later ones play on top
        {
            const auto s = startOf (*it), e = endOf (*it), at = (double) cursor;
            const auto d = at < s ? s - at : at >= e ? at - e + 1.0 : -1.0;

            if (! best.isValid() || d < bestD)
                best = *it, bestD = d;
        }

        return best;
    };

    const auto spb = session->samplesPerBeat();

    if (Session::isInstrumentTrack (track))
    {
        const auto clip = nearest (Session::midiClips (clipHolder (focused)), [spb] (const juce::ValueTree& c) { return (double) c[ids::beat] * spb; },
                                   [spb] (const juce::ValueTree& c) { return Session::clipEnd (c) * spb; });

        return clip.isValid() ? openMidiEditor (clip)
                              : Result::fail (label + L" has no MIDI clips \x2014 record one (ctrl+space), or edit new for an empty one to draw into");
    }

    if (Session::isAudioTrack (track))
    {
        const auto clip = nearest (Session::clips (clipHolder (focused)), [] (const juce::ValueTree& c) { return (double) (juce::int64) c[ids::start]; },
                                   [] (const juce::ValueTree& c) { return (double) ((juce::int64) c[ids::start] + (juce::int64) c[ids::length]); });

        return clip.isValid() ? openAudioEditor (clip) : Result::fail (label + L" has no clips \x2014 record or import one");
    }

    // A sample track's hits; on a kit, every pad's.
    if (Session::isSampleTrack (track) || Session::isKit (track))
        return openHitEditor (focused);

    return Result::fail (label + L" is a bus \x2014 it has no clips");
}

// "edit new": an empty MIDI clip on the focused instrument track to draw into: over the time
// selection, else the bar the cursor is in.
Result App::newMidiClipForEditor()
{
    if (session == nullptr || focused >= session->numTracks() || ! Session::isInstrumentTrack (session->track (focused)))
        return Result::fail (L"edit new makes a MIDI clip on an instrument track \x2014 focus one (\x2191\x2193)");

    if (recording)
        return Result::fail ("stop recording first");

    if (! console.isOpen())
        return Result::fail ("the MIDI editor needs the screen");

    const auto spb = session->samplesPerBeat(), bar = (double) juce::jmax (1, session->beatsPerBar());
    const auto from = hasTimeSelection() ? snapBeats (timeSelection().getStart()) : std::floor ((double) cursor / spb / bar + 1e-9) * bar;
    const auto to = hasTimeSelection() ? snapBeats (timeSelection().getEnd()) : from + bar;
    beginEdit ("new MIDI clip");
    auto clip = Session::makeMidiClip (from, from, to - from);
    clipHolder (focused).appendChild (clip, um());

    if (auto r = openMidiEditor (clip); ! r.ok)
        return r;

    return Result::good (L"new MIDI clip \x00b7 double-click in it to draw notes \x00b7 ctrl+z takes it away");
}

juce::ValueTree App::midiClipAt (int track, double from, double to) const
{
    if (session == nullptr || track < 0 || track >= session->numTracks())
        return {};

    const auto midi = Session::beatClips (clipHolder (track));
    const auto spb = session->samplesPerBeat();

    for (auto it = midi.rbegin(); it != midi.rend(); ++it)
        if ((double) (*it)[ids::beat] * spb < to && Session::clipEnd (*it) * spb > from)
            return *it;

    return {};
}

Result App::toggleLiveKeys()
{
    if (liveKeys.on())
    {
        liveKeys.setOn (false);
        return Result::good ("keys mode off");
    }

    if (session == nullptr)
        return Result::fail ("open a session first, then ctrl+k plays the armed instrument from the keyboard");

    liveKeys.setOn (true);

    // On a kit: the 4x4 pads, and the kit armed so you hear them.
    if (const auto kit = kitHere(); kit >= 0)
    {
        liveKeys.setPads (true, firstPadNote);

        if (! (bool) session->track (kit)[ids::armed])
        {
            beginEdit ("arm");
            session->track (kit).setProperty (ids::armed, true, um());
        }

        return Result::good (juce::String (L"keys mode: z x c v pads 1-4, a s d f 5-8, q w e r 9-12, 1 2 3 4 13-16 play ") + session->track (kit)[ids::name].toString()
                             + L" \x00b7 shift: accent \x00b7 ctrl+space records");
    }

    bool armed = false;

    for (int i = 0; i < session->numTracks(); ++i)
        armed = armed || (Session::isInstrumentTrack (session->track (i)) && (bool) session->track (i)[ids::armed]);

    return Result::good (L"keys mode: the keyboard plays " + liveKeys.range()
                         + (armed ? juce::String() : juce::String (L" \x00b7 arm an instrument track (shift+R) to hear it")));
}

// Keys mode plays pads while you're on a kit, or when a kit is armed and no instrument is.
bool App::keysPlayKit() const
{
    if (session == nullptr)
        return false;

    if (kitHere() >= 0)
        return true;

    bool kitArmed = false;

    for (int i = 0; i < session->numTracks(); ++i)
    {
        const auto t = session->track (i);

        if (Session::isInstrumentTrack (t) && (bool) t[ids::armed])
            return false;

        kitArmed = kitArmed || (Session::isKit (t) && (bool) t[ids::armed]);
    }

    return kitArmed;
}

void App::handleMainKey (const Key& k)
{
    // Arrows: plain = bar, ctrl = 4 bars, alt = 1 step, ctrl+alt = 4 steps. Shift never changes
    // the distance; it extends the selection (time with left/right, tracks with up/down).
    const auto step = k.alt ? (k.ctrl ? Step::FineLarge : Step::Fine) : (k.ctrl ? Step::Large : Step::Normal);

    // Keys mode: typing plays notes (space, arrows and ctrl keys still work); esc leaves it.
    if (liveKeys.on())
    {
        if (k.code == Key::Escape)
        {
            say (toggleLiveKeys());
            return;
        }

        liveKeys.setPads (keysPlayKit(), firstPadNote);

        if (liveKeys.handle (k, juce::Time::getMillisecondCounterHiRes()))
        {
            // A shortcut (shift+R, r zoom...) typed here is kept from taw: say how to get to it.
            if (liveKeys.swallowed())
            {
                keysWarnedAt = juce::Time::getMillisecondCounterHiRes();
                const auto ch = juce::String::charToString ((juce::juce_wchar) k.ch);
                const auto name = juce::CharacterFunctions::isUpperCase ((juce::juce_wchar) k.ch) ? "shift+" + ch : ch;
                say (Result::fail (L"keys mode has the keyboard  14 esc or ctrl+k leaves it, then " + name + " works"));
            }

            return;
        }
    }

    // Naming a new marker: the command line is its name field. Enter keeps the name, esc keeps
    // the number; any other key (arrows, ctrl+...) leaves the number and does its usual job.
    if (namingMarker.isValid())
    {
        if (k.code == Key::Char && ! k.ctrl && ! k.alt && k.ch >= 32)
        {
            commandLine += juce::String::charToString ((juce::juce_wchar) k.ch);
            return;
        }

        if (k.code == Key::Backspace)
        {
            commandLine = commandLine.dropLastCharacters (1);
            return;
        }

        const auto name = commandLine.trim();
        auto marker = std::exchange (namingMarker, {});
        commandLine.clear();

        if (k.code == Key::Enter)
        {
            if (name.isNotEmpty() && marker.getParent().isValid())
            {
                marker.setProperty (ids::name, name, um()); // same undo step as the marker
                say (Result::good ("marker " + name + " at " + formatBars ((juce::int64) marker[ids::position])));
            }
            else
            {
                message.clear();
            }

            return;
        }

        if (k.code == Key::Escape)
        {
            message.clear();
            return;
        }
    }

    // The project settings panel takes the arrows, enter and esc while it's open; the
    // instrument picker takes typing too (it filters).
    if (handleHelpKey (k) || handlePluginPickerKey (k) || handleBusPickerKey (k) || handleSendFaderKey (k) || handleTrackMenuKey (k) || handleAutoPanelKey (k) || handleMidiPanelKey (k) || handleStatsKey (k) || handlePhoneKey (k)
        || handleSettingsKey (k) || handleIoKey (k))
        return;

    // The video row: arrows step frames (ctrl: seconds); holding one scrubs. Alt keeps the beat.
    if (topLane == TopLane::video && session != nullptr && (k.code == Key::Left || k.code == Key::Right) && ! k.alt)
    {
        say (stepFrame (k.code == Key::Right ? +1 : -1, k.ctrl, k.shift));
        return;
    }

    // The markers row: arrows pick markers; the picked one is renamed with enter, removed with del.
    if (topLane == TopLane::markers && session != nullptr)
    {
        if (selectedMarker.isValid() && ! selectedMarker.getParent().isValid())
            selectedMarker = {}; // undone or deleted

        if ((k.code == Key::Left || k.code == Key::Right) && ! k.alt)
        {
            say (stepMarker (k.code == Key::Right ? +1 : -1, k.shift));
            return;
        }

        if (selectedMarker.isValid() && commandLine.isEmpty())
        {
            if (k.code == Key::Enter)
            {
                beginEdit ("rename marker");
                namingMarker = selectedMarker;
                commandLine = selectedMarker[ids::name].toString(); // edit it in place
                say (Result::good (L"rename: enter keeps \x00b7 esc cancels"));
                return;
            }

            if (k.code == Key::Delete || k.code == Key::Backspace)
            {
                beginEdit ("delete marker");
                const auto name = selectedMarker[ids::name].toString();
                session->tree().removeChild (selectedMarker, um());
                selectedMarker = {};
                say (Result::good ("deleted marker " + name + L" \x00b7 ctrl+z brings it back"));
                return;
            }
        }
    }

    // Navigation works the same whether stopped or rolling.
    switch (k.code)
    {
        case Key::Left:  nudge (-1, step, k.shift); return;
        case Key::Right: nudge (+1, step, k.shift); return;
        // Ctrl jumps to the first / last track; with shift it selects every track on the way.
        // Alt moves the selected (or focused) tracks up or down a place (on a lane, its points).
        case Key::Up:
        case Key::Down:
            // Alt+shift+up on a playlist lane: its selection to the main (Pro Tools' key).
            if (k.alt && k.shift && ! k.ctrl && k.code == Key::Up && focusedPlaylist().isValid())
                say (promoteToMain());
            // Ctrl+alt: the track's playlists in turn as the main, lanes open or closed.
            else if (k.ctrl && k.alt && ! k.shift)
                say (cyclePlaylist (k.code == Key::Up ? -1 : +1));
            else if (k.alt && ! k.ctrl && session != nullptr && ! onTopLane() && selectedTracks().size() <= 1 && focusedLaneParam().isNotEmpty())
            {
                // On a lane: its points up or down (the selection's, or the one at the cursor).
                beginEdit ("automation", "auto:" + juce::String (focused) + ":" + focusedLaneParam());
                say (nudgeAutomation (k.code == Key::Up ? +1 : -1));
            }
            else if (k.alt && ! k.ctrl)
            {
                say (moveTracks (k.code == Key::Up ? -1 : +1));
            }
            else if (k.ctrl && session != nullptr && session->numTracks() > 0)
            {
                const auto from = onTopLane() ? 0 : juce::jmin (focused, session->numTracks() - 1);
                topLane = TopLane::none;
                selectedMarker = {};

                if (k.shift && trackAnchor < 0)
                    trackAnchor = from; // the selection grows from where you were

                focusTrack (k.code == Key::Up ? 0 : session->numTracks() - 1, k.shift);
            }
            else
            {
                k.code == Key::Up ? focusUp (k.shift) : focusDown (k.shift);
            }
            return;
        case Key::Home:  moveTo (0, k.shift); return;
        case Key::End:
            if (session != nullptr)
                moveTo (session->contentEnd(), k.shift);
            return;
        case Key::F1: helpVisible = ! helpVisible; settingsVisible = false; return;
        default: break;
    }

    // Delete clears the time selection on the selected (or focused) tracks. So does backspace
    // with nothing typed (a Mac keyboard's delete key sends backspace).
    // On a track showing automation, delete removes the selection's points instead.
    const bool onAutomation = session != nullptr && ! onTopLane() && selectedTracks().size() <= 1 && focusedLaneParam().isNotEmpty();

    if ((k.code == Key::Delete || (k.code == Key::Backspace && commandLine.isEmpty())) && hasTimeSelection() && onAutomation)
    {
        beginEdit ("delete points");
        say (clearAutomation());
        return;
    }

    if ((k.code == Key::Delete || (k.code == Key::Backspace && commandLine.isEmpty())) && hasTimeSelection())
    {
        beginEdit ("delete");
        say (deleteSelection (defaultTargets()));
        return;
    }

    // Alt+C clears the latched clip lights (inputs, tracks, the mix).
    if (k.code == Key::Char && k.alt && ! k.ctrl && (k.ch == 'c' || k.ch == 'C'))
    {
        for (auto& m : inputMeters) m.clipped = false;
        for (auto& m : trackMeters) m.clipped = false;
        for (auto& m : masterMeters) m.clipped = false;
        say (Result::good ("clip lights cleared"));
        return;
    }

    // Alt+M mutes the clips in the selection, else the one under the cursor (again: they play).
    // (Pro Tools' ctrl+M is Enter in a terminal.)
    if (k.code == Key::Char && k.alt && ! k.ctrl && (k.ch == 'm' || k.ch == 'M') && session != nullptr)
    {
        say (execute ("clip mute"));
        return;
    }

    // Alt+shift+3 consolidates the selection into one clip per track, as in Pro Tools.
    if (k.code == Key::Char && k.alt && ! k.ctrl && k.ch == '#')
    {
        beginEdit ("consolidate");
        say (consolidate (defaultTargets()));
        return;
    }

    // Alt+/ toggles a hit at the cursor (at the playhead while rolling) on a sample track.
    if (k.code == Key::Char && k.alt && ! k.ctrl && k.ch == '/')
    {
        say (toggleHitAtCursor());
        return;
    }

    // Alt+[ ] pans the selected (or focused) tracks, 5 at a time.
    if (k.code == Key::Char && (k.ch == '[' || k.ch == ']') && k.alt && ! k.ctrl && commandLine.isEmpty() && session != nullptr)
    {
        if (onTopLane() || mixFocused())
            say (Result::fail (L"alt+[ ] pans a track \x2014 \x2193 to one"));
        else
        {
            juce::StringArray who;

            for (auto t : defaultTargets())
                who.add (juce::String (t));

            beginEdit ("pan", "pan:" + who.joinIntoString (","));
            say (nudgePan (defaultTargets(), k.ch == ']' ? 0.05 : -0.05));
        }

        return;
    }

    // Volume rides act immediately, stopped or rolling, unless you're typing a command.
    // Ctrl (or shift: { }) rides the mix from anywhere, so you don't have to walk down to it.
    // Shift is there because macOS Terminal sends ctrl+[ as Escape.
    if (k.code == Key::Char && (k.ch == '[' || k.ch == ']' || k.ch == '{' || k.ch == '}') && ! k.alt && commandLine.isEmpty())
    {
        const auto delta = (k.ch == ']' || k.ch == '}') ? 1.0 : -1.0;
        const bool mixKey = k.ctrl || k.ch == '{' || k.ch == '}';
        const bool onMix = mixKey || (mixFocused() && selectedTracks().empty());

        if (onTopLane() && ! mixKey)
        {
            say (Result::fail (L"[ ] ride a track \x2014 \x2193 to one (or { } for the mix)"));
            return;
        }

        juce::StringArray who;

        for (auto t : defaultTargets())
            who.add (juce::String (t));

        beginEdit ("volume", onMix ? juce::String ("vol:mix") : "vol:" + who.joinIntoString (","));
        say (mixKey && session != nullptr ? setMixVolume ((double) session->tree()[ids::mixDb] + delta) : nudgeVolume (delta));
        return;
    }

    // Ctrl+alt+p: a copy of the main playlist becomes the main (Pro Tools' duplicate playlist).
    if (k.code == Key::Char && k.ctrl && k.alt && (k.ch == 'p' || k.ch == 'P'))
    {
        say (newPlaylist (true));
        return;
    }

    // Ctrl shortcuts (AltGr arrives as ctrl+alt and types characters, so it's excluded).
    if (k.code == Key::Char && k.ctrl && ! k.alt)
    {
        if (k.ch == 'q')
            quit(); // saves first, like exit
        else if (k.ch == 's' && k.shift && session != nullptr)
        {
            // Save as: the command on the line with this session's name, to make it the new one.
            commandLine = "save as " + session->name();
            say (Result::good (L"save as: type the new name \x00b7 enter saves a copy and works in it \x00b7 esc leaves it"));
        }
        else if (k.ch == 's' && session != nullptr)
            say (execute ("save"));
        else if (k.ch == 'w' && session != nullptr)
            say (execute ("close")); // saves, then back to the sessions
        else if (k.ch == '\\' && session != nullptr)
            say (execute ("ed close")); // every plugin window, from anywhere
        else if (k.ch == 'k')
            say (toggleLiveKeys());
        else if (k.ch == 'b') // the sample browser's window, in front with the keys; from inside it, closes it
            say (browserWindow != nullptr && browserWindow->isActive() ? showBrowser (false) : focusBrowser());
        else if (k.ch == 'z')
            say (undoEdit());
        else if (k.ch == 'y')
            say (redoEdit());
        else if (k.ch == ' ')
            say (record ({})); // record the armed tracks; while playing, punch in/out
        else if (k.ch == 'c' && hasTimeSelection())
            say (copySelection (defaultTargets()));
        else if (k.ch == 'c' && ! commandLine.isEmpty())
            commandLine.clear(); // like a shell; it never quits (q does)
        else if (k.ch == 'c')
            say (Result::fail (L"select a range to copy (shift + \x2190 \x2192) \x00b7 ctrl+q quits"));
        else if (k.ch == 'x')
        {
            beginEdit ("cut");
            say (cutSelection (defaultTargets()));
        }
        // (ctrl+v: dispatchKey, pasteKey)
        else if (k.ch == 'd')
        {
            beginEdit ("duplicate");
            say (duplicateSelection (defaultTargets()));
        }
        else if (k.ch == 'e') // separate: the selection becomes its own clip, else a cut at the cursor
        {
            beginEdit ("separate");
            say (separateClips (defaultTargets()));
        }
        else if (k.ch == 'f') // fades from the selection (Pro Tools' ctrl+f); again: the next curve
        {
            beginEdit ("fade");
            say (fadeSelection (defaultTargets()));
        }
        else if (k.ch == 'p') // a new empty playlist becomes the main (Pro Tools' new playlist)
            say (newPlaylist (false));


        return; // never type ctrl+letters into the command line
    }

    // The command line works the same stopped or rolling: type "2m" during playback, Enter.
    const bool lineEmpty = commandLine.isEmpty();

    switch (k.code)
    {
        case Key::Enter:
            if (! lineEmpty)
            {
                const auto line = commandLine;
                commandLine.clear();
                say (execute (line));
            }
            else
            {
                say (returnPlayhead());
            }
            return;

        case Key::Backspace:
            commandLine = commandLine.dropLastCharacters (1);
            return;

        case Key::Tab:
            say (moveToNextClipEdge (k.shift));
            return;

        case Key::Escape:
            if (! lineEmpty)
                commandLine.clear();
            else if (engine.isRolling())
                say (stop());
            else if (bounce != nullptr)
                bounce->cancel();
            else if (analysing != nullptr && ! analysing->ask.call.has_value()) // an agent's isn't yours to wait for
            {
                analysing.reset();
                say (Result::good ("analysis cancelled"));
            }
            else if (import != nullptr)
                import->cancel();
            else if (helpVisible)
                helpVisible = false;
            else if (timeAnchor >= 0 || trackAnchor >= 0)
                clearSelection();
            else
                message.clear(); // (clip lights: alt+C)
            return;

        case Key::Char:
            if (lineEmpty && k.ch == ' ')
                say (engine.isRolling() ? stop() : play());
            else if (lineEmpty && (k.ch == '+' || k.ch == '='))
                zoom (-1);
            else if (lineEmpty && k.ch == '-')
                zoom (+1);
            else if (lineEmpty && k.ch == '?')
                helpVisible = ! helpVisible, settingsVisible = false;
            // The pad key: plays (and while recording, records) every armed sample track.
            // Shift+. (>) is an accent. With none armed, . types as usual. Held, it's one hit
            // (the samples are one-shots), not a stream of them.
            else if (lineEmpty && (k.ch == '.' || k.ch == '>') && playPads (k.ch == '>' ? 1.0f : 0.8f, k.repeat))
                return;
            // Pro Tools keys on an empty line: r t zoom, q w show the selection's ends, and
            // shift+R S M I arm / solo / mute / monitor the selected (or focused) tracks. Typed
            // commands start with a number or another letter (2m, exit), so they still work.
            else if (lineEmpty && k.ch == 'r')
                zoom (+1);
            else if (lineEmpty && k.ch == 't')
                zoom (-1);
            else if (lineEmpty && (k.ch == 'q' || k.ch == 'w'))
                showSelectionEdge (k.ch == 'w');
            // ~ (shift+`): a marker here (the playhead while rolling). No ctrl+` for it: macOS
            // Terminal sends nothing for that.
            else if (lineEmpty && k.ch == '~' && session != nullptr)
            {
                beginEdit ("marker");
                say (addMarker (engine.isRolling() ? heardPlayhead() : cursor));
            }
            // `: to the markers row (pairs with ~, add a marker); again: back to the track.
            else if (lineEmpty && k.ch == '`' && session != nullptr)
            {
                if (topLane == TopLane::markers)
                    focusTrack (focused);
                else
                    topLane = TopLane::markers, trackAnchor = -1;
            }
            // \: into the routing column on the focused track (inserts, sends, then the output).
            else if (lineEmpty && k.ch == '\\' && session != nullptr)
            {
                if (onTopLane() || (session->numTracks() == 0 && ! mixFocused()))
                    say (Result::fail (L"\\ routes a track or the mix \x2014 \x2193 to one"));
                else
                {
                    if (! ioVisible)
                        ioVisible = true, saveSettings();

                    ioCell = ioFirstInsert;
                    say (Result::good (describeIoCell (ioTrack(), ioCell)));
                }
            }
            // | (shift+\): open or close the plugin under the cursor, playing or not.
            // On an automation lane: the parameters, to change what it shows.
            else if (lineEmpty && k.ch == '|' && session != nullptr && focusedLaneParam().isNotEmpty())
                say (openAutoPanel());
            else if (lineEmpty && k.ch == '|' && session != nullptr)
                say (togglePluginHere());
            // f: the focused track fills the track area (a piano roll on instrument tracks).
            else if (lineEmpty && k.ch == 'f' && session != nullptr)
                say (execute ("fill"));
            // shift+F on a kit (or one of its members): fold its members away under it, or open it.
            else if (lineEmpty && k.ch == 'F' && session != nullptr)
                say (toggleFold (kitHere()));
            // shift+T: the track menu (rename, input, output, effects, width, delete...).
            else if (lineEmpty && k.ch == 'T' && session != nullptr)
                say (openTrackMenu());
            // shift+E: the focused track in its editor, MIDI or audio (or closes it).
            else if (lineEmpty && k.ch == 'E' && session != nullptr)
                say (toggleEditor());
            // shift+W: automation write (mapped controllers moved while playing are recorded).
            else if (lineEmpty && k.ch == 'W' && session != nullptr)
                say (setWrite ({}));
            // shift+A: the focused track's automation lanes open under it (or close).
            else if (lineEmpty && k.ch == 'A' && session != nullptr)
                say (toggleLanes());
            // shift+O on a lane: its automation off (the setting plays, nothing's written) or on.
            else if (lineEmpty && k.ch == 'O' && session != nullptr && focusedLaneParam().isNotEmpty())
                say (toggleLaneOff());
            // shift+P: the focused track's playlists as lanes under it (or closed).
            else if (lineEmpty && k.ch == 'P' && session != nullptr)
                say (togglePlaylistLanes());
            // shift+S on a playlist lane: it plays in the main's place.
            else if (lineEmpty && k.ch == 'S' && focusedPlaylist().isValid())
                say (soloPlaylistLane());
            else if (lineEmpty && (k.ch == 'R' || k.ch == 'S' || k.ch == 'M' || k.ch == 'I'))
                say (execute (k.ch == 'R' ? "r" : k.ch == 'S' ? "s" : k.ch == 'M' ? "m" : "mon"));
            else if ((k.ch == 't' || k.ch == 'T') && tappingTempo())
                tapTempo();
            else if (k.ch >= 32)
                commandLine += juce::String::charToString ((juce::juce_wchar) k.ch);
            return;

        default:
            return;
    }
}

void App::handleDevicePickerKey (const Key& k)
{
    const auto n = (int) deviceChoices.size();

    switch (k.code)
    {
        case Key::Up:   pickIndex = juce::jmax (0, pickIndex - 1); return;
        case Key::Down: pickIndex = juce::jmin (n - 1, pickIndex + 1); return;
        case Key::Left:
        case Key::Right:
            // The row's input, through the type's inputs and none.
            if (n > 0)
                if (auto& c = deviceChoices[(size_t) pickIndex]; ! c.inputs.isEmpty())
                {
                    const int count = c.inputs.size();
                    const int at = juce::jmax (0, c.inputs.indexOf (c.input));
                    c.input = c.inputs[(at + (k.code == Key::Right ? 1 : count - 1)) % count];
                }

            return;
        case Key::Escape:
            if (engine.devices().getCurrentAudioDevice() != nullptr || std::exchange (devicePickerFromSessions, false))
                proceedToSession();
            else
                quit();
            return;
        case Key::Enter:
            if (n > 0)
            {
                const auto r = chooseDevice (deviceChoices[(size_t) pickIndex]);
                say (r);

                if (r.ok)
                {
                    devicePickerFromSessions = false;
                    proceedToSession();
                }
            }
            return;
        case Key::Char:
            if (k.ch == 'r' || k.ch == 'R')
                openDevicePicker(); // rescan, e.g. after plugging the interface in
            else if (k.ch >= '1' && k.ch <= '9' && k.ch - '1' < n)
                pickIndex = k.ch - '1';
            return;
        default:
            return;
    }
}

// Opening a session from the menu: the session file, then its audio and plugins a few per
// frame, so the screen can say what it's loading (plugins can take seconds each).
void App::startOpening (const juce::File& dir)
{
    juce::String error;
    stopBounce(); // the session screen's player

    if (dir.hasFileExtension ("zip")) // a session's zip in the list: unpacked, then opened
    {
        say (openSessionZip (dir));
        return;
    }

    // An agent is mid-call in it (an import): opened as soon as that's in (pollBackgroundSessions).
    if (backgroundBusy (dir))
    {
        openWhenHandedOver = dir;
        say (Result::good (L"finishing an agent's edit to " + Session::nameOf (dir) + L", then opening it\x2026"));
        return;
    }

    timing::mark ("opening " + dir.getFullPathName());
    auto s = loadSession (dir, error);
    timing::mark ("session.json read");

    if (s == nullptr)
    {
        say (Result::fail (error));
        return;
    }

    attachSession (std::move (s));
    timing::mark ("session attached");
    opening = std::make_unique<Opening>();

    for (int i = 0; i < session->numTracks(); ++i)
    {
        const auto t = session->track (i);

        if (Session::isSampleTrack (t))
            opening->steps.push_back ({ "audio", t[ids::sample].toString(), [this, t] { audioFor (t[ids::sample].toString()); } });

        for (const auto& c : Session::clips (t))
            opening->steps.push_back ({ "audio", c[ids::file].toString(), [this, c] { clipFor (c); } });

    }

    // Plugins aren't steps: they load after the session is up (loadNextPlugin).
}

void App::stepOpening()
{
    // About a frame's worth of work, then a frame drawn (a slow plugin still takes its time).
    const auto until = juce::Time::getMillisecondCounterHiRes() + 40.0;

    while (opening->done < opening->steps.size() && juce::Time::getMillisecondCounterHiRes() < until)
{
        const auto& step = opening->steps[opening->done++];
        timing::Scope t ("slow: " + step.kind + " " + step.name, 100.0);
        step.run();
    }

    if (opening->done < opening->steps.size())
        return;

    opening.reset();
    proceedToSession();
    say (Result::good ("opened " + session->name()
                       + (pluginQueue.empty() ? L" \x00b7 " + session->location().getFullPathName()
                                              : L" \x00b7 loading " + juce::String ((int) pluginQueue.size()) + L" plugins (their tracks are silent until they're in)")));
}

void App::handleTemplatePickerKey (const Key& k)
{
    const auto numRecent = (int) recent.size();

    // ctrl+q quits, as it does in a session, from anywhere on the screen (the folder's line
    // and the command line included).
    const bool ctrlQ = k.code == Key::Char && k.ctrl && ! k.alt && (k.ch == 'q' || k.ch == 'Q');

    // Quitting was waiting on a bounce: esc (or ctrl+q) again quits now (the bounce is
    // dropped), any other key means stay.
    if (std::exchange (quitAfterBounces, false))
    {
        if (k.code == Key::Escape || ctrlQ)
        {
            quitRequested = true;
            return;
        }

        say (Result::good (L"staying \x00b7 the bounce carries on"));
    }

    if (ctrlQ)
    {
        editingFolder = screenCommandOpen = false;
        stopBounce();
        quit();
        return;
    }

    // ":help": the screen's own help page takes the keys until ? or esc closes it.
    if (helpVisible)
    {
        if (k.code == Key::Escape || (k.code == Key::Char && k.ch == '?' && ! k.ctrl && ! k.alt))
            helpVisible = false;

        return;
    }

    const auto numTemplates = (int) templates.size();

    // The sessions folder: typed, or picked in Windows' dialog.
    if (handleFolderEditKey (k))
        return;

    // ":" opens the screen's command line (a session name can't have one).
    if (handleScreenCommandKey (k))
        return;

    if (k.code == Key::Char && k.ctrl && ! k.alt && (k.ch == 'o' || k.ch == 'l'))
    {
        if (k.ch == 'o')
            browseSessionsFolder();
        else
        {
            editingFolder = true;
            folderEdit = newSessionParent.getFullPathName();
            folderEditFresh = true;
        }

        return;
    }

    // Between areas: tab and shift+tab, round them all; left and right too, except where they
    // have work of their own (the name's cursor, until it's at either end; seeking a playing bounce).
    if (k.code == Key::Tab && ! k.ctrl && ! k.alt)
    {
        cyclePickArea (k.shift ? -1 : 1);
        return;
    }

    // alt+d: the audio device the bounces play through (the picker comes back here).
    if (k.code == Key::Char && k.alt && ! k.ctrl && (k.ch == 'd' || k.ch == 'D'))
    {
        stopBounce();
        openDevicePicker();
        devicePickerFromSessions = true;
        return;
    }

#if TAW_HUB
    if (k.code == Key::Char && k.alt && ! k.ctrl && (k.ch == 'h' || k.ch == 'H'))
    {
        openHubPage(); // the hub, with no session
        return;
    }
#endif

    // The playing bounce stops before esc means quit.
    if (k.code == Key::Escape)
    {
        if (bouncePlayer != nullptr)
            stopBounce();
        else
            quit();

        return;
    }

    newSessionCursor = juce::jlimit (0, newSessionName.length(), newSessionCursor);

    // The name, a text field: the cursor moves (ctrl: a word at a time), and typing goes where
    // it is. From the lists, backspace still takes the last letter off.
    if (pickArea == PickArea::templates && ! k.alt)
    {
        auto& name = newSessionName;
        auto& at = newSessionCursor;
        const auto isSpace = [&name] (int i) { return juce::CharacterFunctions::isWhitespace (name[i]); };
        const auto wordLeft = [&]
        {
            auto i = at;
            while (i > 0 && isSpace (i - 1)) --i;
            while (i > 0 && ! isSpace (i - 1)) --i;
            return i;
        };
        const auto wordRight = [&]
        {
            auto i = at;
            while (i < name.length() && ! isSpace (i)) ++i;
            while (i < name.length() && isSpace (i)) ++i;
            return i;
        };

        switch (k.code)
        {
            case Key::Left:
                if (at == 0)
                    cyclePickArea (-1); // past the start: the area before
                else
                    at = k.ctrl ? wordLeft() : at - 1;
                return;
            case Key::Right:
                if (at == name.length())
                    cyclePickArea (+1); // past the end: the area after
                else
                    at = k.ctrl ? wordRight() : at + 1;
                return;
            case Key::Home:  at = 0; return;
            case Key::End:   at = name.length(); return;
            case Key::Backspace:
            {
                const auto from = k.ctrl ? wordLeft() : juce::jmax (0, at - 1);
                name = name.substring (0, from) + name.substring (at);
                at = from;
                return;
            }
            case Key::Delete:
                name = name.substring (0, at) + name.substring (k.ctrl ? wordRight() : at + 1);
                return;
            default:
                break;
        }
    }
    else if (k.code == Key::Backspace)
    {
        newSessionName = newSessionName.dropLastCharacters (1);
        return;
    }

    if (pickArea == PickArea::bounces)
    {
        handleBouncesKey (k);
        return;
    }

    const bool inTemplates = pickArea == PickArea::templates;
    auto& index = inTemplates ? templateIndex : sessionIndex;
    const auto count = inTemplates ? numTemplates : numRecent;

    switch (k.code)
    {
        // Off the end of a list: into the area beyond it.
        case Key::Up:
            if (! inTemplates && index == 0)
                movePickArea (PickArea::templates);
            else
                index = juce::jmax (0, index - 1);
            return;
        case Key::Down:
            if (inTemplates && index >= count - 1)
                movePickArea (PickArea::sessions);
            else
                index = juce::jmax (0, juce::jmin (count - 1, index + 1));
            return;
        case Key::Left:
        case Key::Right:
            cyclePickArea (k.code == Key::Left ? -1 : +1);
            return;
        case Key::Enter:
            if (opening != nullptr)
                return; // already opening one

            if (! inTemplates && index < numRecent)
                startOpening (recent[(size_t) index]);
            else if (inTemplates && index < numTemplates)
                say (createSession (templates[(size_t) index]));
            return;
        case Key::Char:
            if (k.ch >= 32 && ! k.ctrl && ! k.alt)
                typeIntoName (juce::String::charToString ((juce::juce_wchar) k.ch));
            return;
        default:
            return;
    }
}

// Into another area of the session screen (an empty list is skipped over).
void App::movePickArea (PickArea to)
{
    if (to == PickArea::sessions && recent.empty())
        return;

    if (to == PickArea::bounces && recentBounces.empty())
        return;

    pickArea = to;
}

void App::cyclePickArea (int direction)
{
    // Each step skips an empty list (movePickArea leaves it where it was); templates are always there.
    auto i = (int) pickArea;

    for (int step = 0; step < 3; ++step)
    {
        i = (i + direction + 3) % 3;
        movePickArea ((PickArea) i);

        if (pickArea == (PickArea) i)
            return;
    }
}

// Typing a name means a new session: the templates take the keys. From a list, the letters
// go on the end; in the name, where the cursor is.
void App::typeIntoName (const juce::String& text)
{
    if (pickArea != PickArea::templates)
        newSessionCursor = newSessionName.length();

    newSessionCursor = juce::jlimit (0, newSessionName.length(), newSessionCursor);
    newSessionName = newSessionName.substring (0, newSessionCursor) + text + newSessionName.substring (newSessionCursor);
    newSessionCursor += text.length();
    pickArea = PickArea::templates;
}

//==============================================================================
void App::updateMeters (double dt)
{
    const auto now = juce::Time::getMillisecondCounterHiRes() / 1000.0;

    for (int i = 0; i < AudioEngine::maxInputs; ++i)
        inputMeters[(size_t) i].update (engine.takeInputPeak (i), now, dt);

    for (int i = 0; i < AudioEngine::maxTracks; ++i)
        trackMeters[(size_t) i].update (engine.takeTrackPeak (i), now, dt);

    for (int i = 0; i < 2; ++i)
        masterMeters[(size_t) i].update (engine.takeMasterPeak (i), now, dt);
}

void App::reportUncleanExit (const juce::File& crashLog, bool reopened)
{
    auto text = juce::String (crashLog.existsAsFile() ? "taw crashed last time" : "taw didn't close cleanly last time");

    const juce::String dot (L" \x00b7 ");

    if (reopened && session != nullptr)
        text << dot << "reopened " << session->name();

    if (crashLog.existsAsFile())
        text << dot << "report: " << crashLog.getFullPathName();

    if (message.isNotEmpty())
        text << dot << message;

    message = text;
    messageIsError = true;
}

void App::say (const Result& r)
{
    if (r.message.isEmpty() && r.ok)
        return;

    message = r.message;
    messageIsError = ! r.ok;
}
} // namespace taw
