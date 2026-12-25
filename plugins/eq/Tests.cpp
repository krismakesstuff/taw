#include "Display.h"
#include "Tester.h"

#include <complex>
#include <cstdio>

// taw EQ, measured. The references are formulas that aren't in Dsp.h: JUCE's biquads, the
// Butterworth curve, and what a bell's or a shelf's gain is at known frequencies.
namespace taw::stock
{
namespace
{
constexpr double pi = juce::MathConstants<double>::pi;

// Everything out of the way: bands at 0 dB, cuts off.
void set (Rig& rig, std::initializer_list<const char*> lines)
{
    for (const auto* l : lines)
        rig.type (l);

    juce::AudioBuffer<float> quiet (2, (int) (0.5 * rig.rate)); // let it get there
    quiet.clear();
    rig.run (quiet);
}

// The plugin's answer to one sample, and its gain at a frequency from that.
struct Impulse
{
    explicit Impulse (Rig& rig, double seconds = 1.5) : rate (rig.rate), out (2, (int) (seconds * rig.rate))
    {
        out.clear();
        out.setSample (0, 0, 1.0f);
        out.setSample (1, 0, 1.0f);
        rig.run (out);
    }

    double db (double hz, int channel = 0) const
    {
        std::complex<double> sum, turn = 1.0;
        const auto by = std::polar (1.0, -2.0 * pi * hz / rate);

        for (int i = 0; i < out.getNumSamples(); ++i, turn *= by)
            sum += turn * (double) out.getSample (channel, i);

        return 20.0 * std::log10 (std::max (1.0e-10, std::abs (sum)));
    }

