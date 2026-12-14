// The take cams' self-tests and the phase 0 spike (docs/plan-take-cams.md):
//   taw --camtest [camera]      a real camera: its frame rate and jitter at 360p, 720p and 1080p,
//                               encoding to MKV, and decoding 9 and 16 tiles at once
//   taw --camgridtest           the grid's layout, no window
//   taw --camtakestest <dir>    recording (made-up frames) and playback pinned to the take file,
//                               through edits, playlists, loop passes, mutes, undo, reopening
#include "App.h"
#include "CamTests.h"
#include "SystemStats.h"

#include <cstdio>
#include <cstring>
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

// A made-up camera frame: its number in 10 black or white blocks across the top half.
constexpr int frameBits = 10;

juce::Image numberedFrame (int n, int w = 640, int h = 360)
{
    // In memory (Windows' native images live on the GPU, slow to write a pixel at a time):
    // B, G, R per pixel.
    juce::Image image (juce::Image::RGB, w, h, false, juce::SoftwareImageType());
    juce::Image::BitmapData px (image, juce::Image::BitmapData::writeOnly);

    for (int y = 0; y < h; ++y)
    {
        auto* line = px.getLinePointer (y);

        for (int x = 0; x < w; ++x)
        {
            const int b = x * frameBits / w;
            const auto v = (uint8_t) (y >= h / 2 ? 0x80 : ((n >> b) & 1) != 0 ? 0xff : 0x00);
            std::memset (line + x * px.pixelStride, v, 3);
        }
    }

    return image;
}

// ...and read back off a decoded picture (-1: none).
int frameNumberOf (const juce::Image& image)
{
    if (! image.isValid())
        return -1;

    int n = 0;

    for (int b = 0; b < frameBits; ++b)
    {
        const auto c = image.getPixelAt ((int) ((b + 0.5) * image.getWidth() / frameBits), image.getHeight() / 4);

        if (c.getBrightness() > 0.5f)
            n |= 1 << b;
    }

    return n;
}

// Frames at 30 a second from ticks0 into a recorder (a dropped stretch: frames missing, as a
// camera in poor light gives), then finished.
void recordFrames (CamRecorder& rec, juce::int64 ticks0, int count, int skipFrom = -1, int skipTo = -1)
{
    const auto perFrame = juce::Time::getHighResolutionTicksPerSecond() / 30;
    int pushed = 0;

    for (int n = 0; n < count; ++n)
    {
        if (n >= skipFrom && n < skipTo)
            continue;

        rec.push (numberedFrame (n), ticks0 + perFrame * n);
        ++pushed;

        // The encoder keeps up (a real camera's frames come 33 ms apart).
        while (rec.frames() + rec.dropped() < pushed - 20 && rec.error().isEmpty() && ! rec.finished())
            juce::Thread::sleep (1);
    }

    rec.waitUntilFinished();
}

void writeSilence (const juce::File& file, double rate, int samples)
{
    file.getParentDirectory().createDirectory();
    std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream> (file);
    auto writer = juce::WavAudioFormat().createWriterFor (stream, juce::AudioFormatWriterOptions{}.withSampleRate (rate).withNumChannels (1).withBitsPerSample (16));
    juce::AudioBuffer<float> b (1, samples);
    b.clear();
    writer->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
}
} // namespace

