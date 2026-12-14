#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

namespace juce
{
class CameraDevice;
}

namespace taw
{
// The one camera. A webcam opens once (DirectShow devices are exclusive), so the cam window,
// the armed tracks' live tile and the take recorder all listen to this. Each frame is stamped
// with the high-resolution clock (QPC on Windows) as it arrives and handed on, on the camera's
// thread.
class CamSource
{
public:
    CamSource();
    ~CamSource();

    static juce::StringArray devices(); // the cameras attached, by name

    // Hears every frame, on the camera's thread: keep it short (a copy, a conversion).
    struct Listener
    {
        virtual ~Listener() = default;
        virtual void camFrame (const juce::Image&, juce::int64 ticks) = 0;
    };

    // Opens the camera called device (empty, or gone: the first) at up to maxW x maxH. Already
    // open as asked: nothing. Takes the camera 0.5 to 2 s. Returns what went wrong, or nothing.
    juce::String open (const juce::String& device, int maxW, int maxH);
    void close();
    bool isOpen() const;
    juce::String device() const { return openName; } // the camera that's open (none: empty)

    void addListener (Listener*);
    void removeListener (Listener*);

    juce::Image latest() const;   // the last frame (invalid: none yet)
    int frames() const;           // how many so far, since it opened
    juce::CameraDevice* camera(); // macOS: for JUCE's viewer

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    juce::String openName;
    int openW = 0, openH = 0;
};

class CamPool;

// A tile's name label, in its picture's top-left corner: the font (scaled with the tile), the
// dark box and the text's place in it. The box is as wide as the text as drawn (measured the
// way Graphics::drawText lays it out, rounded up), cut short only by the place's own width.
struct CamLabel
{
    juce::Font font { juce::FontOptions() };
    juce::Rectangle<int> box, text;
};
CamLabel camLabel (const juce::String& name, juce::Rectangle<int> place);

// The cam window: one window for screen recordings of taw, a view only (on top, never takes
// the keyboard, sized by dragging; its close button hides it, a close from
// outside such as taskkill quits taw: ViewClose.h). Two modes:
// - live ("taw cam"): the camera, one picture, mirrored and filling as set.
// - playback ("taw cams"): a grid of tiles, each a track's take cam as it plays (the pictures
//   come from a CamPool), its name in its corner and room for words under it; or the live
//   camera in one tile while tracks with capture on are armed.
class Cam
{
public:
    explicit Cam (CamSource&);
    ~Cam();

    void show();
    void hide();
    bool isVisible() const;
    bool wasShown() const { return impl != nullptr; } // the window was made this run
    bool takeCloseRequest();  // its close button was pressed since last asked
    bool hasKeyboard() const; // it was activated anyway (Windows can): give the keyboard back
    void tick();              // once a frame: draws what's new

    enum class Mode { live, playback };
    void setMode (Mode);
    Mode mode() const { return currentMode; }

    // A tile in playback. key: the CamPool picture it shows (a track uid); live: the camera.
    struct Tile
    {
        juce::String key, name;
        juce::Rectangle<int> area, picture, caption; // in the window (logical pixels); area: the cell less the caption
        bool live = false, recording = false;        // recording: red-edged
    };
    void setTiles (std::vector<Tile>, const CamPool*);
    const std::vector<Tile>& tiles() const { return tileList; }

    juce::Rectangle<int> contentArea() const; // where the tiles go (logical), empty before it's made
    double scale() const;                     // physical pixels per logical one

    void setMirror (bool); // left and right swapped, as a mirror shows you
    void setFill (bool);   // the picture fills its place (cropped); off: all of it, with bars

    // For tests and the spike: a copy of what the window shows now.
    juce::Image snapshot();

    // Where the window is (JUCE's window state string), kept in settings.json.
    juce::String windowState() const;
    void restoreWindowState (const juce::String&);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    CamSource& source;
    juce::String savedState; // until the window is made
    bool mirror = true, fill = true;
    Mode currentMode = Mode::live;
    std::vector<Tile> tileList;
    const CamPool* pool = nullptr;
    void make();
};
} // namespace taw