    const double rate;
    juce::AudioBuffer<float> out;
};

double biquadDb (const std::array<double, 6>& c, double hz, double rate)
{
    const auto z = std::polar (1.0, -2.0 * pi * hz / rate);
    return 20.0 * std::log10 (std::abs ((c[0] + z * (c[1] + z * c[2])) / (c[3] + z * (c[4] + z * c[5]))));
}

double butterworthDb (double hz, double cut, int order, bool low, double rate)
{
    const double r = std::tan (pi * hz / rate) / std::tan (pi * cut / rate);
    return -10.0 * std::log10 (1.0 + std::pow (low ? 1.0 / r : r, 2 * order));
}

juce::String text (double v) { return juce::String (v, 1); }

// Every type, at many settings and rates, against JUCE's direct-form designs.
void checkBands (Tester& t)
{
    using Design = juce::dsp::IIR::ArrayCoefficients<double>;
    struct Setting { double freq, gain, q; };
    const char* types[] { "bell", "low shelf", "high shelf", "notch" };

    for (const double rate : { 22050.0, 44100.0, 48000.0, 192000.0 })
        for (int type = 0; type < 4; ++type)
            for (const auto& s : { Setting { 1000.0, 9.0, 0.71 }, Setting { 150.0, -12.0, 2.0 }, Setting { 6000.0, 18.0, 5.0 }, Setting { 9000.0, -6.0, 0.3 } })
            {
                Rig rig (rate);
                rig.type ("b2 type " + juce::String (types[type]));
                rig.type ("b2 freq " + juce::String (s.freq));
                rig.type ("b2 gain " + juce::String (s.gain));
                rig.type ("b2 q " + juce::String (s.q));
                set (rig, {});
                const Impulse h (rig);
                const auto gain = juce::Decibels::decibelsToGain (s.gain);
                const auto shelfQ = std::min (2.0, s.q); // as far as a shelf's goes
                const auto want = type == 0 ? Design::makePeakFilter (rate, s.freq, s.q, gain)
                                : type == 1 ? Design::makeLowShelf (rate, s.freq, shelfQ, gain)
                                : type == 2 ? Design::makeHighShelf (rate, s.freq, shelfQ, gain)
                                            : Design::makeNotch (rate, s.freq, s.q);
                double worst = 0.0;

                for (double f = 25.0; f < rate * 0.49 && f < 21000.0; f *= 1.13)
                    if (const auto w = biquadDb (want, f, rate); w > -50.0)
                        worst = std::max ({ worst, std::abs (h.db (f) - w), std::abs (h.db (f, 1) - w) });

                t.near (worst, 0.0, 0.02, juce::String (types[type]) + " " + text (s.freq) + " Hz " + text (s.gain) + " dB Q " + text (s.q) + " at " + text (rate) + ": the furthest from JUCE's design");
            }

    // By known points, at a rate where the warping near half of it doesn't show.
    for (const double gain : { 12.0, -9.0 })
    {
        const auto g = "b2 gain " + juce::String (gain);

        for (const double q : { 0.5, 1.0, 8.0 })
        {
            Rig rig (192000.0);
            set (rig, { "b2 type bell", "b2 freq 1000", g.toRawUTF8(), ("b2 q " + juce::String (q)).toRawUTF8() });
            const Impulse h (rig);
            const double half = std::sqrt (1.0 + 0.25 / (q * q)), side = 0.5 / q; // f0 / Q apart
            const auto what = "bell " + text (gain) + " dB Q " + text (q);
            t.near (h.db (1000.0), gain, 0.01, what + " at its centre");
            t.near (h.db (1000.0 * (half + side)), gain * 0.5, 0.03, what + ": half the dB at the upper edge of its width");
            t.near (h.db (1000.0 * (half - side)), gain * 0.5, 0.03, what + ": and at the lower");
        }

        for (const bool low : { true, false })
        {
            Rig rig (192000.0);
            set (rig, { low ? "b2 type low shelf" : "b2 type high shelf", "b2 freq 1000", g.toRawUTF8() });
            const Impulse h (rig);
            const auto what = juce::String (low ? "low" : "high") + " shelf " + text (gain) + " dB";
            t.near (h.db (low ? 20.0 : 40000.0), gain, 0.05, what + ": its plateau");
            t.near (h.db (1000.0), gain * 0.5, 0.01, what + ": half the dB at its corner");
            t.near (h.db (low ? 40000.0 : 20.0), 0.0, 0.05, what + ": nothing on the other side");
        }
    }

    {
        Rig rig (192000.0);
        set (rig, { "b2 type notch", "b2 freq 1000", "b2 q 4", "b2 gain 12" });
        const Impulse h (rig);
        const double half = std::sqrt (1.0 + 1.0 / 64.0), side = 0.125;
        t.check (h.db (1000.0) < -80.0, "a notch is silent at its frequency: " + text (h.db (1000.0)));
        t.near (h.db (1000.0 * (half + side)), -3.01, 0.03, "a notch's width is its frequency over Q (upper edge)");
        t.near (h.db (1000.0 * (half - side)), -3.01, 0.03, "a notch's width is its frequency over Q (lower edge)");
        t.near (h.db (100.0), 0.0, 0.01, "a notch ignores its gain");
    }

    // A shelf at the highest Q has a hump at its corner, but not a dangerous one.
    for (const auto* line : { "b2 type low shelf", "b2 type high shelf" })
        for (const auto* gain : { "b2 gain 18", "b2 gain -18" })
        {
            Rig rig;
            set (rig, { line, gain, "b2 freq 1000", "b2 q 18" });
            const Impulse h (rig);
            double most = -200.0;

            for (double f = 50.0; f < 20000.0; f *= 1.03)
                most = std::max (most, h.db (f));

            std::printf ("  %s, %s, Q 18: %.1f dB at most\n", line, gain, most);
            t.check (most < (juce::String (gain).contains ("-") ? 8.0 : 26.0), juce::String (line) + ", " + gain + ", Q 18: " + text (most) + " dB at most");
        }

    {
        Rig rig;
        set (rig, { "b1 type bell", "b1 freq 1000", "b1 gain 6", "b2 freq 1000", "b2 gain 5", "b3 freq 1000", "b3 gain -3", "b4 type bell", "b4 freq 1000", "b4 gain 4" });
        t.near (Impulse (rig).db (1000.0), 12.0, 0.01, "the four bands add up");
        set (rig, { "band 1 off", "band 3 off" });
        t.near (Impulse (rig).db (1000.0), 9.0, 0.01, "bands switched off don't");
        set (rig, { "output -4" });
        t.near (Impulse (rig).db (1000.0), 5.0, 0.01, "output");
        const auto tone = sine (48000.0, 1000.0, 1.0, -20.0f);
        auto out = tone;
        rig.run (out);
        t.near (toneDb (out, 48000.0, 1000.0, 24000, 24000), -15.0, 0.02, "and a sine says the same as the impulse");
    }
}

void checkCuts (Tester& t)
{
    const char* slopes[] { "12", "24", "48" };

    for (const double rate : { 22050.0, 48000.0, 96000.0 })
        for (const bool low : { true, false })
            for (int i = 0; i < 3; ++i)
                for (const double cut : { low ? 80.0 : 2000.0, low ? 900.0 : 8000.0 })
                {
                    Rig rig (rate);
                    const auto name = juce::String (low ? "low cut" : "high cut");
                    const int order = 2 << i;
                    set (rig, { (name + " on").toRawUTF8(), (name + " freq " + juce::String (cut)).toRawUTF8(), (name + " slope " + slopes[i]).toRawUTF8() });
                    const Impulse h (rig);
                    const auto what = name + " " + text (cut) + " Hz, " + slopes[i] + " dB/oct at " + text (rate);
                    double worst = 0.0;

                    for (double f = 20.0; f < rate * 0.49 && f < 21000.0; f *= 1.13)
                        if (const auto w = butterworthDb (f, cut, order, low, rate); w > -90.0)
                            worst = std::max (worst, std::abs (h.db (f) - w));

                    t.near (worst, 0.0, 0.05, what + ": the furthest from Butterworth's curve");
                    t.near (h.db (cut), -3.01, 0.01, what + ": at its frequency");
                }

    // Slopes as named, well away from half the sample rate.
    for (int i = 0; i < 3; ++i)
        for (const bool low : { true, false })
        {
            Rig rig (192000.0);
            const auto name = juce::String (low ? "low cut" : "high cut");
            set (rig, { (name + " on").toRawUTF8(), (name + (low ? " freq 800" : " freq 1000")).toRawUTF8(), (name + " slope " + slopes[i]).toRawUTF8() });
            const Impulse h (rig);
            const double slope = low ? h.db (400.0) - h.db (200.0) : h.db (2000.0) - h.db (4000.0);
            t.near (slope, juce::String (slopes[i]).getDoubleValue(), 0.4, name + " " + slopes[i] + ": dB between one octave past it and two");
        }
}

void checkTransparent (Tester& t)
{
    const auto in = noise (48000.0, 1.0, -6.0f);

    const auto same = [&] (Rig& rig)
    {
        auto out = in;
        rig.run (out);

        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < in.getNumSamples(); ++i)
                if (! juce::exactlyEqual (in.getSample (c, i), out.getSample (c, i)))
                    return false;

        return true;
    };

