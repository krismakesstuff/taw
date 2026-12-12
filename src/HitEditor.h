#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace taw
{
class App;

// The hit editor: a sample track's hits, or a whole kit's, in a window over the terminal, for
// the mouse. A drum grid: time across, one row per sample track. Opened on a sample track it has
// that one row; opened on a kit, a row for every pad, in pad order, so every programmed beat of
// the kit is in one place. Shift+E on the track (or "edit" there, or a double-click on its lane)
// opens it.
//
// A double-click in a cell makes a hit (on one: takes it away, as a right-click does); ctrl+click
// makes one at once, and dragging on from there draws one in every cell crossed. Hits drag in
// time (to the grid; ctrl: off it; alt: a copy), a drag over empty space selects several, and
// the selected ones move together or nudge with the arrows. The lane underneath sets how hard
// each one hits. It edits the session tree directly, one undo step per gesture, in taw's undo.
// The cursor, the time selection and the playhead are taw's; keys it doesn't use go to taw, and
// esc hands the keyboard back.
class HitEditor
{
public:
    explicit HitEditor (App&);
    ~HitEditor();

    void open (const juce::ValueTree& track); // a sample track, or a kit (its bus)
    void close();
    bool isOpen() const;
    void* nativeHandle() const;

    void poll(); // once a frame: its close button, the track going away

private:
    struct Grid;
    struct Window;

    App& app;
    std::unique_ptr<Window> window;
};
} // namespace taw
