#include "Dsp.h"
#include "Tester.h"

// What each drum and each control does to the sound, measured against what it should do.
namespace taw::stock
{
namespace
{
using Buffer = juce::AudioBuffer<float>;

juce::MidiMessage on (int note, int velocity = 127) { return juce::MidiMessage::noteOn (10, note, (juce::uint8) velocity); }

// A rig with lines typed into it.
struct Patch : Rig
{
    Patch (Tester& t, std::initializer_list<juce::String> lines, double sampleRate = 48000.0, int block = 512) : Rig (sampleRate, block)
    {
        for (const auto& line : lines)
            t.check (type (line), "typing " + line);
    }

    // The next stretch, with messages at times in seconds.
    Buffer hear (double seconds, std::initializer_list<std::pair<double, juce::MidiMessage>> events = {})
    {
        juce::MidiBuffer m;

        for (const auto& [at, message] : events)
            m.addEvent (message, juce::roundToInt (at * rate));

        return play (seconds, m);
    }
};

double levelDb (const Buffer& b, double rate, double from, double to, int channel = 0)
{
    return rmsDb (b, (int) (from * rate), (int) ((to - from) * rate), channel);
}

// The pitch over a stretch, from where it crosses zero going up.
double hzBetween (const Buffer& b, double rate, double from, double to)
{
    double first = -1.0, last = -1.0;
    int turns = 0;

    for (int i = (int) (from * rate) + 1; i < (int) (to * rate); ++i)
        if (const float a = b.getSample (0, i - 1), c = b.getSample (0, i); a < 0.0f && c >= 0.0f)
        {
            last = i - 1 + (double) (a / (a - c));

            if (first < 0.0)
                first = last;
            else
                ++turns;
        }

    return turns > 0 ? turns * rate / (last - first) : 0.0;
}

// How bright: the frequency half the power is under.
double middleHz (const Buffer& b, double rate, int from = 0)
{
    constexpr int order = 13, size = 1 << order;
    std::vector<float> bins ((size_t) size * 2, 0.0f);
    juce::FloatVectorOperations::copy (bins.data(), b.getReadPointer (0, from), size);
    juce::dsp::FFT (order).performFrequencyOnlyForwardTransform (bins.data());
    double all = 0.0, sum = 0.0;

    for (int i = 0; i <= size / 2; ++i)
        all += (double) bins[(size_t) i] * bins[(size_t) i];

    for (int i = 0; i <= size / 2; ++i)
        if ((sum += (double) bins[(size_t) i] * bins[(size_t) i]) >= all * 0.5)
            return i * rate / size;

    return 0.0;
}

double difference (const Buffer& a, const Buffer& b)
{
    double most = 0.0;

    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < juce::jmin (a.getNumSamples(), b.getNumSamples()); ++i)
            most = juce::jmax (most, (double) std::abs (a.getSample (c, i) - b.getSample (c, i)));