    Rig rig;
    t.check (rig->getLatencySamples() == 0, "no latency");
    t.check (same (rig), "at its defaults it changes nothing, to the bit");
    set (rig, { "b1 type high shelf", "b2 q 18", "b3 freq 20", "b4 type bell" });
    t.check (same (rig), "bells and shelves at 0 dB change nothing, wherever they are");
    set (rig, { "b1 gain 12", "b2 gain -12", "b3 type notch", "low cut on", "high cut on", "output 6" });
    t.check (! same (rig), "with gains it does something");
    set (rig, { "band 1 off", "band 2 off", "band 3 off", "low cut off", "high cut off", "output 0" });
    t.check (same (rig), "all switched off, it's back to nothing, to the bit");
}

// How much of a tone's output isn't a tone. Taking a steady sine from itself (x[n] - 2 cos w
// x[n-1] + x[n-2]) leaves nothing, a smooth change of its level next to nothing, and a click a
// spike. In dB against the tone going in.
double clickDb (const juce::AudioBuffer<float>& b, double rate, double hz, float levelDb)
{
    const double c = 2.0 * std::cos (2.0 * pi * hz / rate);
    double most = 0.0;

    for (int i = 2; i < b.getNumSamples(); ++i)
        most = std::max (most, std::abs ((double) b.getSample (0, i) - c * b.getSample (0, i - 1) + b.getSample (0, i - 2)));

    return 20.0 * std::log10 (std::max (1.0e-10, most)) - (double) levelDb;
}

void checkClicks (Tester& t)
{
    constexpr double rate = 48000.0, tone = 300.0;
    constexpr float level = -12.0f;
    constexpr int block = 256;

    // The frequency goes 100 Hz to 8 kHz and back, twice a second, set once a block.
    const auto sweep = [] (int b) { return 100.0 * std::pow (80.0, 0.5 - 0.5 * std::cos (2.0 * pi * 2.0 * b * block / rate)); };

    const auto run = [&] (const juce::String& what, std::initializer_list<const char*> before, const std::function<void (Rig&, int)>& move, double most)
    {
        Rig rig (rate, block);
        set (rig, before);
        auto audio = sine (rate, tone, 1.0, level);
        rig.run (audio); // under way
        audio = sine (rate, tone, 188 * block / rate, level); // it carries on: the first was whole cycles

        for (int b = 0; b * block < audio.getNumSamples(); ++b)
        {
            move (rig, b);
            float* channels[] { audio.getWritePointer (0, b * block), audio.getWritePointer (1, b * block) };
            juce::AudioBuffer<float> part (channels, 2, block);
            rig.run (part);
        }

        const auto got = clickDb (audio, rate, tone, level);
        std::printf ("  %s: %.1f dB\n", what.toRawUTF8(), got);
        t.check (got < most, what + ": no clicks (" + text (got) + " dB, allowed " + text (most) + ")");
    };

    const auto freqTo = [&] (Rig& r, int b) { r->set (r->indexOf ("b2_freq"), (float) sweep (b)); };
    // What's allowed is a little over what the sweep itself makes: moving the frequency every 16
    // samples instead of every 256 measures the same to 0.1 dB.
    run ("sweeping a bell, +12 dB Q 4", { "b2 gain 12", "b2 q 4", "b2 freq 100" }, freqTo, -57.0);
    run ("sweeping a notch", { "b2 type notch", "b2 q 2", "b2 freq 100" }, freqTo, -60.0);
    run ("sweeping a low shelf, -12 dB", { "b2 type low shelf", "b2 gain -12", "b2 freq 100" }, freqTo, -60.0);
    run ("sweeping the low cut", { "low cut on", "low cut freq 20", "low cut slope 48" },
         [&] (Rig& r, int b) { r->set (r->indexOf ("lc_freq"), (float) (sweep (b) / 8.0)); }, -60.0);

    const auto flip = [] (const char* a, const char* b) { return [a, b] (Rig& r, int i) { if (i % 40 == 7) r.type ((i / 40) % 2 == 0 ? a : b); }; };
    run ("gain jumping 24 dB", { "b2 freq 300", "b2 gain -12" }, flip ("b2 gain 12", "b2 gain -12"), -60.0);
    run ("Q jumping", { "b2 freq 400", "b2 gain 12", "b2 q 0.1" }, flip ("b2 q 18", "b2 q 0.1"), -50.0);
    run ("a notch's Q jumping", { "b2 freq 400", "b2 type notch", "b2 q 0.1" }, flip ("b2 q 18", "b2 q 0.1"), -60.0);
    run ("a band switched on and off", { "b2 freq 300", "b2 gain 12" }, flip ("band 2 off", "band 2 on"), -60.0);
    run ("a band's type changing", { "b2 freq 300", "b2 gain 12" }, flip ("b2 type notch", "b2 type high shelf"), -60.0);
    run ("the low cut switched on and off", { "low cut freq 300", "low cut off" }, flip ("low cut on", "low cut off"), -60.0);
    run ("the low cut's slope changing", { "low cut freq 300", "low cut on" }, flip ("low cut slope 48", "low cut slope 12"), -60.0);
    run ("output jumping 24 dB", {}, flip ("output 12", "output -12"), -60.0);

    // The same sweep with JUCE's biquad, its coefficients swapped each block: this does click, and
    // the measure hears it.
    {
        auto audio = sine (rate, tone, 1.0, level);
        juce::dsp::IIR::Filter<float> f (juce::dsp::IIR::Coefficients<float>::makePeakFilter (rate, 100.0f, 4.0f, 4.0f));

        for (int i = 0; i < audio.getNumSamples(); ++i)
        {
            if (i % block == 0)
                *f.coefficients = *juce::dsp::IIR::Coefficients<float>::makePeakFilter (rate, (float) sweep (i / block), 4.0f, 4.0f);

            audio.setSample (0, i, f.processSample (audio.getSample (0, i)));
        }

        const auto got = clickDb (audio, rate, tone, level);
        std::printf ("  the same bell sweep by swapping a biquad's coefficients: %.1f dB\n", got);
        t.check (got > -45.0, "the click measure hears clicks");
    }

    // However far and fast things move at the highest Q, it dies away once the sound stops.
    {
        Rig rig (22050.0, 32);
        set (rig, { "b1 type bell", "b1 q 18", "b1 gain 18", "b2 q 18", "b2 gain 18", "low cut on", "low cut slope 48", "high cut on", "high cut slope 48" });
        juce::Random random (3);
        double loudest = -200.0;

        for (int b = 0; b < 2000; ++b)
        {
            for (const auto* id : { "b1_freq", "b2_freq", "lc_freq", "hc_freq" })
                rig->set (rig->indexOf (id), 20.0f * std::pow (1000.0f, random.nextFloat()));

            auto audio = noise (22050.0, 32.5 / 22050.0, -12.0f, 2, b + 1);
            rig.run (audio);
            loudest = std::max (loudest, peakDb (audio, 0, audio.getNumSamples()));
        }

        // Two bands of +18 dB on a peak of -12 is 24.
        t.check (loudest < 30.0, "random jumps at the highest Q stay bounded: " + text (loudest) + " dB");
        juce::AudioBuffer<float> quiet (2, 3 * 22050);
        quiet.clear();
        rig.run (quiet);
        t.check (peakDb (quiet, 2 * 22050, 22050) < -100.0, "and die away");
    }

    // Something that isn't a number doesn't stay.
    {
        Rig rig;
        set (rig, { "b1 gain 6", "low cut on" });
        auto bad = noise (48000.0, 0.1, -12.0f);
        bad.setSample (0, 100, std::numeric_limits<float>::quiet_NaN());
        rig.run (bad);
        auto audio = noise (48000.0, 0.1, -12.0f);
        rig.run (audio);
        t.check (std::isfinite (audio.getSample (0, 4000)) && std::isfinite (rmsDb (audio, 0, 4800)), "a NaN coming in doesn't stay");
    }
}

// How it's cut into blocks doesn't matter to the sound.
void checkBlocks (Tester& t)
{
    Rig a (48000.0, 512), b (48000.0, 1), c (48000.0, 77, 1);

    for (auto* r : { &a, &b, &c })
        for (const auto* l : { "b1 gain 5", "b2 type notch", "b3 gain -7", "low cut on", "high cut on", "high cut slope 48", "output 2" })
            r->type (l);

    const auto in = noise (48000.0, 0.5, -12.0f);
    auto x = in, y = in, z = in;
    a.run (x), b.run (y), c.run (z);
    float apart = 0.0f, mono = 0.0f;

    for (int i = 0; i < in.getNumSamples(); ++i)
    {
        apart = std::max (apart, std::abs (x.getSample (0, i) - y.getSample (0, i)));
        mono = std::max (mono, std::abs (x.getSample (0, i) - z.getSample (0, i)));
    }

    t.near (apart, 0.0, 1.0e-6, "blocks of 1 and of 512 sound the same");
    t.near (mono, 0.0, 1.0e-6, "mono sounds as the left of stereo, in blocks of 77");
}

//==============================================================================
// The mouse, as JUCE would tell it.
juce::MouseEvent mouse (juce::Component& c, juce::Point<float> at, juce::Point<float> down, int clicks = 1)
{
    const auto now = juce::Time::getCurrentTime();
    return { juce::Desktop::getInstance().getMainMouseSource(), at, juce::ModifierKeys::leftButtonModifier, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
             &c, &c, now, down, now, clicks, at != down };
}

void checkDisplay (Tester& t)
{
    Rig rig;
    set (rig, { "low cut on", "low cut freq 60", "b1 freq 150", "b1 gain 6", "b2 freq 500", "b2 gain -8", "b2 q 2", "b3 freq 2500", "b3 gain 5", "b4 freq 9k", "b4 gain -4", "high cut on", "high cut freq 14k" });
    const Impulse h (rig);
    const auto made = rig->createDisplay();
    auto& d = dynamic_cast<eq::Display&> (*made);
    d.setSize (844, 270);

    // The curve, read off the picture: the middle of the full-accent pixels in a column.
    const auto picture = d.createComponentSnapshot (d.getLocalBounds(), true, 4.0f);
    const juce::Image::BitmapData pixels (picture, juce::Image::BitmapData::readOnly);
    double worst = 0.0;
    int read = 0;

    for (int x = 40; x < 800; x += 9)
    {
        double sum = 0.0;
        int n = 0, first = -1, last = -1;

        for (int y = 0; y < pixels.height; ++y)
            if (pixels.getPixelColour (x * 4, y) == colours::accent)
                sum += y, ++n, first = first < 0 ? y : first, last = y;

        if (n == 0 || n > 40 || last - first >= n + 2) // off the bottom, or a node is in the way
            continue;

        const auto freq = (double) d.freqAt ((float) x + 0.125f);
        worst = std::max (worst, std::abs ((double) d.dbAt ((float) ((sum / n + 0.5) / 4.0)) - h.db (freq)));
        ++read;
    }

    std::printf ("  the drawn curve, read off the picture at %d places: within %.2f dB of the measured one\n", read, worst);
    t.check (read > 50, "the curve can be read off the picture (" + juce::String (read) + " places)");
    t.near (worst, 0.0, 0.25, "the curve drawn is the curve measured");

    // Dragging, the wheel and a double click.
    const auto value = [&] (const char* id) { return (double) rig->get (rig->indexOf (id)); };
    const auto from = d.nodeAt (2); // band 2
    const juce::Point<float> to { d.xOf (1000.0f), d.yOf (3.0f) };
    d.mouseDown (mouse (d, from, from));
    d.mouseDrag (mouse (d, (from + to) * 0.5f, from));
    d.mouseDrag (mouse (d, to, from));
    d.mouseUp (mouse (d, to, from));
    t.near (value ("b2_freq"), 1000.0, 2.0, "dragging a node sets its frequency");
    t.near (value ("b2_gain"), 3.0, 0.05, "and its gain");
    rig->undo();
    t.near (value ("b2_freq"), 500.0, 0.5, "undo takes the whole drag back: the frequency");
    t.near (value ("b2_gain"), -8.0, 0.01, "and the gain");

    const auto cut = d.nodeAt (0);
    const juce::Point<float> cutTo { d.xOf (200.0f), cut.y + 50.0f };
    d.mouseDown (mouse (d, cut, cut));
    d.mouseDrag (mouse (d, cutTo, cut));
    d.mouseUp (mouse (d, cutTo, cut));
    t.near (value ("lc_freq"), 200.0, 0.5, "a cut's node drags its frequency");

    const auto node = d.nodeAt (3);
    d.mouseDown (mouse (d, node, node));
    d.mouseUp (mouse (d, node, node));
    d.mouseDoubleClick (mouse (d, node, node, 2));
    t.near (value ("b3_on"), 0.0, 0.0, "a double click switches a band off");
    d.mouseDoubleClick (mouse (d, node, node, 2));
    t.near (value ("b3_on"), 1.0, 0.0, "and on");

    const auto q = value ("b3_q");
    juce::MouseWheelDetails up {};
    up.deltaY = 0.3f;
    d.mouseWheelMove (mouse (d, node, node), up);
    t.check (value ("b3_q") > q, "the wheel raises Q");
    rig.type ("b3 type notch");
    t.near (d.nodeAt (3).y, d.yOf (0.0f), 0.01, "a notch's node sits at 0 dB");

    // In its window, a click gives the arrow keys that band's gain.
    const std::unique_ptr<juce::AudioProcessorEditor> editor (rig->createEditor());
    auto& e = dynamic_cast<StockEditor&> (*editor);

    for (auto* child : e.getChildren())
        if (auto* inWindow = dynamic_cast<eq::Display*> (child))
        {
            const auto p = inWindow->nodeAt (4);
            inWindow->mouseDown (mouse (*inWindow, p, p));
            inWindow->mouseUp (mouse (*inWindow, p, p));
        }

    t.check (e.focusedParam() == rig->indexOf ("b4_gain"), "clicking a node focuses its gain");
    const auto was = value ("b4_gain");
    e.keyPressed (juce::KeyPress (juce::KeyPress::upKey));
    t.near (value ("b4_gain"), was + 1.0, 0.01, "so the up arrow raises it");
}

// What each preset does, for checking its description against: gains at some frequencies, and how
// much louder or quieter noise with equal energy in every octave comes out.
void showPresets (Tester& t)
{
    const Rig list;
    const double at[] { 30.0, 60.0, 100.0, 200.0, 300.0, 500.0, 900.0, 1500.0, 3200.0, 5000.0, 7000.0, 12000.0, 16000.0 };
    std::printf ("  %-20s", "preset, dB at");

    for (const auto f : at)
        std::printf ("%7.0f", f);

    std::printf ("   pink\n");

    for (const auto& p : list->presets())
    {
        Rig rig;
        rig->loadPreset (p.id);
        set (rig, {});
        const Impulse h (rig);
        std::printf ("  %-20s", p.name.toRawUTF8());

        for (const auto f : at)
            std::printf ("%7.1f", h.db (f));

        double power = 0.0;
        int n = 0;

        for (double f = 30.0; f < 18000.0; f *= std::pow (2.0, 1.0 / 6.0), ++n)
            power += std::pow (10.0, h.db (f) / 10.0);

        const auto pink = 10.0 * std::log10 (power / n);
        std::printf ("%7.1f\n", pink);
        t.check (pink > -6.0 && pink < 2.0, "preset " + p.name + " is about as loud as what goes in: " + text (pink) + " dB");
    }
}
} // namespace

static void showCost()
{
    Rig rig;
    set (rig, { "low cut on", "low cut slope 48", "high cut on", "high cut slope 48", "b1 gain 3", "b2 gain 3", "b3 gain 3", "b4 gain 3" });
    auto audio = noise (48000.0, 4.0, -12.0f);
    auto began = juce::Time::getMillisecondCounterHiRes();
    rig.run (audio);
    std::printf ("  %.2f%% of a core with everything on", (juce::Time::getMillisecondCounterHiRes() - began) / 40.0);

    juce::AudioBuffer<float> part (2, 512);
    began = juce::Time::getMillisecondCounterHiRes();

    for (int i = 0; i < 375; ++i)
    {
        rig->set (rig->indexOf ("b1_freq"), i % 2 == 0 ? 100.0f : 5000.0f); // keeps every section gliding
        part.clear();
        rig.run (part);
    }

    std::printf (", %.2f%% while it glides\n", (juce::Time::getMillisecondCounterHiRes() - began) / 40.0);
}

void pluginTests (Tester& t)
{
    checkBands (t);
    checkCuts (t);
    checkTransparent (t);
    checkClicks (t);
    checkBlocks (t);
    checkDisplay (t);
    showPresets (t);
    showCost();
}
} // namespace taw::stock
