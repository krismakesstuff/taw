#include "Plugin.h"
#include "Tester.h"

#include <complex>
#include <map>

// Measurements of the rendered sound against what each control promises. Unless a test is about
// them, velocity counts for nothing and the envelope holds at full level.
namespace taw::stock
{
namespace
{
using namespace additive;
using Sound = juce::AudioBuffer<float>;

const char* const steady = "vel 0; amp_a 1; amp_s 100; amp_r 20";

bool type (Rig& rig, const juce::String& lines)
{
    bool ok = true;

    for (const auto& line : juce::StringArray::fromTokens (lines, ";", {}))
        ok = rig.type (line.trim()) && ok;

    return ok;
}

const Engine& engine (Rig& rig) { return dynamic_cast<AdditivePlugin&> (*rig).engine(); }
double hzOf (double note) { return 440.0 * std::exp2 ((note - 69.0) / 12.0); }
double cents (double hz, double from) { return 1200.0 * std::log2 (hz / from); }

struct Midi
{
    explicit Midi (double sampleRate) : rate (sampleRate) {}
    Midi& add (double seconds, const juce::MidiMessage& m) { return buffer.addEvent (m, juce::roundToInt (seconds * rate)), *this; }
    Midi& on (double seconds, int key, int velocity = 100, int channel = 1) { return add (seconds, juce::MidiMessage::noteOn (channel, key, (juce::uint8) velocity)); }
    Midi& off (double seconds, int key, int channel = 1) { return add (seconds, juce::MidiMessage::noteOff (channel, key)); }
    Midi& cc (double seconds, int number, int value) { return add (seconds, juce::MidiMessage::controllerEvent (1, number, value)); }
    operator const juce::MidiBuffer&() const { return buffer; }

    double rate;
    juce::MidiBuffer buffer;
};

// One note's steady sound: a rig set by lines, a key held.
Sound hold (const juce::String& lines, int key, double seconds, double rate = 48000.0)
{
    Rig rig (rate);
    type (rig, steady);
    type (rig, lines);
    return rig.play (seconds, Midi (rate).on (0.0, key));
}

std::complex<double> bin (const Sound& b, double rate, double hz, int from, int length)
{
    std::complex<double> sum;

    for (int i = 0; i < length; ++i)
        sum += (0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / length)) * (double) b.getSample (0, from + i)
             * std::polar (1.0, -juce::MathConstants<double>::twoPi * hz * i / rate);

