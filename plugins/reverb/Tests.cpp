#include "Dsp.h"
#include "Tester.h"

#include <numeric>

namespace taw::stock
{
namespace
{
using Buffer = juce::AudioBuffer<float>;
constexpr double rate = 48000.0;

// The reverb alone (100% wet, unmodulated, cuts out of the way), with these lines typed after.
void wetOnly (Rig& rig, const juce::StringArray& lines)
{
    for (const auto* line : { "mix 100", "predelay 0", "mod 0", "low cut 10", "high cut 20k", "low damping 1", "high damping 1" })
        rig.type (line);

    for (const auto& line : lines)
        rig.type (line);
}

Buffer impulse (double seconds, float left = 1.0f, float right = 1.0f, double at = rate)
{
    Buffer b (2, (int) (seconds * at));
    b.clear();
    b.setSample (0, 0, left);
    b.setSample (1, 0, right);
    return b;
}

Buffer response (const juce::StringArray& lines, double seconds, float left = 1.0f, float right = 1.0f)
{
    Rig rig (rate);
    wetOnly (rig, lines);
    auto b = impulse (seconds, left, right);
    rig.run (b);
    return b;
}

// Band-passes one after the other: two, an octave or so wide, or with sharp six, narrower and much steeper
// (a slowly dying neighbour would be all that's left otherwise). Both channels' power, added.
std::vector<double> bandPower (const Buffer& b, double hz, double at = rate, bool sharp = false)
{
    std::vector<double> power ((size_t) b.getNumSamples(), 0.0);
    const double w = juce::MathConstants<double>::twoPi * hz / at, alpha = std::sin (w) / (sharp ? 4.0 : 2.0), a0 = 1.0 + alpha;

    for (int c = 0; c < b.getNumChannels(); ++c)
    {
        std::vector<std::array<double, 4>> s (sharp ? 6 : 2);

        for (int i = 0; i < b.getNumSamples(); ++i)
        {
            double x = b.getSample (c, i);

            for (auto& z : s)
            {
                const double y = (alpha * (x - z[1]) + 2.0 * std::cos (w) * z[2] - (1.0 - alpha) * z[3]) / a0;
                z = { x, z[0], y, z[2] };
                x = y;
            }

            power[(size_t) i] += x * x;
        }
    }

    return power;
}

// Schroeder's method: what's left to come at each moment falls smoothly; the time from 5 to 35 dB down, doubled, is RT60.
// r (if asked for): how straight that fall is, as a correlation.
double rt60 (std::vector<double> power, double at = rate, double* r = nullptr)
{
    for (size_t i = power.size() - 1; i > 0; --i)
        power[i - 1] += power[i];

    double n = 0.0, sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0, syy = 0.0;

    for (size_t i = 0; i < power.size(); i += 16)
        if (const double y = 10.0 * std::log10 (std::max (power[i] / power[0], 1.0e-30)); y < -5.0 && y > -35.0)
        {
            const double x = (double) i / at;
            n += 1.0, sx += x, sy += y, sxx += x * x, sxy += x * y, syy += y * y;
        }

    const double top = n * sxy - sx * sy, across = n * sxx - sx * sx;

    if (r != nullptr)
        *r = -top / std::sqrt (across * (n * syy - sy * sy));

    return -60.0 * across / top;
}

double correlation (const Buffer& b, int from, int length)
{
    double lr = 0.0, ll = 0.0, rr = 0.0;

    for (int i = from; i < from + length; ++i)
    {
        const double l = b.getSample (0, i), r = b.getSample (1, i);
        lr += l * r, ll += l * l, rr += r * r;
    }

    return lr / std::sqrt (ll * rr + 1.0e-30);
}

double energyDb (const Buffer& b, int from, int length)
{
    double e = 0.0;

    for (int c = 0; c < b.getNumChannels(); ++c)
        for (int i = from; i < from + length; ++i)
            e += (double) b.getSample (c, i) * b.getSample (c, i);

    return 10.0 * std::log10 (e + 1.0e-30);
}

int firstSound (const Buffer& b)
{
    for (int i = 0; i < b.getNumSamples(); ++i)
        if (std::abs (b.getSample (0, i)) > 1.0e-6f || std::abs (b.getSample (1, i)) > 1.0e-6f)
            return i;

    return -1;
}

bool same (const Buffer& a, const Buffer& b, float within = 0.0f)
{
    for (int c = 0; c < a.getNumChannels(); ++c)
        for (int i = 0; i < a.getNumSamples(); ++i)
            if (std::abs (a.getSample (c, i) - b.getSample (c, i)) > within)
                return false;

    return true;
}

// The biggest jump out of line with its neighbours: a click stands out, music and tails don't.
double roughness (const Buffer& b, int from, int to)
{
    double most = 0.0;

    for (int c = 0; c < b.getNumChannels(); ++c)
        for (int i = juce::jmax (3, from); i < to; ++i)
            most = juce::jmax (most, (double) std::abs (b.getSample (c, i) - 3.0f * b.getSample (c, i - 1) + 3.0f * b.getSample (c, i - 2) - b.getSample (c, i - 3)));

    return most;
}

//==============================================================================
void decayTimes (Tester& t)
{
    // A decay of under twice the size is over in a few echoes, too few for a straight fade: within 22% there, 5% elsewhere.
    std::puts ("  RT60 at 1 kHz, damping 1x (set: measured at size 10, 80, 200 ms)");

    for (const double decay : { 0.1, 0.3, 0.8, 2.0, 5.0, 12.0, 30.0 })
    {
        juce::String line;

        for (const int size : { 10, 80, 200 })
        {
            double straight = 0.0;
            const auto got = rt60 (bandPower (response ({ "decay " + juce::String (decay), "size " + juce::String (size) }, juce::jmax (0.6, decay * 1.1)), 1000.0), rate, &straight);
            line << "  " << juce::String (got, 3);
            t.near (got, decay, decay * (decay < 0.002 * size ? 0.22 : 0.05), "RT60 at decay " + juce::String (decay) + ", size " + juce::String (size));
            t.check (straight > 0.985, "a straight fade at decay " + juce::String (decay) + ", size " + juce::String (size) + ": " + juce::String (straight, 4));
        }

        std::printf ("    %5.1f s:%s\n", decay, line.toRawUTF8());
    }

    // The same at other sample rates.
    for (const double at : { 22050.0, 44100.0, 96000.0, 192000.0 })
    {
        Rig rig (at);
        wetOnly (rig, { "decay 1.5" });
        auto b = impulse (2.0, 1.0f, 1.0f, at);
        rig.run (b);
        t.near (rt60 (bandPower (b, 1000.0, at), at), 1.5, 0.12, "RT60 at " + juce::String (at) + " Hz");
    }
}

void damping (Tester& t)
{
    std::puts ("  damping, decay 3 s: RT60 at 40 Hz, 1 kHz, 17 kHz (low cut 60, high cut 12k)");

    for (const auto& [low, high] : { std::pair<double, double> { 1.0, 1.0 }, { 1.5, 2.5 }, { 3.0, 1.0 }, { 1.0, 5.0 }, { 10.0, 10.0 } })
    {
        const auto b = response ({ "decay 3", "low cut 60", "high cut 12k", "low damping " + juce::String (low), "high damping " + juce::String (high) }, 3.4);
        const auto lows = rt60 (bandPower (b, 40.0, rate, true)), mids = rt60 (bandPower (b, 1000.0, rate, true)), highs = rt60 (bandPower (b, 17000.0, rate, true));
        std::printf ("    %4.1fx %4.1fx: %.2f  %.2f  %.2f s\n", low, high, lows, mids, highs);
        const auto who = "damping " + juce::String (low) + "x " + juce::String (high) + "x, ";
        t.near (lows, 3.0 / low, 3.0 / low * (low > 5.0 ? 0.35 : 0.1), who + "lows");
        t.near (highs, 3.0 / high, 3.0 / high * 0.1, who + "highs");
        t.near (mids, 3.0, low > 5.0 ? 0.5 : 0.15, who + "mids");
    }
}

void preDelay (Tester& t)
{
    const int first = firstSound (response ({ "early 100" }, 0.2));
    t.near (first, 0, 0, "no pre-delay: the first reflection is at once");

    for (const double ms : { 1.0, 10.0, 77.0, 250.0 })
        t.near (firstSound (response ({ "early 100", "predelay " + juce::String (ms) }, 0.5)) - first, ms * 48.0, 0, "pre-delay " + juce::String (ms) + " ms in samples");

    Rig rig;
    t.check (rig->getLatencySamples() == 0, "no latency");
    rig.type ("decay 4"), rig.type ("predelay 100"), rig.type ("size 50");
    t.near (rig->getTailLengthSeconds(), 4.15, 1.0e-3, "the tail it tells the host");

    // And it's true: 60 dB down by then.
    wetOnly (rig, { "predelay 100", "early 50", "low damping 1" });
    auto b = impulse (4.6);
    rig.run (b);
    const auto peak = energyDb (b, 4800, 2400), end = energyDb (b, (int) (4.15 * rate), 2400);
    t.check (end < peak - 57.0, "what's left after the tail length: " + juce::String (end - peak, 1) + " dB");
}

void mix (Tester& t)
{
    const auto in = noise (rate, 1.0, -12.0f);
    {
        Rig rig;
        rig.type ("mix 0");
        auto out = in;
        rig.run (out);
        t.check (same (out, in), "mix 0 is the input, bit for bit");
    }
    {
        // 100%: nothing before the pre-delay is up.
        Rig rig;
        wetOnly (rig, { "predelay 50" });
        auto out = in;
        rig.run (out);
        t.check (out.getMagnitude (0, 2400) == 0.0f, "mix 100 has no dry");
    }

    // Between: equal power. The dry is what comes before the pre-delay is up; the wet is against 100%.
    for (const float m : { 25.0f, 50.0f, 75.0f })
    {
        Rig rig, full;
        wetOnly (rig, { "predelay 50", "mix " + juce::String (m) });
        wetOnly (full, { "predelay 50" });
        auto a = impulse (0.5), b = impulse (0.5);
        rig.run (a);
        full.run (b);
        const double angle = m * 0.01 * juce::MathConstants<double>::halfPi;
        t.near (a.getSample (0, 0), std::cos (angle), 1.0e-5, "dry at mix " + juce::String (m));
        t.near (energyDb (a, 2400, 20000) - energyDb (b, 2400, 20000), 20.0 * std::log10 (std::sin (angle)), 0.01, "wet at mix " + juce::String (m));
    }

    // The cuts leave the dry alone.
    {
        Rig rig;
        rig.type ("low cut 500"), rig.type ("high cut 1k"), rig.type ("predelay 250"), rig.type ("mix 50");
        auto out = in;
        rig.run (out);
        auto want = in;
        want.applyGain (std::cos (juce::MathConstants<float>::halfPi * 0.5f));
        juce::AudioBuffer<float> early (out.getArrayOfWritePointers(), 2, 12000), wanted (want.getArrayOfWritePointers(), 2, 12000);
        t.check (same (early, wanted, 1.0e-6f), "the cuts don't touch the dry");
    }
}

void cuts (Tester& t)
{
    // The wet's spectrum with a cut against without, damping 1x so that the loop doesn't change: Butterworth, 12 dB/oct.
    const auto power = [] (const Buffer& b, double hz) { const auto p = bandPower (b, hz, rate, true); return 10.0 * std::log10 (std::accumulate (p.begin(), p.end(), 0.0)); };
    const auto open = response ({ "decay 1", "low cut 10", "high cut 20k" }, 1.5);
    const auto low = response ({ "decay 1", "low cut 200" }, 1.5), high = response ({ "decay 1", "high cut 4k" }, 1.5);
    t.near (power (low, 200.0) - power (open, 200.0), -3.0, 1.2, "low cut 200 at 200 Hz");
    t.near (power (low, 50.0) - power (open, 50.0), -24.0, 3.5, "low cut 200 at 50 Hz");
    t.near (power (low, 2000.0) - power (open, 2000.0), 0.0, 0.1, "low cut 200 at 2 kHz");
    t.near (power (high, 4000.0) - power (open, 4000.0), -3.0, 1.2, "high cut 4k at 4 kHz");
    t.near (power (high, 500.0) - power (open, 500.0), 0.0, 0.1, "high cut 4k at 500 Hz");
    t.check (power (high, 16000.0) - power (open, 16000.0) < -22.0, "high cut 4k at 16 kHz: " + juce::String (power (high, 16000.0) - power (open, 16000.0), 1));
}

void stereo (Tester& t)
{
    {
        const auto b = response ({ "width 0", "early 70", "mod 50" }, 2.0, 1.0f, 0.3f);
        bool identical = true;

        for (int i = 0; i < b.getNumSamples(); ++i)
            identical = identical && juce::exactlyEqual (b.getSample (0, i), b.getSample (1, i));

        t.check (identical, "width 0: left and right are the same");
    }

    const auto wide = response ({}, 2.0), half = response ({ "width 50" }, 2.0), none = response ({ "width 0" }, 2.0);
    const auto wideC = correlation (wide, 2400, 48000), halfC = correlation (half, 2400, 48000);
    std::printf ("  mono in, left against right: %.2f at width 100, %.2f at 50\n", wideC, halfC);
    t.check (std::abs (wideC) < 0.15, "mono in, width 100: left and right are unrelated: " + juce::String (wideC, 3));
    t.near (halfC, 0.6, 0.12, "mono in, width 50: (1 - w2) / (1 + w2)");
    t.near (energyDb (none, 0, 96000) - energyDb (wide, 0, 96000), 0.0, 0.7, "as loud at width 0 as at 100");

    // Neither side is favoured.
    double l = 0.0, r = 0.0;

    for (int i = 0; i < wide.getNumSamples(); ++i)
        l += std::pow (wide.getSample (0, i), 2.0), r += std::pow (wide.getSample (1, i), 2.0);

    t.near (10.0 * std::log10 (l / r), 0.0, 1.0, "mono in: as loud on the left as on the right");

    // A mono track hears what stereo at width 0 would give.
    Rig one (rate, 512, 1);
    wetOnly (one, {});
    Buffer b (1, 96000);
    b.clear();
    b.setSample (0, 0, 1.0f);
    one.run (b);
    double most = 0.0;

    for (int i = 0; i < b.getNumSamples(); ++i)
        most = juce::jmax (most, (double) std::abs (b.getSample (0, i) - none.getSample (0, i)));

    t.check (most < 1.0e-5, "mono is stereo at width 0 (apart by " + juce::String (most, 8) + ")");
}

void levels (Tester& t)
{
    // A steady noise, at 100% wet, once the tail has built up.
    std::puts ("  steady noise, wet against dry in dB (decay: size 10, 40, 80, 200), early 50, default damping");
    double least = 100.0, most = -100.0;

    for (const double decay : { 0.1, 0.5, 2.0, 8.0, 30.0 })
    {
        juce::String line;

        for (const int size : { 10, 40, 80, 200 })
        {
            Rig rig;
            wetOnly (rig, { "low cut 80", "high cut 12k", "low damping 1.5", "high damping 2.5", "decay " + juce::String (decay), "size " + juce::String (size) });
            auto b = noise (rate, decay + 1.5, -12.0f);
            const auto in = energyDb (b, b.getNumSamples() - 48000, 48000);
            rig.run (b);
            const auto got = energyDb (b, b.getNumSamples() - 48000, 48000) - in;
            least = juce::jmin (least, got), most = juce::jmax (most, got);
            line << "  " << juce::String (got, 1);
        }

        std::printf ("    %4.1f s:%s\n", decay, line.toRawUTF8());
    }

    std::printf ("    %.1f dB from the quietest to the loudest\n", most - least);
    t.check (most - least < 12.0, "the wet level stays within 12 dB over all decays and sizes: " + juce::String (most - least, 1));
    t.check (most < 3.0 && least > -14.0, "and near the dry's");

    // More early reflections: louder at the start, the same tail.
    const auto off = response ({ "early 0" }, 2.0), on = response ({ "early 100" }, 2.0);
    t.check (energyDb (on, 0, 3600) > energyDb (off, 0, 3600) + 3.0, "early reflections are heard at the start");
    t.near (energyDb (on, 9600, 40000), energyDb (off, 9600, 40000), 0.01, "and not in the tail");
}

// Sound that goes in and out of tune with itself, only when asked to.
void modulation (Tester& t)
{
    const auto spread = [] (const juce::String& amount)
    {
        Rig rig;
        wetOnly (rig, { "decay 4", "early 0", amount });
        auto b = sine (rate, 1000.0, 6.0, -12.0f);
        rig.run (b);
        const int from = 5 * 48000, n = 48000;
        double power = 0.0, off = 0.0;

        for (double cents = -100.0; cents <= 100.0; cents += 1.0) // 1.7 of them to a line of the spectrum
        {
            const auto p = std::pow (10.0, toneDb (b, rate, 1000.0 * std::pow (2.0, cents / 1200.0), from, n) / 10.0);
            power += p, off += p * cents * cents;
        }

        return std::sqrt (off / power);
    };

    const auto none = spread ("mod 0"), some = spread ("mod 20"), full = spread ("mod 100");
    std::printf ("  a steady 1 kHz comes out spread by %.1f cents rms at mod 0 (all the measurement's), %.1f at 20, %.1f at 100\n", none, some, full);
    t.check (none < 1.5, "mod 0 moves nothing");
    t.check (some > none + 0.5 && full > some * 2.0 && full < 50.0, "modulation spreads a tone, more with more");
}

void smooth (Tester& t)
{
    // Dense: after a little while the echoes are like noise. Then a share of samples further out than their own
    // standard deviation is 31.7%, as a bell curve has it (Abel and Huang's echo density, 1 when it's reached).
    const auto b = response ({ "decay 3", "size 80", "early 50" }, 3.0);
    const auto density = [&] (double at)
    {
        const int from = (int) (at * rate), n = 1200;
        double power = 0.0;
        int out = 0;

        for (int i = from; i < from + n; ++i)
            power += std::pow (b.getSample (0, i), 2.0);

        const double sd = std::sqrt (power / n);

        for (int i = from; i < from + n; ++i)
            out += std::abs (b.getSample (0, i)) > sd ? 1 : 0;

        return out / (0.3173 * n);
    };

    std::printf ("  echo density at size 80 (1: as noise): %.2f at 0, %.2f at 50 ms, %.2f at 100 ms, %.2f at 200 ms\n", density (0.0), density (0.05), density (0.1), density (0.2));
    t.check (density (0.1) > 0.8, "the echoes run together by 100 ms: " + juce::String (density (0.1), 2));

    for (const double at : { 0.2, 0.5, 1.0, 2.0 })
        t.check (density (at) > 0.85, "and stay so at " + juce::String (at) + " s: " + juce::String (density (at), 2));

    // No ringing: late in the tail, the spectrum is as peaky as noise's is (its strongest line about ln n over the mean),
    // where a resonance would stand above that and more so later.
    std::puts ("  strongest line in the tail's spectrum over its mean, 200 Hz to 6 kHz, in dB (noise: about 10)");

    for (const int size : { 20, 80, 200 })
    {
        const auto long_ = response ({ "decay 5", "early 0", "mod 20", "size " + juce::String (size) }, 5.0);
        const auto peak = [&] (double at)
        {
            constexpr int order = 15, n = 1 << order;
            juce::dsp::FFT fft (order);
            std::vector<float> x ((size_t) n * 2, 0.0f);

            for (int i = 0; i < n; ++i)
                x[(size_t) i] = long_.getSample (0, (int) (at * rate) + i) * (float) std::exp (6.9078 * i / (5.0 * rate)); // its fade undone

            fft.performFrequencyOnlyForwardTransform (x.data());
            double sum = 0.0, most = 0.0;
            const int from = (int) (200.0 * n / rate), to = (int) (6000.0 * n / rate);

            for (int k = from; k < to; ++k)
            {
                const double p = std::pow (x[(size_t) k], 2.0);
                sum += p, most = juce::jmax (most, p);
            }

            return 10.0 * std::log10 (most * (to - from) / sum);
        };

        const auto early = peak (0.3), late = peak (3.5);
        std::printf ("    size %3d: %.1f at 0.3 s, %.1f at 3.5 s\n", size, early, late);

        if (size >= 80)
            t.check (late < 14.0, "no line stands out of the tail at size " + juce::String (size) + ": " + juce::String (late, 1) + " dB");
    }
}

void steady (Tester& t)
{
    // DC goes in; none comes to stay.
    {
        Rig rig;
        rig.type ("mix 100"), rig.type ("decay 30"), rig.type ("low damping 1");
        Buffer b (2, 48000 * 20);

        for (int c = 0; c < 2; ++c)
            juce::FloatVectorOperations::fill (b.getWritePointer (c), 0.5f, b.getNumSamples());

        rig.run (b);
        double mean = 0.0;

        for (int i = b.getNumSamples() - 48000; i < b.getNumSamples(); ++i)
            mean += b.getSample (0, i) / 48000.0;

        t.check (std::abs (mean) < 1.0e-3, "no DC builds up: " + juce::String (mean, 6));
    }

    // 30 s of decay, at the smallest size (which goes round most often) and the biggest, for three minutes: noise for a minute,
    // then nothing. It levels off, then falls 60 dB in each 30 s.
    for (const auto* size : { "size 10", "size 200" })
    {
        Rig rig;
        wetOnly (rig, { "decay 30", "mod 100", size });
        std::array<double, 18> level {};

        for (size_t k = 0; k < level.size(); ++k)
        {
            auto b = k < 6 ? noise (rate, 10.0, -12.0f, 2, (int) k + 1) : Buffer (2, 480000);

            if (k >= 6)
                b.clear();

            rig.run (b);
            level[k] = rmsDb (b, 0, b.getNumSamples());
        }

        std::printf ("  30 s, %s, mod 100: %.1f dB after 1 minute of noise at %.1f, %.1f after a minute of nothing, %.1f after two\n", size, level[5], -16.8, level[11], level[17]);
        t.near (level[5], level[3], 1.5, juce::String ("30 s, ") + size + ": it levels off");
        t.check (level[11] < level[5] - 90.0, juce::String ("30 s, ") + size + ": it dies away: " + juce::String (level[11] - level[5], 1));
        t.check (level[17] < level[11] - 20.0 || level[17] < -150.0, juce::String ("30 s, ") + size + ": and goes on dying");
    }
}

void moving (Tester& t)
{
    // Controls that jump while a low, soft tone plays: nothing as rough as the click of a bare cut in the sound would be.
    const auto in = sine (rate, 200.0, 4.0, -12.0f);

    for (const auto& [what, first, then] : { std::tuple<const char*, const char*, const char*> { "size up", "size 60", "size 160" }, { "size down", "size 200", "size 10" }, { "pre-delay", "predelay 10", "predelay 200" },
                                             { "decay", "decay 1", "decay 20" }, { "mix", "mix 0", "mix 100" }, { "width", "width 0", "width 100" }, { "low cut", "low cut 20", "low cut 400" }, { "early", "early 0", "early 100" } })
    {
        Rig rig (rate, 64);
        wetOnly (rig, { "decay 1", first });
        auto a = in;
        Buffer one (a.getArrayOfWritePointers(), 2, 2 * 48000), two (2, 2 * 48000);

        for (int c = 0; c < 2; ++c)
            two.copyFrom (c, 0, a, c, 2 * 48000, 2 * 48000);

        rig.run (one);
        const auto before = one.getMagnitude (48000, 48000);
        rig.type (then);
        rig.run (two);
        const auto rough = roughness (two, 0, 48000);
        std::printf ("  %s to %s: roughness %.5f (a click: %.2f)\n", first, then, rough, before);
        t.check (rough < 0.004, juce::String (what) + " jumping doesn't click: " + juce::String (rough, 5) + " (a cut would be " + juce::String (before, 3) + ")");
        t.check (two.getMagnitude (0, 96000) < 2.0f, juce::String (what) + " jumping stays in bounds");
    }

    // The host's blocks make no difference.
    const auto hiss = noise (rate, 0.5, -12.0f);
    Buffer first;

    for (const int block : { 512, 1, 77 })
    {
        Rig rig (rate, block);
        rig.type ("mod 60");
        auto b = hiss;
        rig.run (b);

        if (block == 512)
            first = b;
        else
            t.check (same (b, first), "blocks of " + juce::String (block) + " sound the same as 512");
    }

    // Something broken going in doesn't stay.
    {
        Rig rig;
        Buffer b (2, 4800);
        b.clear();
        b.setSample (0, 100, std::numeric_limits<float>::quiet_NaN());
        b.setSample (1, 100, std::numeric_limits<float>::infinity());
        rig.run (b);
        b.clear();
        rig.run (b);
        t.check (std::isfinite (b.getSample (0, 4000)) && b.getMagnitude (0, 4800) < 0.01f, "a sample that isn't a number doesn't stay in the loop");
    }

    // reset: silence at once.
    {
        Rig rig;
        auto b = hiss;
        rig.run (b);
        rig->reset();
        b.clear();
        rig.run (b);
        t.check (b.getMagnitude (0, b.getNumSamples()) == 0.0f, "reset empties it");
    }
}

// The picture's handles, by mouse: the same parameters, a drag being one step of undo.
void display (Tester& t)
{
    Rig rig;
    const auto picture = rig->createDisplay();
    auto& d = *picture;
    d.setBounds (0, 0, 844, 210);
    const auto x = [] (double seconds) { return 40.0f + 782.0f * (float) std::cbrt (seconds / 31.0); };
    const auto drag = [&] (juce::Point<float> from, juce::Point<float> to)
    {
        const auto event = [&] (juce::Point<float> p)
        {
            return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), p, juce::ModifierKeys (juce::ModifierKeys::leftButtonModifier), juce::MouseInputSource::defaultPressure,
                                     juce::MouseInputSource::defaultOrientation, juce::MouseInputSource::defaultRotation, juce::MouseInputSource::defaultTiltX, juce::MouseInputSource::defaultTiltY,
                                     &d, &d, juce::Time(), from, juce::Time(), 1, true);
        };