//==============================================================================
int camGridTest()
{
    Checker check;

    // The biggest picture of any column count, worked out the long way.
    auto bestArea = [] (int n, int w, int h, int caption)
    {
        double best = 0.0;

        for (int c = 1; c <= n; ++c)
        {
            const int r = (n + c - 1) / c;
            const int cw = (w - 4 * (c - 1)) / c, ch = (h - 4 * (r - 1)) / r;
            const int cap = caption > 0 ? juce::jmin (ch / 2, juce::jmax (ch / 5, caption)) : 0;
            const double pw = juce::jmin ((double) cw, (ch - cap) * 16.0 / 9.0);
            best = juce::jmax (best, pw * pw * 9.0 / 16.0);
        }

        return best;
    };

    bool allInside = true, noneOverlap = true, allBest = true, captionsBelow = true;

    for (const auto& size : { juce::Point<int> (1920, 1080), juce::Point<int> (1000, 1000), juce::Point<int> (600, 1400), juce::Point<int> (3840, 2160), juce::Point<int> (2400, 600) })
        for (int caption : { 0, 40 })
            for (int n = 1; n <= 16; ++n)
            {
                const juce::Rectangle<int> area (0, 0, size.x, size.y);
                const auto cells = camGrid (n, area, caption);

                if ((int) cells.size() != n)
                {
                    allInside = false;
                    continue;
                }

                double pictureArea = 0.0;

                for (size_t i = 0; i < cells.size(); ++i)
                {
                    const auto& c = cells[i];
                    allInside = allInside && area.contains (c.cell) && c.cell.contains (c.picture) && c.cell.contains (c.caption);
                    captionsBelow = captionsBelow && (caption == 0 ? c.caption.getHeight() == 0 : c.caption.getHeight() >= caption && c.caption.getY() >= c.picture.getBottom());

                    for (size_t j = i + 1; j < cells.size(); ++j)
                        noneOverlap = noneOverlap && ! c.cell.intersects (cells[j].cell);

                    pictureArea = (double) c.picture.getWidth() * c.picture.getHeight();
                }

                // Rounding: within a pixel's row of the best.
                const auto best = bestArea (n, size.x, size.y, caption);
                allBest = allBest && pictureArea >= best - (double) juce::jmax (size.x, size.y) * 2.0;
            }

    check ("1 to 16 tiles, five window shapes, with and without words: every tile inside the window", allInside);
    check ("...no two tiles overlap", noneOverlap);
    check ("...the biggest picture any column count gives", allBest);
    check ("...the caption area under the picture, at least two lines high", captionsBelow);

    check ("1 tile fills a 16:9 window", camGridColumns (1, 1920, 1080, 0) == 1 && camGrid (1, { 0, 0, 1920, 1080 }, 0)[0].picture.getWidth() == 1920);
    check ("3 tiles in a wide window: 3 across", camGridColumns (3, 2400, 600, 0) == 3);
    check ("4 tiles in a 16:9 window: 2x2", camGridColumns (4, 1920, 1080, 0) == 2);
    check ("9 tiles: 3x3", camGridColumns (9, 1920, 1080, 0) == 3);
    check ("3 tiles in a tall window: one above the other", camGridColumns (3, 600, 1400, 0) == 1);

    {
        const auto five = camGrid (5, { 0, 0, 1920, 1080 }, 0);
        const bool threeByTwo = camGridColumns (5, 1920, 1080, 0) == 3 && five.size() == 5 && five[3].row == 1;
        const auto lastRowMiddle = (five[3].cell.getX() + five[4].cell.getRight()) / 2;
        check ("5 tiles: 3x2, the last row centred", threeByTwo && std::abs (lastRowMiddle - 960) <= 4);
    }

    {
        // Ties go to fewer empty cells: 2 tiles in a square window are one above the other or side
        // by side, never in a 2x2 with two empty.
        check ("2 tiles: no empty cells", camGrid (2, { 0, 0, 1000, 1000 }, 0).size() == 2 && camGridColumns (2, 1000, 1000, 0) <= 2);
    }

    {
        // Tile labels: laid out as drawText lays them (one line, word-wrapped, an ellipsis for
        // what doesn't fit), a name is cut only when its tile is too narrow for it. (Measured a
        // hair short, the last word went: "1 Vo..." in a 1280-wide tile.)
        auto drawn = [] (const CamLabel& l, const juce::String& name)
        {
            juce::GlyphArrangement a;
            a.addCurtailedLineOfText (l.font, name, 0.0f, 0.0f, (float) l.text.getWidth(), true);
            juce::String s;
            for (int i = 0; i < a.getNumGlyphs(); ++i)
                s << juce::String::charToString (a.getGlyph (i).getCharacter());
            return s;
        };

        const juce::StringArray names { "1 Vocal", "2 Guitar", "3 Bass", "4 Keys", "12 Lead vocal double", "2.3 Ab", "1 Vocal, 2 Guitar, 3 Bass, 4 Keys" };
        bool whole = true, inside = true, cutWhenNarrow = false;
        juce::String firstCut;

        for (int h = 40; h <= 1200; h += 7)
            for (const auto& name : names)
            {
                const juce::Rectangle<int> wide (10, 20, 4000, h);
                const auto l = camLabel (name, wide);
                const auto shown = drawn (l, name);

                if (shown != name && firstCut.isEmpty())
                    firstCut = name + " at " + juce::String (h) + " high: \"" + shown + "\"";

                whole = whole && shown == name;
                inside = inside && wide.contains (l.box) && l.box.contains (l.text);

                const juce::Rectangle<int> narrow (10, 20, 60, h); // too narrow for most of them
                const auto n = camLabel (name, narrow);
                inside = inside && narrow.contains (n.box) && n.box.getRight() <= narrow.getRight() - 4;
                cutWhenNarrow = cutWhenNarrow || drawn (n, name) != name;
            }

        check ("tile labels: whole at every tile height when there's room (" + (firstCut.isEmpty() ? juce::String ("none cut") : firstCut) + ")", whole);
        check ("...in their tile's corner, cut only to the tile's width", inside && cutWhenNarrow);

        const auto cells = camGrid (1, { 0, 0, 1280, 640 }, 0);
        juce::StringArray shown;
        for (const auto& name : { "1 Vocal", "2 Guitar", "3 Bass", "4 Keys" })
            shown.add (drawn (camLabel (name, cells[0].area), name));
        check ("...one tile in a 1280x640 window: " + shown.joinIntoString (", "), shown.joinIntoString (", ") == "1 Vocal, 2 Guitar, 3 Bass, 4 Keys");
    }

    std::cout << (check.failures == 0 ? "all ok" : "FAILURES") << std::endl;
    return check.failures;
}

