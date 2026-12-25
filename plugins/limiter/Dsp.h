#pragma once

#include "signalsmith-dsp/envelopes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

// A brick-wall lookahead limiter. For each sample, the gain that would bring it to the ceiling;
// the smallest of those over the lookahead; a release; then an averaging filter as long as the
// lookahead, so the gain has come all the way down, smoothly, when the peak comes out of the
// delay. An average of numbers that are each low enough is low enough, so the ceiling is held by
// construction, not by clipping.
//
// True peak: the level is read on the signal interpolated to 4x the rate, and the gain is still
// applied at the plugin's own rate, so the audio goes through no filter.
namespace taw::limiter
{
constexpr int channelsMost = 2;
constexpr std::array<double, 4> lookaheads { 1.0, 2.0, 5.0, 10.0 }; // ms

// The two settings that change the latency.
struct Setup
{
    int lookahead = 2; // into lookaheads
    bool truePeak = true;

    bool operator== (const Setup& o) const { return lookahead == o.lookahead && truePeak == o.truePeak; }
    bool operator!= (const Setup& o) const { return ! (*this == o); }
};

// The level between the samples: a windowed sinc (Kaiser) at a quarter, a half and three quarters
// of the way, then a parabola through the three points around each top, because even at 4x the
// real top of a 20 kHz wave can be 0.5 dB above the nearest point.
struct TruePeak
{
    static constexpr int half = 48, taps = 2 * half; // half: how many samples late it answers

    // Shared, and made the first time (in prepare).
    using Kernel = std::array<std::array<float, (size_t) taps>, 3>;

    static const Kernel& kernel()
    {
        static const Kernel k = []
        {
            Kernel made {};
            constexpr double pi = 3.14159265358979323846, beta = 6.0;
            const auto bessel = [] (double x)
            {
                double sum = 1.0, term = 1.0;

                for (int i = 1; i < 30; ++i)
                    term *= (x * 0.5 / i) * (x * 0.5 / i), sum += term;

                return sum;
            };

            for (size_t p = 0; p < 3; ++p)
            {
                double sum = 0.0;
                std::array<double, (size_t) taps> h {};

                for (int i = 0; i < taps; ++i)
                {
                    const double x = i - (half - 1) - 0.25 * (double) (p + 1), at = x / half;
                    h[(size_t) i] = std::sin (pi * x) / (pi * x) * bessel (beta * std::sqrt (std::max (0.0, 1.0 - at * at))) / bessel (beta);
                    sum += h[(size_t) i];
                }

                for (size_t i = 0; i < (size_t) taps; ++i)
                    made[p][i] = (float) (h[i] / sum);
            }

            return made;
        }();

        return k;
    }

    void reset()
    {
        recent.fill (0.0f);
        at = 0;
        before = 0.0f;
    }

    // Takes a sample; the highest level from the sample `half` ago to the one after it.
    float operator() (float x)
    {
        recent[at] = recent[at + (size_t) taps] = x;
        at = (at + 1) % (size_t) taps;
        const float* in = recent.data() + at; // the oldest first
        const float here = in[half - 1], next = in[half];
        std::array<float, 6> p { before, here, 0.0f, 0.0f, 0.0f, next };

        for (size_t i = 0; i < 3; ++i)
            p[i + 2] = dot (in, (*shape)[i].data());

        before = p[4];
        float top = std::abs (here);

        for (size_t i = 1; i <= 4; ++i)
        {
            const float a = p[i - 1], b = p[i], c = p[i + 1], bend = a - 2.0f * b + c;
            float level = std::abs (b);

            if (level >= std::abs (a) && level >= std::abs (c) && b * bend < 0.0f)
                level += (a - c) * (a - c) / (8.0f * std::abs (bend));

            top = std::max (top, level);
        }

        return top;
    }

private:
    // Eight sums side by side: the compiler can use the processor's vectors without being allowed
    // to reorder floating point everywhere.
    static float dot (const float* a, const float* b)
    {
        std::array<float, 8> sums {};

        for (size_t i = 0; i < (size_t) taps; i += 8)
            for (size_t k = 0; k < 8; ++k)
                sums[k] += a[i + k] * b[i + k];

        return ((sums[0] + sums[4]) + (sums[1] + sums[5])) + ((sums[2] + sums[6]) + (sums[3] + sums[7]));
    }

    const Kernel* shape = &kernel();
    std::array<float, 2 * (size_t) taps> recent {}; // twice over, so it can always be read in one piece
    size_t at = 0;
    float before = 0.0f; // the point at three quarters, last time
};

// The smallest of the last so many values. (Signalsmith's PeakHold does this too, but counts
// samples in an int, which runs out after 3 hours at 192 kHz.)
class SlidingMin
{
public:
    void prepare (int longest)
    {
        size_t n = 1;

        while (n < (size_t) longest + 1)
            n *= 2;

        ring.assign (n, {});
        reset (1);
    }

    void reset (int newLength)
    {
        length = (std::uint64_t) newLength;
        now = first = last = 0;
    }

