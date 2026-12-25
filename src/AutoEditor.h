#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace taw
{
class App;

// The automation editor: one automation lane (a track's, or the mix's) in a window over the
// terminal, for the mouse: its curve against the parameter's own scale, zoomable in time and in
// value, so a move can be placed finely. Shift+E on a lane (or "edit" there, or a double-click on
// the lane) opens it.
//
// Points drag (to the grid in time; shift: ten times finer in value; ctrl: value only), a
// double-click makes one or takes one away, a drag over empty space selects several, and the
// selected ones move together, nudge with the arrows, or take a typed value. It edits the session
// tree directly, one undo step per gesture, in taw's undo. The cursor, the time selection and the
// playhead are taw's; keys it doesn't use go to taw, and esc hands the keyboard back.
class AutoEditor
{
public:
    explicit AutoEditor (App&);
    ~AutoEditor();

    void open (const juce::ValueTree& owner, const juce::String& param); // a TRACK, or the SESSION for the mix
    void close();
    bool isOpen() const;
    void* nativeHandle() const;

    void poll(); // once a frame: its close button, the track going away

private:
    struct Graph;
    struct Window;

    App& app;
    std::unique_ptr<Window> window;
};
} // namespace taw
