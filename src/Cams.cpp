// Take cams and the cam window (Cam.h, CamTakes.h, docs/design.md "Cam"): the one camera,
// recording a video with the takes of tracks with capture on, and playing the takes' cams back
// in a grid, a tile per track playing one.
#include "App.h"

#include <set>

namespace taw
{
namespace
{
juce::Point<int> camCaptureSize (int height)
{
    return height <= 360 ? juce::Point<int> (640, 360) : height >= 1080 ? juce::Point<int> (1920, 1080) : juce::Point<int> (1280, 720);
}

juce::String megabytes (juce::int64 bytes)
{
    return bytes >= (juce::int64) 1 << 30 ? juce::String ((double) bytes / (1 << 30), 1) + " GB" : juce::String (juce::roundToInt ((double) bytes / (1 << 20))) + " MB";
}

juce::StringArray uidsIn (const juce::String& list)
{
    return juce::StringArray::fromTokens (list, " ", "");
}
} // namespace

//==============================================================================
// The decode threads' clock: the timeline position heard (rolling: the playhead less delay
// compensation and the output latency, as the video's; stopped: the cursor). Reads only atomics.
juce::int64 App::camHeard()
{
    const auto& c = camClock;
    return engine.isRolling() ? juce::jmax (c.playFrom.load(), engine.playhead() - c.lateBy.load()) : engine.targetPosition();
}

std::vector<int> App::camCaptureArmed() const
{
    std::vector<int> out;

    if (session == nullptr)
        return out;

    for (int i = 0; i < session->numTracks(); ++i)
        if (const auto t = session->track (i); Session::isAudioTrack (t) && (bool) t[ids::armed] && (bool) t[ids::camCapture])
            out.push_back (i);

    return out;
}

double App::camLateFor (const juce::String& camera) const
{
    const auto it = camLateMs.find (camera);
    return (it != camLateMs.end() ? it->second : 100) / 1000.0;
}

CamSidecar App::camSidecarFor (const juce::String& audioPath)
{
    const auto f = camSidecarFile (session->folder(), audioPath);
    const auto stamp = f.existsAsFile() ? f.getLastModificationTime().toMilliseconds() : (juce::int64) 0;
    auto& cached = camSidecarCache[f.getFullPathName()];

    if (cached.first != stamp || stamp == 0)
        cached = { stamp, readCamSidecar (f) };

    return cached.second;
}

// What plays with a cam on each track: its main playlist (or the lane soloed in its place),
// later clips over earlier ones, muted clips covering what's under them with nothing.
std::shared_ptr<const CamMap> App::buildCamMap()
{
    auto m = std::make_shared<CamMap>();

    if (session == nullptr)
        return m;

    m->sampleRate = sampleRate();
    const auto cams = camFolder (session->folder());
    bool anySolo = false;

    for (int i = 0; i < session->numTracks(); ++i)
        anySolo = anySolo || (bool) session->track (i)[ids::solo];

    for (int i = 0; i < session->numTracks(); ++i)
    {
        const auto t = session->track (i);

        if (! Session::isAudioTrack (t))
            continue;

        CamTrack ct;
        ct.uid = t[ids::uid].toString();
        ct.name = trackLabel (i) + " " + t[ids::name].toString();
        ct.index = i;
        ct.muted = t[ids::mute];
        ct.soloedOut = anySolo && ! (bool) t[ids::solo];
        ct.muteCurve = automationCurve (t, "mute");
        const auto soloed = Session::soloedPlaylist (t);

        for (const auto& seg : Session::timeline (soloed.isValid() ? soloed : t))
        {
            if (seg.muted)
                continue; // a muted clip shows nothing, and covers what's under it

            const auto sc = camSidecarFor (seg.file);

            if (! sc.ok)
                continue;

            const auto videoFile = cams.getChildFile (sc.video);

            if (videoFile.existsAsFile())
                ct.segments.push_back ({ seg.from, seg.to, seg.fileAt, videoFile, sc.at + sc.nudge, seg.file });
        }

        if (! ct.segments.empty())
            m->tracks.push_back (std::move (ct));
    }

    return m;
}

//==============================================================================
// The tiles for now: the tracks with a cam take playing (in track order, cam max at most), a
// live tile while tracks with capture on are armed. Takes coming in within a second are
// decoded ahead, so they appear with a picture; changes within 100 ms make one re-layout.
void App::layOutCams()
{
    if (session == nullptr || camMap == nullptr || camPool == nullptr)
    {
        cam.setTiles ({}, nullptr);
        return;
    }

    const auto sr = sampleRate();
    const bool rolling = engine.isRolling();
    const auto heard = camHeard();
    const auto ahead = rolling ? heard + (juce::int64) (0.1 * sr) : heard; // looked at a batch's length early
    const auto hold = (juce::int64) (0.5 * sr);                            // a gap shorter than this keeps its tile
    const auto named = uidsIn (session->tree()[ids::camPlayback].toString());

    std::vector<const CamTrack*> considered;

    for (const auto& ct : camMap->tracks)
        if (camMode == CamMode::all || named.contains (ct.uid))
            considered.push_back (&ct);

    std::vector<juce::String> want;
    juce::StringArray leftOut;

    for (const auto* ct : considered)
    {
        if (! ct->audibleAt (ahead))
            continue;

        bool on = ct->at (ahead) != nullptr;

        if (! on && std::find (camShown.begin(), camShown.end(), ct->uid) != camShown.end())
        {
            // Between two takes close together (a separate, a crossfade, a punch): it stays.
            const auto* next = ct->after (ahead);
            juce::int64 lastEnd = -1;

            for (const auto& s : ct->segments)
                if (s.to <= ahead)
                    lastEnd = s.to;

            on = next != nullptr && lastEnd >= 0 && next->from - lastEnd < hold;
        }

        if (! on)
            continue;

        if ((int) want.size() < camMax)
            want.push_back (ct->uid);
        else
            leftOut.add (ct->name);
    }

    if (const auto said = leftOut.joinIntoString (", "); said != camLeftOut)
    {
        camLeftOut = said;

        if (said.isNotEmpty())
            say (Result::good ("cam max " + juce::String (camMax) + L": no tile for " + said + L" \x00b7 cam max 16 shows more"));
    }

    // Batched: a change waits up to 100 ms for the others starting or stopping with it.
    if (want != camShown)
    {
        const auto now = juce::Time::getMillisecondCounterHiRes();

        if (! rolling)
            camShown = want;
        else if (camPendingSince == 0.0)
            camPendingSince = now;

        if (rolling && now - camPendingSince >= 100.0)
            camShown = want;
    }

    if (want == camShown)
        camPendingSince = 0.0;

    // One live tile while tracks with capture on are armed (you're in shot), or when nothing
    // asked for has a cam take, so the window is never empty for no reason.
    const auto armed = camCaptureArmed();
    const bool liveTile = ! armed.empty() || considered.empty();
    const int n = (int) camShown.size() + (liveTile ? 1 : 0);
    const auto area = cam.contentArea();
    const auto scale = cam.scale();
    const int captionMin = camWords ? 40 : 0;
    const auto cells = camGrid (n, area, captionMin);

    // The size a tile's picture is decoded at: its place in physical pixels (filling: the
    // whole area, cropped later; fitting: the picture).
    auto decodeSize = [&] (const CamCell& c)
    {
        auto r = camFill ? c.area : c.picture;
        double w = r.getWidth(), h = r.getHeight();

        if (camFill)
        {
            if (w / juce::jmax (1.0, h) > 16.0 / 9.0)
                h = w * 9.0 / 16.0;
            else
                w = h * 16.0 / 9.0;
        }

        return juce::Point<int> (juce::roundToInt (w * scale), juce::roundToInt (h * scale));
    };

    std::vector<Cam::Tile> tiles;
    std::vector<CamPool::Want> wants;
    size_t cell = 0;

    if (liveTile && cell < cells.size())
    {
        juce::StringArray names;

        for (auto i : armed) // as the playback tiles name them: "1 Vocal", "3 Bass, 4 Keys"
            names.add (trackLabel (i) + " " + session->track (i)[ids::name].toString());

        const auto& c = cells[cell++];
        tiles.push_back ({ {}, names.isEmpty() ? juce::String ("live") : names.joinIntoString (", "), c.area, c.picture, c.caption, true, recording && camRec != nullptr });
    }

    for (const auto& uid : camShown)
    {
        if (cell >= cells.size())
            break;

        const auto* ct = camMap->track (uid);
        const auto& c = cells[cell++];
        tiles.push_back ({ uid, ct != nullptr ? ct->name : uid, c.area, c.picture, c.caption, false, false });
        const auto size = decodeSize (c);
        wants.push_back ({ uid, size.x, size.y, -1 });
    }

    // Coming in within a second: decoded ahead at the size it'll have then.
    if (rolling)
    {
        std::vector<CamCell> next;

        for (const auto* ct : considered)
        {
            if (std::find (camShown.begin(), camShown.end(), ct->uid) != camShown.end() || (int) camShown.size() >= camMax)
                continue;

            const auto* seg = ct->after (heard);

            if (seg == nullptr || seg->from - heard > (juce::int64) sr || ! ct->audibleAt (seg->from))
                continue;

            if (next.empty())
                next = camGrid (n + 1, area, captionMin);

            if (! next.empty())
            {
                const auto size = decodeSize (next.back());
                wants.push_back ({ ct->uid, size.x, size.y, seg->from });
            }
        }
    }

    camPool->setWants (std::move (wants));
    cam.setTiles (std::move (tiles), camPool.get());
}

//==============================================================================
// Once a frame: the camera opened while it's wanted, the playback's map, tiles and pictures.
void App::syncCam()
{
    if (cam.takeCloseRequest())
    {
        cam.hide();
        saveSettings(); // where its window was
    }

    // Passes still being written: a video that never had a frame goes.
    for (auto it = camFinishing.begin(); it != camFinishing.end();)
    {
        if ((*it)->finished())
        {
            if ((*it)->frames() == 0)
                (*it)->file.deleteFile();

            it = camFinishing.erase (it);
        }
        else
        {
            ++it;
        }
    }

    // Consolidates' cams rendering: one done, its picture's in the map.
    for (auto it = camRenders.begin(); it != camRenders.end();)
    {
        if ((*it)->done.load())
        {
            if ((*it)->error.isNotEmpty())
                say (Result::fail ("the consolidated clip's cam didn't render: " + (*it)->error));

            camMapDirty = true;
            it = camRenders.erase (it);
        }
        else
        {
            ++it;
        }
    }

    if (session == nullptr)
    {
        camMap.reset();
        camMapDirty = true;
        camSidecarCache.clear();
    }

    // The decode threads' clock, as the video's.
    int outputLatency = 0;

    if (auto* d = engine.devices().getCurrentAudioDevice())
        outputLatency = d->getOutputLatencyInSamples();

    camClock.lateBy = mixLatency + outputLatency;
    camClock.playFrom = playFrom;

    const bool playback = cam.isVisible() && camMode != CamMode::live;

    if (playback)
    {
        if (camPool == nullptr)
            camPool = std::make_unique<CamPool> ([this] { return camHeard(); }, juce::jlimit (1, 8, camThreads));

        if (camMapDirty || camMap == nullptr)
        {
            camMap = buildCamMap();
            camMapDirty = false;
        }

        camPool->setMap (camMap);
        layOutCams();
    }
    else if (camPool != nullptr)
    {
        cam.setTiles ({}, nullptr);
        camPool.reset(); // its decoders and pictures go with it
        camShown.clear();
    }

    // The camera: open while the window shows it live, a track with capture on is armed, or a
    // take is recording it. Opening takes it a moment (and the screen waits).
    bool liveTile = false;

    for (const auto& t : cam.tiles())
        liveTile = liveTile || t.live;

    // Headless (tests, --exec): never by itself.
    const bool wanted = camRec != nullptr
                        || (interactive && (! camCaptureArmed().empty() || (cam.isVisible() && (camMode == CamMode::live || liveTile))));

    if (wanted && ! camSource.isOpen() && camOpenFailed.isEmpty())
    {
        const auto size = camCaptureSize (camSize);

        if (const auto error = camSource.open (camDevice, size.x, size.y); error.isNotEmpty())
        {
            camOpenFailed = error;
            say (Result::fail (error));
        }
    }
    else if (! wanted)
    {
        camOpenFailed.clear();

        if (camSource.isOpen())
            camSource.close();
    }

    cam.tick();

    // It's only a view: the keyboard stays with taw.
    if (cam.hasKeyboard())
        console.focusTerminal();
}

//==============================================================================
// Recording: one video per record pass, shared by the tracks with capture on recorded in it.
void App::startCamRecording (const std::vector<int>& tracks)
{
    std::vector<int> capture;

    for (auto i : tracks)
        if ((bool) session->track (i)[ids::camCapture])
            capture.push_back (i);

    if (capture.empty())
        return;

    if (! camSource.isOpen())
    {
        const auto size = camCaptureSize (camSize);

        if (const auto error = camSource.open (camDevice, size.x, size.y); error.isNotEmpty())
        {
            say (Result::fail (L"no cam with this take \x00b7 " + error));
            return;
        }
    }

    const auto folder = camFolder (session->folder());
    folder.createDirectory();

    if (folder.getBytesFreeOnVolume() < (juce::int64) 2 << 30)
        say (Result::fail (L"under 2 GB free on " + folder.getFullPathName().substring (0, 3) + L" \x00b7 recording anyway (cam disk shows what the cams take)"));

    CamRecorder::Settings settings;
    settings.maxrateKbps = camSize <= 360 ? 1500 : camSize >= 1080 ? 6000 : 3000;
    settings.maxHeight = camSize;
    const auto stamp = juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");
    camRec = std::make_shared<CamRecorder> (folder.getNonexistentChildFile (stamp, ".mkv", false), settings);
    camFeed.set (camRec);
    camSource.addListener (&camFeed);

    for (auto& l : live)
        if (! l.finishing && l.cam == nullptr && std::find (capture.begin(), capture.end(), l.recorder->trackIndex) != capture.end())
            l.cam = camRec;
}

void App::stopCamRecording()
{
    if (camRec == nullptr)
        return;

    camFeed.set (nullptr);
    camRec->stop(); // the encoder finishes the file in the background
    camFinishing.push_back (std::move (camRec));
    camRec.reset();
}

// The sidecar, once both ends are known: where the audio thread wrote the take's first sample,
// and the camera's first frame.
void App::writeCamSidecar (LiveTake& l)
{
    if (l.cam == nullptr || l.camWritten || session == nullptr || l.recorder->startSample.load() < 0 || l.cam->firstTicks() < 0)
        return;

    double inputLatency = 0.0;

    if (auto* d = engine.devices().getCurrentAudioDevice())
        inputLatency = d->getInputLatencyInSamples() / juce::jmax (1.0, sampleRate());

    CamSidecar sc;
    sc.audio = l.recorder->file.getFileName();
    sc.video = l.cam->file.getFileName();
    sc.camera = camSource.device();
    sc.late = camLateFor (sc.camera);
    sc.at = camAt (l.recorder->startTicks.load(), inputLatency, l.cam->firstTicks(), sc.late);
    l.camWritten = taw::writeCamSidecar (camSidecarFile (session->folder(), sc.audio), sc);
    camMapDirty = true;
}

//==============================================================================
// capture, cam capture: the tracks record the camera with their takes, or stop.
Result App::camCapture (const std::vector<int>& tracks)
{
    if (session == nullptr)
        return Result::fail ("no session");

    if (tracks.empty())
        return Result::fail (L"which track? \x00b7 2 capture");

    for (auto i : tracks)
        if (! Session::isAudioTrack (session->track (i)))
            return Result::fail ("track " + trackLabel (i) + L" isn't an audio track \x00b7 only audio takes record the camera");

    bool on = false;

    for (auto i : tracks)
        on = on || ! (bool) session->track (i)[ids::camCapture];

    for (auto i : tracks)
    {
        if (on)
            session->track (i).setProperty (ids::camCapture, true, um());
        else
            session->track (i).removeProperty (ids::camCapture, um());
    }

    juce::StringArray names;

    for (auto i : tracks)
        names.add (trackLabel (i) + " " + session->track (i)[ids::name].toString());

    return Result::good (names.joinIntoString (", ")
                         + (on ? L" record the camera with their takes \x00b7 armed, cam playback shows you live \x00b7 cam playback plays the takes' cams"
                               : L": no camera with their takes"));
}

//==============================================================================
// Consolidate made a new take file of [from, to): its cam. Called before the range is cleared.
juce::String App::consolidateCam (const juce::ValueTree& holder, juce::int64 from, juce::int64 to, const juce::File& audio)
{
    if (session == nullptr)
        return {};

    const auto sr = sampleRate();
    const auto cams = camFolder (session->folder());
    std::vector<CamSegment> segments;
    CamSidecar firstSidecar;

    for (const auto& seg : Session::timeline (holder))
    {
        if (seg.muted || seg.to <= from || seg.from >= to)
            continue;

        const auto sc = camSidecarFor (seg.file);
        const auto videoFile = cams.getChildFile (sc.video);

        if (! sc.ok || ! videoFile.existsAsFile())
            continue;

        CamSegment s { seg.from, seg.to, seg.fileAt, videoFile, sc.at + sc.nudge, seg.file };

        if (s.from < from) // cut to the range
        {
            s.fileAt += from - s.from;
            s.from = from;
        }

        s.to = juce::jmin (s.to, to);

        if (segments.empty())
            firstSidecar = sc;

        segments.push_back (s);
    }

    if (segments.empty())
        return {};

    const auto sidecar = camSidecarFile (session->folder(), audio.getFileName());

    // One video, one mapping throughout (a trim or pieces of one pass): the new file points at
    // it, nothing cut or encoded. (The range's quiet ends show that take's camera too.)
    const auto videoAtFrom = segments.front().seconds (from, sr);
    const bool oneVideo = std::all_of (segments.begin(), segments.end(), [&] (const CamSegment& s)
                                       { return s.video == segments.front().video && std::abs (s.seconds (from, sr) - videoAtFrom) < 0.001; });

    if (oneVideo)
    {
        CamSidecar sc = firstSidecar;
        sc.audio = audio.getFileName();
        sc.video = segments.front().video.getFileName();
        sc.at = videoAtFrom;
        sc.nudge = 0.0;
        taw::writeCamSidecar (sidecar, sc);
        camMapDirty = true;
        return L"its cam with it";
    }

    // Pieces of several: what played, rendered to a new video, in the background.
    auto job = std::make_unique<CamRenderJob> (std::move (segments), from, to, sr, cams.getChildFile (audio.getFileNameWithoutExtension() + ".mkv"), sidecar,
                                               audio.getFileName());
    job->startThread (juce::Thread::Priority::low);
    camRenders.push_back (std::move (job));
    return L"its cam renders in the background";
}

//==============================================================================
juce::ValueTree App::camClipAtCursor (juce::String& error)
{
    if (session == nullptr || focused < 0 || focused >= session->numTracks())
    {
        error = "no track";
        return {};
    }

    const auto t = session->track (focused);
    const auto soloed = Session::soloedPlaylist (t);

    for (const auto& seg : Session::timeline (soloed.isValid() ? soloed : t))
        if (cursor >= seg.from && cursor < seg.to)
        {
            if (! readCamSidecar (camSidecarFile (session->folder(), seg.file)).ok)
            {
                error = L"that take has no cam \x00b7 capture on the track records one with the next take";
                return {};
            }

            return seg.clip;
        }

    error = L"no take under the cursor on track " + trackLabel (focused) + L" \x00b7 put the cursor on a take with a cam";
    return {};
}

// cam nudge +2f / -1f / +30ms: the picture of the take under the cursor later (+) or earlier,
// every clip of that take with it.
Result App::camNudge (const juce::String& amount)
{
    juce::String error;
    const auto clip = camClipAtCursor (error);

    if (! clip.isValid())
        return Result::fail (error);

    auto text = amount.removeCharacters (" ").toLowerCase();
    double seconds = 0.0;

    if (text.isEmpty()) // what the take's nudged by now
    {
        const auto total = -readCamSidecar (camSidecarFile (session->folder(), clip[ids::file].toString())).nudge * 1000.0;
        return Result::good ("cam nudge " + juce::String (total >= 0 ? "+" : "") + juce::String (total, 0) + " ms on " + clip[ids::file].toString().fromLastOccurrenceOf ("/", false, false)
                             + L" \x00b7 cam nudge +1f, -2f (frames) or +30ms \x00b7 + shows the picture later");
    }

    if (text.endsWith ("ms"))
        seconds = text.dropLastCharacters (2).getDoubleValue() / 1000.0;
    else if (text.endsWith ("f"))
        seconds = text.dropLastCharacters (1).getDoubleValue() / 30.0;
    else
        return Result::fail (L"cam nudge +1f, -2f (frames) or +30ms \x00b7 + shows the picture later");

    const auto file = camSidecarFile (session->folder(), clip[ids::file].toString());
    auto sc = readCamSidecar (file);
    sc.nudge -= seconds; // later picture: an earlier place in the video
    taw::writeCamSidecar (file, sc);
    camMapDirty = true;

    const auto total = -sc.nudge * 1000.0;
    return Result::good ("cam nudged " + juce::String (seconds * 1000.0, 0) + " ms on " + clip[ids::file].toString().fromLastOccurrenceOf ("/", false, false)
                         + L" (" + (total >= 0 ? "+" : "") + juce::String (total, 0) + L" ms in all) \x00b7 every clip of that take moves with it");
}

// cam sync: the cursor on the take's loudest moment (a clap), to step the picture to with cam
// nudge. cam sync keep: what the nudge says becomes the camera's latency, for takes to come.
Result App::camSync (const juce::String& what)
{
    juce::String error;
    const auto clip = camClipAtCursor (error);

    if (! clip.isValid())
        return Result::fail (error);

    const auto file = camSidecarFile (session->folder(), clip[ids::file].toString());
    const auto sc = readCamSidecar (file);

    if (what == "keep")
    {
        const auto late = juce::jmax (0.0, sc.late + sc.nudge);
        const auto camera = sc.camera.isNotEmpty() ? sc.camera : camSource.device();
        camLateMs[camera] = juce::roundToInt (late * 1000.0);
        saveSettings();
        return Result::good (camera + "'s latency: " + juce::String (camLateMs[camera]) + L" ms, for the takes from now on \x00b7 this one keeps its nudge");
    }

    const auto* data = clipFor (clip);

    if (data == nullptr || data->audio == nullptr)
        return Result::fail ("that take's audio isn't loaded");

    const auto& audio = *data->audio;
    const auto offset = juce::jlimit<juce::int64> (0, audio.getNumSamples(), (juce::int64) clip[ids::offset]);
    const auto length = juce::jlimit<juce::int64> (0, audio.getNumSamples() - offset, (juce::int64) clip[ids::length]);
    juce::int64 loudest = offset;
    float peak = 0.0f;

    for (int ch = 0; ch < audio.getNumChannels(); ++ch)
        for (auto i = offset; i < offset + length; ++i)
            if (const auto v = std::abs (audio.getSample (ch, (int) i)); v > peak)
            {
                peak = v;
                loudest = i;
            }

    setCursor ((juce::int64) clip[ids::start] + loudest - offset);
    return Result::good (L"the clap: the cursor's on it \x00b7 cam nudge +1f / -1f until the hands meet in the cam window, then cam sync keep");
}

// cam disk: what the cams take. cam clean up: the videos no session file in the folder uses,
// listed; cam clean up yes: to the recycle bin.
Result App::camDisk (bool cleanUp, bool sure)
{
    if (session == nullptr)
        return Result::fail ("no session");

    const auto folder = camFolder (session->folder());

    if (! folder.isDirectory())
        return Result::good (L"no cams in this session \x00b7 capture on a track records them");

    // The take files every session file here uses (save as puts several in one folder, all
    // sharing cams\): what's open (undo history aside), and each one's saved file and unsaved work.
    std::set<juce::String> usedAudio;
    std::function<void (const juce::ValueTree&)> walkTree = [&] (const juce::ValueTree& n)
    {
        if (n.hasType (ids::CLIP))
            usedAudio.insert (juce::File::createFileWithoutCheckingPath (n[ids::file].toString().replaceCharacter ('\\', '/').fromLastOccurrenceOf ("/", false, false)).getFileNameWithoutExtension());

        for (const auto& c : n)
            walkTree (c);
    };
    walkTree (session->tree());

    auto everyFile = Session::allIn (session->folder());

    if (std::find (everyFile.begin(), everyFile.end(), session->location()) == everyFile.end())
        everyFile.push_back (session->location()); // not saved yet

    for (const auto& where : everyFile)
        for (const auto& f : { Session::fileOf (where), Session::ownFolderOf (where).getChildFile ("unsaved").getChildFile ("session.json") })
            if (f.existsAsFile())
                walkTree (varToTree (juce::JSON::parse (f)));

    std::set<juce::String> usedVideos, recordingNow;

    if (camRec != nullptr)
        recordingNow.insert (camRec->file.getFileName());

    for (const auto& r : camFinishing)
        recordingNow.insert (r->file.getFileName());

    juce::Array<juce::File> unusedSidecars;

    for (const auto& f : folder.findChildFiles (juce::File::findFiles, false, "*.json"))
    {
        if (usedAudio.count (f.getFileNameWithoutExtension()) > 0)
            usedVideos.insert (readCamSidecar (f).video);
        else
            unusedSidecars.add (f);
    }

    juce::int64 total = 0, unusedBytes = 0;
    juce::Array<juce::File> unused;
    const auto videos = folder.findChildFiles (juce::File::findFiles, false, "*.mkv");

    for (const auto& v : videos)
    {
        total += v.getSize();

        if (usedVideos.count (v.getFileName()) == 0 && recordingNow.count (v.getFileName()) == 0)
        {
            unused.add (v);
            unusedBytes += v.getSize();
        }
    }

    if (! cleanUp)
        return Result::good ("cams: " + juce::String (videos.size()) + (videos.size() == 1 ? " video, " : " videos, ") + megabytes (total)
                             + (unused.isEmpty() ? juce::String (L" \x00b7 every one is used")
                                                 : L" \x00b7 " + juce::String (unused.size()) + " no take uses (" + megabytes (unusedBytes) + L"): cam clean up lists them"));

    if (unused.isEmpty() && unusedSidecars.isEmpty())
        return Result::good (L"nothing to clean up \x00b7 every cam is used by a take");

    juce::StringArray names;

    for (const auto& v : unused)
        names.add (v.getFileName());

    if (! sure)
        return Result::good ("cam clean up would delete " + juce::String (unused.size()) + (unused.size() == 1 ? " video" : " videos") + " ("
                             + megabytes (unusedBytes) + "): " + names.joinIntoString (", ") + L" \x00b7 cam clean up yes deletes them (to the recycle bin)");

    int gone = 0;

    for (const auto& v : unused)
        gone += v.moveToTrash() ? 1 : 0;

    for (const auto& f : unusedSidecars)
        f.moveToTrash();

    camMapDirty = true;
    return Result::good ("deleted " + juce::String (gone) + (gone == 1 ? " video" : " videos") + ", " + megabytes (unusedBytes) + L" freed \x00b7 in the recycle bin");
}

//==============================================================================
// cam                      the live cam on and off
// cam capture, capture     the tracks record the camera with their takes
// cam playback [all]       the window plays the selected tracks' (or every track's) take cams
// cam list, cam 2, cam logi, cam mirror, cam fill|fit
// cam max 9, cam words on|off, cam size 360|720|1080, cam late 120
// cam nudge +1f, cam sync [keep], cam disk, cam clean up [yes]
Result App::camCommand (const juce::String& rest, const std::vector<int>& targets)
{
    const auto words = juce::StringArray::fromTokens (rest.toLowerCase(), " ", "\"");
    const auto first = words[0];
    const auto arg = words[1];

    if (first == "capture")
        return camCapture (targets);

    if (first == "nudge")
        return camNudge (words.size() > 1 ? rest.fromFirstOccurrenceOf (" ", false, false) : juce::String());

    if (first == "sync")
        return camSync (arg);

    if (first == "disk")
        return camDisk (false, false);

    if ((first == "clean" && arg == "up") || first == "cleanup")
        return camDisk (true, words[first == "cleanup" ? 1 : 2] == "yes");

    if (first == "max")
    {
        if (arg.isEmpty())
            return Result::good ("cam max " + juce::String (camMax) + L" tiles \x00b7 cam max 4 for fewer");

        camMax = juce::jlimit (1, 16, arg.getIntValue());
        saveSettings();
        return Result::good ("cam max " + juce::String (camMax) + (camMax == 1 ? " tile" : " tiles"));
    }

    if (first == "words")
    {
        camWords = arg.isEmpty() ? ! camWords : arg != "off";
        saveSettings();
        return Result::good (camWords ? L"cam words on \x00b7 room for words under each tile" : L"cam words off \x00b7 the pictures fill the tiles");
    }

    if (first == "size")
    {
        const int size = arg.getIntValue();

        if (arg.isEmpty())
            return Result::good ("cam size " + juce::String (camSize) + L"p \x00b7 cam size 360, 720 or 1080 (the camera's picture, for the takes to come)");

        if (size != 360 && size != 720 && size != 1080)
            return Result::fail ("cam size " + juce::String (camSize) + L" \x00b7 cam size 360, 720 or 1080 (the camera's picture, for the takes to come)");

        camSize = size;
        saveSettings();

        if (camSource.isOpen() && camRec == nullptr)
            camSource.close(); // opened again at the new size when it's next wanted

        return Result::good ("cam size " + juce::String (size) + L"p \x00b7 for the takes to come"
                             + (size == 1080 ? juce::String (L" \x00b7 about twice 720's disk and decoding") : juce::String()));
    }

    if (first == "late")
    {
        const auto camera = camSource.device().isNotEmpty() ? camSource.device() : camDevice.isNotEmpty() ? camDevice : CamSource::devices()[0];

        if (arg.isEmpty())
            return Result::good (camera + L"'s latency: " + juce::String (juce::roundToInt (camLateFor (camera) * 1000.0)) + L" ms \x00b7 cam late 120 sets it, cam sync measures it");

        camLateMs[camera] = juce::jlimit (0, 1000, arg.getIntValue());
        saveSettings();
        return Result::good (camera + L"'s latency: " + juce::String (camLateMs[camera]) + L" ms, for the takes from now on");
    }

    // The window from here on.
    if (! interactive)
        return Result::fail ("the cam window needs taw's screen");

    auto showMode = [this] (CamMode m)
    {
        camMode = m;
        cam.setMode (m == CamMode::live ? Cam::Mode::live : Cam::Mode::playback);
        cam.show();
        camOpenFailed.clear();
        saveSettings();
    };

    if (first == "playback")
    {
        if (session == nullptr)
            return Result::fail ("cam playback needs a session open");

        if (arg == "all")
        {
            showMode (CamMode::all);
            return Result::good (L"taw cams: every track's take cams as they play, a tile each \x00b7 drag its corner to size it \x00b7 cam max, cam words");
        }

        juce::StringArray uids, names;

        for (auto i : targets)
            if (Session::isAudioTrack (session->track (i)))
            {
                uids.add (session->track (i)[ids::uid].toString());
                names.add (trackLabel (i) + " " + session->track (i)[ids::name].toString());
            }

        if (uids.isEmpty())
            return Result::fail (L"cam playback plays audio tracks' take cams \x00b7 pick one, or cam playback all");

        session->tree().setProperty (ids::camPlayback, uids.joinIntoString (" "), um());
        showMode (CamMode::playback);
        return Result::good ("taw cams: " + names.joinIntoString (", ") + L"'s take cams as they play \x00b7 cam playback all for every track");
    }

    const auto names = CamSource::devices();

    if (first.isEmpty() || first == "on" || first == "off")
    {
        if (first == "off" || (first.isEmpty() && cam.isVisible() && camMode == CamMode::live))
        {
            cam.hide();
            saveSettings();
            return Result::good (L"cam hidden \x00b7 cam shows it");
        }

        if (names.isEmpty())
            return Result::fail ("no camera found");

        showMode (CamMode::live);
        return Result::good ("cam: " + (camDevice.isNotEmpty() ? camDevice : names[0]) + L" \x00b7 drag its corner to size it \x00b7 cam list, mirror, fill|fit");
    }

    if (first == "list")
    {
        if (names.isEmpty())
            return Result::fail ("no camera found");

        juce::StringArray lines;

        for (int i = 0; i < names.size(); ++i)
            lines.add (juce::String (i + 1) + " " + names[i] + (names[i] == camSource.device() ? " (on)" : ""));

        return Result::good ("cameras: " + lines.joinIntoString (juce::String (L" \x00b7 ")));
    }

    if (first == "mirror")
    {
        camMirror = ! camMirror;
        cam.setMirror (camMirror);
        saveSettings();
        return Result::good (camMirror ? "cam mirrored" : "cam not mirrored");
    }

    if (first == "fill" || first == "fit")
    {
        camFill = first == "fill";
        cam.setFill (camFill);
        saveSettings();
        return Result::good (camFill ? "cam fills its place (cropped to it)" : "cam shows the whole picture");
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
        return Result::fail ("no camera " + rest + L" \x00b7 cam list shows them \x00b7 cam playback, capture, mirror, fill, fit, off");

    if (camRec != nullptr)
        return Result::fail ("not while a take records the camera");

    camDevice = names[index];
    camSource.close(); // opened again as this one
    showMode (CamMode::live);
    return Result::good ("cam: " + camDevice);
}
} // namespace taw