    double operator() (double v)
    {
        const auto mask = ring.size() - 1;

        while (last != first && ring[(size_t) (last - 1) & mask].value >= v) // can never be the smallest again
            --last;

        ring[(size_t) last++ & mask] = { v, now };

        if (ring[(size_t) first & mask].when + length <= now)
            ++first;

        ++now;
        return ring[(size_t) first & mask].value;
    }

private:
    struct Entry
    {
        double value = 0.0;
        std::uint64_t when = 0;
    };

    std::vector<Entry> ring;
    std::uint64_t length = 1, now = 0, first = 0, last = 0;
};

// One limiter at one Setup, so at one latency.
class Engine
{
public:
    // With true peak on, the gain is all the way down this many samples before a peak and stays
    // for as many after: what's between two samples depends on several on both sides.
    static constexpr int guard = 6;

    static int lookaheadSamples (double rate, const Setup& s)
    {
        return std::max (1, (int) std::lround (lookaheads[(size_t) s.lookahead] * 0.001 * rate));
    }

    static int latency (double rate, const Setup& s)
    {
        return lookaheadSamples (rate, s) + (s.truePeak ? TruePeak::half + guard : 0);
    }

    // Allocates for the longest setup.
    void prepare (double sampleRate, int channelCount)
    {
        rate = sampleRate;
        channels = channelCount;
        const Setup longest { (int) lookaheads.size() - 1, true };
        const int ahead = lookaheadSamples (rate, longest);
        size_t n = 1;

        while (n < (size_t) latency (rate, longest) + 1)
            n *= 2;

        ceilings.assign (n, 1.0f);

        for (auto& c : channel)
        {
            c.driven.assign (n, 0.0f);
            c.dry.assign (n, 0.0f);
            c.least.prepare (ahead + 1 + 2 * guard);
            c.smooth.resize (ahead + 1, 3);
        }

        start (longest);
    }

    // From silence, at another setup. No allocation.
    void start (const Setup& s)
    {
        now = s;
        late = latency (rate, s);
        const int ahead = lookaheadSamples (rate, s), around = s.truePeak ? guard : 0;
        std::fill (ceilings.begin(), ceilings.end(), 1.0f);

        for (auto& c : channel)
        {
            std::fill (c.driven.begin(), c.driven.end(), 0.0f);
            std::fill (c.dry.begin(), c.dry.end(), 0.0f);
            c.peak.reset();
            c.least.reset (ahead + 1 + 2 * around);
            c.smooth.set (ahead + 1);
            c.smooth.reset (1.0);
            c.released = 1.0;
        }
    }

    const Setup& setup() const { return now; }
    int latency() const { return late; }

    struct Out
    {
        std::array<float, channelsMost> limited {}, unlimited {}, dry {}; // unlimited: after the input gain
        float gain = 1.0f; // the lower of the channels'
    };

    // driven: after the input gain. release: how much of the way back each sample goes.
    void tick (const std::array<float, channelsMost>& driven, const std::array<float, channelsMost>& dry,
               float ceiling, double link, double release, Out& out)
    {
        const auto mask = ceilings.size() - 1;
        const auto then = (at - (size_t) late) & mask;
        std::array<double, channelsMost> need { 1.0, 1.0 };
        ceilings[at] = ceiling;

        for (size_t c = 0; c < (size_t) channels; ++c)
        {
            channel[c].driven[at] = driven[c];
            channel[c].dry[at] = dry[c];
            const float peak = now.truePeak ? channel[c].peak (driven[c]) : std::abs (driven[c]);

            if (peak > ceiling)
                need[c] = (double) ceiling / (double) peak;
        }

        const double lowest = std::min (need[0], need[1]);
        // The ceiling as it was when what comes out now was measured.
        const float limit = ceilings[(at - (size_t) (late - (now.truePeak ? TruePeak::half : 0))) & mask];
        out.gain = 1.0f;

        for (size_t c = 0; c < (size_t) channels; ++c)
        {
            auto& ch = channel[c];

            // In dB: linked by half, a channel with nothing to do goes down by half as many. Never
            // above what it needs itself, so no setting of the link breaks the ceiling.
            if (lowest < need[c] && link > 0.0)
                need[c] = link >= 1.0 ? lowest : std::min (need[c], need[c] * std::pow (lowest / need[c], link));

            const double held = ch.least (need[c]);
            ch.released = std::min (held, ch.released + (held - ch.released) * release);
            const auto gain = (float) ch.smooth (ch.released);
            const float x = ch.driven[then], y = x * gain;
            out.unlimited[c] = x;
            out.dry[c] = ch.dry[then];
            out.limited[c] = std::clamp (y, -limit, limit); // only ever the last bit of rounding
            out.gain = std::min (out.gain, gain);
            clipped = std::max (clipped, std::abs (y) - limit);
        }

        at = (at + 1) & mask;
    }

