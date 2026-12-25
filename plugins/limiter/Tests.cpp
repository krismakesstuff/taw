#include "Display.h"
#include "Dsp.h"
#include "Tester.h"

#include <functional>
#include <thread>

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();

namespace taw::stock
{
void pluginTests (Tester&);

namespace
{
using Audio = juce::AudioBuffer<float>;

double kaiserSinc (double x, double half, double beta)
{
    const auto bessel = [] (double v)
    {
        double sum = 1.0, term = 1.0;

        for (int i = 1; i < 50; ++i)
            term *= (v * 0.5 / i) * (v * 0.5 / i), sum += term;

        return sum;
    };

    if (std::abs (x) >= half)
        return 0.0;

    const double pi = juce::MathConstants<double>::pi;
    return (std::abs (x) < 1.0e-9 ? 1.0 : std::sin (pi * x) / (pi * x)) * bessel (beta * std::sqrt (1.0 - x * x / (half * half))) / bessel (beta);
}

// The peak between the samples, on a finer grid and with a longer filter than the plugin's own:
// 16x, 128 taps.
double truePeakDb (const Audio& b)
{
    constexpr int times = 16, half = 64;
    static const auto kernel = []
    {
        std::vector<std::vector<float>> k;

        for (int p = 0; p < times; ++p)
        {
            k.emplace_back();

            for (int i = 0; i < 2 * half; ++i)
                k.back().push_back ((float) kaiserSinc (i - (half - 1) - (double) p / times, half, 8.0));
        }

        return k;
    }();

    float top = 0.0f;

    for (int c = 0; c < b.getNumChannels(); ++c)
        for (int n = 0; n + 2 * half <= b.getNumSamples(); ++n)
            for (const auto& k : kernel)
            {
                float sum = 0.0f;

                for (int i = 0; i < 2 * half; ++i)
                    sum += k[(size_t) i] * b.getSample (c, n + i);

                top = std::max (top, std::abs (sum));
            }

    return juce::Decibels::gainToDecibels ((double) top, -200.0);
}

// Noise with nothing above hz.
Audio noiseUpTo (double rate, double hz, double seconds, float gainDb, int channels)
{
    constexpr int half = 150;
    const auto white = noise (rate, seconds + 2.0 * half / rate, gainDb, channels, 7);
    Audio out (channels, (int) (seconds * rate));
    const double f = 2.0 * hz / rate;
    std::vector<float> k;

    for (int i = -half; i <= half; ++i)
        k.push_back ((float) (f * kaiserSinc (i * f, half * f, 6.0)));

    for (int c = 0; c < channels; ++c)
        for (int n = 0; n < out.getNumSamples(); ++n)
        {
            float sum = 0.0f;

            for (int i = 0; i <= 2 * half; ++i)
                sum += k[(size_t) i] * white.getSample (c, n + i);

            out.setSample (c, n, sum);
        }

    return out;
}

Audio make (double rate, double seconds, int channels, const std::function<float (int, int)>& f)
{
    Audio b (channels, (int) (seconds * rate));

    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < b.getNumSamples(); ++i)
            b.setSample (c, i, f (c, i));

    return b;
}

std::vector<std::pair<juce::String, Audio>> nasty (double rate, int channels)
{
    const double s = 0.06;
    const int burst = (int) (rate * 0.013);
    std::vector<std::pair<juce::String, Audio>> all;
    all.push_back ({ "a sine", sine (rate, 997.0, s, 0.0f, channels) });
    all.push_back ({ "a low sine", sine (rate, 41.0, s, 0.0f, channels) });
    all.push_back ({ "noise", noise (rate, s, 0.0f, channels) });
    all.push_back ({ "impulses", make (rate, s, channels, [] (int c, int i) { return i % 401 == 57 + 100 * c ? (i % 2 == 0 ? 1.0f : -1.0f) : 0.0f; }) });
    all.push_back ({ "a square wave", make (rate, s, channels, [] (int, int i) { return (i / 50) % 2 == 0 ? 1.0f : -1.0f; }) });
    auto bursts = noise (rate, s, 0.0f, channels, 3);

    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < bursts.getNumSamples(); ++i)
            bursts.setSample (c, i, (i / burst + c) % 2 == 0 ? 0.0f : bursts.getSample (c, i) > 0.0f ? 1.0f : -1.0f);

