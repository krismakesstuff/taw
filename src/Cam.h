#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace taw
{
// Cam: a window showing a camera, live, for screen recordings of taw (the recorder captures the
// desktop; taw records nothing of it). Like the keycast window it stays on top, never takes the
// keyboard, and is sized by dragging. The camera is open only while the window shows.
class Cam
{
public:
    Cam();
    ~Cam();

    static juce::StringArray devices(); // the cameras attached, by name

    // Opens the camera called device (empty, or gone: the first) and shows the window, made the
    // first time. Returns what went wrong, or nothing.
    juce::String show (const juce::String& device);
    void hide(); // and lets the camera go

    bool isVisible() const;
    bool wasShown() const { return impl != nullptr; } // the window was made this run
    bool takeCloseRequest();  // its close button was pressed since last asked
    bool hasKeyboard() const; // it was activated anyway (Windows can): give the keyboard back
    void tick();              // once a frame: draws a new picture if there is one

    juce::String device() const { return openName; } // the camera that's open (none: empty)

    void setMirror (bool); // left and right swapped, as a mirror shows you
    void setFill (bool);   // the picture fills the window (cropped); off: all of it, with bars

    // For tests: whether a picture has arrived, its size, and how many have.
    bool hasPicture() const;
    int pictures() const; // how many so far
    juce::Rectangle<int> pictureSize() const;

    // Where the window is (JUCE's window state string), kept in settings.json.
    juce::String windowState() const;
    void restoreWindowState (const juce::String&);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    juce::String openName;
    juce::String savedState; // until the window is made
    bool mirror = true, fill = true;
};
} // namespace taw