    float clipped = -std::numeric_limits<float>::max(); // the most the clamp has taken off, for the tests

private:
    struct Channel
    {
        std::vector<float> driven, dry;
        TruePeak peak;
        SlidingMin least;
        signalsmith::envelopes::BoxStackFilter<double> smooth { 1, 3 };
        double released = 1.0;
    };

    std::array<Channel, channelsMost> channel;
    std::vector<float> ceilings;
    Setup now;
    double rate = 48000.0;
    int channels = 2, late = 0;
    size_t at = 0;
};

// The limiter, with its settings moving smoothly and its latency changeable while it runs: the
// other engine starts at the new setup, fills up, and is faded to. Both keep the ceiling, so any
// mix of them does.
class Limiter
{
public:
    struct Settings
    {
        float gain = 1.0f, ceiling = 1.0f, link = 1.0f; // gains, and 0 to 1
        float releaseMs = 100.0f;                       // to get 63% of the way back
        Setup setup;
        bool bypassed = false;
    };

    // What it did over a block, for the meters.
    struct Meter
    {
        float in = 0.0f, out = 0.0f, gain = 1.0f;

        void add (const Meter& m) { in = std::max (in, m.in), out = std::max (out, m.out), gain = std::min (gain, m.gain); }
    };

    void prepare (double sampleRate, int channelCount)
    {
        rate = sampleRate;
        channels = std::clamp (channelCount, 1, channelsMost);

        for (auto& e : engines)
            e.prepare (rate, channels);

        fresh = true;
    }

    // Forgets the sound (audio thread, or stopped): the next block starts from silence.
    void clear() { fresh = true; }

    void process (float* const* audio, int from, int count, const Settings& s, Meter& meter)
    {
        if (fresh)
        {
            // Nothing to be smooth with: the settings are simply what they are.
            engines[active].start (s.setup);
            gain.jump (s.gain), ceiling.jump (s.ceiling), link.jump (s.link), wet.jump (s.bypassed ? 0.0f : 1.0f);
            warming = fading = 0;
            fresh = false;
        }

        const int ramp = std::max (1, (int) (rate * 0.02));
        gain.aim (s.gain, ramp), ceiling.aim (s.ceiling, ramp), link.aim (s.link, ramp), wet.aim (s.bypassed ? 0.0f : 1.0f, ramp);
        const double release = 1.0 - std::exp (-1000.0 / ((double) s.releaseMs * rate));
        const int fadeLength = std::max (1, (int) (rate * 0.01));

        if (fading == 0 && s.setup != engines[active].setup())
        {
            engines[1 - active].start (s.setup);
            warming = engines[1 - active].latency();
            fading = fadeLength;
        }

        std::array<float, channelsMost> dry {}, driven {};
        Engine::Out a, b;

        for (int i = from; i < from + count; ++i)
        {
            const float g = gain.next(), top = ceiling.next(), l = link.next(), w = wet.next();

            for (size_t c = 0; c < (size_t) channels; ++c)
            {
                dry[c] = std::isfinite (audio[c][i]) ? audio[c][i] : 0.0f;
                driven[c] = std::clamp (dry[c] * g, -1.0e6f, 1.0e6f); // the detector's sums stay finite
            }

            engines[active].tick (driven, dry, top, (double) l, release, a);
            float mix = 0.0f;

            if (fading > 0)
            {
                engines[1 - active].tick (driven, dry, top, (double) l, release, b);

                if (warming > 0)
                    --warming;
                else
                    mix = 1.0f - (float) --fading / (float) fadeLength;
            }

            Meter m;
            m.gain = a.gain + (b.gain - a.gain) * mix;

            for (size_t c = 0; c < (size_t) channels; ++c)
            {
                float y = a.limited[c];

                if (mix > 0.0f)
                    y = y * (1.0f - mix) + b.limited[c] * mix;

                m.in = std::max (m.in, std::abs (a.unlimited[c]));
                m.out = std::max (m.out, std::abs (y));

                if (w < 1.0f)
                    y = y * w + (a.dry[c] * (1.0f - mix) + b.dry[c] * mix) * (1.0f - w);

                audio[c][i] = y;
            }

            meter.add (m);

            if (mix >= 1.0f)
                active = 1 - active;
        }
    }

    float clipped() const { return std::max (engines[0].clipped, engines[1].clipped); }

private:
    // A straight line to the new value.
    struct Smooth
    {
        float value = 0.0f, target = 0.0f, step = 0.0f;
        int left = 0;

        void jump (float v) { value = target = v, left = 0; }

        void aim (float v, int samples)
        {
            if (v > target || v < target)
                target = v, left = samples, step = (v - value) / (float) samples;
        }

        float next()
        {
            if (left > 0)
                value = --left == 0 ? target : value + step;

            return value;
        }
    };

    std::array<Engine, 2> engines;
    size_t active = 0;
    int warming = 0, fading = 0;
    Smooth gain, ceiling, link, wet;
    double rate = 48000.0;
    int channels = 2;
    bool fresh = true;
};
} // namespace taw::limiter
