#include "Dsp.h"
#include "StockEditor.h"
#include "Tester.h"

#include <algorithm>
#include <limits>

// The compressor against its theory. Levels are peak levels. Most measurements use a constant
// signal ("steady"): its level is the same at every sample, so output over input is the gain
// itself, sample by sample, with nothing to average.
namespace taw::stock
{
namespace
{
using Buffer = juce::AudioBuffer<float>;

Buffer steady (double rate, double seconds, float levelDb, int channels = 2)
{
    Buffer b (channels, (int) (rate * seconds));

    for (int c = 0; c < channels; ++c)
        juce::FloatVectorOperations::fill (b.getWritePointer (c), juce::Decibels::decibelsToGain (levelDb, -200.0f), b.getNumSamples());

    return b;
}

Buffer joined (std::initializer_list<Buffer> parts)
{
    int n = 0, at = 0;

    for (const auto& p : parts)
        n += p.getNumSamples();

    Buffer b (parts.begin()->getNumChannels(), n);

    for (const auto& p : parts)
    {
        for (int c = 0; c < b.getNumChannels(); ++c)
            b.copyFrom (c, at, p, c, 0, p.getNumSamples());

        at += p.getNumSamples();
    }

    return b;
}

// Output over input at one sample, in dB.
double gainAt (const Buffer& in, const Buffer& out, int i, int channel = 0)
{
    return 20.0 * std::log10 (std::abs ((double) out.getSample (channel, i) / (double) in.getSample (channel, i)));
}

void set (Tester& t, Rig& rig, std::initializer_list<const char*> lines)
{
    for (const auto* line : lines)
        t.check (rig.type (line), juce::String ("typing ") + line);
}

// The gain once it has settled on a steady signal.
double settled (Rig& rig, float levelDb)
{
    const auto in = steady (rig.rate, 1.5, levelDb);
    auto out = in;
    rig.run (out);
    return gainAt (in, out, in.getNumSamples() - 1);
}

// The textbook curve, written here on its own so a slip in Dsp.h can't hide: output level.
double theory (double in, double threshold, double ratio, double knee)
{
    if (2.0 * (in - threshold) < -knee)
        return in;

    if (2.0 * std::abs (in - threshold) <= knee && knee > 0.0)
        return in + (1.0 / ratio - 1.0) * std::pow (in - threshold + knee / 2.0, 2.0) / (2.0 * knee);

    return threshold + (in - threshold) / ratio;
}

void curve (Tester& t)
{
    for (const float threshold : { -40.0f, -20.0f, -6.0f })
        for (const float ratio : { 1.0f, 2.0f, 4.0f, 20.0f })
            for (const float knee : { 0.0f, 6.0f, 24.0f })
            {
                Rig rig;
                rig->set (rig->indexOf ("threshold"), threshold);
                rig->set (rig->indexOf ("ratio"), ratio);
                rig->set (rig->indexOf ("knee"), knee);
                rig.type ("attack 1ms");
                rig.type ("release 5ms");

                for (const float in : { -50.0f, -30.0f, -21.0f, -12.0f, 0.0f })
                    t.near (in + settled (rig, in), theory (in, threshold, ratio, knee), 0.02,
                            "a steady " + juce::String (in) + " dB at threshold " + juce::String (threshold) + ", " + juce::String (ratio) + ":1, knee " + juce::String (knee));
            }

    // A tone, whose level is its peaks'. It settles a little above the curve, because the reduction
    // falls slightly between one peak and the next: more so for low notes.
    for (const auto& [hz, within] : { std::pair { 1000.0, 0.1 }, { 100.0, 0.5 } })
    {
        Rig rig;
        rig.type ("knee 0");
        auto tone = sine (48000.0, hz, 2.0, -8.0f);
        rig.run (tone);
        t.near (toneDb (tone, 48000.0, hz, 48000, 48000), theory (-8.0, -20.0, 4.0, 0.0), within, juce::String (hz) + " Hz at -8 dB");
    }

    // The knee joins the straight parts without a step or a corner, and more in is never less out.
    for (const float knee : { 1.0f, 6.0f, 24.0f })
    {
        const compressor::Curve c { -30.0f, 20.0f, knee };
        const float h = 0.01f;

        for (const float at : { -30.0f - knee / 2.0f, -30.0f + knee / 2.0f })
        {
            t.near (c.reduction (at + 1.0e-3f), c.reduction (at - 1.0e-3f), 3.0e-3, "no step at the edge of a " + juce::String (knee) + " dB knee");
            const auto before = (c.reduction (at) - c.reduction (at - h)) / h, after = (c.reduction (at + h) - c.reduction (at)) / h;
            t.near (after, before, 0.03, "no corner at the edge of a " + juce::String (knee) + " dB knee");
        }

        bool rises = true;

        for (float x = -60.0f; x < 0.0f; x += 0.1f)
            rises = rises && x + 0.1f - c.reduction (x + 0.1f) > x - c.reduction (x);

        t.check (rises, "the curve always rises, knee " + juce::String (knee));
    }
}

// Attack and release are time constants: how long the reduction, in dB, takes to go 63.2% (1 - 1/e)
// of the way after the level steps from under the threshold to over it, and back.
void timing (Tester& t)
{
    const double part = 1.0 - std::exp (-1.0);

    for (const double rate : { 44100.0, 48000.0, 192000.0 })
        for (const auto& [attack, release] : { std::pair { 0.1, 5.0 }, { 10.0, 120.0 }, { 200.0, 400.0 }, { 1.0, 2000.0 } })
        {
            Rig rig (rate, 512, 1);
            set (t, rig, { "knee 0" });
            rig->set (rig->indexOf ("attack"), (float) attack);
            rig->set (rig->indexOf ("release"), (float) release);

            const auto quiet = steady (rate, 0.1, -40.0f, 1), loud = steady (rate, attack * 0.012 + 0.1, -8.0f, 1), after = steady (rate, release * 0.0015 + 0.05, -40.0f, 1);
            const auto in = joined ({ quiet, loud, after });
            auto out = in;
            rig.run (out);
            const int up = quiet.getNumSamples(), down = up + loud.getNumSamples();
            const auto who = juce::String (attack) + " / " + juce::String (release) + " ms at " + juce::String (rate);
            t.near (gainAt (in, out, up - 1), 0.0, 0.001, "nothing before the step, " + who);
            t.near (gainAt (in, out, down - 1), -9.0, 0.01, "all of it by the end, " + who);

            int a = up, r = down;

            while (a < down && -gainAt (in, out, a) < 9.0 * part)
                ++a;

            while (r < in.getNumSamples() && -gainAt (in, out, r) > 9.0 * (1.0 - part))
                ++r;

            // Within 1%, or two samples when that's longer.
            t.near ((a - up) * 1000.0 / rate, attack, std::max (attack * 0.01, 2000.0 / rate), "attack, " + who);
            t.near ((r - down) * 1000.0 / rate, release, std::max (release * 0.01, 2000.0 / rate), "release, " + who);
        }
}

void detector (Tester& t)
{
    const auto reductionOf = [&t] (double hz, const char* lowCut)
    {
        Rig rig;
        set (t, rig, { lowCut });
        auto tone = sine (48000.0, hz, 2.0, -6.0f);
        rig.run (tone);
        return -6.0 - toneDb (tone, 48000.0, hz, 48000, 48000);
    };

    const auto low = reductionOf (40.0, "detector low cut off"), lowCut = reductionOf (40.0, "detector low cut 200");
    t.check (low > 8.0, "40 Hz at -6 dB is turned down without the low cut: " + juce::String (low));
    t.near (lowCut, 0.0, 0.05, "and not with it at 200 Hz"); // -28 dB there: under the threshold
    t.near (reductionOf (4000.0, "detector low cut 200"), reductionOf (4000.0, "detector low cut off"), 0.1, "4 kHz is the same either way");

    // Its slope: 12 dB/oct Butterworth, so -3 dB at the frequency and -12.3 an octave below it.
    for (const auto& [hz, loss] : { std::pair { 200.0, 3.01 }, { 100.0, 12.3 } })
    {
        Rig rig;
        set (t, rig, { "detector low cut 200", "threshold -40", "knee 0", "release 2s", "attack 1" });
        auto tone = sine (48000.0, hz, 3.0, -6.0f);
        rig.run (tone);
        t.near (toneDb (tone, 48000.0, hz, 96000, 48000), -6.0 - (34.0 - loss) * 0.75, 0.2, "the detector's low cut at " + juce::String (hz) + " Hz");
    }

    // The sound itself isn't filtered: under the threshold it comes out as it went in.
    Rig rig;
    set (t, rig, { "detector low cut 500", "threshold 0" });
    const auto in = sine (48000.0, 40.0, 0.5, -12.0f);
    auto out = in;
    rig.run (out);
    double worst = 0.0;

    for (int i = 0; i < in.getNumSamples(); ++i)
        worst = std::max (worst, (double) std::abs (in.getSample (0, i) - out.getSample (0, i)));

    t.near (worst, 0.0, 1.0e-6, "the detector's low cut doesn't touch the sound");
}

void output (Tester& t)
{
    // -8 dB at the defaults with no knee: 9 dB of reduction.
    const double wet = juce::Decibels::decibelsToGain (-9.0);

    for (const float mix : { 0.0f, 25.0f, 50.0f, 100.0f })
    {
        Rig rig;
        set (t, rig, { "knee 0" });
        rig->set (rig->indexOf ("mix"), mix);
        t.near (settled (rig, -8.0f), juce::Decibels::gainToDecibels (1.0 + mix / 100.0 * (wet - 1.0)), 0.01, "mix " + juce::String (mix));
    }

    {
        Rig rig;
        set (t, rig, { "mix 0", "makeup 12", "threshold -50" });
        auto warm = noise (48000.0, 0.1, -3.0f); // while the mix gets there
        rig.run (warm);
        const auto in = noise (48000.0, 0.5, -3.0f);
        auto out = in;
        rig.run (out);
        bool same = true;

        for (int i = 0; i < in.getNumSamples(); ++i)
            same = same && juce::exactlyEqual (in.getSample (0, i), out.getSample (0, i));

        t.check (same, "mix 0 is the dry sound, bit for bit");
    }

    {
        Rig rig;
        set (t, rig, { "makeup 6.5" });
        t.near (settled (rig, -40.0f), 6.5, 0.01, "makeup");
        set (t, rig, { "makeup -12" });
        t.near (settled (rig, -40.0f), -12.0, 0.01, "makeup down");
    }

    // Auto makeup: half the curve's reduction at 0 dB, on top of makeup, whatever the sound.
    for (const auto& [threshold, ratio, knee] : { std::tuple { -20.0f, 4.0f, 6.0f }, { -40.0f, 2.0f, 0.0f }, { -4.0f, 10.0f, 24.0f } })
    {
        Rig rig;
        rig->set (rig->indexOf ("threshold"), threshold);
        rig->set (rig->indexOf ("ratio"), ratio);
        rig->set (rig->indexOf ("knee"), knee);
        set (t, rig, { "auto makeup on", "makeup 2", "release 20" });
        const auto expected = -0.5 * theory (0.0, threshold, ratio, knee);
        t.near (settled (rig, -55.0f), expected + 2.0, 0.01, "auto makeup at threshold " + juce::String (threshold));
        t.near (settled (rig, -3.0f), expected + 2.0 + theory (-3.0, threshold, ratio, knee) + 3.0, 0.02, "and over the threshold");
        set (t, rig, { "auto makeup off" });
        t.near (settled (rig, -55.0f), 2.0, 0.01, "auto makeup off");
    }

    // Linked: a loud left and a quiet right get one gain, so the image stays where it was.
    {
        Rig rig;
        set (t, rig, { "threshold -30", "attack 1", "release 30" });
        auto in = noise (48000.0, 1.0, -6.0f);
        in.applyGain (1, 0, in.getNumSamples(), 0.1f);
        auto out = in;
        rig.run (out);
        double worst = 0.0, most = 0.0;

        for (int i = 0; i < in.getNumSamples(); ++i)
            if (std::abs (in.getSample (0, i)) > 1.0e-3f && std::abs (in.getSample (1, i)) > 1.0e-4f)
            {
                worst = std::max (worst, std::abs (gainAt (in, out, i, 0) - gainAt (in, out, i, 1)));
                most = std::min (most, gainAt (in, out, i, 1));
            }

        t.near (worst, 0.0, 0.001, "left and right get the same gain");
        t.check (most < -10.0, "the quiet side comes down with the loud one: " + juce::String (most));
    }
}

void sidechain (Tester& t)
{
    const auto key = [] (float levelDb)
    { return joined ({ steady (48000.0, 0.5, -100.0f), sine (48000.0, 1000.0, 0.5, levelDb), steady (48000.0, 1.0, -100.0f) }); };

    // Quiet, a key for half a second, quiet. The main signal is loud throughout.
    for (const int channels : { 1, 2 })
        for (const bool monoKey : { false, true })
        {
            Rig rig (48000.0, 512, channels, true);

            if (monoKey)
            {
                auto layout = rig->getBusesLayout();
                layout.inputBuses.getReference (1) = juce::AudioChannelSet::mono();
                t.check (rig->setBusesLayout (layout), "a mono sidechain is taken");
                rig->prepareToPlay (48000.0, 512);
            }

            const auto who = juce::String (channels == 1 ? " (mono" : " (stereo") + (monoKey ? ", mono key)" : ", stereo key)");
            set (t, rig, { "sidechain external", "release 50", "knee 0" });
            const auto in = sine (48000.0, 300.0, 2.0, -3.0f, channels);
            auto out = in;
            const auto k = key (-8.0f);
            rig.run (out, &k);

            // Tone levels over tenths of a second that hold whole cycles.
            t.near (toneDb (out, 48000.0, 300.0, 19200, 4800), -3.0, 0.01, "a loud main signal doesn't trigger it" + who);
            t.near (toneDb (out, 48000.0, 300.0, 43200, 4800), -12.0, 0.1, "the key turns it down by the curve" + who);
            t.near (toneDb (out, 48000.0, 300.0, 86400, 4800), -3.0, 0.01, "and it comes back" + who);

            if (channels == 2)
                t.near (toneDb (out, 48000.0, 300.0, 43200, 4800, 1), -12.0, 0.1, "right too" + who);
        }

    // Key on the right only: still heard.
    {
        Rig rig (48000.0, 512, 2, true);
        set (t, rig, { "sidechain external", "knee 0" });
        auto k = sine (48000.0, 1000.0, 1.0, -8.0f);
        k.clear (0, 0, k.getNumSamples());
        auto out = sine (48000.0, 300.0, 1.0, -30.0f);
        rig.run (out, &k);
        t.near (toneDb (out, 48000.0, 300.0, 43200, 4800), -39.0, 0.1, "a key on one side only, over a quiet main signal");
    }

    // The low cut works on the key.
    {
        Rig rig (48000.0, 512, 2, true);
        set (t, rig, { "sidechain external", "detector low cut 200" });
        const auto k = sine (48000.0, 40.0, 1.0, -6.0f);
        auto out = sine (48000.0, 300.0, 1.0, -10.0f);
        rig.run (out, &k);
        t.near (toneDb (out, 48000.0, 300.0, 43200, 4800), -10.0, 0.05, "a 40 Hz key, cut");
    }

    // Internal with a key playing: the key is ignored.
    {
        Rig rig (48000.0, 512, 2, true);
        const auto k = sine (48000.0, 1000.0, 1.0, 0.0f);
        auto out = sine (48000.0, 300.0, 1.0, -40.0f);
        rig.run (out, &k);
        t.near (toneDb (out, 48000.0, 300.0, 43200, 4800), -40.0, 0.01, "internal doesn't hear the key");
    }

    // The host has the bus off: external hears silence, and auto makeup stays out of it.
    {
        Rig rig;
        set (t, rig, { "sidechain external", "auto makeup on", "threshold -50" });
        t.near (settled (rig, -3.0f), 0.0, 0.001, "external with no sidechain: unchanged");
        set (t, rig, { "sidechain internal", "auto makeup off", "knee 0" });
        t.near (settled (rig, -3.0f), theory (-3.0, -50.0, 4.0, 0.0) + 3.0, 0.01, "and internal again: compressed");
    }
}

void robust (Tester& t)
{
    // The same whatever the host's block size.
    const auto in = noise (48000.0, 0.5, -3.0f);
    auto a = in, b = in;

    for (auto* x : { &a, &b })
    {
        Rig rig (48000.0, x == &a ? 512 : 1);
        set (t, rig, { "detector low cut 150", "auto makeup on", "attack 0.5", "release 20" });
        rig.run (*x);
    }

    float worst = 0.0f;

    for (int i = 0; i < in.getNumSamples(); ++i)
        worst = std::max (worst, std::abs (a.getSample (0, i) - b.getSample (0, i)));

    t.near (worst, 0.0, 1.0e-6, "blocks of 1 and of 512 give the same sound");

    // Turning a knob on a steady signal moves the output in small steps, not one.
    for (const auto* line : { "makeup 24", "mix 0", "auto makeup on", "threshold -60", "ratio 20" })
    {
        Rig rig;
        set (t, rig, { "attack 0.1", "threshold -30" });
        auto before = steady (48000.0, 0.5, -12.0f), after = before;
        rig.run (before);
        set (t, rig, { line });
        rig.run (after);
        float last = before.getSample (0, before.getNumSamples() - 1), step = 0.0f, total = std::abs (after.getSample (0, after.getNumSamples() - 1) - last);

        for (int i = 0; i < after.getNumSamples(); ++i)
            step = std::max (step, std::abs (after.getSample (0, i) - std::exchange (last, after.getSample (0, i))));

        t.check (total > 0.01f && step < total * 0.02f, juce::String (line) + " doesn't click: a step of " + juce::String (step, 5) + " in " + juce::String (total, 5));
    }

    // Not-a-number from the plugin before: gone with the sound that had it.
    Rig rig;
    set (t, rig, { "detector low cut 100" });
    auto bad = steady (48000.0, 0.1, -6.0f), good = sine (48000.0, 1000.0, 0.5, -6.0f);
    bad.setSample (0, 100, std::numeric_limits<float>::quiet_NaN());
    bad.setSample (1, 200, std::numeric_limits<float>::infinity());
    rig.run (bad);
    rig.run (good);
    bool finite = true;

    for (int i = 0; i < good.getNumSamples(); ++i)
        finite = finite && std::isfinite (good.getSample (0, i));

    t.check (finite, "it recovers from a NaN");
    t.near (rig->getLatencySamples(), 0, 0, "no latency");
}

void display (Tester& t)
{
    Rig rig;
    const std::unique_ptr<juce::AudioProcessorEditor> editor (rig->createEditor());
    juce::Component* d = nullptr;

    for (auto* c : editor->getChildren())
        if (c->getTitle() == "Curve and reduction")
            d = c;

    t.check (d != nullptr, "the window has its display");

    if (d == nullptr)
        return;

    const auto mouse = [d] (juce::Point<float> from, juce::Point<float> to, bool dragged)
    {
        return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), to, juce::ModifierKeys::leftButtonModifier, juce::MouseInputSource::defaultPressure,
                                 juce::MouseInputSource::defaultOrientation, juce::MouseInputSource::defaultRotation, juce::MouseInputSource::defaultTiltX,
                                 juce::MouseInputSource::defaultTiltY, d, d, juce::Time(), from, juce::Time(), 1, dragged);
    };
    const auto drag = [&] (juce::Point<float> from, juce::Point<float> to)
    {
        d->mouseDown (mouse (from, from, false));
        d->mouseDrag (mouse (from, (from + to) * 0.5f, true));
        d->mouseDrag (mouse (from, to, true));
        d->mouseUp (mouse (from, to, true));
    };
    const int threshold = rig->indexOf ("threshold");
    const float side = (float) d->getHeight() - 32.0f, dbPerPixel = 66.0f / side; // the plots are square to this scale