    all.push_back ({ "full-scale bursts", std::move (bursts) });
    return all;
}

bool same (const Audio& a, int aFrom, const Audio& b, int bFrom, int length)
{
    for (int c = 0; c < a.getNumChannels(); ++c)
        for (int i = 0; i < length; ++i)
            if (! juce::exactlyEqual (a.getSample (c, aFrom + i), b.getSample (c, bFrom + i)))
                return false;

    return true;
}

const juce::StringArray lookaheadText { "1 ms", "2 ms", "5 ms", "10 ms" };

//==============================================================================
void ceilingHolds (Tester& t)
{
    for (const double rate : { 22050.0, 44100.0, 48000.0, 96000.0, 192000.0 })
        for (const int channels : { 1, 2 })
        {
            const auto signals = nasty (rate, channels);

            for (const auto& ahead : lookaheadText)
                for (const char* link : { "0", "50", "100" })
                    for (const char* tp : { "off", "on" })
                    {
                        const Rig rig (rate, 160, channels);
                        rig->run ("gain 12"), rig->run ("ceiling -3"), rig->run ("release 1");
                        rig->run ("lookahead " + ahead), rig->run ("link " + juce::String (link)), rig->run ("true peak " + juce::String (tp));
                        const auto most = juce::Decibels::decibelsToGain (-3.0f);

                        for (const auto& [name, signal] : signals)
                        {
                            auto audio = signal;
                            rig->reset();
                            const_cast<Rig&> (rig).run (audio);
                            const auto got = audio.getMagnitude (0, audio.getNumSamples());
                            t.check (got <= most, name + " at " + juce::String (rate) + ", " + juce::String (channels) + " ch, lookahead " + ahead + ", link " + link
                                                      + ", true peak " + tp + ": peak " + juce::String (juce::Decibels::gainToDecibels (got), 4) + " dB, ceiling -3");
                            // And it isn't held by simply being quiet. (With true peak on, random full-scale samples have tops between them 5 dB and more higher.)
                            t.check (got > most * (juce::String (tp) == "on" ? 0.35f : 0.9f), name + ": it comes up to the ceiling, " + juce::String (juce::Decibels::gainToDecibels (got), 2));
                        }
                    }
        }

    // By the gain, not by the clamp behind it: what that takes off is rounding.
    float clipped = -1.0f;

    for (int ahead = 0; ahead < 4; ++ahead)
        for (const bool tp : { false, true })
        {
            limiter::Limiter l;
            l.prepare (48000.0, 2);
            limiter::Limiter::Settings s;
            s.gain = 8.0f, s.ceiling = 0.5f, s.link = 0.3f, s.releaseMs = 1.0f, s.setup = { ahead, tp };
            limiter::Limiter::Meter m;

            for (const auto& [name, signal] : nasty (48000.0, 2))
            {
                auto audio = signal;
                l.process (audio.getArrayOfWritePointers(), 0, audio.getNumSamples(), s, m);
            }

            clipped = std::max (clipped, l.clipped());
        }

    std::printf ("  the final clamp took off at most %.2g of a ceiling of 0.5\n", (double) std::max (0.0f, clipped));
    t.check (clipped < 1.0e-6f, "the gain alone holds the ceiling (the clamp took off " + juce::String (clipped, 8) + ")");
}

