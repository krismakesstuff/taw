#pragma once

#include "StockPlugin.h"

namespace taw::stock
{
// taw's dark theme, for the controls and for a plugin's own display.
namespace colours
{
inline const juce::Colour background { 0xff1e1e1e }, panel { 0xff262626 }, line { 0xff3a3a3a }, text { 0xffd0d0d0 }, dim { 0xff868686 },
    accent { 0xffd7875f }, good { 0xff87af5f }, bad { 0xffd75f5f };
}

juce::Font uiFont (float height, bool bold = false);

// A stock plugin's window: preset bar, the plugin's display, knobs and switches by section, and
// taw's command line along the bottom. Everything works by mouse, by keys and by typing:
//
//   type + enter     a command (StockPlugin::run); up/down with a line typed: earlier lines
//   left right       the control before / after; tab, shift+tab: the section before / after
//   up down, ] [     nudge it (shift: ten steps)
//   del              its default
//   page up / down   the preset before / after
//   ctrl+z, ctrl+y   undo, redo (ctrl+shift+z too)
//   esc              clears the line
//
// Space on an empty line goes to the host (play / stop in taw).
class StockEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit StockEditor (StockPlugin&);
    ~StockEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;
    void mouseDown (const juce::MouseEvent&) override;

    int focusedParam() const { return focus; }
    void focusParam (int index);
    juce::String typedLine() const { return typed; }
    void say (const Reply&);

private:
    struct Control;
    struct Look;
    struct Section
    {
        juce::String name;
        std::vector<int> params;
        juce::Rectangle<int> area;
    };

    void timerCallback() override;
    int layOut (int width); // places everything; the height it takes
    void showPresetMenu();
    void enter();

    StockPlugin& plugin;
    std::unique_ptr<Look> look;
    juce::TextButton previous { "<" }, next { ">" }, presetName;
    std::unique_ptr<juce::Component> display;
    std::vector<Section> sections;
    std::vector<std::unique_ptr<Control>> controls; // by parameter index
    juce::Rectangle<int> commandArea;

    int focus = 0;
    juce::String typed;
    juce::StringArray history;
    int historyAt = 0;
    Reply message;
};
} // namespace taw::stock