//==============================================================================
struct CamTest
{
    static int takes (const juce::File& dir)
    {
        std::setvbuf (stdout, nullptr, _IONBF, 0); // each line as it's checked, even into a pipe
        Checker check;
        juce::String why;

        if (! videoAvailable (why))
        {
            std::cout << "FAILED  " << why << std::endl;
            return 1;
        }

        dir.deleteRecursively();
        dir.getParentDirectory().createDirectory();
        juce::String error;
        const double rate = 44100.0;

        {
            auto made = Session::create (dir, {}, rate, error);

            if (made == nullptr)
            {
                std::cout << "FAILED  " << error << std::endl;
                return 1;
            }
        }

        // The video: 12 s of numbered frames, a dropped second in it (frames 150-179: the camera
        // slowed down), every frame keeping its own time.
        const auto cams = camFolder (dir);
        const auto video = cams.getChildFile ("20261212-120000.mkv");
        const auto t0 = juce::Time::getHighResolutionTicks();
        {
            CamRecorder::Settings settings;
            CamRecorder rec (video, settings);
            recordFrames (rec, t0, 360, 150, 180);
            check ("the recorder wrote an MKV: " + juce::String (rec.frames()) + " frames, " + juce::String (video.getSize() / 1024) + " KB",
                   rec.error().isEmpty() && video.existsAsFile() && rec.frames() == 330 && rec.dropped() == 0 && rec.width() == 640 && rec.height() == 360);
            check ("its first frame's time is kept", rec.firstTicks() == t0);
        }

        {
            VideoDecoder d;
            const bool open = d.open (video, error, 1);
            juce::Image pic;
            auto at = [&] (double s)
            {
                if (d.seek (s) < 0)
                    return -1;
                d.render (pic, 320, 180);
                return frameNumberOf (pic);
            };

            check ("it plays: 1.0 s is frame 30", open && at (1.0) == 30);
            check ("10.0 s is frame 300 (seeking back and forth)", at (10.0) == 300 && at (0.5) == 15 && at (9.99) == 299);
            check ("a dropped stretch keeps the last frame (5.5 s: 149), then on time (6.0 s: 180)", at (5.5) == 149 && at (6.0) == 180);
        }

        // A crash mid-take: the MKV cut off part way still opens and plays up to there.
        {
            const auto cut = cams.getChildFile ("cut.mkv");
            const juce::ScopeGuard gone { [cut] { cut.deleteFile(); } }; // once the decoder below has let go of it
            juce::MemoryBlock bytes;
            video.loadFileAsData (bytes);
            bytes.setSize (bytes.getSize() * 6 / 10);
            cut.replaceWithData (bytes.getData(), bytes.getSize());
            VideoDecoder d;
            juce::Image pic;
            const bool open = d.open (cut, error, 1);
            const auto frame = open ? d.seek (2.0) : -1;

            if (frame >= 0)
                d.render (pic, 320, 180);

            check ("an MKV cut off mid-write opens and plays (2.0 s: frame 60)", open && frameNumberOf (pic) == 60);
        }

        check ("camAt: the audio 0.2 s after the video's first frame, 50 ms input and 100 ms camera latency: 0.25 s in",
               std::abs (camAt (t0 + juce::Time::getHighResolutionTicksPerSecond() / 5, 0.05, t0, 0.1) - 0.25) < 1.0e-6);

        // The session: a take file (10 s) on track 1, its cam 0.5 s into the video.
        auto appOwned = std::make_unique<App> (dir, juce::File(), juce::String(), juce::String());
        auto& app = *appOwned;

        if (app.session == nullptr)
            return 1;

        auto& s = *app.session;
        app.execute ("add");
        app.execute ("add");
        auto track = s.track (0);
        const auto uid = track[ids::uid].toString();
        const auto sr = (juce::int64) rate;
        writeSilence (dir.getChildFile ("audio/01-Vox-take.wav"), rate, (int) (10 * sr));
        writeSilence (dir.getChildFile ("audio/01-Vox-take2.wav"), rate, (int) (10 * sr));

        // The sidecar, as recording writes it: a take whose first sample came 0.5 s after the
        // camera's first frame (no device here: no input latency; the camera's 100 ms).
        {
            LiveTake l;
            l.recorder = std::make_shared<Recorder>();
            l.recorder->file = dir.getChildFile ("audio/01-Vox-take.wav");
            l.recorder->startSample = 0;
            l.recorder->startTicks = t0 + juce::Time::getHighResolutionTicksPerSecond() * 4 / 10;
            l.cam = std::make_shared<CamRecorder> (cams.getChildFile ("unused.mkv"), CamRecorder::Settings{});
            app.writeCamSidecar (l);
            check ("no sidecar before the camera's first frame", ! l.camWritten);
            l.cam->push (numberedFrame (0), t0);
            app.writeCamSidecar (l);
            const auto sc = readCamSidecar (camSidecarFile (dir, "audio/01-Vox-take.wav"));
            check ("the sidecar: written once both are known, at 0.5 s (0.4 s later, plus the camera's 100 ms)",
                   l.camWritten && sc.ok && sc.video == "unused.mkv" && std::abs (sc.at - 0.5) < 1.0e-6 && sc.audio == "01-Vox-take.wav");
            l.cam->waitUntilFinished();
            l.cam->file.deleteFile();

            // Point it at the made-up video, and the second take 4 s into it.
            auto fixed = sc;
            fixed.video = video.getFileName();
            writeCamSidecar (camSidecarFile (dir, "audio/01-Vox-take.wav"), fixed);
            fixed.audio = "01-Vox-take2.wav";
            fixed.at = 7.0;
            writeCamSidecar (camSidecarFile (dir, "audio/01-Vox-take2.wav"), fixed);
        }

        // What shows at a timeline position (seconds): the frame number the tile's picture
        // carries, or -1 (no take with a cam there).
        CamPool pool ([&] { return heardAt; }, 0);
        auto shows = [&] (double seconds, const juce::String& who = {})
        {
            const auto id = who.isEmpty() ? uid : who;
            app.camSidecarCache.clear();
            const auto map = app.buildCamMap();
            pool.setMap (map);
            pool.setWants ({ { id, 320, 180, -1 } });
            heardAt = (juce::int64) std::llround (seconds * rate);
            const auto* t = map->track (id);

            if (t == nullptr || t->at (heardAt) == nullptr)
                return -1;

            pool.step();
            return frameNumberOf (pool.picture (id));
        };
        // The frame expected: the video 0.5 s in at the file's start.
        auto expect = [] (double fileSeconds, double at = 0.5) { return (int) std::floor ((at + fileSeconds) * 30.0 + 1.0e-6); };

        auto clip = Session::makeClip ("audio/01-Vox-take.wav", 2 * sr, 0, 5 * sr);
        track.appendChild (clip, nullptr);
        check ("a take at 2 s: at 3 s the picture is 1 s into the file (frame " + juce::String (expect (1.0)) + ")", shows (3.0) == expect (1.0));
        check ("before the clip, no cam", shows (1.5) == -1);
        check ("past the clip's end, no cam", shows (7.5) == -1);

        // Trim its start by half a second: what's left shows the same pictures.
        clip.setProperty (ids::start, 2 * sr + sr / 2, nullptr).setProperty (ids::offset, sr / 2, nullptr).setProperty (ids::length, 5 * sr - sr / 2, nullptr);
        check ("trimmed: the same picture at 3 s", shows (3.0) == expect (1.0) && shows (2.4) == -1);

        // Move it a second later: the picture goes with it.
        clip.setProperty (ids::start, 3 * sr + sr / 2, nullptr);
        check ("moved 1 s later: at 4 s, the picture that was at 3 s", shows (4.0) == expect (1.0));

        // Separate at 5 s: both pieces carry on with the file's pictures.
        app.focusTrack (0);
        app.setCursor (5 * sr);
        app.execute ("sep");
        check ("separated: two clips", Session::clips (track).size() == 2);
        check ("...each side of the cut shows its part of the take", shows (4.9) == expect (1.9) && shows (5.1) == expect (2.1));

        // Copy the second piece to 10 s.
        {
            auto copy = Session::clips (track)[1].createCopy();
            const auto offset = (juce::int64) copy[ids::offset];
            copy.setProperty (ids::start, 10 * sr, nullptr);
            track.appendChild (copy, nullptr);
            check ("a copy at 10 s shows its own part of the take", shows (10.5) == expect ((double) offset / rate + 0.5));
        }

        // Later wins: a clip of the second take over part of the first.
        {
            auto over = Session::makeClip ("audio/01-Vox-take2.wav", 4 * sr, sr, sr);
            track.appendChild (over, nullptr);
            check ("a later clip over an earlier one: its picture where it lies", shows (4.5) == expect (1.5, 7.0));
            check ("...the earlier one's on either side", shows (3.9) == expect (0.9) && shows (5.1) == expect (2.1));

            // Muted: it covers what's under it with nothing (no tile).
            over.setProperty (ids::clipMute, true, nullptr);
            check ("a muted clip on top: no cam over it, not the take underneath", shows (4.5) == -1 && shows (5.1) == expect (2.1));
            track.removeChild (over, nullptr);
        }

        // A muted track shows nothing; mute automation counts where it plays.
        {
            track.setProperty (ids::mute, true, nullptr);
            app.camSidecarCache.clear();
            auto map = app.buildCamMap();
            check ("a muted track: no tile", map->track (uid) != nullptr && ! map->track (uid)->audibleAt (4 * sr));
            track.removeProperty (ids::mute, nullptr);
            map = app.buildCamMap();
            check ("unmuted: a tile", map->track (uid)->audibleAt (4 * sr));
        }

        // Undo: the edits taken back, the picture with them.
        {
            const auto before = shows (4.0);
            s.undo()->beginNewTransaction ("move");
            for (auto& c : Session::clips (track))
                c.setProperty (ids::start, (juce::int64) c[ids::start] + 2 * sr, s.undo());
            const auto moved = shows (6.0);
            s.undo()->undo();
            check ("undo puts the picture back", moved == before && shows (4.0) == before);
        }

        // Playlists: a new main with the second take, and back (ctrl+p's pl).
        {
            const auto first = shows (4.0);
            app.focusTrack (0);
            app.execute ("pl new");
            if (Session::clips (track).empty())
                track.appendChild (Session::makeClip ("audio/01-Vox-take2.wav", 3 * sr, 0, 3 * sr), nullptr);

            check ("a new playlist with another take: its picture", shows (4.0) == expect (1.0, 7.0));
            app.execute ("pl 1");
            check ("switching back: the first take's picture", shows (4.0) == first);

            // A soloed lane plays (and shows) in the main's place.
            const auto lanes = Session::playlists (track);
            bool soloed = false;

            for (auto l : lanes)
                if (! Session::clips (l).empty() && Session::clips (l)[0][ids::file].toString().contains ("take2"))
                {
                    l.setProperty (ids::solo, true, nullptr);
                    soloed = Session::soloedPlaylist (track).isValid();
                }

            check ("a soloed lane shows its take instead", soloed && shows (4.0) == expect (1.0, 7.0));

            for (auto l : Session::playlists (track))
                l.removeProperty (ids::solo, nullptr);

            check ("unsoloed: the main's again", shows (4.0) == first);
        }

        // Loop recording: one file, one video through three passes, a clip per pass.
        {
            auto loopTrack = s.track (1);
            const auto loopUid = loopTrack[ids::uid].toString();
            writeSilence (dir.getChildFile ("audio/02-Loop.wav"), rate, (int) (7 * sr));
            CamSidecar sc;
            sc.audio = "02-Loop.wav";
            sc.video = video.getFileName();
            sc.at = 4.0;
            sc.ok = true;
            writeCamSidecar (camSidecarFile (dir, "audio/02-Loop.wav"), sc);
            const auto pass = 2 * sr;
            app.placeLoopTake (1, "audio/02-Loop.wav", 0, 3 * pass, { 0, pass });
            const auto mainNow = Session::clips (loopTrack);
            check ("three passes: the last on the main", mainNow.size() == 1 && (juce::int64) mainNow[0][ids::offset] == 2 * pass);
            check ("...it shows the third pass's pictures", shows (0.5, loopUid) == expect (4.5, 4.0));

            // Each earlier pass, chosen as the main, shows its own.
            bool each = true;
            const auto lists = Session::playlists (loopTrack);
            app.focusTrack (1);

            for (int i = 0; i < (int) lists.size(); ++i)
            {
                app.execute ("pl " + juce::String (i + 1));
                const auto c = Session::clips (loopTrack);
                const auto passOffset = c.empty() ? -1.0 : (double) (juce::int64) c.back()[ids::offset] / rate;
                each = each && passOffset >= 0.0 && shows (0.5, loopUid) == expect (passOffset + 0.5, 4.0);
                app.execute ("pl " + juce::String (i + 1));
            }

            check ("...and each earlier pass, on its playlist, its own (" + juce::String ((int) lists.size()) + " playlists)", lists.size() == 2 && each);
        }

        // Closing and reopening: the cams are pinned to the files, nothing in the session.
        {
            const auto before = shows (4.0);
            check ("the session saves", s.save());
            appOwned.reset();
            auto again = std::make_unique<App> (dir, juce::File(), juce::String(), juce::String());
            auto map = again->buildCamMap();
            CamPool reopened ([&] { return heardAt; }, 0);
            reopened.setMap (map);
            reopened.setWants ({ { uid, 320, 180, -1 } });
            heardAt = 4 * sr;
            reopened.step();
            check ("reopened: the same picture", frameNumberOf (reopened.picture (uid)) == before && before >= 0);

            // capture: a track flag, saved, undoable; not on a bus.
            again->focusTrack (0);
            again->execute ("capture");
            check ("capture: the track records the camera", (bool) again->session->track (0)[ids::camCapture]);
            again->execute ("1 capture");
            check ("capture again: it doesn't", ! (bool) again->session->track (0)[ids::camCapture]);
            again->execute ("cam capture");
            check ("cam capture: the same", (bool) again->session->track (0)[ids::camCapture]);

            // cam disk / clean up: the unused video listed, deleted only when asked.
            const auto stray = cams.getChildFile ("20200101-000000.mkv");
            stray.replaceWithText ("x");

            // Another session file in the folder (save as) uses a video the open one doesn't;
            // and its unsaved changes use one more. Neither is cleaned up.
            auto usesVideo = [&] (const juce::String& audio, const juce::String& videoName)
            {
                cams.getChildFile (videoName).replaceWithText ("y");
                CamSidecar sc;
                sc.audio = audio.fromLastOccurrenceOf ("/", false, false);
                sc.video = videoName;
                sc.ok = true;
                writeCamSidecar (camSidecarFile (dir, audio), sc);
                juce::ValueTree t (ids::SESSION);
                juce::ValueTree track (ids::TRACK);
                track.appendChild (Session::makeClip (audio, 0, 0, 100), nullptr);
                t.appendChild (track, nullptr);
                return juce::JSON::toString (treeToVar (t));
            };
            dir.getChildFile ("other take.session.json").replaceWithText (usesVideo ("audio/99-Other.wav", "20200102-000000.mkv"));
            dir.getChildFile ("other take.session").getChildFile ("unsaved").createDirectory();
            dir.getChildFile ("other take.session").getChildFile ("unsaved").getChildFile ("session.json").replaceWithText (usesVideo ("audio/98-Work.wav", "20200103-000000.mkv"));

            const auto disk = again->camDisk (false, false);
            check ("cam disk: counts the videos and the one no take uses: " + disk.message, disk.ok && disk.message.contains ("4 videos") && disk.message.contains ("1 no take uses"));
            const auto list = again->camDisk (true, false);
            check ("cam clean up: lists it, deletes nothing", list.message.contains ("20200101-000000.mkv") && stray.existsAsFile() && video.existsAsFile());
            again->camDisk (true, true);
            check ("cam clean up yes: only the unused one goes", ! stray.existsAsFile() && video.existsAsFile());
            check ("...not the videos another session file here uses, saved or unsaved",
                   cams.getChildFile ("20200102-000000.mkv").existsAsFile() && cams.getChildFile ("20200103-000000.mkv").existsAsFile());
            dir.getChildFile ("other take.session.json").deleteFile();
            dir.getChildFile ("other take.session").deleteRecursively();

            // cam nudge on the take under the cursor: every clip of it moves.
            again->focusTrack (0);
            again->setCursor (4 * sr);
            const auto r = again->camNudge ("+3f");
            const auto sc = readCamSidecar (camSidecarFile (dir, "audio/01-Vox-take.wav"));
            check ("cam nudge +3f: the take's picture 3 frames later", r.ok && std::abs (sc.nudge + 0.1) < 1.0e-6);
            const auto asked = again->camNudge ({});
            check ("cam nudge alone: the take's nudge, as a reply (" + asked.message + ")", asked.ok && asked.message.startsWith ("cam nudge +100 ms"));
            reopened.setMap (again->buildCamMap());
            again->camSidecarCache.clear();
            reopened.setMap (again->buildCamMap());
            reopened.step();
            check ("...shown so", frameNumberOf (reopened.picture (uid)) == before - 3);

            // The window, as syncCam lays it out each frame (stopped: the tiles at the cursor).
            auto& a = *again;
            const auto loopUid = a.session->track (1)[ids::uid].toString();
            auto frame = [&] (int times = 1)
            {
                for (int i = 0; i < times; ++i)
                {
                    a.syncCam();
                    juce::MessageManager::getInstance()->runDispatchLoopUntil (15);
                }
            };
            auto tileKeys = [&]
            {
                juce::StringArray keys;
                for (const auto& t : a.cam.tiles())
                    keys.add (t.live ? juce::String ("live") : t.key);
                return keys.joinIntoString (" ");
            };

            a.cam.restoreWindowState ({});
            a.camMode = App::CamMode::all;
            a.cam.setMode (Cam::Mode::playback);
            a.cam.show();
            a.setCursor (sr / 2); // the loop take plays here, track 1's doesn't
            frame (3);
            check ("cam playback all, at 0.5 s: one tile, the loop track's (" + tileKeys() + ")", tileKeys() == loopUid);

            {
                auto copy = Session::clips (a.session->track (1)).back().createCopy();
                copy.setProperty (ids::start, 3 * sr, nullptr);
                a.session->track (1).appendChild (copy, nullptr);
                a.rebuildGraph();
            }

            a.setCursor (4 * sr); // both play
            frame (3);
            check ("at 4 s: both, in track order (" + tileKeys() + ")", tileKeys() == uid + " " + loopUid);

            juce::Image shown;

            for (int i = 0; i < 100 && ! shown.isValid(); ++i)
            {
                frame();
                shown = a.camPool != nullptr ? a.camPool->picture (uid) : juce::Image();
            }

            check ("...track 1's tile shows its take's frame", frameNumberOf (shown) == before - 3);
            const auto& tiles = a.cam.tiles();
            check ("...side by side in the window, not overlapping", tiles.size() == 2 && ! tiles[0].area.intersects (tiles[1].area)
                                                                         && a.cam.contentArea().contains (tiles[1].area));

            a.camMax = 1;
            frame (2);
            check ("cam max 1: only the first track's", tileKeys() == uid && a.camLeftOut.contains (a.session->track (1)[ids::name].toString()));
            a.camMax = 9;

            a.session->track (0).setProperty (ids::mute, true, nullptr);
            a.rebuildGraph();
            frame (2);
            check ("track 1 muted: its tile goes", tileKeys() == loopUid);
            a.session->track (0).removeProperty (ids::mute, nullptr);
            a.rebuildGraph();

            a.camMode = App::CamMode::playback;
            a.session->tree().setProperty (ids::camPlayback, uid, nullptr);
            frame (2);
            check ("cam playback with track 1 named: its tile alone", tileKeys() == uid);

            a.setCursor (20 * sr); // nothing of track 1 plays here
            frame (2);
            check ("...where it has no take: no tiles", tileKeys().isEmpty());

            a.session->tree().setProperty (ids::camPlayback, "t999", nullptr);
            frame (2);
            check ("named tracks with no cams: the live tile", tileKeys() == "live");

            // The live tile names the armed tracks as the playback tiles do: number and name.
            {
                auto label = [&] (int i) { return a.trackLabel (i) + " " + a.session->track (i)[ids::name].toString(); };
                auto liveName = [&]
                {
                    for (const auto& t : a.cam.tiles())
                        if (t.live)
                            return t.name;
                    return juce::String ("(no live tile)");
                };

                const juce::var wasCapture[] { a.session->track (0)[ids::camCapture], a.session->track (1)[ids::camCapture] };
                a.session->track (0).setProperty (ids::camCapture, true, nullptr);
                a.session->track (0).setProperty (ids::armed, true, nullptr);
                frame (2);
                check ("the live tile, track 1 armed: \"" + liveName() + "\"", liveName() == label (0) && liveName().startsWith ("1 "));

                a.session->track (1).setProperty (ids::camCapture, true, nullptr);
                a.session->track (1).setProperty (ids::armed, true, nullptr);
                frame (2);
                check ("...tracks 1 and 2 armed: \"" + liveName() + "\"", liveName() == label (0) + ", " + label (1));

                for (int i : { 0, 1 })
                {
                    a.session->track (i).removeProperty (ids::armed, nullptr);
                    a.session->track (i).setProperty (ids::camCapture, wasCapture[i], nullptr);
                }

                frame (2);
            }

            // Settings asked with no value say it, as a reply, not an error.
            {
                const auto size = a.camCommand ("size", {});
                check ("cam size alone: its value, not an error (" + size.message + ")", size.ok && size.message.startsWith ("cam size " + juce::String (a.camSize)));
                check ("...cam size 500: an error", ! a.camCommand ("size 500", {}).ok);
                const auto max = a.camCommand ("max", {});
                const auto late = a.camCommand ("late", {});
                check ("cam max, cam late alone: replies", max.ok && late.ok);
            }

            a.cam.hide();
            frame();
            check ("hidden: the decode pool goes", a.camPool == nullptr);

            // Consolidate: the video follows the audio. One take throughout points the new file
            // at its video; pieces of two takes render a new one of what played.
            {
                a.execute ("add");
                const int ti = a.session->numTracks() - 1;
                auto t3 = a.session->track (ti);
                const auto uid3 = t3[ids::uid].toString();
                CamPool p ([&] { return heardAt; }, 0);
                auto showsOn = [&] (double seconds)
                {
                    a.camSidecarCache.clear();
                    p.setMap (a.buildCamMap());
                    p.setWants ({ { uid3, 320, 180, -1 } });
                    heardAt = (juce::int64) std::llround (seconds * rate);
                    p.step();
                    return frameNumberOf (p.picture (uid3));
                };

                t3.appendChild (Session::makeClip ("audio/01-Vox-take.wav", 30 * sr, sr, 2 * sr), nullptr);
                a.rebuildGraph();
                const auto was = showsOn (30.51);
                a.timeAnchor = 29 * sr + sr / 2;
                a.timeHead = 32 * sr + sr / 2;
                const auto r1 = a.consolidate ({ ti });
                const auto made = Session::clips (t3);
                const auto newFile = made.size() == 1 ? made[0][ids::file].toString() : juce::String();
                const auto sc1 = readCamSidecar (camSidecarFile (dir, newFile));
                check ("consolidating one take: its cam points at the same video (" + r1.message + ")",
                       r1.ok && newFile.contains ("cons") && sc1.ok && sc1.video == video.getFileName() && r1.message.contains ("its cam with it"));
                check ("...the same picture as before", was >= 0 && showsOn (30.51) == was && showsOn (31.91) == was + 42);

                // Two takes, a second each: a new video, rendered in the background.
                t3.removeAllChildren (nullptr);
                t3.appendChild (Session::makeClip ("audio/01-Vox-take.wav", 40 * sr, 0, sr), nullptr);
                t3.appendChild (Session::makeClip ("audio/01-Vox-take2.wav", 41 * sr, 0, sr), nullptr);
                a.rebuildGraph();
                const auto first = showsOn (40.51), second = showsOn (41.51);
                a.timeAnchor = 40 * sr;
                a.timeHead = 42 * sr;
                const auto r2 = a.consolidate ({ ti });
                check ("consolidating two takes: its cam renders (" + r2.message + ")", r2.ok && r2.message.contains ("renders"));

                for (int i = 0; i < 3000 && ! a.camRenders.empty(); ++i)
                    frame();

                const auto made2 = Session::clips (t3);
                const auto sc2 = made2.size() == 1 ? readCamSidecar (camSidecarFile (dir, made2[0][ids::file].toString())) : CamSidecar();
                check ("...a new video for the new file", a.camRenders.empty() && sc2.ok && sc2.video != video.getFileName() && cams.getChildFile (sc2.video).existsAsFile());
                check ("...showing each take's picture where it played, to a frame (" + juce::String (first) + ", " + juce::String (second) + ")",
                       first >= 0 && second >= 0 && first != second && std::abs (showsOn (40.51) - first) <= 1 && std::abs (showsOn (41.51) - second) <= 1);
            }
        }

        std::cout << (check.failures == 0 ? "all ok" : "FAILURES") << std::endl;
        dir.deleteRecursively();
        return check.failures;
    }