    return most;
}

const juce::StringArray models { "kick", "snare", "rim", "clap", "tom", "hat", "cym" };

void setModels (Tester& t, Patch& p, const juce::String& to)
{
    for (const auto& m : models)
        t.check (p.type (m + "_model " + to), m + " model " + to);
}

void keys (Tester& t)
{
    // Every key: the ones on the map sound, the rest are silent.
    for (const auto* model : { "808", "909" })
        for (int note = 0; note < 128; ++note)
        {
            Patch p (t, {});
            setModels (t, p, model);
            const auto b = p.hear (0.25, { { 0.0, on (note) } });
            const auto loud = peakDb (b, 0, b.getNumSamples());
            const auto d = drum::drumOf (note);

            if (d < 0)
                t.check (loud < -150.0, juce::String (model) + " key " + juce::String (note) + " is silent");
            else // none lost, none that jumps out: the kit's in balance as it starts
                t.check (loud > -20.0 && loud < -3.0, juce::String (model) + " " + drum::names[(size_t) d].name + " (" + juce::String (note) + ") peaks at " + juce::String (loud, 1) + " dB");
        }

    for (int d = 0; d < drum::drums; ++d)
        t.check (drum::drumOf (drum::names[(size_t) d].note) == d, juce::String (drum::names[(size_t) d].name) + "'s key plays it");
}

void kicks (Tester& t)
{
    for (const auto* model : { "808", "909" })
    {
        const juce::String who = juce::String (model) + " kick";

        for (const double hz : { 40.0, 55.0, 80.0 })
        {
            Patch p (t, { "kick_model " + juce::String (model), "kick tune " + juce::String (hz), "kick decay 4000", "kick click 0" });
            const auto b = p.hear (1.6, { { 0.0, on (36) } });
            t.near (hzBetween (b, p.rate, 0.8, 1.5), hz, hz * 0.004, who + " settles at its tune");
        }

        // It starts above its pitch, and further above with more sweep.
        const auto early = [&] (const char* sweep)
        {
            Patch p (t, { "kick_model " + juce::String (model), "kick sweep " + juce::String (sweep), "kick click 0" });
            return hzBetween (p.hear (0.2, { { 0.0, on (36) } }), p.rate, 0.0, 0.06);
        };
        const double none = early ("0"), some = early ("50"), most = early ("100");
        t.near (none, 50.0, 1.5, who + " with no sweep starts at its pitch");
        t.check (some > none * 1.04 && most > some * 1.02, who + "'s sweep: " + juce::String (none, 1) + ", " + juce::String (some, 1) + ", " + juce::String (most, 1) + " Hz");

        // The decay is the time to fall 60 dB.
        Patch p (t, { "kick_model " + juce::String (model), "kick decay 1000", "kick drive 0", "kick click 0" });
        const auto b = p.hear (1.2, { { 0.0, on (36) } });
        t.near (levelDb (b, p.rate, 0.2, 0.3) - levelDb (b, p.rate, 0.7, 0.8), 30.0, 1.0, who + " falls 60 dB in its decay");

        const auto click = [&] (const char* amount)
        {
            Patch c (t, { "kick_model " + juce::String (model), "kick drive 0", "kick click " + juce::String (amount) });
            return middleHz (c.hear (0.3, { { 0.0, on (36) } }), c.rate);
        };
        t.check (click ("100") >= click ("0"), who + "'s click brightens it");
    }
}

void decays (Tester& t)
{
    struct One { const char* param; int note; const char* from; const char* to; };

    for (const auto* model : { "808", "909" })
        for (const auto& d : { One { "snare decay", 38, "150", "1200" }, { "clap decay", 39, "150", "1500" }, { "tom decay", 45, "150", "1500" }, { "closed hat decay", 42, "30", "300" },
                               { "open hat decay", 46, "200", "2000" }, { "crash decay", 49, "500", "5000" }, { "ride decay", 51, "400", "4000" }, { "conga decay", 63, "100", "1000" } })
        {
            const auto left = [&] (const char* ms)
            {
                Patch p (t, { juce::String (d.param) + " " + ms });
                setModels (t, p, model);
                const auto b = p.hear (0.4, { { 0.0, on (d.note) } });
                return levelDb (b, p.rate, 0.12, 0.3);
            };
            const double a = left (d.from), b = left (d.to);
            t.check (b > a + 6.0, juce::String (model) + " " + d.param + " " + d.to + " rings longer than " + d.from + ": " + juce::String (b, 1) + " and " + juce::String (a, 1) + " dB");
        }
}

void controls (Tester& t)
{
    // Tune and tone move the sound the way they say.
    struct One { const char* param; int note; const char* low; const char* high; };

    for (const auto* model : { "808", "909" })
        for (const auto& c : { One { "snare tone", 38, "0", "100" }, { "snare snappy", 38, "0", "100" }, { "clap tone", 39, "0", "100" }, { "hat tone", 42, "0", "100" }, { "tom tune", 45, "-12", "12" },
                               { "rim tune", 37, "-12", "12" }, { "cowbell tune", 56, "-12", "12" }, { "conga tune", 63, "-12", "12" }, { "snare tune", 38, "-12", "12" }, { "cymbal tune", 51, "-12", "12" } })
        {
            const auto at = [&] (const char* value)
            {
                Patch p (t, { juce::String (c.param) + " " + value });
                setModels (t, p, model);

                if (juce::String (c.param) == "snare tune")
                    p.type ("snare snappy 0");

                return middleHz (p.hear (0.3, { { 0.0, on (c.note) } }), p.rate);
            };
            const double a = at (c.low), b = at (c.high);
            t.check (b > a * 1.15, juce::String (model) + " " + c.param + " raises it: " + juce::String (a, 0) + " to " + juce::String (b, 0) + " Hz");
        }

    // Each choice of model changes its own drum, and only that.
    const std::pair<const char*, int> of[] { { "kick", 36 }, { "snare", 38 }, { "rim", 37 }, { "clap", 39 }, { "tom", 45 }, { "hat", 42 }, { "cym", 49 } };

    for (const auto& [name, note] : of)
        for (const auto& [other, key] : of)
        {
            Patch a (t, {}), b (t, { juce::String (name) + "_model 909" });
            const bool changed = difference (a.hear (0.2, { { 0.0, on (key) } }), b.hear (0.2, { { 0.0, on (key) } })) > 1.0e-3;
            t.check (changed == (note == key), juce::String (name) + "'s model " + (note == key ? "changes it" : "leaves the " + juce::String (other)));
        }

    // Levels: 6 dB is 6 dB, and off is off.
    const std::pair<const char*, int> levels[] { { "kick level", 36 }, { "snare level", 38 }, { "rim level", 37 }, { "clave level", 75 }, { "clap level", 39 }, { "tom level", 41 }, { "closed hat level", 42 },
                                                 { "open hat level", 46 }, { "conga level", 64 }, { "crash level", 49 }, { "ride level", 51 }, { "cowbell level", 56 }, { "maracas level", 70 } };

    for (const auto& [param, note] : levels)
    {
        const auto at = [&, name = param, key = note] (const char* value)
        {
            Patch p (t, { juce::String (name) + " " + value });
            const auto b = p.hear (0.3, { { 0.0, on (key) } });
            return peakDb (b, 0, b.getNumSamples());
        };
        t.near (at ("0") - at ("-6"), 6.0, 0.05, juce::String (param) + " in dB");
        t.check (at ("off") < -150.0, juce::String (param) + " off");
    }

    // Velocity.
    for (const auto& [name, note] : of)
    {
        const auto at = [&, key = note] (const char* amount, int velocity)
        {
            Patch p (t, { juce::String ("velocity ") + amount });
            const auto b = p.hear (0.3, { { 0.0, on (key, velocity) } });
            return peakDb (b, 0, b.getNumSamples());
        };
        t.near (at ("0", 20), at ("0", 127), 0.01, juce::String (name) + ": with no velocity amount every hit's the same");
        t.check (at ("100", 127) > at ("100", 40) + 9.0, juce::String (name) + ": velocity turns it down");
    }

    // Width: at nothing the two sides are one; at 100% a hat leans right. The kick stays put.
    {
        const auto lean = [&] (const char* width, int note)
        {
            Patch p (t, { juce::String ("width ") + width });
            const auto b = p.hear (0.2, { { 0.0, on (note) } });
            return levelDb (b, p.rate, 0.0, 0.1, 1) - levelDb (b, p.rate, 0.0, 0.1, 0);
        };
        t.near (lean ("0", 42), 0.0, 1.0e-6, "no width: the hat's in the middle");
        t.check (lean ("100", 42) > 3.0 && lean ("100", 50) < -3.0, "width puts the hat right and the high tom left");
        t.near (lean ("100", 36), 0.0, 1.0e-6, "the kick's always in the middle");
    }

    // Drive evens it out: the loud part comes nearer the quiet.
    {
        const auto crest = [&] (const char* amount)
        {
            Patch p (t, { juce::String ("drive ") + amount });
            const auto b = p.hear (0.3, { { 0.0, on (36) }, { 0.0, on (38) } });
            return peakDb (b, 0, b.getNumSamples()) - levelDb (b, p.rate, 0.0, 0.3);
        };
        t.check (crest ("100") < crest ("0") - 3.0, "drive presses the kit together");
    }
}

void playing (Tester& t)
{
    // A closed hat stops an open one, and so does the pedal; a kick doesn't.
    for (const auto& [note, stops] : { std::pair { 42, true }, { 44, true }, { 36, false } })
    {
        Patch p (t, { "open hat decay 3000", "closed hat level off", "kick level off" });
        const auto b = p.hear (0.6, { { 0.0, on (46) }, { 0.2, on (note) } });
        t.check ((levelDb (b, p.rate, 0.25, 0.5) < -100.0) == stops, "key " + juce::String (note) + (stops ? " stops" : " leaves") + " the open hat");
    }

    // Hits land on their sample, whatever the block.
    {
        const auto play = [&] (int block)
        {
            Patch p (t, { "drive 30" }, 48000.0, block);
            return p.hear (0.5, { { 0.01, on (36) }, { 0.0731, on (42) }, { 0.11, on (38) }, { 0.2502, on (49) }, { 0.3, on (36) } });
        };
        const auto whole = play (512);
        t.check (difference (whole, play (1)) < 1.0e-6 && difference (whole, play (333)) < 1.0e-6, "blocks of any size make the same sound");
        t.check (peakDb (whole, 0, 480) < -150.0 && peakDb (whole, 480, 48) > -40.0, "a hit starts on its sample");
    }

    // Struck again mid-ring, and held or let go: no click, no difference.
    for (const auto* model : { "808", "909" })
    {
        Patch p (t, { "kick decay 3000", "kick click 0", "kick sweep 0", "kick drive 0", "kick_model " + juce::String (model) });
        const auto b = p.hear (0.6, { { 0.0, on (36) }, { 0.303, on (36) } });
        float most = 0.0f;

        for (int i = 1; i < b.getNumSamples(); ++i)
            most = juce::jmax (most, std::abs (b.getSample (0, i) - b.getSample (0, i - 1)));

        t.check (most < 0.02f, juce::String (model) + " kick struck again doesn't click (steps of " + juce::String (most, 4) + ")");
    }

    {
        Patch a (t, {}), b (t, {});
        t.check (difference (a.hear (0.4, { { 0.0, on (49) } }), b.hear (0.4, { { 0.0, on (49) }, { 0.05, juce::MidiMessage::noteOff (10, 49) } })) < 1.0e-9, "a short note plays the whole drum");
    }

    // All sound off, a very fast roll, and that everything ends.
    {
        Patch p (t, { "crash decay 10000" });
        const auto b = p.hear (0.5, { { 0.0, on (49) }, { 0.2, juce::MidiMessage::controllerEvent (10, 120, 0) } });
        t.check (levelDb (b, p.rate, 0.25, 0.5) < -150.0, "all sound off");
        juce::MidiBuffer roll;

        for (int i = 0; i < 400; ++i)
            roll.addEvent (on (i % 2 == 0 ? 42 : 38, 100), i * 48);

        const auto r = p.play (0.5, roll);
        t.check (peakDb (r, 0, r.getNumSamples()) < 6.0, "a roll of a hit a millisecond stays in hand");
        const auto after = p.hear (2.0);
        t.check (peakDb (after, after.getNumSamples() - 4800, 4800) < -150.0, "it ends in silence");
    }

    // The same at any sample rate.
    for (const auto* model : { "808", "909" })
        for (const auto& name : drum::names)
        {
            const auto at = [&] (double rate)
            {
                Patch p (t, {}, rate);
                setModels (t, p, model);
                const auto b = p.hear (0.4, { { 0.0, on (name.note) } });
                return levelDb (b, rate, 0.0, 0.3);
            };
            t.near (at (96000.0), at (44100.0), 2.5, juce::String (model) + " " + name.name + " is as loud at 96 kHz as at 44.1");
        }

    // A pad clicked in the window.
    {
        drum::Engine e;
        drum::Settings s;
        s.level.fill (1.0f);
        e.prepare (48000.0);
        Buffer b (2, 512);
        b.clear();
        e.pads.asked = 1u << drum::snare;
        e.process (b.getWritePointer (0), b.getWritePointer (1), 512, {}, s);
        t.check (e.sounding() == 1 && e.pads.hits[drum::snare] == 1 && peakDb (b, 0, 512) > -30.0, "clicking a pad plays it");
    }
}
} // namespace

void pluginTests (Tester& t)
{
    keys (t);
    kicks (t);
    decays (t);
    controls (t);
    playing (t);
}
} // namespace taw::stock
