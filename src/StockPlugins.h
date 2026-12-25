#pragma once

#include <juce_core/juce_core.h>

// The plugins that come with taw (plugins/, docs/plan-stock-plugins.md): a "plugins" folder
// beside it holding "taw EQ.vst3" and the rest, their presets (Presets/taw/<plugin>/...) and the
// OpenPresets files that describe those (OpenPresets/taw/<plugin>/...).
namespace taw::stock
{
juce::File folder(); // none when there isn't one (the hub's copy of taw, a build without them)

// Whether two .vst3 bundles are the same plugin, by the class IDs they're made with. Read from
// their moduleinfo.json, so nothing is loaded; a bundle without one is nobody's.
bool samePlugin (const juce::File& a, const juce::File& b);

// taw --install-plugins: copies them to the current user's own plugin and preset folders, where
// other DAWs look. What's there already is replaced only when it's taw's. Prints what it did;
// the exit code is 1 when something couldn't be written.
int install();
} // namespace taw::stock