    static inline juce::int64 heardAt = 0;
};

int camTakesTest (const juce::File& dir) { return CamTest::takes (dir); }

//==============================================================================
// Phase 0: what this machine and camera give. Prints numbers; fails only when nothing works.
int camSpike (const juce::String& device, const juce::File& scratch)
{
    std::setvbuf (stdout, nullptr, _IONBF, 0);
    auto pump = [] (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
    const auto names = CamSource::devices();
    std::cout << names.size() << " camera(s): " << names.joinIntoString (", ") << std::endl;
    SystemStats stats;
    juce::File clip;
    int failures = 0;

    struct Timer final : CamSource::Listener
    {
        void camFrame (const juce::Image& image, juce::int64 ticks) override
        {
            const std::lock_guard<std::mutex> l (lock);
            times.push_back (ticks);
            size = image.getBounds();
            if (recorder != nullptr)
                recorder->push (image, ticks);
        }
        std::mutex lock;
        std::vector<juce::int64> times;
        juce::Rectangle<int> size;
        CamRecorder* recorder = nullptr;
    };

    scratch.createDirectory();

    if (! names.isEmpty())
    {
        CamSource source;

        for (const auto height : { 360, 720, 1080 })
        {
            const auto w = height == 360 ? 640 : height == 720 ? 1280 : 1920;
            const auto started = juce::Time::getMillisecondCounterHiRes();

            if (const auto error = source.open (device, w, height); error.isNotEmpty())
            {
                std::cout << "        " << height << "p: " << error << std::endl;
                continue;
            }

            Timer timer;
            source.addListener (&timer);

            for (int i = 0; i < 100 && source.frames() == 0; ++i)
                pump (20);

            const auto opened = juce::Time::getMillisecondCounterHiRes() - started;
            pump (1000); // its exposure settles
            {
                const std::lock_guard<std::mutex> l (timer.lock);
                timer.times.clear();
            }

            stats.sample();
            pump (4000);
            stats.sample();
            source.removeListener (&timer);
            std::vector<juce::int64> times;
            {
                const std::lock_guard<std::mutex> l (timer.lock);
                times = timer.times;
            }

            double mean = 0.0, worst = 0.0, sq = 0.0;
            const auto tps = (double) juce::Time::getHighResolutionTicksPerSecond();

            for (size_t i = 1; i < times.size(); ++i)
            {
                const auto d = (double) (times[i] - times[i - 1]) / tps * 1000.0;
                mean += d;
                sq += d * d;
                worst = juce::jmax (worst, d);
            }

            const auto n = (double) juce::jmax<size_t> (1, times.size() - 1);
            mean /= n;
            const auto jitter = std::sqrt (juce::jmax (0.0, sq / n - mean * mean));
            std::cout << "        " << height << "p asked: " << timer.size.getWidth() << "x" << timer.size.getHeight() << ", "
                      << juce::String (times.size() / 4.0, 1) << " fps, frames " << juce::String (mean, 1) << " ms apart (jitter "
                      << juce::String (jitter, 1) << " ms, worst " << juce::String (juce::roundToInt (worst)) << " ms), opened in " << juce::roundToInt (opened)
                      << " ms, taw's CPU " << juce::roundToInt (stats.tawCpu * 100.0f * stats.threads) << "% of a core" << std::endl;
            failures += times.size() < 20 ? 1 : 0;
        }

        // Recording 10 s at each size from the camera, as take cams record (720p's is decoded below).
        for (const auto height : { 360, 720, 1080 })
        {
            const auto w = height == 360 ? 640 : height == 720 ? 1280 : 1920;

            if (! source.open (device, w, height).isEmpty())
                continue;

            const auto file = scratch.getChildFile ("spike-" + juce::String (height) + ".mkv");
            file.deleteFile();
            CamRecorder::Settings settings;
            settings.maxHeight = height;
            settings.maxrateKbps = height == 360 ? 1500 : height == 720 ? 3000 : 6000;
            CamRecorder rec (file, settings);
            Timer timer;
            timer.recorder = &rec;
            source.addListener (&timer);
            pump (500);
            stats.sample();
            pump (10000);
            stats.sample();
            source.removeListener (&timer);
            rec.waitUntilFinished();
            std::cout << "        recording " << height << "p 10 s: " << rec.width() << "x" << rec.height() << ", " << rec.frames() << " frames, " << rec.dropped()
                      << " dropped, " << juce::String ((double) file.getSize() / (1 << 20), 1) << " MB (" << juce::roundToInt ((double) file.getSize() / (1 << 20) * 6.0)
                      << " MB a minute), taw's CPU " << juce::roundToInt (stats.tawCpu * 100.0f * stats.threads) << "% of a core (capture + encode), memory "
                      << juce::roundToInt (stats.tawMemoryMB) << " MB" << (rec.error().isNotEmpty() ? " " + rec.error() : juce::String()) << std::endl;
            failures += rec.frames() < 100 ? 1 : 0;

            if (height == 720)
                clip = file;
        }

        source.close();
    }

    // No camera: a made-up 10 s at 720p to decode.
    if (clip == juce::File() || ! clip.existsAsFile())
    {
        clip = scratch.getChildFile ("spike-made-up.mkv");
        clip.deleteFile();
        CamRecorder rec (clip, {});
        stats.sample();
        const auto t0 = juce::Time::getHighResolutionTicks();
        const auto perFrame = juce::Time::getHighResolutionTicksPerSecond() / 30;

        for (int n = 0; n < 300; ++n)
        {
            rec.push (numberedFrame (n, 1280, 720), t0 + perFrame * n);

            while (rec.frames() + rec.dropped() < n - 20 && rec.error().isEmpty() && ! rec.finished())
                juce::Thread::sleep (1);
        }

        rec.waitUntilFinished();
        stats.sample();
        std::cout << "        made-up 720p, 10 s encoded as fast as it goes: " << rec.frames() << " frames, "
                  << juce::String ((double) clip.getSize() / (1 << 20), 1) << " MB" << std::endl;
    }

    // Decoding: 9 and 16 tiles of it at once, at 30 fps, scaled into a 1920x1080 grid.
    for (const auto [tiles, threads] : { std::pair<int, int> (4, 2), std::pair<int, int> (9, 2), std::pair<int, int> (9, 3), std::pair<int, int> (16, 2), std::pair<int, int> (16, 4) })
    {
        auto map = std::make_shared<CamMap>();
        map->sampleRate = 48000.0;
        std::vector<CamPool::Want> wants;
        const auto cells = camGrid (tiles, { 0, 0, 1920, 1080 }, 0);

        for (int i = 0; i < tiles; ++i)
        {
            CamTrack t;
            t.uid = "t" + juce::String (i);
            t.segments.push_back ({ 0, (juce::int64) (48000 * 60), 0, clip, (double) i * 0.37, "x.wav" }); // each its own place in it
            map->tracks.push_back (t);
            wants.push_back ({ t.uid, cells[(size_t) i].picture.getWidth(), cells[(size_t) i].picture.getHeight(), -1 });
        }

        const auto start = juce::Time::getMillisecondCounterHiRes();
        CamPool pool ([start] { return (juce::int64) ((juce::Time::getMillisecondCounterHiRes() - start) * 48.0) % (48000 * 9); }, threads);
        pool.setMap (map);
        pool.setWants (wants);
        stats.sample();
        std::vector<int> first (tiles);

        for (int i = 0; i < tiles; ++i)
            first[(size_t) i] = pool.serial ("t" + juce::String (i));

        juce::Thread::sleep (10000);
        stats.sample();
        int pictures = 0;

        for (int i = 0; i < tiles; ++i)
            pictures += pool.serial ("t" + juce::String (i)) - first[(size_t) i];

        std::cout << "        decoding " << tiles << " tiles at once (" << threads << " threads, 1920x1080 grid): " << juce::String (pictures / 10.0 / tiles, 1)
                  << " pictures a second per tile (of 30), taw's CPU " << juce::roundToInt (stats.tawCpu * 100.0f * stats.threads)
                  << "% of a core, memory " << juce::roundToInt (stats.tawMemoryMB) << " MB, " << pool.opens() << " decoders opened" << std::endl;
    }

    std::cout << "        still needs the user at the camera: a clap in front of it with a take, stepped with cam nudge, then cam sync keep (the camera's latency)" << std::endl;
    return failures;
}
} // namespace taw
