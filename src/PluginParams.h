#pragma once

#include "OpenPresets.h"
#include "ParamLanguage.h"
#include "Plugins.h"

// Any hosted plugin's settings by name and in its own units: "2 set b threshold -20", "2 preset b
// warm vocal", and the agents' set_parameters and load_preset. PluginParams.cpp has App's side.
namespace taw::params
{
juce::String show (const juce::AudioProcessorParameter&, float value); // "-20.0 dB", as the plugin says it
juce::String range (const juce::AudioProcessorParameter&);             // "-60.0 dB to 0.0 dB", "low, mid, high"

// The value (0 to 1) for text as people type it: the plugin's own units ("-20", "2k", "on", "24
// dB/oct"), "up 1", "down", "reset"; a plain 40, 40% or 0.4 of the way where it has none. Plugins
// differ in what text they read, and some answer nonsense, so what they give back is checked by how
// they show it, and else the value that shows the number is looked for. Nothing: it doesn't take that.
std::optional<float> read (const juce::AudioProcessorParameter&, const juce::String& typed);

// A plugin's parameters as ParamLanguage.h takes them, in the order of settable(); and how well a
// line ("threshold -20") fits it, to tell which of a track's plugins is meant (0: not at all).
std::vector<lang::Named> names (const PluginSlot&);
int fit (const PluginSlot&, const juce::String& line);

// taw's one reader of the OpenPresets files, up to date. Message thread; what it gives out is
// good until the next call.
openpresets::Library& library();
} // namespace taw::params
