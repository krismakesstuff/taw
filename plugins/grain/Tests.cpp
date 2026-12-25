#include "Dsp.h"
#include "Tester.h"

#include <ctime>

// What each control does to the sound, measured against what it should do.
namespace taw::stock
{
namespace
{
using Buffer = juce::AudioBuffer<float>;

juce::MidiMessage on (int note, int velocity = 127, int channel = 1) { return juce::MidiMessage::noteOn (channel, note, (juce::uint8) velocity); }
juce::MidiMessage off (int note, int channel = 1) { return juce::MidiMessage::noteOff (channel, note); }
juce::MidiMessage cc (int number, int value) { return juce::MidiMessage::controllerEvent (1, number, value); }

// A rig with lines typed into it.
struct Patch : Rig
{
    Patch (Tester& t, std::initializer_list<const char*> lines, double sampleRate = 48000.0, int block = 512) : Rig (sampleRate, block)
    {
        for (const auto* line : lines)
            t.check (type (line), juce::String ("typing ") + line);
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

// Steady: full level from the start, nothing random but what a test adds.
#define STEADY "amp_a 0", "amp_s 100", "amp_r 3", "vel 0", "flt_type off", "pos_spread 0", "pitch_spread 0", "pan_spread 0", "jitter 0"

double hzOf (int note) { return 440.0 * std::pow (2.0, (note - 69) / 12.0); }

double levelDb (const Buffer& b, double rate, double from, double to, int channel = 0)
{
    return rmsDb (b, (int) (from * rate), (int) ((to - from) * rate), channel);
}

// The frequency near hz, from how far its phase turns between two stretches of the sound.
double measuredHz (const Buffer& b, double rate, double hz, int from, int length)
{
    const int hop = juce::jmax (1, (int) (rate / hz * 4.0));
    const auto phase = [&] (int start)
    {
        double re = 0.0, im = 0.0;

        for (int i = 0; i < length; ++i)
        {
            const double w = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / length), a = juce::MathConstants<double>::twoPi * hz * i / rate;
            re += w * b.getSample (0, start + i) * std::cos (a), im -= w * b.getSample (0, start + i) * std::sin (a);
        }

        return std::atan2 (im, re);
    };

    double turned = phase (from + hop) - phase (from) - juce::MathConstants<double>::twoPi * hz * hop / rate;
    turned = std::remainder (turned, juce::MathConstants<double>::twoPi);
    return hz + turned * rate / (juce::MathConstants<double>::twoPi * hop);
}

double cents (double got, double want) { return 1200.0 * std::log2 (got / want); }

// Power at each frequency, 32768 points, Blackman-Harris (nothing leaks past 4 bins above -92 dB).
struct Spectrum
{
    static constexpr int order = 15, size = 1 << order;

    Spectrum (const Buffer& b, double sampleRate, int from, int channel = 0) : rate (sampleRate), bins ((size_t) size * 2, 0.0f)
    {
        juce::FloatVectorOperations::copy (bins.data(), b.getReadPointer (channel, from), size);
        juce::dsp::WindowingFunction<float> window ((size_t) size, juce::dsp::WindowingFunction<float>::blackmanHarris, true);
        window.multiplyWithWindowingTable (bins.data(), (size_t) size);
        juce::dsp::FFT (order).performFrequencyOnlyForwardTransform (bins.data());
    }

    double hz (int bin) const { return bin * rate / size; }
    double power (int bin) const { return (double) bins[(size_t) bin] * bins[(size_t) bin]; }

    double centroid() const
    {
        double sum = 0.0, weighted = 0.0;

        for (int i = 1; i < size / 2; ++i)
            sum += power (i), weighted += power (i) * hz (i);

        return weighted / sum;
    }

    // The power between two frequencies over all of it, in dB.
    double share (double from, double to) const
    {
        double in = 0.0, all = 0.0;

        for (int i = 1; i < size / 2; ++i)
            all += power (i), in += hz (i) >= from && hz (i) < to ? power (i) : 0.0;

        return 10.0 * std::log10 (in / all + 1.0e-20);
    }

    double rate;
    std::vector<float> bins;
};

// The stretches of sound between silences of 3 ms or more: where each starts and how long it is.
std::vector<std::pair<int, int>> events (const Buffer& b, double rate, float threshold)
{
    std::vector<std::pair<int, int>> found;
    int last = -1000000;

    for (int i = 0; i < b.getNumSamples(); ++i)
        if (std::abs (b.getSample (0, i)) > threshold)
        {
            if (i - last > 0.003 * rate)
                found.push_back ({ i, 1 });

            found.back().second = i - found.back().first + 1;
            last = i;
        }

    return found;
}

double difference (const Buffer& a, const Buffer& b)
{
    double most = 0.0;

    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < juce::jmin (a.getNumSamples(), b.getNumSamples()); ++i)
            most = juce::jmax (most, (double) std::abs (a.getSample (c, i) - b.getSample (c, i)));