        d.mouseDown (event (from));
        d.mouseDrag (event ((from + to) * 0.5f));
        d.mouseDrag (event (to));
        d.mouseUp (event (to));
    };

    const int decay = rig->indexOf ("decay"), pre = rig->indexOf ("predelay");
    drag ({ x (2.01), 190.0f }, { x (8.01), 190.0f });
    t.near (rig->get (decay), 8.0, 0.05, "dragging the decay's handle to 8 s");
    t.check (rig->undo(), "undoing the drag");
    t.near (rig->get (decay), 2.0, 1.0e-3, "a drag is one step of undo");
    drag ({ x (0.01), 14.0f }, { x (0.05), 14.0f });
    t.near (rig->get (pre), 50.0, 0.5, "dragging the pre-delay's handle to 50 ms");
    drag ({ 400.0f, 60.0f }, { 600.0f, 60.0f });
    t.near (rig->get (decay), 2.0, 1.0e-3, "dragging elsewhere does nothing");
}

// Each preset, measured: what its description says is checked against this.
void presetTable (Tester& t)
{
    std::puts ("  presets: RT60 at 100 Hz, the middle, 8 kHz; wet energy before 50 ms after the pre-delay against after; steady wet level (at 100%)");
    const Rig list;

    for (const auto& p : list->presets())
    {
        Rig rig;
        rig->loadPreset (p.id);
        const auto wants = rig->get (rig->indexOf ("decay"));
        const int start = (int) (rig->get (rig->indexOf ("predelay")) * 48.0f);
        rig.type ("mix 100");
        // Between where the lows' and the highs' damping begin.
        const auto middle = std::sqrt (reverb::lowCorner (rig->get (rig->indexOf ("low_cut"))) * reverb::highCorner (rig->get (rig->indexOf ("high_cut"))));
        auto b = impulse (wants * 1.2 + 0.7);
        rig.run (b);
        const auto lows = rt60 (bandPower (b, 100.0)), mids = rt60 (bandPower (b, middle)), highs = rt60 (bandPower (b, 8000.0));
        const auto clear = energyDb (b, start, 2400) - energyDb (b, start + 2400, b.getNumSamples() - start - 2400);
        auto n = noise (rate, wants + 1.5, -12.0f);
        const auto in = energyDb (n, n.getNumSamples() - 48000, 48000);
        rig.run (n);
        const auto level = energyDb (n, n.getNumSamples() - 48000, 48000) - in;
        std::printf ("    %-14s %5.2f %5.2f %5.2f s  %+5.1f dB  %+5.1f dB\n", p.id.toRawUTF8(), lows, mids, highs, clear, level);
        t.near (mids, wants, wants * 0.25, "preset " + p.name + ": RT60");
    }
}
} // namespace

void pluginTests (Tester& t)
{
    decayTimes (t);
    damping (t);
    preDelay (t);
    mix (t);
    cuts (t);
    stereo (t);
    levels (t);
    modulation (t);
    smooth (t);
    steady (t);
    moving (t);
    display (t);
    presetTable (t);
}
} // namespace taw::stock