void ceilingHoldsWhileMoving (Tester& t)
{
    Rig rig (48000.0, 64);
    juce::Random random (4);
    rig.type ("gain 18");
    float recent = 0.0f;
    int since = 0; // blocks since the ceiling was last anywhere else
    double now = -1.0;
    bool ok = true;

    for (int i = 0; i < 4000; ++i)
    {
        // The ceiling glides over 20 ms and is as late as the audio: 32 ms at most, 24 blocks.
        if (i % 40 == 0)
        {
            const double next = -(double) random.nextInt (24);
            recent = (float) juce::jmax (now, next);
            now = next, since = 0;
            rig->run ("ceiling " + juce::String (next));
        }

        if (i % 7 == 0)
            rig->run ("link " + juce::String (random.nextInt (101)));
        if (i % 11 == 0)
            rig->run ("gain " + juce::String (random.nextInt (24)));
        if (i % 13 == 0)
            rig->run ("release " + juce::String (1 + random.nextInt (500)));
        if (i % 57 == 0)
            rig->run ("lookahead " + lookaheadText[random.nextInt (4)]);
        if (i % 91 == 0)
            rig->run ("true peak " + juce::String (random.nextBool() ? "on" : "off"));

        auto audio = noise (48000.0, 64.0 / 48000.0, 0.0f, 2, i + 1);
        rig.run (audio);
        const auto limit = ++since > 25 ? (float) now : recent;
        ok = ok && audio.getMagnitude (0, audio.getNumSamples()) <= juce::Decibels::decibelsToGain (limit) * 1.000001f;
    }

    t.check (ok, "the ceiling holds while every control moves, lookahead and true peak too");
}

void truePeak (Tester& t)
{
    double worst = -100.0;
    juce::String worstAt;

    for (const double rate : { 44100.0, 48000.0, 96000.0 })
    {
        const double pi = juce::MathConstants<double>::pi;
        std::vector<std::pair<juce::String, Audio>> signals;
        // Every sample 3 dB under the wave's real top.
        const auto quarter = [pi] (int, int i) { return (float) std::sin (pi * 0.5 * i + pi * 0.25); };
        signals.push_back ({ "a sine at a quarter of the rate", make (rate, 0.1, 1, quarter) });
        signals.push_back ({ "bursts of it", make (rate, 0.1, 1, [&] (int c, int i) { return (i / 400) % 2 == 0 ? 0.0f : quarter (c, i); }) });
        signals.push_back ({ "19 kHz", sine (rate, 19000.0, 0.1, 0.0f, 1) });
        signals.push_back ({ "noise to 20 kHz", noiseUpTo (rate, 20000.0, 0.3, 3.0f, 1) });
        auto bursts = signals.back().second;

        for (int i = 0; i < bursts.getNumSamples(); ++i)
            if ((i / 300) % 3 != 0)
                bursts.setSample (0, i, bursts.getSample (0, i) * 0.05f);

        signals.push_back ({ "bursts of noise to 20 kHz", std::move (bursts) });

        for (const auto& [name, signal] : signals)
            for (const auto& ahead : { "1 ms", "5 ms" })
                for (const char* release : { "1", "100" })
                {
                    Rig rig (rate, 256, 1);
                    rig.type ("gain 12"), rig.type ("ceiling -1"), rig.type ("release " + juce::String (release)), rig.type ("lookahead " + juce::String (ahead));
                    auto audio = signal;
                    rig.run (audio);
                    const auto over = truePeakDb (audio) + 1.0;

                    if (over > worst)
                        worst = over, worstAt = name + " at " + juce::String (rate) + ", lookahead " + ahead + ", release " + release + " ms";

                    t.check (over <= 0.15, "true peak: " + name + " at " + juce::String (rate) + ", lookahead " + ahead + ": over by " + juce::String (over, 3) + " dB");
                }
    }

    std::printf ("  true peaks are over the ceiling by at most %.3f dB (%s)\n", worst, worstAt.toRawUTF8());

    // Up to the very edge of the band, where no two filters agree on what's between the samples.
    {
        Rig rig (48000.0, 256, 1);
        rig.type ("gain 12");
        auto audio = noise (48000.0, 0.4, 0.0f, 1);
        rig.run (audio);
        const auto over = truePeakDb (audio) + 1.0;
        std::printf ("  white noise (to 24 kHz at 48 kHz): %.3f dB\n", over);
        t.check (over <= 0.2, "true peak: white noise over by " + juce::String (over, 3) + " dB");
    }

    // Off: the samples are held, what's between them isn't.
    {
        Rig rig (48000.0, 256, 1);
        rig.type ("true peak off"), rig.type ("gain 12");
        auto audio = make (48000.0, 0.2, 1, [] (int, int i) { return (float) std::sin (juce::MathConstants<double>::halfPi * (i + 0.5)); });
        rig.run (audio);
        t.near (peakDb (audio, 2000, 7000), -1.0, 0.001, "true peak off: the samples are at the ceiling");
        t.near (truePeakDb (audio), 2.01, 0.15, "true peak off: the wave between them is 3 dB over");
    }
}