    drag ({ 100.0f, 100.0f }, { 60.0f, 100.0f });
    t.near (rig->get (threshold), -20.0f - 40.0f * dbPerPixel, 0.05, "dragging left on the curve lowers the threshold");
    t.check (dynamic_cast<StockEditor&> (*editor).focusedParam() == threshold, "and the keys go to it");
    rig->undo();
    t.near (rig->get (threshold), -20.0, 0.001, "one undo for the drag");
    drag ({ 500.0f, 150.0f }, { 500.0f, 120.0f });
    t.near (rig->get (threshold), -20.0f + 30.0f * dbPerPixel, 0.05, "dragging up on the history raises it");
    rig->undo();
    d->mouseDown (mouse ({ 100.0f, 100.0f }, { 100.0f, 100.0f }, false));
    d->mouseUp (mouse ({ 100.0f, 100.0f }, { 100.0f, 100.0f }, false));
    t.check (! rig->undo(), "a click alone isn't an undo step");
}

//==============================================================================
// Rough stand-ins for what the presets are for, peaking near -6 dB: to see each does its job.
Buffer hits (double everySeconds, double hz, double decaySeconds, float noisy)
{
    auto b = noise (48000.0, 4.0, 0.0f);

    for (int i = 0; i < b.getNumSamples(); ++i)
    {
        const double at = std::fmod (i / 48000.0, everySeconds);
        const auto body = std::sin (juce::MathConstants<double>::twoPi * hz * at) * std::exp (-at / decaySeconds);

        for (int c = 0; c < 2; ++c)
            b.setSample (c, i, (float) (0.5 * (body * (1.0 - noisy) + b.getSample (c, i) * noisy * std::exp (-at / (decaySeconds * 0.5)))));
    }

    return b;
}

