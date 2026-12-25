#include "Params.h"

#include "../../src/ParamLanguage.h"

namespace taw::stock
{
using Unit = Param::Unit;
using Kind = Param::Kind;

// juce::String (v, 0) isn't a whole number but every digit there is.
static juce::String fixed (float v, int places)
{
    return places > 0 ? juce::String (v, places) : juce::String (juce::roundToInt (v));
}

juce::String Param::text (float v) const
{
    if (kind == Kind::toggle)
        return v >= 0.5f ? "on" : "off";

    if (kind == Kind::choice)
        return choices[juce::jlimit (0, choices.size() - 1, juce::roundToInt (v))];

    if (minText.isNotEmpty() && v <= min + (max - min) * 1.0e-6f)
        return minText;

    // A hair under zero (a knob's position turned back into dB) isn't "-0.0".
    const auto shown = numberText (v);
    return shown.startsWithChar ('-') && ! shown.containsAnyOf ("123456789") ? shown.substring (1) : shown;
}

juce::String Param::numberText (float v) const
{
    const auto places = [this] (float x, int most)
    {
        const auto a = std::abs (x);
        return fixed (x, decimals >= 0 ? decimals : a >= 100.0f ? 0 : a >= 10.0f ? juce::jmin (1, most) : most);
    };

    switch (unit)
    {
        case Unit::hz:        return v >= 1000.0f ? fixed (v / 1000.0f, 2) + " kHz" : places (v, 2) + " Hz";
        case Unit::db:        return fixed (v, decimals >= 0 ? decimals : 1) + " dB";
        case Unit::ms:        return v >= 1000.0f ? fixed (v / 1000.0f, 2) + " s" : places (v, 2) + " ms";
        case Unit::seconds:   return v < 1.0f ? juce::String (juce::roundToInt (v * 1000.0f)) + " ms" : fixed (v, 2) + " s";
        case Unit::percent:   return fixed (v, decimals >= 0 ? decimals : 0) + " %";
        case Unit::semitones: return places (v, 2) + " st";
        case Unit::cents:     return fixed (v, decimals >= 0 ? decimals : 0) + " ct";
        case Unit::ratio:     return places (v, 1) + ":1";
        case Unit::times:     return places (v, 2) + "x";
        case Unit::perSecond: return places (v, 1) + " /s";
        case Unit::dbPerOct:  return places (v, 1) + " dB/oct";
        case Unit::none:
        default:              return places (v, 2);
    }
}

std::optional<float> Param::value (const juce::String& typedIn) const
{
    const auto typed = typedIn.trim().toLowerCase();

    if (typed.isEmpty())
        return std::nullopt;

    if (kind == Kind::toggle)
    {
        if (typed == "on" || typed == "yes" || typed == "true" || typed == "1")
            return 1.0f;
        if (typed == "off" || typed == "no" || typed == "false" || typed == "0")
            return 0.0f;

        return std::nullopt;
    }

    if (kind == Kind::choice)
    {
        // Exactly, then the only one it starts, then the same number ("24" is "24 dB/oct").
        for (int i = 0; i < choices.size(); ++i)
            if (choices[i].equalsIgnoreCase (typed))
                return (float) i;

        // Note values said in full: "1/8 dotted" is 1/8d.
        if (const auto note = typed.replace (" dotted", "d").replace (" triplet", "t"); note != typed)
            return value (note);

        // The same number, whole: "1" is "1 ms", not "10 ms".
        if (const auto n = lang::number (typed))
            for (int i = 0; i < choices.size(); ++i)
                if (const auto c = lang::number (choices[i]); c && juce::exactlyEqual (*c, *n))
                    return (float) i;

        int found = -1, count = 0;

        for (int i = 0; i < choices.size(); ++i)
            if (lang::hasWords (choices[i], typed) && ! typed.containsChar ('/'))
                found = i, ++count;

        if (count == 1)
            return (float) found;

        found = -1, count = 0;

        for (int i = 0; i < choices.size(); ++i)
            if (choices[i].startsWithIgnoreCase (typed))
                found = i, ++count;

        return count == 1 ? std::optional<float> ((float) found) : std::nullopt;
    }

    if (minText.isNotEmpty() && typed == minText.toLowerCase())
        return min;

    if (const auto n = lang::number (typed, unit == Unit::seconds))
        return juce::jlimit (min, max, (float) *n);

    return std::nullopt;
}

std::unique_ptr<juce::RangedAudioParameter> Param::make() const
{
    const juce::ParameterID pid (id, 1);
    const auto self = *this;

    // Hosts show this text, and hand back text typed into them: the same reading as everywhere.
    if (kind == Kind::choice)
        return std::make_unique<juce::AudioParameterChoice> (pid, name, choices, (int) def,
            juce::AudioParameterChoiceAttributes().withAutomatable (canAutomate)
                .withStringFromValueFunction ([self] (int v, int) { return self.text ((float) v); })
                .withValueFromStringFunction ([self] (const juce::String& t) { return (int) self.value (t).value_or (self.def); }));

    if (kind == Kind::toggle)
        return std::make_unique<juce::AudioParameterBool> (pid, name, def >= 0.5f,
            juce::AudioParameterBoolAttributes().withAutomatable (canAutomate)
                .withStringFromValueFunction ([self] (bool v, int) { return self.text (v ? 1.0f : 0.0f); })
                .withValueFromStringFunction ([self] (const juce::String& t) { return self.value (t).value_or (self.def) >= 0.5f; }));

    juce::NormalisableRange<float> range (min, max);

    if (centre > min && centre < max)
        range.setSkewForCentre (centre);

    return std::make_unique<juce::AudioParameterFloat> (pid, name, range, def,
        juce::AudioParameterFloatAttributes().withAutomatable (canAutomate)
            .withStringFromValueFunction ([self] (float v, int) { return self.text (v); })
            .withValueFromStringFunction ([self] (const juce::String& t) { return self.value (t).value_or (self.def); }));
}

//==============================================================================
Param number (juce::String id, juce::String name, juce::String section, float min, float max, float def, Unit unit)
{
    Param p;
    p.id = std::move (id), p.name = std::move (name), p.section = std::move (section);
    p.min = min, p.max = max, p.def = def, p.unit = unit;
    return p;
}

Param hz (juce::String id, juce::String name, juce::String section, float min, float max, float def)
{
    return number (std::move (id), std::move (name), std::move (section), min, max, def, Unit::hz).mid (std::sqrt (min * max));
}

Param db (juce::String id, juce::String name, juce::String section, float min, float max, float def)
{
    return number (std::move (id), std::move (name), std::move (section), min, max, def, Unit::db);
}

Param ms (juce::String id, juce::String name, juce::String section, float min, float max, float def)
{
    return number (std::move (id), std::move (name), std::move (section), min, max, def, Unit::ms)
        .mid (min > 0.0f ? std::sqrt (min * max) : max * 0.1f);
}

Param percent (juce::String id, juce::String name, juce::String section, float def, float min, float max)
{
    return number (std::move (id), std::move (name), std::move (section), min, max, def, Unit::percent);
}

Param choice (juce::String id, juce::String name, juce::String section, juce::StringArray choices, int def)
{
    auto p = number (std::move (id), std::move (name), std::move (section), 0.0f, (float) (choices.size() - 1), (float) def);
    p.kind = Kind::choice;
    p.choices = std::move (choices);
    return p;
}

Param toggle (juce::String id, juce::String name, juce::String section, bool def)
{
    auto p = number (std::move (id), std::move (name), std::move (section), 0.0f, 1.0f, def ? 1.0f : 0.0f);
    p.kind = Kind::toggle;
    return p;
}
} // namespace taw::stock