    return sum;
}

// The frequency of a tone near one expected (within 1 / 4 of the window), from how far its phase moves.
double frequency (const Sound& b, double rate, double near, double at, double window)
{
    double hz = near;

    for (int turn = 0; turn < 3; ++turn)
    {
        const int n = (int) (window * rate), from = (int) (at * rate), later = n / 4;
        const auto a = bin (b, rate, hz, from, n), c = bin (b, rate, hz, from + later, n);
        const auto moved = std::arg (c * std::conj (a) * std::polar (1.0, -juce::MathConstants<double>::twoPi * hz * later / rate));
        hz += moved * rate / (juce::MathConstants<double>::twoPi * later);
    }

    return hz;
}

double tone (const Sound& b, double rate, double hz, double at = 0.2, double window = 0.5)
{
    return toneDb (b, rate, hz, (int) (at * rate), (int) (window * rate));
}

// The biggest step in slope, sample to sample: a click is a big one.
double roughest (const Sound& b, int from, int to)
{
    double most = 0.0;

    for (int i = juce::jmax (from, 2); i < to; ++i)
        most = juce::jmax (most, (double) std::abs (b.getSample (0, i) - 2.0f * b.getSample (0, i - 1) + b.getSample (0, i - 2)));

    return most;
}

// The highest thing in the spectrum that isn't within reach of one of these frequencies, dB.
double strayDb (const Sound& b, double rate, const std::vector<double>& wanted, int from)
{
    constexpr int order = 15, size = 1 << order;
    juce::dsp::FFT fft (order);
    std::vector<float> data ((size_t) size * 2, 0.0f);
    double sum = 0.0;

    for (int i = 0; i < size; ++i)
    {
        const double a = juce::MathConstants<double>::twoPi * i / size;
        const double w = 0.35875 - 0.48829 * std::cos (a) + 0.14128 * std::cos (2.0 * a) - 0.01168 * std::cos (3.0 * a); // side lobes under -92 dB
        data[(size_t) i] = (float) (w * b.getSample (0, from + i));
        sum += w;
    }

    fft.performFrequencyOnlyForwardTransform (data.data());
    double most = 0.0;

    for (int i = 8; i < size / 2; ++i)
    {
        const double hz = i * rate / size;

        if (std::none_of (wanted.begin(), wanted.end(), [&] (double w) { return std::abs (w - hz) < 8.0 * rate / size; }))
            most = juce::jmax (most, 2.0 * (double) data[(size_t) i] / sum);
    }

    return juce::Decibels::gainToDecibels (most, -200.0);
}

//==============================================================================
void pitch (Tester& t)
{
    for (const double rate : { 22050.0, 44100.0, 48000.0, 96000.0, 192000.0 })
        for (const int key : { 24, 45, 69, 96 })
        {
            const auto b = hold ("a wave sine", key, 1.3, rate);
            t.near (cents (frequency (b, rate, hzOf (key), 0.1, 1.0), hzOf (key)), 0.0, 0.05, "key " + juce::String (key) + " at " + juce::String (rate) + " in tune (cents)");
        }

    t.near (cents (frequency (hold ("a wave sine; a coarse 7; a fine -30", 60, 1.3), 48000.0, hzOf (66.7), 0.1, 1.0), hzOf (60)), 670.0, 0.05, "coarse 7, fine -30 (cents)");
    t.near (cents (frequency (hold ("a level off; b level 0; b coarse -12; b fine 25", 60, 1.3), 48000.0, hzOf (48.25), 0.1, 1.0), hzOf (60)), -1175.0, 0.05, "B's own coarse and fine (cents)");

    // The bend wheel, both ways, and its middle.
    for (const auto& [wheel, want] : { std::pair { 0, -200.0 }, { 8192, 0.0 }, { 16383, 200.0 } })
    {
        Rig rig;
        type (rig, steady);
        rig.type ("a wave sine");
        const auto b = rig.play (1.3, Midi (48000.0).add (0.0, juce::MidiMessage::pitchWheel (1, wheel)).on (0.0, 69));
        t.near (cents (frequency (b, 48000.0, 440.0 * std::exp2 (want / 1200.0), 0.1, 1.0), 440.0), want, 0.1, "bend (cents)");
    }
}

void recipesHeard (Tester& t)
{
    constexpr double rate = 48000.0;
    const double f = hzOf (45); // 110 Hz

    const auto levels = [&] (const juce::String& lines)
    {
        const auto b = hold ("a partials 64; " + lines, 45, 1.0);
        std::vector<double> dB;

        for (int k = 1; k <= 24; ++k)
            dB.push_back (tone (b, rate, f * k));

        return dB;
    };

    const auto db = [] (double gain) { return juce::Decibels::gainToDecibels (gain, -200.0); };

    struct Case { const char* name; std::function<double (int)> want; };
    const Case cases[] {
        { "saw", [] (int k) { return 1.0 / k; } },
        { "square", [] (int k) { return k % 2 == 1 ? 1.0 / k : 0.0; } },
        { "triangle", [] (int k) { return k % 2 == 1 ? 1.0 / (k * k) : 0.0; } },
        { "pulse", [] (int k) { return k % 4 == 0 ? 0.0 : std::abs (std::sin (juce::MathConstants<double>::pi * k / 4.0)) / k / std::sin (juce::MathConstants<double>::pi / 4.0); } },
        { "sine", [] (int k) { return k == 1 ? 1.0 : 0.0; } },
        { "organ", [] (int k) { return std::map<int, double> { { 1, 1.0 }, { 2, 0.8 }, { 3, 0.7 }, { 4, 0.5 }, { 5, 0.25 }, { 6, 0.35 }, { 8, 0.4 }, { 10, 0.1 }, { 12, 0.15 }, { 16, 0.15 } }[k]; } },
    };

    for (const auto& c : cases)
    {
        const auto got = levels ("a wave " + juce::String (c.name));

        for (int k = 1; k <= 24; ++k)
        {
            const auto who = juce::String (c.name) + " partial " + juce::String (k) + " (dB)";

            if (const auto want = c.want (k); want > 0.0)
                t.near (got[(size_t) k - 1] - got[0], db (want), 0.05, who);
            else
                t.check (got[(size_t) k - 1] < got[0] - 95.0, who + " is there: " + juce::String (got[(size_t) k - 1] - got[0]));
        }
    }

    // The bell's ratios, and the voice's formants staying put while the note moves.
    const auto bell = hold ("a wave bell; a partials 64", 69, 1.0);
    t.near (tone (bell, rate, 440.0 * 1.2) - tone (bell, rate, 440.0), db (0.75), 0.1, "the bell's minor third");
    t.near (tone (bell, rate, 440.0 * 2.51) - tone (bell, rate, 440.0), db (0.3), 0.1, "the bell's fifth partial");
    t.check (tone (bell, rate, 440.0 * 3.5) < tone (bell, rate, 440.0) - 80.0, "nothing between the bell's partials");

    for (const int key : { 41, 48, 53 })
    {
        const auto b = hold ("a wave vocal; a partials 64", key, 1.0);
        const auto h = hzOf (key);
        int loudest = 1;
        const auto lift = [&] (int k) { return tone (b, rate, h * k) + db (k); }; // over a saw's

        for (int k = 1; h * k < 2000.0; ++k)
            if (lift (k) > lift (loudest))
                loudest = k;

        t.near (h * loudest, 700.0, h * 0.51 + 5.0, "vocal, key " + juce::String (key) + ": the first formant (Hz)");
    }

    // Tilt, odd/even and the count, against the untouched saw.
    const auto plain = levels ("a wave saw");

    for (const double tilt : { -12.0, -5.0, 6.0, 12.0 })
    {
        const auto got = levels ("a tilt " + juce::String (tilt));

        for (const int k : { 2, 4, 7, 16 })
            t.near ((got[(size_t) k - 1] - got[0]) - (plain[(size_t) k - 1] - plain[0]), tilt * std::log2 (k), 0.1 + 0.02 * std::abs (tilt), "tilt " + juce::String (tilt) + ", partial " + juce::String (k));
    }

    const auto odd = levels ("a oddeven -100"), lessEven = levels ("a oddeven -50"), even = levels ("a oddeven 100"), lessOdd = levels ("a oddeven 50");

    for (int k = 1; k <= 12; ++k)
    {
        const auto n = (size_t) k - 1;
        const bool isOdd = k % 2 == 1;
        t.check (isOdd ? std::abs ((odd[n] - odd[0]) - (plain[n] - plain[0])) < 0.05 : odd[n] < odd[0] - 95.0, "odd only, partial " + juce::String (k));
        t.check (! isOdd ? std::abs ((even[n] - even[1]) - (plain[n] - plain[1])) < 0.05 : even[n] < even[1] - 95.0, "even only, partial " + juce::String (k));
        t.near ((lessEven[n] - lessEven[0]) - (plain[n] - plain[0]), isOdd ? 0.0 : -6.02, 0.05, "odd/even -50, partial " + juce::String (k));
        t.near ((lessOdd[n] - lessOdd[1]) - (plain[n] - plain[1]), isOdd ? -6.02 : 0.0, 0.05, "odd/even 50, partial " + juce::String (k));
    }

    for (const int count : { 1, 5, 17 })
    {
        const auto got = levels ("a partials " + juce::String (count));
        t.near (got[(size_t) count - 1] - got[0], db (1.0 / count), 0.05, "partial " + juce::String (count) + " of " + juce::String (count));
        t.check (got[(size_t) count] < got[0] - 95.0, "none after " + juce::String (count));
    }

    // Every recipe about as loud (RMS), however it's reshaped.
    const auto loud = [&] (const juce::String& lines) { return rmsDb (hold (lines, 45, 1.0), 9600, 24000); };
    const auto saw = loud ("a wave saw");

    for (const auto* lines : { "a wave sine", "a wave triangle", "a wave square", "a wave pulse", "a wave organ", "a wave bell", "a wave vocal", "a tilt 12", "a tilt -12", "a oddeven 100", "a partials 3", "a stretch 60" })
        t.near (loud (lines), saw, 0.6, juce::String (lines) + ": as loud as the saw (dB RMS)");
}

void stretchHeard (Tester& t)
{
    const double f = hzOf (57);

    for (const double stretch : { -100.0, -30.0, 5.0, 100.0 })
    {
        const auto b = hold ("a partials 8; a stretch " + juce::String (stretch), 57, 1.3);

        for (const int k : { 1, 2, 3, 5, 8 })
        {
            const auto want = f * std::pow ((double) k, 1.0 + stretch / 400.0);
            t.near (cents (frequency (b, 48000.0, want, 0.1, 1.0), want), 0.0, 0.1, "stretch " + juce::String (stretch) + ", partial " + juce::String (k) + " (cents)");
        }
    }
}

void brightnessHeard (Tester& t)
{
    const double f = hzOf (45);
    const auto plain = hold ("", 45, 1.0), half = hold ("brightness 50", 45, 1.0), none = hold ("brightness 0", 45, 1.0);

    // At 50% of 32 partials the edge is the square root of 32, 5.66: all there below it, faded
    // by an octave above, along 3b^2 - 2b^3.
    for (int k = 1; k <= 16; ++k)
    {
        const auto b = juce::jlimit (0.0, 1.0, 1.0 - std::log2 (k) + 2.5), kept = b * b * (3.0 - 2.0 * b);
        const auto got = tone (half, 48000.0, f * k) - tone (plain, 48000.0, f * k);

        if (kept > 0.0)
            t.near (got, juce::Decibels::gainToDecibels (kept), 0.1, "brightness 50, partial " + juce::String (k));
        else
            t.check (got < -65.0, "brightness 50, partial " + juce::String (k) + " is gone: " + juce::String (got));
    }

    t.near (tone (none, 48000.0, f), tone (plain, 48000.0, f), 0.05, "brightness 0 keeps the first partial");
    t.check (tone (none, 48000.0, 2.0 * f) < -100.0, "and only that");
    t.check (rmsDb (hold ("brightness 0; a oddeven 100", 45, 1.0), 9600, 24000) > -30.0, "even only, brightness 0, isn't silent");

    // Its envelope: opens in the attack, closes in the decay to the sustain, both signs.
    const auto high = [f] (const Sound& b, double at) { return tone (b, 48000.0, f * 12.0, at, 0.05); };
    const auto up = hold ("brightness 0; bright_env 100; br_a 300; br_d 500; br_s 0", 45, 1.4);
    t.check (high (up, 0.02) < -90.0 && high (up, 0.28) > high (plain, 0.28) - 1.0 && high (up, 1.0) < -90.0, "the brightness envelope opens and closes");
    const auto down = hold ("brightness 100; bright_env -100; br_a 100; br_d 100; br_s 100", 45, 0.6);
    t.check (high (down, 0.4) < -90.0 && tone (down, 48000.0, f, 0.4, 0.1) > -25.0, "and the other way with a negative amount");
}

void aliasing (Tester& t)
{
    double worst = -200.0;

    for (const double rate : { 22050.0, 44100.0, 48000.0 })
        for (const int key : { 85, 100, 108, 127 })
            for (const auto* wave : { "saw", "bell" })
            {
                const auto b = hold ("a wave " + juce::String (wave) + "; a partials 64; a tilt 6; a level 0", key, 1.7, rate);
                std::vector<double> wanted;

                for (const auto r : recipes()[(size_t) (wave[0] == 's' ? sawWave : bellWave)].ratio)
                    if ((double) r * hzOf (key) < rate * 0.5)
                        wanted.push_back ((double) r * hzOf (key));

                const auto stray = strayDb (b, rate, wanted, (int) (rate * 0.05));
                worst = juce::jmax (worst, stray);
                t.check (stray < -85.0, juce::String (wave) + " at key " + juce::String (key) + ", " + juce::String (rate) + ": " + juce::String (stray) + " dB somewhere it shouldn't be");
            }

    std::printf ("  the loudest thing that isn't a partial: %.1f dB\n", worst);

    // A partial that crosses the top fades rather than stops.
    Rig rig (44100.0);
    type (rig, steady);
    type (rig, "a wave sine; a coarse 36");
    Midi m (44100.0);
    m.on (0.0, 99);

    for (int i = 0; i <= 100; ++i)
        m.add (0.2 + i * 0.005, juce::MidiMessage::pitchWheel (1, juce::jmin (16383, 8192 + i * 82)));

    const auto b = rig.play (1.0, m);
    t.check (peakDb (b, 4000, 4000) > -30.0 && peakDb (b, 40000, 4000) < -100.0, "a partial bent past the top is gone");
}

//==============================================================================
void envelopes (Tester& t)
{
    // Heard through a high sine, from its peaks in each half millisecond.
    const auto outline = [] (const Sound& b, double at) { return (double) b.getMagnitude (0, (int) (at * 48000.0) - 12, 24); };
    const auto run = [] (const juce::String& lines, double seconds, double off)
    {
        Rig rig;
        type (rig, "vel 0; a wave sine; a level 0; " + lines);
        return rig.play (seconds, Midi (48000.0).on (0.0, 100).off (off, 100));
    };

    const auto full = outline (run ("amp_a 0; amp_s 100", 0.5, 1.0), 0.3);
    const auto b = run ("amp_a 200; amp_d 400; amp_s 40; amp_r 300", 1.4, 0.9);
    t.near (outline (b, 0.1) / full, 0.5, 0.01, "half way up in half the attack");
    t.near (outline (b, 0.2) / full, 1.0, 0.01, "full at the attack's end");
    t.near (outline (b, 0.4) / full, 0.4 + 0.6 * (std::exp (-2.5) * 1.00678 - 0.00678), 0.01, "half way through the decay");
    t.near (outline (b, 0.61) / full, 0.4, 0.005, "at the sustain when the decay ends");
    t.near (outline (b, 0.89) / full, 0.4, 0.005, "and staying there");
    t.near (outline (b, 1.05) / full, 0.4 * (std::exp (-2.5) * 1.00678 - 0.00678), 0.01, "half way through the release");
    t.check (outline (b, 1.19) > 1.0e-5 && peakDb (b, (int) (1.201 * 48000.0), 4800) < -150.0, "silent when the release ends, not before");

    const auto fast = run ("amp_a 0; amp_d 0; amp_s 50; amp_r 0", 0.4, 0.2);
    t.near (outline (fast, 0.01) / full, 0.5, 0.01, "times of 0 are quick");
    t.check (peakDb (fast, (int) (0.2025 * 48000.0), 2400) < -150.0, "a release of 0 too");

    // Notes start and stop on their sample, whatever the block.
    for (const int block : { 1, 37, 512 })
    {
        Rig rig (48000.0, block);
        type (rig, "a wave sine; amp_a 0; amp_r 0");
        const auto s = rig.play (0.1, Midi (48000.0).on (1001 / 48000.0, 100).off (3001 / 48000.0, 100));
        t.check (peakDb (s, 0, 1001) < -150.0 && peakDb (s, 1002, 12) > -60.0, "a note starts on its sample, blocks of " + juce::String (block));
        t.check (peakDb (s, 2990, 12) > -40.0 && peakDb (s, 3001 + 97, 1000) < -150.0, "and stops on it");
    }

    // The same sound whatever the block size.
    Sound one, other;

    for (const int block : { 512, 77 })
    {
        Rig rig (48000.0, block);
        type (rig, "unison 3; lfo depth 30; bright_env -40");
        (block == 512 ? one : other) = rig.play (0.6, Midi (48000.0).on (0.01, 50).on (0.123, 57).off (0.4, 50));
    }

    double apart = 0.0;

    for (int i = 0; i < one.getNumSamples(); ++i)
        apart = juce::jmax (apart, (double) std::abs (one.getSample (0, i) - other.getSample (0, i)));

    t.check (apart < 1.0e-4, "blocks of 512 and 77 sound the same: " + juce::String (apart, 6));
}

void levels (Tester& t)
{
    // Velocity: at 70%, gain is 0.3 + 0.7 (v / 127)^2.
    const auto struck = [] (int velocity, const char* amount)
    {
        Rig rig;
        type (rig, "amp_s 100; vel " + juce::String (amount));
        return rmsDb (rig.play (0.6, Midi (48000.0).on (0.0, 57, velocity)), 9600, 16800);
    };

    for (const int v : { 20, 64, 100 })
    {
        const auto x = v / 127.0;
        t.near (struck (v, "70") - struck (127, "70"), juce::Decibels::gainToDecibels (0.3 + 0.7 * x * x), 0.1, "velocity " + juce::String (v) + " at 70% (dB)");
        t.near (struck (v, "100") - struck (127, "100"), juce::Decibels::gainToDecibels (x * x), 0.1, "velocity " + juce::String (v) + " at 100% (dB)");
        t.near (struck (v, "0"), struck (127, "0"), 0.05, "velocity amount 0");
    }

    Rig rig;
    const auto b = rig.play (1.0, Midi (48000.0).on (0.0, 60));
    const auto peak = peakDb (b, 0, 48000), rms = rmsDb (b, 24000, 24000);
    std::printf ("  one note at the defaults: peak %.1f dBFS, RMS %.1f\n", peak, rms);
    t.check (peak > -18.0 && peak < -12.0, "one note at the defaults peaks at " + juce::String (peak, 1));

    Rig four;
    const auto c = four.play (1.0, Midi (48000.0).on (0.0, 48).on (0.0, 60).on (0.0, 64).on (0.0, 67));
    t.check (peakDb (c, 0, 48000) < -0.5, "a chord of four doesn't clip: " + juce::String (peakDb (c, 0, 48000), 1));

    const auto base = rmsDb (hold ("", 57, 0.6), 9600, 16800);
    t.near (rmsDb (hold ("a level -18", 57, 0.6), 9600, 16800) - base, -12.0, 0.05, "A level");
    t.near (rmsDb (hold ("output -24", 57, 0.6), 9600, 16800) - base, -24.0, 0.05, "output");
    t.near (rmsDb (hold ("output 12", 57, 0.6), 9600, 16800) - base, 12.0, 0.05, "output up");
    t.check (rmsDb (hold ("a level off", 57, 0.6), 0, 24000) < -150.0, "both levels off is silence");
}

//==============================================================================
void polyphony (Tester& t)
{
    // How many sound at once, and which go: released first, then the oldest.
    for (const int voices : { 1, 3, 16 })
    {
        Rig rig;
        type (rig, steady);
        rig.type ("voices " + juce::String (voices));
        Midi m (48000.0);

        for (int i = 0; i < 20; ++i)
            m.on (i * 0.01, 40 + i);

        rig.play (0.3, m);
        t.check (engine (rig).running() == voices, juce::String (voices) + " voices: " + juce::String (engine (rig).running()) + " are running");
        t.check (engine (rig).playing (59) && ! engine (rig).playing (59 - voices), "the newest are kept");
    }

    {
        Rig rig;
        type (rig, "voices 3; amp_r 5s");
        rig.play (0.3, Midi (48000.0).on (0.0, 50).on (0.02, 52).on (0.04, 54).off (0.1, 54).off (0.12, 52).on (0.2, 60));
        t.check (engine (rig).playing (50) && engine (rig).playing (52) && ! engine (rig).playing (54), "a released note is stolen before a held one, the first released first");
        rig.play (0.1, Midi (48000.0).on (0.0, 61).on (0.05, 62));
        t.check (! engine (rig).playing (50) && engine (rig).playing (60), "then the oldest held");
    }

    // Stealing doesn't click: no rougher than the notes themselves, attacks included.
    {
        const char* const smooth = "a wave sine; a level 0; amp_a 30; amp_s 100; vel 0; voices ";
        const auto play = [&] (const char* voices)
        {
            Rig rig;
            type (rig, juce::String (smooth) + voices);
            return rig.play (1.0, Midi (48000.0).on (0.0, 57).on (0.2, 60).on (0.5031, 64).on (0.7017, 67));
        };

        const auto stolen = roughest (play ("2"), 0, 48000), all = roughest (play ("8"), 0, 48000);
        t.check (stolen < all * 1.5, "stealing is smooth: " + juce::String (stolen, 5) + " against " + juce::String (all, 5));

        const auto one = roughest (play ("1"), 0, 48000);
        t.check (one < all * 1.5, "one voice changes note smoothly: " + juce::String (one, 5) + " against " + juce::String (all, 5));

        // The same key again while it sounds: one voice, no click, and one note-off ends it.
        Rig rig;
        type (rig, juce::String (smooth) + "8; amp_r 50");
        const auto again = rig.play (0.5, Midi (48000.0).on (0.0, 57).on (0.2011, 57).on (0.2511, 57));
        t.check (engine (rig).running() == 1 && roughest (again, 0, 24000) < all * 1.5, "a key struck again while sounding");
        const auto after = rig.play (0.2, Midi (48000.0).off (0.0, 57));
        t.check (engine (rig).running() == 0 && peakDb (after, 4800, 4800) < -150.0, "and let go once");
    }

    // One voice: back to the key still held.
    {
        Rig rig;
        type (rig, steady);
        type (rig, "a wave sine; voices 1");
        const auto b = rig.play (2.0, Midi (48000.0).on (0.0, 57).on (0.4, 64).off (0.8, 64));
        t.near (cents (frequency (b, 48000.0, hzOf (57), 1.0, 0.8), hzOf (57)), 0.0, 0.1, "one voice goes back to the key still down (cents)");
        rig.play (0.2, Midi (48000.0).off (0.0, 57));
        t.check (engine (rig).running() == 0, "and stops when that's let go");
    }

    // Nothing runs once the sound is over, or when it has decayed to nothing under a held key.
    {
        Rig rig;
        type (rig, "amp_r 100; unison 4");
        rig.play (0.2, Midi (48000.0).on (0.0, 50).on (0.0, 60));
        t.check (engine (rig).running() == 2, "two voices run");
        const auto tail = rig.play (0.3, Midi (48000.0).off (0.0, 50).off (0.0, 60));
        t.check (engine (rig).running() == 0 && peakDb (tail, 4900, 9000) < -199.0, "none after the release, and true silence");
        type (rig, "amp_s 0; amp_d 50");
        rig.play (0.2, Midi (48000.0).on (0.0, 50));
        t.check (engine (rig).running() == 0, "none after a decay to nothing");
        rig.play (0.05, Midi (48000.0).on (0.0, 50));
        rig->reset();
        t.check (peakDb (rig.play (0.05), 0, 2400) < -199.0, "reset stops everything");
    }
}

void midi (Tester& t)
{
    const auto level = [] (const Sound& b, double at) { return rmsDb (b, (int) (at * 48000.0), 4800); };

    {
        Rig rig;
        type (rig, steady);
        const auto b = rig.play (1.2, Midi (48000.0).on (0.0, 60).cc (0.1, 64, 127).off (0.2, 60).cc (0.7, 64, 0));
        t.near (level (b, 0.5), level (b, 0.05), 0.3, "the pedal holds a note let go");
        t.check (level (b, 0.75) < -150.0, "until it comes up");
        const auto c = rig.play (0.6, Midi (48000.0).cc (0.0, 64, 127).on (0.1, 60).cc (0.2, 64, 0));
        t.check (level (c, 0.4) > -40.0, "the pedal coming up leaves held keys alone");
    }

    for (const int number : { 120, 123 })
    {
        Rig rig;
        type (rig, "amp_r 400; amp_s 100");
        const auto b = rig.play (0.8, Midi (48000.0).cc (0.0, 64, 127).on (0.0, 60).on (0.0, 67).cc (0.2, number, 0));
        t.check (engine (rig).running() == 0, "controller " + juce::String (number) + " stops every note");
        t.check ((level (b, 0.21) > -60.0) == (number == 123), number == 120 ? "all sound off at once" : "all notes off through the release");
    }

    {
        Rig rig;
        type (rig, steady);
        rig.play (0.2, Midi (48000.0).on (0.0, 60, 100, 3).off (0.1, 60, 9).on (0.0, 64, 100, 16));
        t.check (engine (rig).running() == 1 && engine (rig).playing (64), "any channel plays");
        rig.play (0.2, Midi (48000.0).add (0.0, juce::MidiMessage (0x90, 64, 0)));
        t.check (engine (rig).running() == 0, "a note-on of velocity 0 is a note-off");
    }
}

void movement (Tester& t)
{
    constexpr double rate = 48000.0;

    // Glide: from one note to the next in a straight line of semitones, in the time given.
    {
        Rig rig;
        type (rig, steady);
        type (rig, "a wave sine; voices 1; glide 400");
        const auto b = rig.play (1.6, Midi (rate).on (0.0, 60).on (0.5, 72));
        const auto at = [&] (double when, double note) { return cents (frequency (b, rate, hzOf (note), when - 0.025, 0.04), hzOf (60)); };
        t.near (cents (frequency (b, rate, hzOf (60), 0.1, 0.3), hzOf (60)), 0.0, 0.2, "the first note doesn't glide");
        t.near (at (0.6, 63.0), 300.0, 12.0, "a quarter of the way (cents)");
        t.near (at (0.7, 66.0), 600.0, 12.0, "half way");
        t.near (at (0.8, 69.0), 900.0, 12.0, "three quarters");
        t.near (cents (frequency (b, rate, hzOf (72), 1.0, 0.5), hzOf (60)), 1200.0, 0.2, "there");
    }

    // The LFO: how far and how fast each destination moves.
    {
        const auto b = hold ("a wave sine; lfo rate 2; lfo depth 50", 81, 1.6);
        double low = 1.0e9, high = 0.0;

        for (double at = 0.3; at < 1.4; at += 0.005)
        {
            const auto hz = frequency (b, rate, hzOf (81), at, 0.03);
            low = juce::jmin (low, hz), high = juce::jmax (high, hz);
        }

        t.near (cents (high, hzOf (81)), 100.0, 4.0, "LFO to pitch, 50%: up a semitone (cents)");
        t.near (cents (low, hzOf (81)), -100.0, 4.0, "and down one");

        const auto range = [&] (const Sound& s, double hz)
        {
            double least = 100.0, most = -200.0;

            for (double at = 0.3; at < 1.4; at += 0.01)
            {
                const auto dB = tone (s, rate, hz, at, 0.03);
                least = juce::jmin (least, dB), most = juce::jmax (most, dB);
            }

            return std::pair { least, most };
        };

        const auto [quiet, loud] = range (hold ("a wave sine; lfo dest level; lfo rate 2; lfo depth 50", 69, 1.6), 440.0);
        t.near (loud - quiet, 6.02, 0.2, "LFO to level, 50%: 6 dB");
        const auto [dark, light] = range (hold ("lfo dest brightness; brightness 50; lfo rate 2; lfo depth 100", 69, 1.6), 440.0 * 10.0);
        const auto [steadyLow, steadyHigh] = range (hold ("lfo dest brightness; brightness 50; lfo rate 2; lfo depth 100", 69, 1.6), 440.0);
        t.check (dark < -90.0 && light > -40.0, "LFO to brightness closes and opens the tenth partial");
        t.near (steadyHigh - steadyLow, 0.0, 0.2, "and leaves the first alone");

        // Its rate, from when the level comes round again.
        const auto s = hold ("a wave sine; lfo dest level; lfo rate 4; lfo depth 100", 100, 2.0);
        std::vector<double> dips;

        for (double at = 0.1; at < 1.9; at += 0.001)
            if (const auto m = [&] (double x) { return s.getRMSLevel (0, (int) (x * rate), 240); }; m (at) < m (at - 0.004) && m (at) <= m (at + 0.004) && m (at) < 0.02f)
                if (dips.empty() || at - dips.back() > 0.05)
                    dips.push_back (at);

        t.check (dips.size() >= 6, "the LFO goes round");

        if (dips.size() >= 2)
            t.near ((dips.back() - dips.front()) / (double) (dips.size() - 1), 0.25, 0.004, "every quarter second at 4 Hz");
    }

    // The mod wheel adds vibrato with the depth at 0: 30% of two semitones.
    {
        Rig rig;
        type (rig, steady);
        type (rig, "a wave sine; lfo rate 2");
        const auto b = rig.play (1.6, Midi (rate).cc (0.0, 1, 127).on (0.0, 81));
        double high = 0.0;

        for (double at = 0.3; at < 1.4; at += 0.005)
            high = juce::jmax (high, frequency (b, rate, hzOf (81), at, 0.03));

        t.near (cents (high, hzOf (81)), 60.0, 3.0, "mod wheel up: vibrato (cents)");
    }
}

void unison (Tester& t)
{
    constexpr double rate = 48000.0;

    // Four voices, 40 cents: at -40, -13.3, 13.3 and 40, a second and more apart in the beat.
    const auto b = hold ("a wave sine; unison 4; detune 40; spread 0", 93, 3.0);

    for (const double c : { -40.0, -40.0 / 3.0, 40.0 / 3.0, 40.0 })
    {
        const auto want = hzOf (93) * std::exp2 (c / 1200.0);
        t.near (cents (frequency (b, rate, want, 0.1, 1.5), want), 0.0, 0.1, "a unison voice at " + juce::String (c, 1) + " cents");
    }

    t.near (tone (b, rate, hzOf (93), 0.1, 2.5) < -60.0 ? 1.0 : 0.0, 1.0, 0.0, "and none in the middle");

    // Spread: none is mono, all puts the outer two at the sides.
    double apart = 0.0;

    for (int i = 0; i < b.getNumSamples(); ++i)
        apart = juce::jmax (apart, (double) std::abs (b.getSample (0, i) - b.getSample (1, i)));

    t.check (apart < 1.0e-6, "spread 0 is mono");
    const auto wide = hold ("a wave sine; unison 2; detune 40; spread 100", 93, 3.0);
    const auto low = hzOf (93) * std::exp2 (-40.0 / 1200.0), high = hzOf (93) * std::exp2 (40.0 / 1200.0);
    const auto on = [&] (double hz, int channel) { return toneDb (wide, rate, hz, 4800, 120000, channel); };
    t.check (on (low, 0) - on (low, 1) > 60.0 && on (high, 1) - on (high, 0) > 60.0, "spread 100: the lower on the left, the upper on the right");
    const auto part = hold ("a wave sine; unison 2; detune 40; spread 50", 93, 3.0);
    t.near (toneDb (part, rate, low, 4800, 120000, 0) - toneDb (part, rate, low, 4800, 120000, 1), 20.0 * std::log10 (std::tan (juce::MathConstants<double>::pi * 0.375)), 0.1, "spread 50, side to side (dB)");

    // As loud with four as with one, over time, and the peaks not piled up at the start.
    const auto one = hold ("", 57, 3.0), four = hold ("unison 4; spread 0", 57, 3.0);
    t.near (rmsDb (four, 4800, 134400), rmsDb (one, 4800, 134400), 1.5, "four in unison as loud as one (dB RMS)");
    t.check (peakDb (four, 0, 9600) < peakDb (one, 0, 9600) + 5.0, "the four don't peak together: " + juce::String (peakDb (four, 0, 9600) - peakDb (one, 0, 9600), 1) + " dB over one");
}

void endurance (Tester& t)
{
    const auto b = hold ("a partials 64; b level -12; b wave bell", 45, 60.0);
    const auto early = frequency (b, 48000.0, 110.0, 0.5, 2.0), late = frequency (b, 48000.0, 110.0, 57.5, 2.0);
    t.near (cents (late, early), 0.0, 0.01, "a note held for 60 s keeps its pitch (cents)");
    t.near (cents (late, 110.0), 0.0, 0.02, "in tune");
    t.near (rmsDb (b, 57 * 48000, 96000), rmsDb (b, 24000, 96000), 0.05, "and its level (dB)");
    t.near (tone (b, 48000.0, 110.0 * 63.0, 57.5, 2.0), tone (b, 48000.0, 110.0 * 63.0, 0.5, 2.0), 0.1, "its top partials too");
}

// Turning a knob while a note holds: nothing jumps. Against the roughness of the note itself.
void knobs (Tester& t)
{
    for (const auto* line : { "a level -30", "b level 0", "a oddeven 100", "a partials 3", "brightness 10", "a wave organ", "a tilt -12", "output -20", "unison 4", "vel 100", "amp_s 30" })
    {
        Rig rig;
        type (rig, steady);
        type (rig, "a partials 8; b wave sine");
        const auto before = rig.play (0.5, Midi (48000.0).on (0.0, 45));
        rig.type (line);
        const auto after = rig.play (0.1);
        rig.play (0.2);
        const auto settled = rig.play (0.2);
        const auto usual = juce::jmax (roughest (before, 9600, 24000), roughest (settled, 0, 9600));
        t.check (roughest (after, 0, 4800) < usual * 1.6, juce::String (line) + " while playing is smooth: " + juce::String (roughest (after, 0, 4800) / usual, 2) + " times the note's own");
    }
}

void cost (Tester& t)
{
    const auto run = [] (const juce::String& lines, int notes)
    {
        Rig rig;
        type (rig, lines);
        Midi m (48000.0);

        for (int i = 0; i < notes; ++i)
            m.on (0.0, 24 + i);

        rig.play (0.2, m);
        double best = 1.0e9;

        for (int go = 0; go < 4; ++go) // the best of a few: the machine has other things to do
        {
            const auto began = juce::Time::getMillisecondCounterHiRes();
            rig.play (1.0);
            best = juce::jmin (best, juce::Time::getMillisecondCounterHiRes() - began);
        }

        return best / 10.0;
    };

    const auto usual = run ("reset", 4), big = run ("preset warm pad", 8);
    const auto worst = run ("a partials 64; b partials 64; a level 0; b wave saw; b level 0; unison 4; voices 16; amp_s 100; lfo depth 10", 16);
    std::printf ("  CPU at 48 kHz, of one core: defaults, 4 notes %.2f%%; Warm Pad, 8 notes %.1f%%; 16 notes x 4 x 2 x 64 = 8192 sines %.1f%%\n", usual, big, worst);
    t.check (usual < 10.0 && worst < 200.0, "the cost is bearable"); // far over what's expected: other machines are slower, and debug builds
}
} // namespace

void pluginTests (Tester& t)
{
    pitch (t);
    recipesHeard (t);
    stretchHeard (t);
    brightnessHeard (t);
    aliasing (t);
    envelopes (t);
    levels (t);
    polyphony (t);
    midi (t);
    movement (t);
    unison (t);
    endurance (t);
    knobs (t);
    cost (t);
}
} // namespace taw::stock