void latency (Tester& t)
{
    for (const double rate : { 22050.0, 44100.0, 48000.0, 96000.0, 192000.0 })
        for (const auto& ahead : lookaheadText)
            for (const char* tp : { "off", "on" })
            {
                Rig rig (rate, 100);
                rig.type ("lookahead " + ahead), rig.type ("true peak " + juce::String (tp));
                const auto want = (int) std::lround (ahead.getDoubleValue() * 0.001 * rate) + (juce::String (tp) == "on" ? 54 : 0);
                const auto who = "at " + juce::String (rate) + ", lookahead " + ahead + ", true peak " + tp;
                t.near (rig->getLatencySamples(), want, 0.0, "the latency " + who);
                const auto in = noise (rate, 0.1, -12.0f);
                t.check (same (rig.runAligned (in), 0, in, 0, in.getNumSamples()), "below the ceiling the audio is only delayed, bit for bit, by what's reported, " + who);
            }

    // Changed while it runs: reported at once, silent about nothing, and right again once it's over.
    {
        Rig rig (48000.0, 64);
        int seed = 1;

        for (const auto* line : { "lookahead 10", "true peak off", "lookahead 1 ms", "lookahead 5", "true peak on", "lookahead 2" })
        {
            auto first = noise (48000.0, 0.05, -12.0f, 2, ++seed);
            rig.run (first);
            const auto before = rig->getLatencySamples();
            rig.type (line);
            t.check (rig->getLatencySamples() != before, juce::String (line) + " changes what's reported at once");
            const auto in = noise (48000.0, 0.2, -12.0f, 2, ++seed);
            auto out = in;
            rig.run (out);
            const int late = rig->getLatencySamples(), settled = 64 + late + 480; // it fills, and fades over 10 ms
            t.check (same (out, settled + late, in, settled, in.getNumSamples() - settled - late), juce::String (line) + " while it runs: then a pure delay of what's reported");
            t.check (rmsDb (out, 0, 1500) > -20.0, juce::String (line) + " while it runs leaves no hole");
        }
    }

    // A state loaded before the plugin is prepared, as when a session opens or renders offline.
    {
        Rig from;
        from.type ("lookahead 10"), from.type ("true peak off");
        juce::MemoryBlock state;
        from->getStateInformation (state);
        const std::unique_ptr<juce::AudioProcessor> p (createPluginFilter());
        p->setStateInformation (state.getData(), (int) state.getSize());
        p->setRateAndBufferSizeDetails (96000.0, 32);
        p->prepareToPlay (96000.0, 32);
        t.near (p->getLatencySamples(), 960, 0.0, "a state loaded before prepare: its latency");
    }

    // Changed from another thread: what's reported and what's done still agree, before and after
    // the message thread has got to it.
    {
        Rig rig;
        const auto before = rig->getLatencySamples();
        std::thread ([&] { rig->getParameters()[rig->indexOf ("lookahead")]->setValueNotifyingHost (1.0f); }).join();
        t.near (rig->getLatencySamples(), before, 0.0, "from another thread, nothing is reported there");
        const auto in = noise (48000.0, 0.1, -12.0f);
        t.check (same (rig.runAligned (in), 0, in, 0, in.getNumSamples()), "nor done");
        juce::Timer::callAfterDelay (400, [] { juce::MessageManager::getInstance()->stopDispatchLoop(); });
        juce::MessageManager::getInstance()->runDispatchLoop();
        t.near (rig->getLatencySamples(), 534, 0.0, "the message thread reports it soon after");
        rig->reset();
        t.check (same (rig.runAligned (in), 0, in, 0, in.getNumSamples()), "and then it's done");
    }

    // Bypassed by the host.
    {
        Rig rig;
        rig.type ("gain 20");
        const auto in = noise (48000.0, 0.01, -3.0f);
        auto out = in;
        juce::MidiBuffer midi;
        rig->processBlockBypassed (out, midi);
        const int late = rig->getLatencySamples();
        t.check (same (out, late, in, 0, in.getNumSamples() - late), "bypassed, it's the same delay and nothing else");
    }
}

