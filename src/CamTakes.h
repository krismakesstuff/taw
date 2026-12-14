#pragma once

#include "Automation.h"
#include "Cam.h"
#include "Video.h"

#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>

namespace taw
{
// Take cams: a camera video recorded with every take on tracks with capture on, played back
// in step with the take (docs/plan-take-cams.md, docs/design.md "Cam").
//
// A cam belongs to the take FILE, not the clip: a sidecar in cams\ says which video and where
// the video is at the file's first sample. Every clip showing part of that file shows the
// matching picture, so trims, moves, copies, playlists and undo need nothing:
//     video seconds = at + nudge + (clip.offset + (heard - clip.start)) / sampleRate

//==============================================================================
// cams\<audio file's name>.json: which video, and where.
struct CamSidecar
{
    juce::String audio;   // the take file's name ("03-Vox-20261212-140311.wav")
    juce::String video;   // in cams\ ("20261212-140311.mkv")
    double at = 0.0;      // video seconds at the audio file's first sample
    double nudge = 0.0;   // the user's fix, seconds (cam nudge)
    juce::String camera;  // the camera's name
    double late = 0.1;    // the camera latency allowed for when at was worked out, seconds
    bool ok = false;      // read (or made) fine
};

juce::File camFolder (const juce::File& sessionFolder);                                  // <session>\cams
juce::File camSidecarFile (const juce::File& sessionFolder, const juce::String& audioPath); // cams\<stem>.json
CamSidecar readCamSidecar (const juce::File&);
bool writeCamSidecar (const juce::File&, const CamSidecar&);

// Where the video is at the audio file's first sample, all times on the high-resolution clock:
// the audio's first sample was captured inputLatency before the callback that wrote it
// (startTicks); the video's time 0 was exposed `late` before its first frame arrived.
double camAt (juce::int64 audioStartTicks, double inputLatencySeconds, juce::int64 videoFirstTicks, double lateSeconds);

//==============================================================================
// One record pass's video: frames from the camera (any rate; each keeps its own time) encoded
// to H.264 in an MKV (which plays up to where it stopped if taw doesn't finish it). The camera's
// thread converts each frame into a ring of frames and returns; the encoder thread ("taw cam
// rec", low priority) encodes and writes. A full ring drops frames (counted).
class CamRecorder
{
public:
    struct Settings
    {
        int fps = 30;                 // what the camera is asked for: the keyframe spacing (a second)
        int crf = 23, maxrateKbps = 3000;
        juce::String preset = "veryfast";
        int ring = 30;                // frames of slack
        int maxHeight = 0;            // a bigger picture is scaled down to this (0: as it comes)
    };

    CamRecorder (const juce::File& out, Settings);
    ~CamRecorder(); // stops (finishing the file) if it hasn't

    // The camera's thread (or a test's): a frame and when it arrived (high-resolution ticks).
    void push (const juce::Image&, juce::int64 ticks);

    void stop();              // no more frames: the encoder finishes the file in the background
    bool finished() const;    // ...and has
    void waitUntilFinished(); // blocks (tests, quitting)

    const juce::File file;
    juce::int64 firstTicks() const { return first.load(); } // -1: no frame yet
    int frames() const { return encoded.load(); }
    int dropped() const { return droppedFrames.load(); }
    int width() const { return w.load(); }
    int height() const { return h.load(); }
    juce::String error() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    std::atomic<juce::int64> first { -1 };
    std::atomic<int> encoded { 0 }, droppedFrames { 0 }, w { 0 }, h { 0 };
};

//==============================================================================
// What plays with a cam, per track, in time order: built on the message thread from the tree
// (and the sidecars) and handed to the decode threads whole, never changed after.
struct CamSegment
{
    juce::int64 from = 0, to = 0; // timeline, samples
    juce::int64 fileAt = 0;       // the take file's sample at from
    juce::File video;
    double at = 0.0;              // sidecar at + nudge
    juce::String audio;           // the take file (as the clip names it)

    double seconds (juce::int64 heard, double sampleRate) const
    {
        return at + (double) (fileAt + (heard - from)) / sampleRate;
    }
};

struct CamTrack
{
    juce::String uid, name; // name: as the track row shows it ("3 Vox")
    int index = 0;          // the track's place in the session
    std::vector<CamSegment> segments;

    // Heard or not: a muted track (or one soloed out) shows no cam; mute automation counts as
    // it plays.
    bool muted = false, soloedOut = false;
    Curve muteCurve;
    bool audibleAt (juce::int64 pos) const
    {
        if (soloedOut)
            return false;
        return muteCurve.empty() ? ! muted : muteCurve.at (pos) < 0.5f;
    }