    return most;
}

// The sharpest corner in a sound: a click is a big one. For low, plain tones.
double corner (const Buffer& b, int from, int to)
{
    double most = 0.0;

    for (int i = juce::jmax (1, from); i < to - 1; ++i)
        most = juce::jmax (most, (double) std::abs (b.getSample (0, i + 1) - 2.0f * b.getSample (0, i) + b.getSample (0, i - 1)));

    return most;
}

//==============================================================================
void pitch (Tester& t)
{
    double worst = 0.0;

    for (const double rate : { 22050.0, 44100.0, 48000.0, 96000.0, 192000.0 })
        for (const int note : { 24, 45, 60, 69, 84, 100 })
        {
            Patch p (t, { STEADY }, rate);
            const auto b = p.hear (1.0, { { 0.0, on (note) } });
            const auto off = cents (measuredHz (b, rate, hzOf (note), (int) (rate * 0.2), (int) (rate * 0.5)), hzOf (note));
            worst = juce::jmax (worst, std::abs (off));
        }

    t.near (worst, 0.0, 0.1, "every note is in tune, in cents");

    // Reversed grains too, and with grains apart from each other.
    Patch reversed (t, { STEADY, "reverse 100", "density 5", "size 150" });
    auto b = reversed.hear (0.15, { { 0.0, on (69) } });
    t.near (cents (measuredHz (b, 48000.0, 440.0, 1200, 4800), 440.0), 0.0, 2.0, "a reversed grain is in tune, in cents");

    Patch tuned (t, { STEADY, "coarse -7", "fine 25" });
    b = tuned.hear (1.0, { { 0.0, on (69) } });
    const auto want = 440.0 * std::pow (2.0, (-7.0 + 0.25) / 12.0);
    t.near (cents (measuredHz (b, 48000.0, want, 9600, 24000), want), 0.0, 0.1, "coarse and fine, in cents");

    for (const auto& [wheel, semitones] : { std::pair { 0, -2.0 }, { 16383, 2.0 }, { 12288, 1.0 } })
    {
        Patch p (t, { STEADY });
        b = p.hear (1.0, { { 0.0, on (69) }, { 0.1, juce::MidiMessage::pitchWheel (3, wheel) } });
        const auto bent = 440.0 * std::pow (2.0, semitones / 12.0);
        t.near (cents (measuredHz (b, 48000.0, bent, 14400, 24000), bent), 0.0, 0.5, "pitch bend " + juce::String (semitones) + ", in cents");
    }

    std::printf ("  tuning: within %.3f cents, C1 to E7, 22.05 to 192 kHz\n", worst);
}

// Everything that isn't a harmonic of the note, below 18 kHz, against the note.
void aliasing (Tester& t)
{
    double worst = -200.0;

    for (const double rate : { 44100.0, 48000.0, 96000.0 })
        for (const char* table : { "table saw to square", "table harmonic sweep", "table hard sync" })
            for (const int note : { 60, 84, 97, 108, 120 })
            {
                Patch p (t, { STEADY, table, "position 50", "shape 0", "size 100", "density 100" }, rate);
                const auto b = p.hear (1.2, { { 0.0, on (note) } });
                const Spectrum s (b, rate, (int) (rate * 0.2));
                double stray = 0.0, tone = 0.0;

                for (int i = 8; i < s.size / 2 && s.hz (i) < 18000.0; ++i)
                {
                    const auto away = std::abs (std::remainder (s.hz (i), hzOf (note))) * s.size / rate;
                    (away <= 6.0 ? tone : stray) += s.power (i);
                }

                worst = juce::jmax (worst, 10.0 * std::log10 (stray / tone));
            }

    // Smooth grains overlapping evenly add up to a steady tone, so all that's stray is aliasing.
    t.check (worst < -60.0, "aliasing on high notes is under -60 dB: " + juce::String (worst, 1));
    std::printf ("  aliasing below 18 kHz: %.1f dB at worst, C4 to C9\n", worst);
}

void tables (Tester& t)
{
    // Moving Position changes the spectrum of every table, and hardly the level.
    const auto names = grain::Bank::names();
    double quietest = 100.0, loudest = -100.0, least = 100.0;

    for (int table = 0; table < names.size(); ++table)
    {
        double low = 1.0e9, high = 0.0;

        for (const int position : { 0, 13, 37, 50, 71, 100 })
        {
            Patch p (t, { STEADY });
            t.check (p.type ("table " + names[table]) && p.type ("position " + juce::String (position)), "choosing " + names[table]);
            const auto b = p.hear (1.0, { { 0.0, on (48) } });
            const auto c = Spectrum (b, 48000.0, 9600).centroid(), l = levelDb (b, 48000.0, 0.2, 1.0);
            low = juce::jmin (low, c), high = juce::jmax (high, c);
            quietest = juce::jmin (quietest, l), loudest = juce::jmax (loudest, l);
        }

        least = juce::jmin (least, high / low);
        t.check (high / low > 1.3, names[table] + ": Position moves the middle of its spectrum (" + juce::String (low, 0) + " to " + juce::String (high, 0) + " Hz)");
    }

    t.check (loudest - quietest < 3.0, "tables and positions are within 3 dB: " + juce::String (loudest - quietest, 2));
    std::printf ("  tables: Position moves the spectral centroid by %.1fx or more; level within %.1f dB over every table and position\n", least, loudest - quietest);

    // A square's even harmonics are gone; a saw's are where they should be.
    Patch saw (t, { STEADY }), square (t, { STEADY, "position 100" });
    const auto a = saw.hear (1.0, { { 0.0, on (57) } }), b = square.hear (1.0, { { 0.0, on (57) } });
    const auto part = [] (const Buffer& x, int n) { return toneDb (x, 48000.0, 220.0 * n, 9600, 24000) - toneDb (x, 48000.0, 220.0, 9600, 24000); };
    t.near (part (a, 2), -6.02, 0.1, "the saw's 2nd harmonic");
    t.near (part (a, 5), -13.98, 0.1, "the saw's 5th harmonic");
    t.check (part (b, 2) < -70.0, "the square has no 2nd harmonic");
    t.near (part (b, 3), -9.54, 0.1, "the square's 3rd harmonic");

    // Position Spread: each grain has its own spectrum, so the brightness wanders.
    const auto wander = [&t] (const char* line)
    {
        Patch p (t, { STEADY, "table harmonic sweep", "position 50", "size 60", "density 5", line });
        const auto x = p.hear (4.0, { { 0.0, on (48) } });
        double low = 1.0e9, high = 0.0;

        for (int i = 0; i < 20; ++i)
        {
            double sum = 0.0, moved = 0.0;

            for (int k = i * 9600 + 200; k < i * 9600 + 2600; ++k)
                sum += std::pow (x.getSample (0, k), 2.0f), moved += std::pow (x.getSample (0, k + 1) - x.getSample (0, k), 2.0f);

            low = juce::jmin (low, moved / sum), high = juce::jmax (high, moved / sum);
        }

        return high / low;
    };

    t.near (wander ("pos_spread 0"), 1.0, 0.05, "with no position spread every grain is alike");
    t.check (wander ("pos_spread 40") > 4.0, "position spread makes grains differ");
}

void grains (Tester& t)
{
    // Short grains far apart, counted and measured.
    for (const auto& [density, line] : { std::pair { 5.0, "density 5" }, { 20.0, "density 20" }, { 50.0, "density 50" } })
    {
        Patch p (t, { STEADY, "size 10", "shape 100", line });
        const auto found = events (p.hear (2.0, { { 0.0, on (96) } }), 48000.0, 0.003f);
        t.near ((double) found.size(), density * 2.0, 1.0, juce::String (line) + ": grains in 2 seconds");
        t.check (! found.empty() && found[0].first < 48, "the first grain starts with the note");
        double worst = 0.0;

        for (size_t i = 1; i < found.size(); ++i)
            worst = juce::jmax (worst, std::abs ((found[i].first - found[i - 1].first) / 48000.0 - 1.0 / density));

        t.near (worst * 1000.0, 0.0, 0.3, juce::String (line) + ": evenly spaced, ms out (to a part of a cycle)");
        t.near (found[0].second / 48.0, 10.0, 0.5, "a 10 ms grain, in ms");
    }

    for (const double rate : { 44100.0, 96000.0 })
        for (const auto& [ms, line] : { std::pair { 5.0, "size 5" }, { 80.0, "size 80" }, { 400.0, "size 400" } })
        {
            Patch p (t, { STEADY, "density 1", "shape 100", line }, rate);
            const auto found = events (p.hear (0.9, { { 0.0, on (96) } }), rate, 0.003f);
            t.check (found.size() == 1, "one grain");
            t.near (found.empty() ? 0.0 : found[0].second * 1000.0 / rate, ms, 0.5 + ms * 0.02, juce::String (line) + ": its length in ms");
        }

    // Jitter: the same number, unevenly.
    {
        Patch p (t, { STEADY, "size 5", "shape 100", "density 20", "jitter 100" });
        const auto found = events (p.hear (10.0, { { 0.0, on (96) } }), 48000.0, 0.003f);
        double least = 1.0, most = 0.0;

        for (size_t i = 1; i < found.size(); ++i)
        {
            const auto apart = (found[i].first - found[i - 1].first) / 48000.0;
            least = juce::jmin (least, apart), most = juce::jmax (most, apart);
        }

        t.near ((double) found.size(), 200.0, 12.0, "jitter keeps the density"); // two that touch count once
        t.check (least < 0.02 && most > 0.08, "jitter spreads the gaps: " + juce::String (least * 1000.0, 1) + " to " + juce::String (most * 1000.0, 1) + " ms");
    }

    // Shape: how much of its length a grain is at full level (its RMS against its peak).
    const auto fullness = [&t] (const char* line)
    {
        Patch p (t, { STEADY, "size 100", "density 1", "table fm", line }); // FM at 0: a sine
        const auto x = p.hear (0.11, { { 0.0, on (84) } });
        return rmsDb (x, 0, 4800) - (peakDb (x, 0, 4800) - 3.01);
    };

    t.near (fullness ("shape 0"), 10.0 * std::log10 (13.0 / 35.0), 0.15, "a smooth grain's level against its peak, dB");
    t.near (fullness ("shape 100"), 10.0 * std::log10 (1.0 - 0.05 * 22.0 / 35.0), 0.15, "a hard grain's");

    // A dense, long cloud has as many grains as it should: none are dropped.
    {
        const auto waves = juce::File (juce::String (TAW_PLUGIN_SOURCE)).getChildFile ("Waves.bin");
        juce::MemoryBlock data;
        waves.loadFileAsData (data);
        const grain::Bank bank (data.getData(), (int) data.getSize());
        const auto engine = std::make_unique<grain::Engine> (bank);
        grain::Settings s;
        s.size = 500.0f, s.density = 100.0f, s.jitter = 1.0f, s.voices = 16;
        s.amp = { 0.0f, 0.0f, 1.0f, 100.0f };
        engine->prepare (48000.0);
        juce::MidiBuffer m;

        for (int i = 0; i < 16; ++i)
            m.addEvent (on (40 + i), 0);

        Buffer out (2, 480);
        int least = 1 << 20, most = 0;

        for (int i = 0; i < 300; ++i)
        {
            engine->process (out.getWritePointer (0), out.getWritePointer (1), 480, i == 0 ? m : juce::MidiBuffer(), s);
            least = juce::jmin (least, engine->activeGrains()), most = juce::jmax (most, engine->activeGrains());
        }

        t.check (least >= 16 * 47 && most <= 16 * 53, "100 a second of 500 ms is 50 at once in each of 16 voices: " + juce::String (least) + " to " + juce::String (most));

        m.clear();
        m.addEvent (juce::MidiMessage::allNotesOff (1), 0);

        for (int i = 0; i < 20; ++i)
            engine->process (out.getWritePointer (0), out.getWritePointer (1), 480, i == 0 ? m : juce::MidiBuffer(), s);

        t.check (engine->activeGrains() == 0 && engine->activeVoices() == 0, "no grains or voices run after the release");
        t.check (juce::exactlyEqual (out.getMagnitude (0, 480), 0.0f), "and it's silent, exactly");
    }
}

// Density and size over their whole ranges, wherever grains overlap; and grains on their own.
void loudness (Tester& t)
{
    for (const char* spread : { "pitch_spread 0", "pitch_spread 0.1", "pitch_spread 3" })
    {
        double low = 100.0, high = -100.0, sparseLow = 100.0, sparseHigh = -100.0;

        for (const int note : { 36, 60, 84 })
            for (const int size : { 5, 20, 80, 200, 500 })
                for (const int density : { 2, 5, 12, 25, 50, 100 })
                {
                    const double overlap = size * density * 0.001;
                    Patch p (t, { STEADY, "jitter 30", "shape 20", spread });
                    t.check (p.type ("size " + juce::String (size)) && p.type ("density " + juce::String (density)), "size and density");
                    const auto b = p.hear (5.0, { { 0.0, on (note) } });

                    if (overlap >= 0.99)
                    {
                        const auto l = levelDb (b, 48000.0, 0.2, 5.0);
                        low = juce::jmin (low, l), high = juce::jmax (high, l);
                    }
                    else if (size >= 20 || note > 40) // a 5 ms grain is under half a cycle of C2
                    {
                        const auto l = peakDb (b, 0, b.getNumSamples());
                        sparseLow = juce::jmin (sparseLow, l), sparseHigh = juce::jmax (sparseHigh, l);
                    }
                }

        t.check (high - low < 4.0, juce::String (spread) + ": the level stays within 4 dB while grains overlap: " + juce::String (high - low, 2));
        t.check (sparseHigh - sparseLow < 6.0, juce::String (spread) + ": sparse grains peak within 6 dB of each other: " + juce::String (sparseHigh - sparseLow, 2));
        std::printf ("  loudness, %s: %.1f to %.1f dB RMS over density and size with grains overlapping; apart, they peak at %.1f to %.1f dB\n", spread, low, high, sparseLow, sparseHigh);
    }

    // The cloud is there from the first moment, even with long grains.
    Patch p (t, { STEADY, "size 500", "density 50" });
    const auto b = p.hear (1.5, { { 0.0, on (60) } });
    t.near (levelDb (b, 48000.0, 0.005, 0.03), levelDb (b, 48000.0, 0.5, 1.5), 1.5, "long grains are at full level at once, dB");

    Patch d (t, {});
    const auto n = d.hear (2.0, { { 0.0, on (60, 100) } });
    const auto peak = peakDb (n, 0, 96000), rms = levelDb (n, 48000.0, 0.5, 2.0);
    t.check (peak > -18.0 && peak < -10.0 && rms > -24.0 && rms < -12.0, "one note at the defaults: " + juce::String (peak, 1) + " dB peak, " + juce::String (rms, 1) + " RMS");
    std::printf ("  one note at the defaults, velocity 100: %.1f dB peak, %.1f dB RMS sustained\n", peak, rms);
}

void scatter (Tester& t)
{
    const auto side = [&t] (const char* line)
    {
        Patch p (t, { "vel 0", line });
        const auto b = p.hear (3.0, { { 0.0, on (60) } });
        double same = 0.0, apart = 0.0;

        for (int i = 0; i < b.getNumSamples(); ++i)
            same += std::pow (b.getSample (0, i) + b.getSample (1, i), 2.0), apart += std::pow (b.getSample (0, i) - b.getSample (1, i), 2.0);

        return apart / same;
    };

    t.check (juce::exactlyEqual (side ("pan_spread 0"), 0.0), "pan spread 0: both channels the same, exactly");
    t.check (side ("pan_spread 30") > 0.001 && side ("pan_spread 100") > 4.0 * side ("pan_spread 30"), "pan spread widens");

    // Equal power: a grain is as loud wherever it is.
    {
        Patch p (t, { STEADY, "pan_spread 100", "size 100", "density 5" });
        const auto b = p.hear (4.0, { { 0.0, on (72) } });
        double low = 1.0e9, high = 0.0, widest = 0.0;

        for (int i = 0; i < 20; ++i)
        {
            const double l = std::pow (b.getRMSLevel (0, i * 9600, 4800), 2.0), r = std::pow (b.getRMSLevel (1, i * 9600, 4800), 2.0);
            low = juce::jmin (low, l + r), high = juce::jmax (high, l + r), widest = juce::jmax (widest, std::abs (10.0 * std::log10 (l / r)));
        }

        t.near (10.0 * std::log10 (high / low), 0.0, 0.1, "panned grains have the same power, dB");
        t.check (widest > 12.0, "some are nearly all one side: " + juce::String (widest, 1) + " dB");
    }

    // Pitch spread: single grains' pitches, a semitone or two each way.
    for (const auto& [most, line] : { std::pair { 0.0, "pitch_spread 0" }, { 2.0, "pitch_spread 2" } })
    {
        Patch p (t, { STEADY, "table fm", "size 100", "density 5", line });
        const auto b = p.hear (12.0, { { 0.0, on (81) } });
        double low = 100.0, high = -100.0;

        for (int i = 0; i < 60; ++i)
        {
            int crossings = 0, first = 0, last = 0;

            for (int k = i * 9600 + 1000; k < i * 9600 + 3800; ++k)
                if (b.getSample (0, k) < 0.0f && b.getSample (0, k + 1) >= 0.0f)
                    last = k, first = crossings++ == 0 ? k : first;

            const auto semitones = 12.0 * std::log2 ((crossings - 1) * 48000.0 / (last - first) / 880.0);
            low = juce::jmin (low, semitones), high = juce::jmax (high, semitones);
        }

        t.near (high, most, most * 0.15 + 0.1, juce::String (line) + ": the highest grain, semitones");
        t.near (low, -most, most * 0.15 + 0.1, juce::String (line) + ": the lowest");
    }

    // Octaves: at 100% a third each down, in place and up.
    for (const auto& [share, line] : { std::pair { 0.0, "octaves 0" }, { 0.5, "octaves 50" }, { 1.0, "octaves 100" } })
    {
        Patch p (t, { STEADY, "table fm", "size 40", "density 20", line });
        const auto b = p.hear (30.0, { { 0.0, on (81) } });
        int counts[3] {};

        for (int i = 0; i < 600; ++i)
        {
            const double l[] { toneDb (b, 48000.0, 440.0, i * 2400, 1920), toneDb (b, 48000.0, 880.0, i * 2400, 1920), toneDb (b, 48000.0, 1760.0, i * 2400, 1920) };
            ++counts[std::max_element (std::begin (l), std::end (l)) - std::begin (l)];
        }

        t.near (counts[0] / 600.0, share / 3.0, 0.05, juce::String (line) + ": the share an octave down");
        t.near (counts[2] / 600.0, share / 3.0, 0.05, juce::String (line) + ": the share an octave up");
    }

    // Reverse: a grain that drifts from dull to bright goes from bright to dull.
    const auto drift = [&t] (const char* line)
    {
        Patch p (t, { STEADY, "table harmonic sweep", "position 50", "pos_spread 40", "size 200", "density 2", line });
        const auto b = p.hear (10.0, { { 0.0, on (48) } });
        int rising = 0;

        for (int i = 0; i < 20; ++i)
        {
            const auto bright = [&] (int from)
            {
                double sum = 0.0, moved = 0.0;

                for (int k = from; k < from + 1500; ++k)
                    sum += std::pow (b.getSample (0, k), 2.0f), moved += std::pow (b.getSample (0, k + 1) - b.getSample (0, k), 2.0f);

                return moved / sum;
            };

            rising += bright (i * 24000 + 7000) > bright (i * 24000 + 1500) ? 1 : 0;
        }

        return rising;
    };

    const int forwards = drift ("reverse 0"), backwards = drift ("reverse 100"), half = drift ("reverse 50");
    t.check (forwards >= 19 && backwards <= 1 && half > 4 && half < 16,
             "reverse turns the drift round (of 20 grains, rising: " + juce::String (forwards) + ", " + juce::String (half) + " at 50%, " + juce::String (backwards) + " at 100%)");
}

void filter (Tester& t)
{
    // Its gain at some frequencies, from a saw's harmonics with and without it.
    const auto response = [&t] (const char* type, const char* cutoff, const char* reso, double hz)
    {
        Patch with (t, { STEADY, type, cutoff, reso }), without (t, { STEADY });
        const auto a = with.hear (1.2, { { 0.0, on (45) } }), b = without.hear (1.2, { { 0.0, on (45) } });
        return toneDb (a, 48000.0, hz, 9600, 48000) - toneDb (b, 48000.0, hz, 9600, 48000);
    };

    // Two poles, bilinear: the analogue response at tan (pi f / rate).
    const auto theory = [] (int kind, double cutoff, double reso, double hz)
    {
        const auto warp = [] (double f) { return std::tan (juce::MathConstants<double>::pi * f / 48000.0); };
        const double w = warp (hz) / warp (cutoff), q = 0.5 * std::pow (24.0, reso);
        const double under = std::sqrt (std::pow (1.0 - w * w, 2.0) + std::pow (w / q, 2.0));
        const double trim = std::sqrt (juce::jmin (1.0, 0.7071 / q));
        return 20.0 * std::log10 ((kind == 0 ? trim : kind == 1 ? w / q : w * w * trim) / under);
    };

    for (const double hz : { 220.0, 1100.0, 4400.0, 8800.0 })
    {
        t.near (response ("flt_type low-pass", "cutoff 1000", "reso 10", hz), theory (0, 1000.0, 0.1, hz), 0.3, "low-pass at " + juce::String (hz));
        t.near (response ("flt_type low-pass", "cutoff 1000", "reso 80", hz), theory (0, 1000.0, 0.8, hz), 0.3, "resonant low-pass at " + juce::String (hz));
        t.near (response ("flt_type band-pass", "cutoff 1000", "reso 50", hz), theory (1, 1000.0, 0.5, hz), 0.3, "band-pass at " + juce::String (hz));
        t.near (response ("flt_type high-pass", "cutoff 3000", "reso 10", hz), theory (2, 3000.0, 0.1, hz), 0.3, "high-pass at " + juce::String (hz));
    }

    // Its cutoff thrown about as fast as it goes, at full resonance.
    Patch wild (t, { STEADY, "flt_type low-pass", "cutoff 600", "reso 100", "lfo_rate 20", "lfo_cut 100", "env_cut 100", "mod_d 20" });
    const auto b = wild.hear (3.0, { { 0.0, on (36) }, { 0.5, on (43) } });
    t.check (peakDb (b, 0, b.getNumSamples()) < 6.0, "it stays bounded under fast modulation: " + juce::String (peakDb (b, 0, b.getNumSamples()), 1) + " dB");
}

void envelopes (Tester& t)
{
    // FM at 0 is a sine, and dense hard grains hold it steady.
    Patch p (t, { STEADY, "table fm", "density 100", "size 100", "amp_a 200", "amp_d 400", "amp_s 50", "amp_r 300" });
    const auto b = p.hear (2.0, { { 0.0, on (81) }, { 1.2, off (81) } });
    const auto at = [&b] (double s) { return levelDb (b, 48000.0, s - 0.005, s + 0.005); };
    const auto top = at (0.2);
    const auto fall = [] (double x) { return (1.0 - std::exp (-5.0 * x)) / (1.0 - std::exp (-5.0)); };
    t.near (at (0.1) - top, -6.02, 0.5, "half way up the attack, dB");
    t.near (at (0.3) - top, 20.0 * std::log10 (1.0 - 0.5 * fall (0.25)), 0.5, "a quarter through the decay, dB");
    t.near (at (0.9) - top, -6.02, 0.4, "the sustain, dB");
    t.near (at (1.35) - top, -6.02 + 20.0 * std::log10 (1.0 - fall (0.5)), 0.6, "half way through the release, dB");
    t.check (juce::exactlyEqual (b.getMagnitude (0, (int) (1.51 * 48000), 20000), 0.0f), "silent when the release is over");

    // Velocity.
    const auto at64 = [&t] (const char* line, int velocity)
    {
        Patch v (t, { STEADY, line });
        return levelDb (v.hear (0.5, { { 0.0, on (69, velocity) } }), 48000.0, 0.1, 0.5);
    };

    t.near (at64 ("vel 0", 1), at64 ("vel 0", 127), 0.01, "velocity amount 0: all alike");
    t.near (at64 ("vel 100", 64) - at64 ("vel 100", 127), 40.0 * std::log10 (64.0 / 127.0), 0.1, "velocity 64 at 100%, dB");
    t.near (at64 ("output -12", 127) - at64 ("output 0", 127), -12.0, 0.05, "output");

    // An event lands on its sample whatever the blocks.
    for (const int block : { 1, 64, 480, 1000 })
    {
        Patch x (t, { STEADY }, 48000.0, block);
        const auto y = x.hear (0.1, { { 0.0301, on (69) } });
        int first = 0;

        while (first < y.getNumSamples() && std::abs (y.getSample (0, first)) < 1.0e-9f)
            ++first;

        t.check (first >= 1445 && first <= 1447, "a note starts on its sample, in blocks of " + juce::String (block) + ": " + juce::String (first));
    }
}

void modulation (Tester& t)
{
    const auto brightness = [] (const Buffer& b, double s)
    {
        double sum = 1.0e-12, moved = 0.0;

        for (int k = (int) (s * 48000.0); k < (int) (s * 48000.0) + 2400; ++k)
            sum += std::pow (b.getSample (0, k), 2.0f), moved += std::pow (b.getSample (0, k + 1) - b.getSample (0, k), 2.0f);

        return std::sqrt (moved / sum) * 48000.0 / juce::MathConstants<double>::twoPi; // Hz, for a sine
    };

    // On the harmonic sweep a position has one brightness, so it can be read back from the sound.
    const auto still = [&] (const char* position)
    {
        Patch p (t, { STEADY, "table harmonic sweep", "density 100", position });
        return brightness (p.hear (0.5, { { 0.0, on (48) } }), 0.3);
    };

    const double none = still ("position 0"), half = still ("position 50"), full = still ("position 100");
    t.check (none < half && half < full, "the harmonic sweep brightens along its length");

    Patch env (t, { STEADY, "table harmonic sweep", "density 100", "env_pos 100", "mod_a 0", "mod_d 1000", "mod_s 50" });
    const auto e = env.hear (2.0, { { 0.0, on (48) } });
    t.check (brightness (e, 0.002) > full * 0.8, "the mod envelope starts at the top");
    t.near (brightness (e, 1.5) / half, 1.0, 0.05, "and holds Position at its sustain");

    Patch down (t, { STEADY, "table harmonic sweep", "density 100", "position 100", "env_pos -50", "mod_s 100" });
    t.near (brightness (down.hear (1.0, { { 0.0, on (48) } }), 0.7) / half, 1.0, 0.05, "a negative amount takes it down");

    Patch wheel (t, { STEADY, "table harmonic sweep", "density 100" });
    const auto w = wheel.hear (1.0, { { 0.0, on (48) }, { 0.3, cc (1, 127) } });
    t.near (brightness (w, 0.2) / none, 1.0, 0.05, "before the mod wheel");
    t.near (brightness (w, 0.7) / full, 1.0, 0.05, "the mod wheel takes Position to the end");

    // The LFO: 2 Hz, from 0 to 100% and back about 50%, starting with the note.
    Patch lfo (t, { STEADY, "table harmonic sweep", "density 100", "position 50", "lfo_rate 2", "lfo_pos 100" });
    const auto l = lfo.hear (1.2, { { 0.0, on (48) } });
    t.near (brightness (l, 0.1) / full, 1.0, 0.15, "LFO to Position, at the top");
    t.near (brightness (l, 0.35) / none, 1.0, 0.25, "at the bottom");
    t.near (brightness (l, 0.6) / full, 1.0, 0.15, "and at the top a cycle on");

    // Cutoff: the LFO by its whole travel, and the envelope.
    const auto high = [] (const Buffer& b, double s) { return toneDb (b, 48000.0, 3520.0, (int) (s * 48000.0), 2400) - toneDb (b, 48000.0, 220.0, (int) (s * 48000.0), 2400); };
    Patch cut (t, { STEADY, "flt_type low-pass", "cutoff 1000", "lfo_rate 2", "lfo_cut 60" });
    const auto c = cut.hear (1.2, { { 0.0, on (57) } });
    t.check (high (c, 0.1) - high (c, 0.35) > 24.0, "LFO to Cutoff opens and closes it: " + juce::String (high (c, 0.1) - high (c, 0.35), 1) + " dB at 3.5 kHz");
    Patch sweep (t, { STEADY, "flt_type low-pass", "cutoff 200", "env_cut 60", "mod_a 0", "mod_d 500" });
    const auto s = sweep.hear (1.2, { { 0.0, on (57) } });
    t.check (high (s, 0.02) - high (s, 0.8) > 24.0, "Mod Env to Cutoff falls away: " + juce::String (high (s, 0.02) - high (s, 0.8), 1) + " dB at 3.5 kHz");
}

void voices (Tester& t)
{
    const auto tone = [] (const Buffer& b, int note, double from, double to) { return toneDb (b, 48000.0, hzOf (note), (int) (from * 48000.0), (int) ((to - from) * 48000.0)); };

    // Two voices, three notes: the oldest goes, without a click.
    {
        Patch p (t, { STEADY, "table fm", "density 100", "size 100", "voices 2", "amp_a 10" });
        const auto b = p.hear (1.0, { { 0.0, on (45) }, { 0.1, on (52) }, { 0.5, on (57) } });
        t.check (tone (b, 45, 0.2, 0.45) > -30.0 && tone (b, 45, 0.6, 0.95) < -75.0, "the oldest note is stolen");
        t.check (tone (b, 52, 0.6, 0.95) > -30.0 && tone (b, 57, 0.6, 0.95) > -30.0, "the others sound");
        const auto steady = corner (b, 14400, 23000), steal = corner (b, 23900, 24600);
        // A cut in this tone would be a corner of up to 0.2; its own are tiny. (A slow attack, so the new note's isn't what's measured.)
        t.check (steal < steady * 3.0 + 0.002, "a steal doesn't click: " + juce::String (steal, 5) + " against " + juce::String (steady, 5));
    }

    // One let go of is stolen before an older one held.
    {
        Patch p (t, { STEADY, "table fm", "voices 2", "amp_r 5000" });
        const auto b = p.hear (1.0, { { 0.0, on (45) }, { 0.1, on (52) }, { 0.2, off (52) }, { 0.3, on (57) } });
        t.check (tone (b, 45, 0.5, 0.95) > -30.0 && tone (b, 52, 0.5, 0.95) < -75.0, "a released note is stolen first");
    }

    // Sixteen stolen at once by sixteen.
    {
        Patch p (t, { STEADY, "table fm", "voices 16", "amp_r 100", "output -12" });
        juce::MidiBuffer m;

        for (int i = 0; i < 16; ++i)
            m.addEvent (on (36 + i), 0), m.addEvent (on (60 + i), 24000);

        const auto b = p.play (1.0, m);
        t.check (tone (b, 36, 0.6, 0.95) < -60.0 && tone (b, 60, 0.6, 0.95) > -45.0 && tone (b, 75, 0.6, 0.95) > -45.0, "a chord of 16 steals a chord of 16");
    }

    // The same key again takes its own voice's place: no build-up, no click, and one release ends it.
    {
        Patch p (t, { STEADY, "table fm", "density 100", "size 100", "amp_a 10" });
        const auto b = p.hear (1.5, { { 0.0, on (45) }, { 0.3, on (45) }, { 0.6, on (45, 127, 5) }, { 1.0, off (45) } });
        t.near (levelDb (b, 48000.0, 0.7, 0.95), levelDb (b, 48000.0, 0.1, 0.28), 0.3, "repeated note-ons don't pile up");
        t.check (corner (b, 14300, 15500) < corner (b, 4800, 14000) * 3.0 + 0.002, "or click");
        t.check (levelDb (b, 48000.0, 1.1, 1.4) < -150.0, "a note-off on any channel ends it");
    }

    // The pedal.
    {
        Patch p (t, { STEADY });
        const auto b = p.hear (1.2, { { 0.0, cc (64, 127) }, { 0.0, on (60) }, { 0.2, off (60) }, { 0.8, cc (64, 0) } });
        t.check (levelDb (b, 48000.0, 0.5, 0.79) > -30.0, "the pedal holds a note let go of");
        t.check (levelDb (b, 48000.0, 0.85, 1.1) < -150.0, "until it's let up");
        const auto held = p.hear (0.6, { { 0.0, on (60) }, { 0.1, cc (64, 127) }, { 0.2, cc (64, 0) } });
        t.check (levelDb (held, 48000.0, 0.3, 0.6) > -30.0, "a key still down keeps sounding when the pedal comes up");
    }

    for (const auto& [number, what] : { std::pair { 123, "all notes off" }, { 120, "all sound off" } })
    {
        Patch p (t, { STEADY, "amp_r 50" });
        const auto b = p.hear (1.0, { { 0.0, on (60) }, { 0.0, on (64, 127, 9) }, { 0.3, cc (number, 0) } });
        t.check (levelDb (b, 48000.0, 0.1, 0.29) > -30.0 && levelDb (b, 48000.0, 0.4, 0.9) < -150.0, juce::String (what));
    }

    // One voice: back to the last key still down, without a new attack.
    {
        const auto near = [&] (const Buffer& b, int note, double at, const char* what)
        {
            t.near (cents (measuredHz (b, 48000.0, hzOf (note), (int) (at * 48000.0), 4800), hzOf (note)), 0.0, 1.0, juce::String (what) + ", in cents");
            t.check (tone (b, note, at, at + 0.1) > -25.0, juce::String (what) + ": heard");
        };

        Patch p (t, { STEADY, "table fm", "density 100", "size 100", "voices 1", "amp_a 20" });
        auto b = p.hear (1.6, { { 0.0, on (57) }, { 0.2, on (64) }, { 0.4, on (69) }, { 0.6, off (69) }, { 0.8, off (57) }, { 1.0, off (64) } });
        near (b, 57, 0.05, "one voice: the first key");
        near (b, 64, 0.25, "a second key moves it");
        near (b, 69, 0.45, "and a third");
        near (b, 64, 0.65, "letting go goes back to the last still down");
        near (b, 64, 0.85, "a note-off for a key that isn't sounding changes nothing");
        t.check (levelDb (b, 48000.0, 1.05, 1.5) < -150.0, "and it stops when the last is let go");
        t.check (corner (b, 9000, 48000) < 0.004, "moving doesn't click: " + juce::String (corner (b, 9000, 48000), 5));

        // The envelope carries on falling when it goes back; a new key starts it again.
        Patch fall (t, { STEADY, "table fm", "density 100", "size 100", "voices 1", "amp_d 1000", "amp_s 0" });
        b = fall.hear (0.8, { { 0.0, on (57) }, { 0.3, on (64) }, { 0.6, off (64) } });
        t.check (levelDb (b, 48000.0, 0.31, 0.33) > levelDb (b, 48000.0, 0.27, 0.29) + 6.0, "a new key has a new attack");
        t.check (levelDb (b, 48000.0, 0.62, 0.64) < levelDb (b, 48000.0, 0.57, 0.59), "going back has none");

        // The pedal: it goes back to a key that's down, and holds the last when none is.
        Patch pedal (t, { STEADY, "table fm", "density 100", "size 100", "voices 1" });
        b = pedal.hear (1.6, { { 0.0, cc (64, 127) }, { 0.0, on (57) }, { 0.2, on (64) }, { 0.4, off (64) }, { 0.6, off (57) }, { 0.8, on (69) }, { 1.0, off (69) }, { 1.3, cc (64, 0) } });
        near (b, 57, 0.45, "with the pedal down it still goes back to a key that's down");
        near (b, 57, 0.65, "the pedal holds the last key");
        near (b, 69, 0.85, "a new key takes over from one held by the pedal");
        near (b, 69, 1.1, "and is held in its turn, not the one before");
        t.check (levelDb (b, 48000.0, 1.35, 1.6) < -150.0, "until the pedal comes up");

        // All notes off forgets the keys that were down.
        Patch panic (t, { STEADY, "voices 1" });
        b = panic.hear (1.0, { { 0.0, on (57) }, { 0.1, on (64) }, { 0.2, cc (123, 0) }, { 0.4, on (69) }, { 0.6, off (69) } });
        t.check (levelDb (b, 48000.0, 0.25, 0.39) < -150.0 && levelDb (b, 48000.0, 0.65, 1.0) < -150.0, "all notes off forgets the keys that were down");

        // It doesn't start the release of a note already let go of again.
        Patch tail (t, { STEADY, "amp_r 300" });
        b = tail.hear (0.6, { { 0.0, on (57) }, { 0.1, off (57) }, { 0.3, cc (123, 0) } });
        t.check (levelDb (b, 48000.0, 0.41, 0.6) < -150.0, "all notes off leaves a release as it was");

        // Far-apart grains: a new key has one at once.
        Patch sparse (t, { STEADY, "voices 1", "density 1", "size 20", "shape 100" });
        const auto found = events (sparse.hear (0.6, { { 0.0, on (84) }, { 0.3, on (96) } }), 48000.0, 0.003f);
        t.check (found.size() == 2 && std::abs (found[1].first - 14400) < 48, "with sparse grains a new key starts one at once");
    }

    // The same notes make the same sound every time.
    Patch a (t, {}), b (t, {});
    t.check (juce::exactlyEqual (difference (a.hear (0.5, { { 0.0, on (60) } }), b.hear (0.5, { { 0.0, on (60) } })), 0.0), "it renders the same twice");
}

void typing (Tester& t)
{
    Patch p (t, { "pos 50" });
    t.near (p->get (p->indexOf ("position")), 50.0, 0.01, "\"pos 50\" sets Position");
    t.near (p->get (p->indexOf ("pos_spread")), 10.0, 0.01, "and leaves Position Spread");
}

void cpu (Tester& t)
{
    const auto cost = [&t] (const char* what, double rate, int notes, std::initializer_list<const char*> lines)
    {
        Patch p (t, lines, rate);
        juce::MidiBuffer m;

        for (int i = 0; i < notes; ++i)
            m.addEvent (on (36 + i * 3), 0);

        const auto began = std::clock(); // the processor's time, so other programs don't count
        p.play (2.0, m);
        const auto taken = 50.0 * (double) (std::clock() - began) / CLOCKS_PER_SEC;
        std::printf ("  %s: %.1f%% of a core\n", what, taken);
        return taken;
    };

    cost ("4 notes at the defaults, 48 kHz", 48000.0, 4, {});
    cost ("dense (6 notes, 60 grains/s of 250 ms), 48 kHz", 48000.0, 6, { "density 60", "size 250" });
    cost ("worst (16 notes, 100 grains/s of 500 ms), 48 kHz", 48000.0, 16, { "density 100", "size 500", "voices 16", "pos_spread 50", "octaves 50", "lfo_pos 50" });
    cost ("worst, 192 kHz", 192000.0, 16, { "density 100", "size 500", "voices 16", "pos_spread 50", "octaves 50", "lfo_pos 50" });
}
} // namespace

void pluginTests (Tester& t)
{
    {
        juce::Random random (3);
        bool same = true;

        for (int i = 0; i < 1000; ++i)
        {
            float a[4], b[4], y[4];
            const float blend = random.nextFloat(), x = random.nextFloat();

            for (int k = 0; k < 4; ++k)
                a[k] = random.nextFloat() - 0.5f, b[k] = random.nextFloat() - 0.5f, y[k] = a[k] + (b[k] - a[k]) * blend;

            const float want = y[1] + 0.5f * x * (y[2] - y[0] + x * (2.0f * y[0] - 5.0f * y[1] + 4.0f * y[2] - y[3] + x * (3.0f * (y[1] - y[2]) + y[3] - y[0])));
            same = same && std::abs (grain::cubic (a, b, blend, x) - want) < 1.0e-5f;
        }

        t.check (same, "the four-at-a-time cubic is the cubic");
    }

    pitch (t);
    aliasing (t);
    tables (t);
    grains (t);
    loudness (t);
    scatter (t);
    filter (t);
    envelopes (t);
    modulation (t);
    voices (t);
    typing (t);
    cpu (t);
}
} // namespace taw::stock