// Notes or words of 0.4 s, loud (-6) and soft (-18) by turns.
Buffer phrases (double hz)
{
    auto b = sine (48000.0, hz, 4.0, -6.0f);

    for (int i = 0; i < b.getNumSamples(); ++i)
    {
        const double at = std::fmod (i / 48000.0, 0.5);
        const bool soft = (i / 24000) % 2 == 1;
        const auto shape = std::min ({ 1.0, at / 0.01, std::max (0.0, (0.45 - at) / 0.05) });
        b.applyGain (i, 1, (float) (shape * (soft ? 0.25 : 1.0)));
    }

    return b;
}

void presets (Tester& t)
{
    const auto kick = hits (0.5, 55.0, 0.15, 0.02f), drums = hits (0.25, 180.0, 0.08, 0.4f), voice = phrases (300.0), bass = phrases (70.0);

    struct Use { const char* id; const Buffer* sound; const Buffer* key; double least, most; }; // the range the deepest reduction should be in
    const Use uses[] {
        { "vocal-smooth", &voice, nullptr, 6.0, 10.0 },
        { "vocal-catch-peaks", &voice, nullptr, 3.0, 7.0 },
        { "spoken-word", &voice, nullptr, 9.0, 14.0 },
        { "drum-bus-punch", &drums, nullptr, 2.0, 9.0 },
        { "parallel-drums", &drums, nullptr, 25.0, 36.0 },
        { "kick-click", &kick, nullptr, 5.0, 12.0 },
        { "bass-steady", &bass, nullptr, 8.0, 13.0 },
        { "acoustic-guitar", &voice, nullptr, 6.0, 10.0 },
        { "mix-glue", &drums, nullptr, 0.5, 4.0 },
        { "slow-leveller", &voice, nullptr, 5.0, 10.0 },
        { "sidechain-duck", &bass, &kick, 12.0, 21.0 },
        { "voice-over-duck", &drums, &voice, 9.0, 14.0 },
    };

    for (const auto& u : uses)
    {
        Rig rig (48000.0, 512, 2, u.key != nullptr);
        t.check (rig->loadPreset (u.id), juce::String ("there is a preset ") + u.id);
        const auto value = [&] (const char* id) { return (double) rig->get (rig->indexOf (id)); };
        auto out = *u.sound;
        rig.run (out, u.key);
        double deepest = 0.0, least = 1000.0, front = 0.0; // front: in the first 2 ms of a hit, where they come each quarter second

        // Two seconds in; the gain with makeup and mix taken back off.
        for (int i = 96000; i < out.getNumSamples(); ++i)
            if (std::abs (u.sound->getSample (0, i)) > 1.0e-3f)
            {
                const auto gain = juce::Decibels::decibelsToGain (gainAt (*u.sound, out, i), -200.0);
                const auto wet = 1.0 + (gain - 1.0) / (value ("mix") * 0.01);
                const auto down = value ("makeup") - 20.0 * std::log10 (std::max (1.0e-6, wet));
                deepest = std::max (deepest, down);
                least = std::min (least, down);

                if (i % 12000 < 96)
                    front = std::max (front, down);
            }

        const auto change = rmsDb (out, 96000, 96000) - rmsDb (*u.sound, 96000, 96000);
        std::printf ("  %-18s %4.1f to %4.1f dB of reduction, level %+.1f dB, peak %.1f dB\n", u.id, least, deepest, change, peakDb (out, 96000, 96000));
        t.check (deepest >= u.least && deepest <= u.most, juce::String (u.id) + " turns down by " + juce::String (deepest, 1) + " dB");
        t.check (peakDb (out, 96000, 96000) < 0.0, juce::String (u.id) + " stays under 0 dB");

        if (const juce::String id (u.id); id == "drum-bus-punch" || id == "kick-click")
            t.check (front < deepest * 0.45, id + " lets the front of a hit through: " + juce::String (front, 1) + " dB there, " + juce::String (deepest, 1) + " after");
        else if (id == "slow-leveller")
            t.check (deepest - least < 4.0, id + " doesn't follow single notes: it moves by " + juce::String (deepest - least, 1) + " dB");

        if (u.key == nullptr)
            t.check (std::abs (change) < 3.0, juce::String (u.id) + " is about as loud as it was: " + juce::String (change, 1) + " dB");
        else
        {
            Rig alone;
            alone->loadPreset (u.id);
            auto same = *u.sound;
            alone.run (same);
            t.near (rmsDb (same, 96000, 96000), rmsDb (*u.sound, 96000, 96000), 0.001, juce::String (u.id) + " does nothing without a key");
        }
    }
}

// Not a pass or a fail: what a steady low tone picks up as the reduction moves between its peaks.
void distortion()
{
    for (const double hz : { 50.0, 1000.0 })
    {
        Rig rig;
        auto tone = sine (48000.0, hz, 2.0, -8.0f);
        rig.run (tone);
        double sum = 0.0;

        for (int h = 2; h <= 9; ++h)
            sum += std::pow (10.0, toneDb (tone, 48000.0, hz * h, 48000, 48000) / 10.0);

        std::printf ("  distortion at %.0f Hz, defaults, 9 dB down: %.2f%%\n", hz, 100.0 * std::sqrt (sum / std::pow (10.0, toneDb (tone, 48000.0, hz, 48000, 48000) / 10.0)));
    }
}
} // namespace

void pluginTests (Tester& t)
{
    curve (t);
    timing (t);
    detector (t);
    output (t);
    sidechain (t);
    robust (t);
    display (t);
    presets (t);
    distortion();
}
} // namespace taw::stock