    const CamSegment* at (juce::int64 pos) const;   // playing at pos (nullptr: none)
    const CamSegment* after (juce::int64 pos) const; // the next to start after pos
};

struct CamMap
{
    double sampleRate = 44100.0;
    std::vector<CamTrack> tracks; // in session order, only those with cam takes

    const CamTrack* track (const juce::String& uid) const;
};

// Consolidate's cam when the range played pieces of several videos: the pictures that played
// over [from, to) of the timeline, from these segments (in time order), rendered to one new
// video at 30 fps, black where no cam played, at the first video's size. Its time 0 is `from`
// (a sidecar's at: 0). Slow (decodes and encodes every frame): for a background thread, which
// stop() ends early (the file then goes). Returns what went wrong, or nothing.
juce::String renderCams (const std::vector<CamSegment>&, juce::int64 from, juce::int64 to, double sampleRate, const juce::File& out,
                         const std::function<bool()>& stop);

// ...on its own thread ("taw cam render", low priority), then the sidecar for the new take file.
struct CamRenderJob final : juce::Thread
{
    CamRenderJob (std::vector<CamSegment> s, juce::int64 f, juce::int64 t, double sr, juce::File video, juce::File sidecar, juce::String audio)
        : Thread ("taw cam render"), segments (std::move (s)), from (f), to (t), sampleRate (sr), out (std::move (video)), sidecarFile (std::move (sidecar)),
          audioName (std::move (audio))
    {
    }

    ~CamRenderJob() override { stopThread (30000); }

    void run() override
    {
        error = renderCams (segments, from, to, sampleRate, out, [this] { return threadShouldExit(); });

        if (error.isEmpty())
        {
            CamSidecar sc;
            sc.audio = audioName;
            sc.video = out.getFileName();
            sc.late = 0.0; // the pictures are already where they played
            writeCamSidecar (sidecarFile, sc);
        }

        done = true;
    }

    const std::vector<CamSegment> segments;
    const juce::int64 from, to;
    const double sampleRate;
    const juce::File out, sidecarFile;
    const juce::String audioName;
    juce::String error; // read once done
    std::atomic<bool> done { false };
};

//==============================================================================
// The grid: n tiles in an area, the column count giving the biggest picture (the cell less the
// caption area, fitted at the video's aspect); ties go to fewer empty cells. The last row is
// centred. Plain layout, tested without a window (--camgridtest).
struct CamCell
{
    juce::Rectangle<int> cell, area, picture, caption; // area: the cell less the caption; picture: fitted in area
    int column = 0, row = 0;
};
std::vector<CamCell> camGrid (int n, juce::Rectangle<int> within, int captionMin, double aspect = 16.0 / 9.0, int gap = 4);
int camGridColumns (int n, int w, int h, int captionMin, double aspect = 16.0 / 9.0, int gap = 4);

//==============================================================================
// The decode pool: a picture per tile (a track), decoded at the tile's size from the CamMap at
// the clock, by a few shared threads ("taw cams", low priority). A tile keeps its decoder while
// the clips it plays come from one video; a second decoder opens the next video ahead of a
// change. A tile coming in is decoded ahead at its start, so it appears with a picture.
class CamPool
{
public:
    // heard: the timeline position the picture is for (samples), asked on the decode threads.
    // threads 0: none (tests call step()).
    CamPool (std::function<juce::int64()> heard, int threads);
    ~CamPool();

    void setMap (std::shared_ptr<const CamMap>);

    struct Want
    {
        juce::String uid;
        int w = 0, h = 0;          // physical pixels
        juce::int64 warmAt = -1;   // >= 0: a tile coming in: decode its picture for then, not for the clock
    };
    void setWants (std::vector<Want>); // tiles not named are let go

    juce::Image picture (const juce::String& uid) const; // the latest (another size for a frame or two after a resize)
    int serial (const juce::String& uid) const;         // bumps with each new picture (-1: none)

    // For tests: what a tile shows (its video, its frame number; -1 none).
    juce::File shownVideo (const juce::String& uid) const;
    juce::int64 shownFrame (const juce::String& uid) const;
    int opens() const { return openCount.load(); } // decoders opened so far

    bool step(); // one turn of decoding on the calling thread: true if a picture changed

private:
    struct Slot;
    struct Worker;
    std::function<juce::int64()> clock;
    mutable std::mutex lock; // slots, map
    std::map<juce::String, std::shared_ptr<Slot>> slots;
    std::shared_ptr<const CamMap> map;
    std::vector<std::unique_ptr<Worker>> workers;
    std::atomic<int> openCount { 0 };
    std::atomic<unsigned> nextSlot { 0 };
    bool work (Slot&, const CamMap&);
    std::shared_ptr<Slot> find (const juce::String&) const;
};
} // namespace taw
