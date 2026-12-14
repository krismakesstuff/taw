#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

struct AVFrame;

namespace taw
{
// Picture for scoring: a video file decoded with FFmpeg, in a window of its own that follows
// the playhead. The audio is the clock; the picture only ever looks at where the playhead is.

struct VideoInfo
{
    int width = 0, height = 0;
    double fps = 0.0;      // the stream's frame rate (r_frame_rate), what "a frame" means
    int fpsNum = 25, fpsDen = 1; // ...exactly
    double duration = 0.0; // seconds
    juce::String codec;
};

// The FFmpeg DLLs are there and load (Windows loads them on first use). why: what's missing.
bool videoAvailable (juce::String& why);

// Decodes the frame showing at a time, exactly: the last frame whose timestamp is at or before
// it. Moving forward a little decodes on from where it is; anything else seeks to the keyframe
// before and decodes up to the frame. One thread at a time.
class VideoDecoder
{
public:
    VideoDecoder();
    ~VideoDecoder();

    // threads: FFmpeg's decoding threads (2 for the video; 1 for a cam tile, where many decode
    // at once and each thread would copy the decoder's state).
    bool open (const juce::File&, juce::String& error, int threads = 2);
    const VideoInfo& info() const { return videoInfo; }
    bool isOpen() const { return impl != nullptr; }

    // Positions on the frame showing at `seconds` (0 = the start of the first frame) and returns
    // its number (from its timestamp), or -1 before the start, past the end, or on an error.
    juce::int64 seek (double seconds);

    // That frame, scaled to w x h (an ARGB image, reused when it's already that size).
    void render (juce::Image& into, int w, int h);
    const AVFrame* frame() const; // ...as decoded (nullptr: none)

    int seeks = 0, decodedFrames = 0; // what it took, for tests

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    VideoInfo videoInfo;
};

// Bouncing with picture: an MP4 of the video, re-encoded as H.264 so every frame is exactly
// where it was (each one is the frame the window would show then; black before or after the
// video), with the mix as AAC. Fed the mix a block at a time, it encodes the frames up to there.
class VideoMuxer
{
public:
    // from: where in the video the bounce starts, seconds (negative: black until it starts).
    // samples: how long the bounce is, at sampleRate.
    VideoMuxer (const juce::File& out, const juce::File& video, double from, juce::int64 samples, double sampleRate, juce::String& error);
    ~VideoMuxer();

    bool write (const juce::AudioBuffer<float>&, int numSamples);
    bool finish(); // the rest of the picture, then the file's index

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

// The video window and the thread that keeps it on the right frame. The window is only a view:
// a normal window (move it, size it, put it on another screen) that never takes the keyboard
// and takes no clicks. Its close button hides it.
class VideoPlayer
{
public:
    // clock: where the picture should be, in seconds into the video; asked on the decoder
    // thread, so it reads only what's safe there. Negative (or NaN): before the video, black.
    explicit VideoPlayer (std::function<double()> clock);
    ~VideoPlayer();

    bool open (const juce::File&, juce::String& error);
    const VideoInfo& info() const;
    juce::File file() const;

    void setVisible (bool);
    bool isVisible() const;
    bool takeCloseRequest(); // its close button was pressed (it's hidden) since last asked
    bool hasKeyboard() const; // it was activated anyway (Windows can): give the keyboard back

    // Where the window is, to put it back there next time (JUCE's window state string).
    juce::String windowState() const;
    void restoreWindowState (const juce::String&);

    // For tests: the frame on screen (-1: black) and a copy of the picture.
    juce::int64 shownFrame() const;
    juce::Image snapshot() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

// Re-rendered picture: a version number at the end of a file's name, before the extension
// ("shot_v003.mp4", "shot-v3.mov", "shotv0005.mp4"): prefix "shot_v", number 3. number -1: none.
struct VideoVersion
{
    juce::String prefix;
    int number = -1;
};
VideoVersion videoVersion (const juce::String& fileName);

// The highest-numbered sibling of a versioned file: same folder, prefix and extension (the
// newer one on a tie, v01 and v001). The file itself when there's none higher, or no version.
juce::File latestVideoVersion (const juce::File&);

// A file another app is writing (a render): says when it has changed from what's loaded and
// then held still (the same size and time) for a while. Times in milliseconds, any clock.
struct FileSettle
{
    struct Stamp
    {
        juce::int64 size = -1, modified = 0; // size -1: no file
        bool operator== (const Stamp& o) const { return size == o.size && modified == o.modified; }
        bool operator!= (const Stamp& o) const { return ! (*this == o); }
    };
    static Stamp stampOf (const juce::File&);

    void reset (Stamp nowLoaded) { loaded = seen = nowLoaded; since = 0; }
    bool changed() const { return seen != loaded; } // a change seen, settled or not

    // Called now and then with the file's stamp. A missing file is no change (yet).
    bool settled (Stamp now, juce::int64 nowMs, juce::int64 settleMs = 1500)
    {
        if (now.size < 0 || now == loaded)
        {
            seen = loaded;
            return false;
        }

        if (now != seen)
        {
            seen = now;
            since = nowMs;
            return false;
        }

        return nowMs - since >= settleMs;
    }

    void accept() { loaded = seen; } // what's seen is loaded now (or given up on, until it changes again)

    Stamp loaded, seen;
    juce::int64 since = 0;
};
} // namespace taw
