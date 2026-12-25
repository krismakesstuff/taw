#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <functional>
#include <vector>

namespace taw::stock
{
// A parameter as a plugin declares it. Values are in real units everywhere (dB, Hz, ms, 0-100 for
// percent; a choice's index; 0 or 1 for a switch): in presets, the DSP and typed lines.
//
// The id is for ever: sessions, automation and presets hold it. The name is what a person or an
// agent types ("Low Cut Freq" answers to "low cut freq", "lc_freq", "low cut f").
struct Param
{
    enum class Kind { number, choice, toggle };
    enum class Unit { none, hz, db, ms, seconds, percent, semitones, cents, ratio, times, perSecond, dbPerOct };

    juce::String id, name, section; // section: the group it's drawn in
    Kind kind = Kind::number;
    Unit unit = Unit::none;
    float min = 0.0f, max = 1.0f, def = 0.0f;
    float centre = 0.0f;         // what the middle of the knob is (skew); min: linear
    juce::StringArray choices;
    juce::String minText;        // what min is called when it isn't a number: "off", "-inf"
    bool canAutomate = true;
    int decimals = -1;           // -1: to suit the size of the number

    // Chained onto the makers below.
    Param offAtMin (juce::String text = "off") const { auto p = *this; p.minText = std::move (text); return p; }
    Param noAutomation() const { auto p = *this; p.canAutomate = false; return p; }
    Param mid (float c) const { auto p = *this; p.centre = c; return p; }
    Param places (int n) const { auto p = *this; p.decimals = n; return p; }

    juce::String text (float value) const;                                // "2.50 kHz", "-6.0 dB", "off"
    std::optional<float> value (const juce::String& typed) const;         // the same back, and as people type it
    std::unique_ptr<juce::RangedAudioParameter> make() const;

    juce::String numberText (float value) const; // text, for a number: with its unit
};

// Makers. The range's skew: hz and times are logarithmic, others linear unless .mid() says.
Param number (juce::String id, juce::String name, juce::String section, float min, float max, float def, Param::Unit = Param::Unit::none);
Param hz (juce::String id, juce::String name, juce::String section, float min, float max, float def);
Param db (juce::String id, juce::String name, juce::String section, float min, float max, float def);
Param ms (juce::String id, juce::String name, juce::String section, float min, float max, float def); // min 0 is fine
Param percent (juce::String id, juce::String name, juce::String section, float def, float min = 0.0f, float max = 100.0f);
Param choice (juce::String id, juce::String name, juce::String section, juce::StringArray choices, int def);
Param toggle (juce::String id, juce::String name, juce::String section, bool def);
} // namespace taw::stock