void gains (Tester& t)
{
    // Under the ceiling the input gain is just that.
    {
        Rig rig;
        rig.type ("gain 6"), rig.type ("ceiling 0");
        const auto out = rig.runAligned (sine (48000.0, 1000.0, 0.5, -20.0f));
        t.near (toneDb (out, 48000.0, 1000.0, 4800, 14400), -14.0, 0.01, "6 dB of input gain on -20");
    }

    for (const char* ceiling : { "-24", "-6", "0" })
    {
        Rig rig;
        rig.type ("gain 12"), rig.type ("ceiling " + juce::String (ceiling));
        const auto out = rig.runAligned (sine (48000.0, 1000.0, 0.5, 0.0f));
        t.near (peakDb (out, 4800, 14400), juce::String (ceiling).getDoubleValue(), 0.03, "a loud sine sits at the ceiling, " + juce::String (ceiling));
    }

    // A steady wave gets a steady gain, so it stays clean.
    {
        Rig rig;
        rig.type ("gain 6"), rig.type ("ceiling 0"), rig.type ("lookahead 10"), rig.type ("release 1000");
        const auto out = rig.runAligned (sine (48000.0, 100.0, 1.5, 0.0f));
        const auto third = toneDb (out, 48000.0, 300.0, 24000, 24000) - toneDb (out, 48000.0, 100.0, 24000, 24000);
        std::printf ("  100 Hz limited by 6 dB, 10 ms and 1 s: third harmonic %.1f dB\n", third);
        t.check (third < -60.0, "a 100 Hz sine limited by 6 dB stays clean: third harmonic " + juce::String (third, 1) + " dB");
    }

    // The gain is down before the peak and never jumps: over 5 ms, no step bigger than twice the average.
    {
        Rig rig (48000.0, 512, 1);
        rig.type ("true peak off"), rig.type ("ceiling -20"), rig.type ("lookahead 5");
        const auto in = make (48000.0, 0.2, 1, [] (int, int i) { return i < 4800 ? 0.05f : 1.0f; });
        const auto out = rig.runAligned (in);
        float step = 0.0f;

        for (int i = 1; i < 4800; ++i)
            step = std::max (step, std::abs (out.getSample (0, i) - out.getSample (0, i - 1)) / 0.05f);

        t.near (out.getSample (0, 4800 - 260) / 0.05f, 1.0, 1.0e-6, "the gain isn't down earlier than the lookahead");
        t.near (out.getSample (0, 4799) / 0.05f, 0.1, 0.01, "it's down when the peak arrives");
        t.check (step < 2.2f * 0.9f / 240.0f, "it comes down smoothly: biggest step " + juce::String (step, 5));
    }
}

void release (Tester& t)
{
    for (const double ms : { 1.0, 20.0, 100.0, 1000.0 })
        for (const double rate : { 44100.0, 96000.0 })
        {
            Rig rig (rate, 128, 1);
            rig.type ("true peak off"), rig.type ("lookahead 1 ms"), rig.type ("ceiling -12"), rig.type ("release " + juce::String (ms));
            const int end = (int) (rate * 0.05);
            const auto out = rig.runAligned (make (rate, 0.1 + ms * 0.004, 1, [&] (int, int i) { return i < end ? 1.0f : 0.1f; }));
            const auto low = juce::Decibels::decibelsToGain (-12.0), want = low + (1.0 - low) * (1.0 - std::exp (-1.0));
            int at = end;

            while (at < out.getNumSamples() - 1 && out.getSample (0, at) / 0.1f < want)
                ++at;

            // The averaging filter holds it back by about half the lookahead.
            t.near ((at - end) * 1000.0 / rate, ms + 0.5, 0.3 + ms * 0.01, "release " + juce::String (ms) + " ms at " + juce::String (rate) + ": 63% of the way back after");
        }
}

