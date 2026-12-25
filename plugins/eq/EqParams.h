#pragma once

#include "Dsp.h"
#include "StockPlugin.h"

// taw EQ's parameters (docs/plan-stock-plugins.md, section 1), and reading them as Settings.
namespace taw::stock::eq
{
inline std::vector<Param> parameters()
{
    const juce::StringArray slopes { "12 dB/oct", "24 dB/oct", "48 dB/oct" }, types { "bell", "low shelf", "high shelf", "notch" };
    const std::array<int, (size_t) numBands> type { 1, 0, 0, 2 };
    const std::array<float, (size_t) numBands> freq { 100.0f, 400.0f, 2000.0f, 8000.0f };

    std::vector<Param> p { toggle ("lc_on", "Low Cut", "Low Cut", false),
                           hz ("lc_freq", "Low Cut Freq", "Low Cut", 20.0f, 1000.0f, 80.0f),
                           choice ("lc_slope", "Low Cut Slope", "Low Cut", slopes, 1) };

    for (int i = 0; i < numBands; ++i)
    {
        const auto id = "b" + juce::String (i + 1), name = "Band " + juce::String (i + 1);
        p.push_back (toggle (id + "_on", name, name, true));
        p.push_back (choice (id + "_type", name + " Type", name, types, type[(size_t) i]));
        p.push_back (hz (id + "_freq", name + " Freq", name, 20.0f, 20000.0f, freq[(size_t) i]));
        p.push_back (db (id + "_gain", name + " Gain", name, -18.0f, 18.0f, 0.0f));
        p.push_back (number (id + "_q", name + " Q", name, 0.1f, 18.0f, 0.71f).mid (1.34f));
    }

    p.push_back (toggle ("hc_on", "High Cut", "High Cut", false));
    p.push_back (hz ("hc_freq", "High Cut Freq", "High Cut", 1000.0f, 20000.0f, 12000.0f));
    p.push_back (choice ("hc_slope", "High Cut Slope", "High Cut", slopes, 1));
    p.push_back (db ("output", "Output", "Output", -18.0f, 18.0f, 0.0f));
    return p;
}

// Looks the parameters up once; reading them is then safe from any thread.
class Reader
{
public:
    static constexpr size_t count = 7 + 5 * (size_t) numBands;
    using Values = std::array<float, count>;

    explicit Reader (const StockPlugin& p)
    {
        size_t n = 0;

        for (const auto* id : { "lc_on", "lc_freq", "lc_slope", "hc_on", "hc_freq", "hc_slope", "output" })
            raw[n++] = &p.raw (id);

        for (int b = 1; b <= numBands; ++b)
            for (const auto* what : { "_on", "_type", "_freq", "_gain", "_q" })
                raw[n++] = &p.raw ("b" + juce::String (b) + what);
    }

    Values values() const
    {
        Values v {};

        for (size_t i = 0; i < count; ++i)
            v[i] = raw[i]->load (std::memory_order_relaxed);

        return v;
    }

    static bool same (const Values& a, const Values& b)
    {
        for (size_t i = 0; i < count; ++i)
            if (! juce::exactlyEqual (a[i], b[i]))
                return false;

        return true;
    }

    static Settings settings (const Values& v)
    {
        Settings s;
        s.low = { v[0] >= 0.5f, v[1], 1 << juce::roundToInt (v[2]) };
        s.high = { v[3] >= 0.5f, v[4], 1 << juce::roundToInt (v[5]) };
        s.output = v[6];

        for (size_t b = 0; b < (size_t) numBands; ++b)
        {
            const auto* x = v.data() + 7 + 5 * b;
            s.bands[b] = { x[0] >= 0.5f, (Type) juce::roundToInt (x[1]), x[2], x[3], x[4] };
        }

        return s;
    }

private:
    std::array<const std::atomic<float>*, count> raw {};
};
} // namespace taw::stock::eq
