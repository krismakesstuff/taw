#pragma once

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <optional>
#include <vector>

// How a plugin's parameters are named and valued in a typed line: "threshold -20", "b1 freq 2k",
// "mix 30", "ratio up 1". One reading of it, shared by taw's command line (and so its agents) and
// the command line in the stock plugins' own windows, so what works in one works in the other.
// JUCE's core only; no state. (docs/plan-stock-plugins.md)
namespace taw::lang
{
struct Named
{
    juce::String id, name; // "b1_freq", "Band 1 Freq". Either may be typed.
};

// A line cut into the parameter it names and what's left for the value.
struct Match
{
    int index = -1;     // into the list given, or -1
    juce::String rest;  // the value as typed ("-20", "up 1", ""), trimmed
    juce::String error; // when index is -1: no such parameter, or which of several
};

namespace detail
{
struct Piece
{
    juce::String text; // lower case
    int end;           // where it ends in the line
};

// "b1 freq 2k" -> b, 1, freq, 2, k. Letters and digits part, and punctuation separates.
inline std::vector<Piece> pieces (const juce::String& line)
{
    std::vector<Piece> out;
    const auto isDigit = [] (juce::juce_wchar c) { return c >= '0' && c <= '9'; };

    for (int i = 0; i < line.length();)
    {
        const auto c = line[i];

        if (! juce::CharacterFunctions::isLetterOrDigit (c))
        {
            ++i;
            continue;
        }

        int e = i + 1;

        while (e < line.length() && juce::CharacterFunctions::isLetterOrDigit (line[e]) && isDigit (line[e]) == isDigit (c))
            ++e;

        out.push_back ({ line.substring (i, e).toLowerCase(), e });
        i = e;
    }

    return out;
}

// How well the first n pieces typed name this: 0 not at all; 1 each starts a word of the name, in
// order; 2 they are whole words of it; 3 they start every word of it ("pos" is Position before it's
// pos_spread); 4 they are all of it. The name's numbers must be whole ("band 1" isn't Band 12).
inline int rank (const std::vector<Piece>& typed, size_t n, const std::vector<Piece>& name)
{
    size_t at = 0;
    bool whole = true;

    for (size_t i = 0; i < n; ++i)
    {
        const auto& t = typed[i].text;
        const bool number = t.containsOnly ("0123456789");

        while (at < name.size() && ! (number ? name[at].text == t : name[at].text.startsWith (t)))
            ++at;

        if (at == name.size())
            return 0;

        whole = whole && name[at].text == t;
        ++at;
    }

    return (n == name.size() ? 3 : 1) + (whole ? 1 : 0);
}
} // namespace detail

// The parameter a line starts with: its id or name, or the words of its name shortened, as long as
// only one fits ("thresh", "low cut f"). The longest reading wins, so numbers in names work.
inline Match match (const std::vector<Named>& params, const juce::String& line)
{
    const auto typed = detail::pieces (line);
    std::vector<std::array<std::vector<detail::Piece>, 3>> names;

    // A switch's id can end in "_on" (b1_on, Band 1). That word is left for the value, so "b1 on"
    // turns it on rather than asking after it.
    const auto isSwitch = [] (const Named& p) { return p.id.endsWith ("_on"); };

    for (const auto& p : params)
        names.push_back ({ detail::pieces (isSwitch (p) ? p.id.dropLastCharacters (3) : p.id), detail::pieces (p.name),
                           detail::pieces (p.name.removeCharacters ("-/")) }); // "predelay" for Pre-delay

    std::vector<int> several;

    for (size_t n = typed.size(); n > 0; --n)
    {
        if (typed[0].text.containsOnly ("0123456789"))
            break;

        int best = 0;
        std::vector<int> found;

        for (size_t i = 0; i < names.size(); ++i)
        {
            const auto r = std::max ({ detail::rank (typed, n, names[i][0]), detail::rank (typed, n, names[i][1]), detail::rank (typed, n, names[i][2]) });

            if (r > best)
                found.clear(), best = r;

            if (r > 0 && r == best)
                found.push_back ((int) i);
        }

        if (found.size() == 1)
        {
            auto rest = line.substring (typed[n - 1].end).trimStart();

            if (rest.startsWithChar ('=') || rest.startsWithChar (':'))
                rest = rest.substring (1);

            // "b1_on off", "b1_on = 1": the id in full, then a value.
            if (isSwitch (params[(size_t) found.front()]))
            {
                const auto after = rest.trimCharactersAtStart ("_ ");

                if (after.equalsIgnoreCase ("on"))
                    rest = after;
                else if (after.startsWithIgnoreCase ("on") && ! juce::CharacterFunctions::isLetterOrDigit (after[2]))
                    rest = after.substring (3).trimCharactersAtStart ("=: ");
            }

            return { found.front(), rest.trim(), {} };
        }

        if (found.size() > 1 && several.empty())
            several = found;
    }

    if (several.empty())
        return { -1, {}, "no parameter called " + line.trim().quoted() };

    juce::StringArray list;

    for (size_t i = 0; i < several.size() && i < 8; ++i)
        list.add (params[(size_t) several[i]].name);

    if (several.size() > 8)
        list.add ("...");

    return { -1, {}, "which one? " + list.joinIntoString (", ") };
}

// A number as typed, in the unit's base: "2k" 2000, "2.5 khz" 2500, "250ms" 250, "1.5s" 1500 (in
// ms), "-6 dB" -6, "30%" 30, "4:1" 4, "-inf" (a very low number). seconds: plain numbers and "s"
// are seconds and ms are thousandths. Nothing when it isn't a number.
inline std::optional<double> number (const juce::String& textIn, bool seconds = false)
{
    const auto text = textIn.trim().toLowerCase().removeCharacters (" ,");

    if (text == "-inf" || text == "-infdb")
        return -1000.0;

    int e = 0;

    while (e < text.length() && juce::String ("+-0123456789.").containsChar (text[e]))
        ++e;

    const auto digits = text.substring (0, e), unit = text.substring (e);

    if (! digits.containsAnyOf ("0123456789") || digits.substring (1).containsAnyOf ("+-"))
        return std::nullopt;

    const auto v = digits.getDoubleValue();

    if (unit == "k" || unit == "khz")
        return v * 1000.0;
    if (unit == "s" || unit == "sec")
        return seconds ? v : v * 1000.0;
    if (unit == "ms")
        return seconds ? v / 1000.0 : v;

    for (const auto* known : { "", "hz", "db", "%", "st", "ct", "cents", "x", ":1", "/s", "db/oct" })
        if (unit == known)
            return v;

    return std::nullopt;
}

// "up", "up 3", "down 0.5": a step from where it is now (a sign alone sets the value, as it does
// everywhere in taw: "-6" is -6 dB). The amount, signed; without one, 0 for the default step.
struct Step
{
    int direction = 0;            // 1 or -1
    std::optional<double> amount; // always positive
};

inline std::optional<Step> step (const juce::String& value)
{
    const auto word = value.upToFirstOccurrenceOf (" ", false, false).toLowerCase();
    const auto rest = value.fromFirstOccurrenceOf (" ", false, false).trim();

    if (word != "up" && word != "down")
        return std::nullopt;

    Step s { word == "up" ? 1 : -1, std::nullopt };

    if (rest.isNotEmpty())
    {
        const auto n = number (rest);

        if (! n)
            return std::nullopt;

        s.amount = std::abs (*n);
    }

    return s;
}

// Presets by typed words: every word starts a word of the text, any order. For "preset warm pad".
inline bool hasWords (const juce::String& text, const juce::String& words)
{
    const auto in = detail::pieces (text), want = detail::pieces (words);

    return std::all_of (want.begin(), want.end(), [&] (const auto& w)
                        { return std::any_of (in.begin(), in.end(), [&] (const auto& t) { return t.text.startsWith (w.text); }); });
}
} // namespace taw::lang