void link (Tester& t)
{
    // Left 12 dB over the ceiling, right well under it.
    const auto in = make (48000.0, 0.5, 2, [] (int c, int i) { return (c == 0 ? 1.0f : 0.1f) * (float) std::sin (juce::MathConstants<double>::twoPi * 1000.0 * i / 48000.0); });

    for (const double amount : { 0.0, 25.0, 50.0, 100.0 })
    {
        Rig rig;
        rig.type ("ceiling -12"), rig.type ("release 1000"), rig.type ("link " + juce::String (amount));
        const auto out = rig.runAligned (in);
        const auto who = "link " + juce::String (amount) + "%: ";
        t.near (toneDb (out, 48000.0, 1000.0, 9600, 9600, 0), -12.0, 0.05, who + "the loud side is at the ceiling");
        t.near (toneDb (out, 48000.0, 1000.0, 9600, 9600, 1), -20.0 - 12.0 * amount * 0.01, 0.05, who + "the quiet side goes down by its share");
    }
}

void odds (Tester& t)
{
    Rig rig;
    auto audio = noise (48000.0, 0.1, 0.0f);
    audio.setSample (0, 100, std::numeric_limits<float>::quiet_NaN());
    audio.setSample (1, 200, std::numeric_limits<float>::infinity());
    audio.setSample (0, 300, 1.0e30f);
    rig.run (audio);
    t.check (std::isfinite (audio.getMagnitude (0, audio.getNumSamples())) && peakDb (audio, 0, audio.getNumSamples()) <= -0.9999, "broken samples coming in don't get out");
    auto after = noise (48000.0, 1.5, -12.0f);
    rig.run (after);
    t.check (rmsDb (after, 60000, 9600) > -20.0, "nor does it stay down after them");

    t.check (rig->run ("reset max").ok && rig->run ("RESET MAX").ok, "reset max can be typed");
    rig.type ("gain 5");
    t.check (rig->run ("reset gain").ok && std::abs (rig->get (0)) < 0.001f, "reset gain is still the gain's");

    t.check (rig->run ("lookahead 1").ok && rig->getLatencySamples() == 48 + 54, "lookahead 1 is 1 ms, not 10");
    t.check (rig->run ("lookahead 10").ok && rig->getLatencySamples() == 480 + 54, "lookahead 10 is 10 ms");

    for (const char* id : { "lookahead", "true_peak" })
        t.check (! rig->getParameters()[rig->indexOf (id)]->isAutomatable(), juce::String (id) + " can't be automated");
}

// A kick, a bass and noise: something with peaks, at about the level of an unmastered mix.
Audio programme()
{
    juce::Random random (9);
    return make (48000.0, 3.0, 2, [&] (int c, int i)
                 {
                     const double s = i / 48000.0, beat = std::fmod (s, 0.5), pi2 = juce::MathConstants<double>::twoPi;
                     const double kick = 0.65 * std::exp (-beat * 18.0) * std::sin (pi2 * (50.0 * beat + 6.0 * (1.0 - std::exp (-beat * 40.0))));
                     const double snare = 0.5 * std::exp (-std::fmod (s + 0.25, 0.5) * 25.0) * (random.nextDouble() * 2.0 - 1.0);
                     return (float) (kick + snare + 0.12 * std::sin (pi2 * 82.0 * s) + 0.05 * std::sin (pi2 * (c == 0 ? 440.0 : 554.0) * s));
                 });
}

void presets (Tester& t)
{
    const auto in = programme();
    std::printf ("  presets on a test mix peaking at %.1f dB, crest %.1f:\n", peakDb (in, 0, in.getNumSamples()), peakDb (in, 0, in.getNumSamples()) - rmsDb (in, 0, in.getNumSamples()));
    const Rig list;

    for (const auto& p : list->presets())
    {
        Rig rig;
        rig->loadPreset (p.id);
        const auto out = rig.runAligned (in);
        const auto peak = peakDb (out, 0, out.getNumSamples()), louder = rmsDb (out, 0, out.getNumSamples()) - rmsDb (in, 0, in.getNumSamples());
        std::printf ("    %-20s peak %6.2f  true peak %6.2f  rms %+5.1f  crest %4.1f  latency %d\n", p.name.toRawUTF8(), peak, truePeakDb (out), louder, peak - rmsDb (out, 0, out.getNumSamples()), rig->getLatencySamples());
        // How much it bends a low note, 6 dB over its ceiling.
        const auto level = rig->get (rig->indexOf ("ceiling")) - rig->get (rig->indexOf ("gain")) + 6.0f;
        rig->reset();
        const auto note = rig.runAligned (sine (48000.0, 50.0, 1.5, level));
        const auto third = toneDb (note, 48000.0, 150.0, 24000, 24000) - toneDb (note, 48000.0, 50.0, 24000, 24000);
        std::printf ("    %-20s third harmonic of 50 Hz %.0f dB\n", "", third);

        if (p.id == "steady-bass")
            t.check (third < -60.0, "preset Steady Bass leaves low notes clean: " + juce::String (third, 1));
        if (p.id == "flattened")
            t.check (third > -30.0, "preset Flattened distorts low notes: " + juce::String (third, 1));

        t.check (peak <= rig->get (rig->indexOf ("ceiling")) + 1.0e-4, "preset " + p.name + " keeps its ceiling");
    }
}
void display (Tester& t)
{
    Rig rig;
    const auto shown = rig->createDisplay();
    shown->setSize (844, rig->displayHeight());
    rig.type ("gain 8");
    auto audio = programme();
    rig.run (audio);

    const auto at = [] (double db) { return juce::Point<float> (300.0f, 6.0f + (float) ((12.0 - db) / 48.0 * 208.0)); };
    const auto event = [&] (juce::Point<float> to, juce::Point<float> from)
    {
        const auto now = juce::Time::getCurrentTime();
        return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), to, juce::ModifierKeys::leftButtonModifier, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                 shown.get(), shown.get(), now, from, now, 1, to != from);
    };
    const int ceiling = rig->indexOf ("ceiling");

    shown->mouseDown (event (at (-1.0), at (-1.0)));
    shown->mouseDrag (event (at (-5.0), at (-1.0)));
    shown->mouseDrag (event (at (-9.0), at (-1.0)));
    shown->mouseUp (event (at (-9.0), at (-1.0)));
    t.near (rig->get (ceiling), -9.0, 0.02, "dragging the ceiling's line");
    rig.type ("undo");
    t.near (rig->get (ceiling), -1.0, 0.001, "one undo for the drag");
    shown->mouseDown (event (at (-20.0), at (-20.0)));
    shown->mouseDrag (event (at (-10.0), at (-20.0)));
    shown->mouseUp (event (at (-10.0), at (-20.0)));
    t.near (rig->get (ceiling), -1.0, 0.001, "dragging elsewhere does nothing");

    const auto picture = [&] { return shown->createComponentSnapshot (shown->getLocalBounds(), true, 1.0f); };
    const auto number = [&] (const juce::Image& i) // the lit pixels of the max reduction
    {
        int n = 0;

        for (int y = 12; y < 70; ++y)
            for (int x = 722; x < 838; ++x)
                n += i.getPixelAt (x, y).getRed() > 150 && i.getPixelAt (x, y).getBlue() < 130 ? 1 : 0;

        return n;
    };
    const auto before = number (picture());
    shown->mouseDown (event ({ 780.0f, 40.0f }, { 780.0f, 40.0f }));
    shown->mouseUp (event ({ 780.0f, 40.0f }, { 780.0f, 40.0f }));
    t.check (before > 0 && number (picture()) != before, "a click resets the max reduction");
}
} // namespace

void pluginTests (Tester& t)
{
    ceilingHolds (t);
    ceilingHoldsWhileMoving (t);
    truePeak (t);
    latency (t);
    gains (t);
    release (t);
    link (t);
    odds (t);
    display (t);
    presets (t);
}
} // namespace taw::stock
