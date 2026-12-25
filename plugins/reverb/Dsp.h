#pragma once

// taw Reverb's engine: a feedback delay network.
//
// The structure (stereo spread over 8 channels, steps of delay + Hadamard mixing, a loop of 8
// delays mixed by a Householder matrix, more steps after it, separate early reflections) is adapted from
// "reverb.h" in Signalsmith Basics (https://github.com/Signalsmith-Audio/basics), whose notice is:
//
//   Copyright 2022-2025 Signalsmith Audio / Geraint Luff
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software
//   and associated documentation files (the "Software"), to deal in the Software without
//   restriction, including without limitation the rights to use, copy, modify, merge, publish,
//   distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the
//   Software is furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all copies or
//   substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING
//   BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
//   NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
//   DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
//   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
// What's different here:
// - Every delay line, not just the loop, fades what goes through it by as much as the decay time says for its own
//   length, lows and highs by their own decay times. So however sound gets through, it is
//   60 dB down after the decay time, with a short decay in a big size too.
// - Everything moves on a clock of its own (every 32 samples), so the host's block size makes no difference.
// - The delay lengths are a table, so they're the same with every compiler.
// - Mono, pre-delay, width, and levels that hold steadier as decay and size move.

#include "signalsmith-dsp/delay.h"
#include "signalsmith-dsp/mix.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace taw::stock::reverb
{
constexpr int channels = 8;
constexpr int tick = 32; // samples between looks at the settings
using Frame = std::array<float, channels>;

struct Settings // the parameters, in their own units
{
    float preDelayMs = 10.0f, sizeMs = 80.0f, decay = 2.0f, early = 50.0f, mod = 20.0f, lowCut = 80.0f, highCut = 12000.0f,
          lowDamp = 1.5f, highDamp = 2.5f, width = 100.0f, mix = 25.0f;
};

// Where the lows' and highs' own decay times take over: they follow the cuts, so damping stays inside
// what can be heard.
inline float lowCorner (float lowCut) { return lowCut + 100.0f; }
inline float highCorner (float highCut) { return highCut * 0.5f; }

// The delays of each stage, as parts of the size. In each spreading step the eight are one in each eighth of the
// step, at an uneven place in it, in a shuffled order; the first is 0, so nothing is late.
enum Stage { spread1, spread2, loop, spread3, spread4, earlyTaps, numStages };

inline const std::array<std::array<double, channels>, numStages>& delayTable()
{
    static const auto table = []
    {
        const auto step = [] (double length, std::array<double, channels> at)
        {
            for (auto& a : at)
                a *= length / 8.0;

            return at;
        };

        std::array<double, channels> loopTimes {};
        constexpr double octaves[] { 0.0625, -0.0625, 0.1875, -0.1875, 0.3125, -0.3125, 0.4375, -0.4375 };

        for (size_t i = 0; i < channels; ++i)
            loopTimes[i] = std::pow (2.0, octaves[i]);

        return std::array<std::array<double, channels>, numStages> {
            step (0.2, { 3.37, 0.0, 6.71, 1.83, 5.12, 7.59, 2.46, 4.28 }),
            step (0.5, { 1.29, 5.63, 2.81, 7.94, 0.0, 4.47, 6.18, 3.72 }),
            loopTimes,
            step (0.3, { 6.33, 2.17, 0.0, 4.86, 7.41, 1.58, 3.69, 5.24 }),
            step (0.15, { 2.74, 7.23, 5.51, 0.0, 3.92, 6.67, 1.36, 4.15 }),
            step (0.75, { 0.0, 2.63, 4.31, 6.88, 5.39, 1.17, 7.72, 3.54 }) };
    }();

    return table;
}

constexpr double maxSizeMs = 200.0, maxPreDelayMs = 250.0;

// How far the loop's delays swing at 100% modulation, each way, in ms. With the square root of the
// size: a small size goes round more often, and would drift further from the pitch otherwise.
inline double swingMs (double modPercent, double sizeMs) { return 1.2 * modPercent * 0.01 * std::sqrt (sizeMs / 80.0); }

// The mix: equal power (dry falls as a cosine while wet rises as a sine), exact at both ends.
inline float dryGain (float mix) { return mix <= 0.0f ? 1.0f : mix >= 100.0f ? 0.0f : (float) std::cos (mix * 0.01 * 1.5707963267948966); }
inline float wetGain (float mix) { return mix <= 0.0f ? 0.0f : mix >= 100.0f ? 1.0f : (float) std::sin (mix * 0.01 * 1.5707963267948966); }

// The tail's level for a steady sound going in. Left alone, it would follow the decay time (15 times the time, 12 dB
// louder); held level, a long tail would start very quietly. This is a third of the way: 1 dB for each doubling.
inline constexpr float earlyFull = 0.9f; // the early reflections' gain at 100%
inline double tailPower (double decay) { return 0.8 * std::cbrt (decay / 2.0); }

// Whether a control has moved at all (written so that compilers don't warn of comparing floats).
inline bool differs (float a, float b) { return a < b || a > b; }

// A gain or a setting on its way somewhere: moved every tick, in a straight line between ticks.
struct Glide
{
    float value = 0.0f, step = 0.0f;

    void jump (float to) { value = to, step = 0.0f; }

    // Towards to by k of the way; true if that's a move. It arrives, exactly.
    bool towards (float to, float k)
    {
        const auto move = to - value;
        const auto next = std::abs (move) <= 1.0e-4f * std::max (std::abs (to), 0.01f) ? to : value + move * k;
        const bool moved = differs (next, value);
        step = (next - value) / (float) tick;
        end = next;
        return moved;
    }

    void arrive() { value = end, step = 0.0f; }
    float end = 0.0f;
};

// A second-order state variable filter (A. Simper, Cytomic: "Linear Trapezoidal Integrated SVF") on several channels
// at once. Its gain at 0 Hz and at the top is right however low its frequency, which matters inside a loop
// that goes round for 30 seconds.
template <int n>
struct Filters
{
    using Row = std::array<float, n>;
    Row a1 {}, a2 {}, a3 {}, m0 {}, m1 {}, m2 {}, s1 {}, s2 {};

    void clear() { s1.fill (0.0f), s2.fill (0.0f); }

    void set (size_t c, double g, double k, double dry, double band, double low)
    {
        const double a = 1.0 / (1.0 + g * (g + k));
        a1[c] = (float) a, a2[c] = (float) (g * a), a3[c] = (float) (g * g * a);
        m0[c] = (float) dry, m1[c] = (float) band, m2[c] = (float) low;
    }

    // g: tan (pi f / rate); lnGain: the shelf's gain, natural log of it (0 or less).
    void lowShelf (size_t c, double g, double lnGain)
    {
        const double root = std::exp (lnGain * 0.25), a = root * root;
        set (c, g / root, shelfK, 1.0, shelfK * (a - 1.0), a * a - 1.0);
    }

    void highShelf (size_t c, double g, double lnGain)
    {
        const double root = std::exp (lnGain * 0.25), a = root * root;
        set (c, g * root, shelfK, a * a, shelfK * (1.0 - a) * a, 1.0 - a * a);
    }

    void lowPass (size_t c, double g) { set (c, g, butterworthK, 0.0, 0.0, 1.0); }
    void highPass (size_t c, double g) { set (c, g, butterworthK, 1.0, -butterworthK, -1.0); }

    void run (Row& x)
    {
        for (size_t c = 0; c < (size_t) n; ++c)
        {
            const float v0 = x[c], v3 = v0 - s2[c];
            const float v1 = a1[c] * s1[c] + a2[c] * v3;
            const float v2 = s2[c] + a2[c] * s1[c] + a3[c] * v3;
            s1[c] = 2.0f * v1 - s1[c];
            s2[c] = 2.0f * v2 - s2[c];
            x[c] = m0[c] * v0 + m1[c] * v1 + m2[c] * v2;
        }
    }

    // 1.6: gently sloped shelves that never rise above their ends, so nothing in the loop can grow.
    static constexpr double shelfK = 1.6, butterworthK = 1.4142135623730951;
};

// Eight delay lines, and the fading that goes with each one's length. A new length is faded to, not slid to.
class Lines
{
public:
    void prepare (int longest)
    {
        size_t size = 1;

        while (size < (size_t) longest + 16)
            size *= 2;

        buffer.assign (size * channels, 0.0f);
        mask = size - 1;
        clear();
    }

    void clear()
    {
        std::fill (buffer.begin(), buffer.end(), 0.0f);
        lows.clear();
        highs.clear();
    }

    void aim (const std::array<double, channels>& parts, double sizeSamples, int least)
    {
        from = to;

        for (size_t c = 0; c < channels; ++c)
            to[c] = std::max (least, (int) std::lround (parts[c] * sizeSamples));
    }

    void settle() { from = to; }

    // The gains for lines this long. perSample: natural log of the mids' gain for each sample.
    // along: how far from the old lengths to the new. extra: what's added to each length (modulation).
    void fadeBy (double perSample, double lowDamp, double highDamp, double lowG, double highG, double along, const std::array<double, channels>& extra, bool jump)
    {
        constexpr double deepest = -11.5; // -100 dB

        for (size_t c = 0; c < channels; ++c)
        {
            const double length = from[c] + (to[c] - from[c]) * along + extra[c];
            const double mids = std::max (perSample * length, -40.0);
            lows.lowShelf (c, lowG, std::max (mids * (lowDamp - 1.0), deepest));
            highs.highShelf (c, highG, std::max (mids * (highDamp - 1.0), deepest));
            const auto g = (float) std::exp (mids);

            if (jump)
                gain[c] = g;

            step[c] = (g - gain[c]) / (float) tick;
        }
    }

    void hold() { step.fill (0.0f); }

    void write (const Frame& x)
    {
        at = (at + 1) & mask;
        std::copy (x.begin(), x.end(), buffer.begin() + (std::ptrdiff_t) (at * channels));
    }

    // After write: 0 is what was just written.
    void read (Frame& out, float fade) const
    {
        for (size_t c = 0; c < channels; ++c)
            out[c] = buffer[((at - (size_t) to[c]) & mask) * channels + c];

        if (fade < 1.0f)
            for (size_t c = 0; c < channels; ++c)
            {
                const float old = buffer[((at - (size_t) from[c]) & mask) * channels + c];
                out[c] = old + (out[c] - old) * fade;
            }
    }

    // One line at a delay that isn't a whole number of samples.
    float readBetween (size_t c, float extra, float fade) const
    {
        const float now = between (c, to[c], extra);

        if (fade >= 1.0f)
            return now;

        const float old = between (c, from[c], extra);
        return old + (now - old) * fade;
    }

    void damp (Frame& x)
    {
        lows.run (x);
        highs.run (x);

        for (size_t c = 0; c < channels; ++c)
        {
            gain[c] += step[c];
            x[c] *= gain[c];
        }
    }

private:
    struct View // a line as the interpolator reads it: [0] is the newest it needs
    {
        const float* data;
        size_t first, mask;
        float operator[] (int i) const { return data[((first - (size_t) i) & mask) * channels]; }
    };

    float between (size_t c, int whole, float extra) const
    {
        const auto more = (int) extra;
        const View view { buffer.data() + c, at - (size_t) (whole + more - interpolator.latency), mask };
        return interpolator.fractional (view, extra - (float) more);
    }

    std::vector<float> buffer; // frames of eight
    size_t mask = 0, at = 0;
    std::array<int, channels> from {}, to {};
    Filters<channels> lows, highs;
    Frame gain {}, step {};
    signalsmith::delay::InterpolatorLagrange7<float> interpolator;
};

class Engine
{
public:
    // Allocates; everything after it doesn't.
    void prepare (double sampleRate)
    {
        rate = sampleRate;
        const double most = maxSizeMs * 0.001 * rate;

        for (size_t s = 0; s < numStages; ++s)
        {
            const auto& parts = delayTable()[s];
            lines[s].prepare ((int) (*std::max_element (parts.begin(), parts.end()) * most + 2.0 * swingMs (100.0, maxSizeMs) * 0.001 * rate) + 8);
        }

        size_t length = 1;

        while (length < (size_t) (maxPreDelayMs * 0.001 * rate) + 8)
            length *= 2;

        for (auto& p : pre)
            p.assign (length, 0.0f);

        preMask = length - 1;
        fadeTicks = std::max (1, (int) std::lround (0.04 * rate / tick));
        follow = 1.0f - (float) std::exp (-tick / (0.03 * rate));
        clear();
    }

    // Silence, and the settings taken up at once at the next sample.
    void clear()
    {
        for (auto& l : lines)
            l.clear();

        for (auto& p : pre)
            std::fill (p.begin(), p.end(), 0.0f);

        cuts[0].clear();
        cuts[1].clear();
        phases = { 0.0, 0.25, 0.5, 0.75 };
        left = 0;
        fresh = true;
    }

    // In place. right: null for mono.
    void process (const Settings& s, float* leftSide, float* rightSide, int samples)
    {
        for (int i = 0; i < samples;)
        {
            if (left == 0)
                look (s);

            const int n = std::min (left, samples - i);
            auto* r = rightSide != nullptr ? rightSide + i : nullptr;

            if (sizeFade.busy())
                run<true> (leftSide + i, r, n);
            else
                run<false> (leftSide + i, r, n);

            i += n;
            left -= n;
        }
    }

private:
    using Hadamard = signalsmith::mix::Hadamard<float, channels>;
    using Householder = signalsmith::mix::Householder<float, channels>;
    static constexpr size_t swung = 4; // how many of the loop's lines are modulated

    // From one delay to another, over fadeTicks.
    struct Fade
    {
        int ticksLeft = 0;
        float value = 1.0f, step = 0.0f;
        bool busy() const { return ticksLeft > 0; }
        void begin (int ticks) { ticksLeft = ticks, value = 0.0f, step = 1.0f / (float) (ticks * tick); }
        void end() { ticksLeft = 0, value = 1.0f, step = 0.0f; }
    };

    static void mix (Frame& x)
    {
        Hadamard::unscaledInPlace (x);

        for (auto& v : x)
            v *= 0.35355339059327373f; // 1 / sqrt (8): as much energy out as in
    }

    double warp (double hz) const { return std::tan (3.141592653589793 * std::min (hz / rate, 0.49)); }

    // Every tick: where the settings are now, and lines from here to where they'll be at the next.
    void look (const Settings& s)
    {
        left = tick;

        for (auto* g : { &decay, &earlyGain, &lowCut, &highCut, &lowDamp, &highDamp, &midGain, &sideGain, &dry, &wet, &swing, &tailGain })
            if (! fresh)
                g->arrive();

        // Lengths: one fade at a time, then on to wherever the control has got to.
        const auto turn = [this] (Fade& f, bool wanted, auto&& aim, auto&& settle)
        {
            if (f.busy() && --f.ticksLeft == 0)
            {
                f.end();
                settle();
            }

            if (fresh || (wanted && ! f.busy()))
            {
                aim();

                if (fresh)
                    f.end(), settle();
                else
                    f.begin (fadeTicks);
            }

            return f.busy();
        };

        const bool resizing = sizeFade.busy();
        const bool sizing = turn (sizeFade, differs (s.sizeMs, size), [&]
                                  {
                                      size = s.sizeMs;

                                      for (size_t k = 0; k < numStages; ++k)
                                          lines[k].aim (delayTable()[k], size * 0.001 * rate, k == loop ? 8 : 0);
                                  },
                                  [&] { for (auto& l : lines) l.settle(); });

        turn (preFade, differs (s.preDelayMs, preDelay), [&]
              {
                  preDelay = s.preDelayMs;
                  preFrom = preTo;
                  preTo = (int) std::lround (preDelay * 0.001 * rate);
              },
              [&] { preFrom = preTo; });

        // Everything else. Times and frequencies go by ratio.
        const float k = fresh ? 1.0f : follow, sides = s.width * 0.01f;
        bool fades = resizing || sizing || fresh, filters = fresh;

        for (auto [g, to] : { std::pair<Glide*, float> { &decay, std::log (s.decay) }, { &lowDamp, s.lowDamp }, { &highDamp, s.highDamp },
                              { &swing, (float) (swingMs (s.mod, s.sizeMs) * 0.001 * rate) } })
            fades |= move (*g, to, k);

        for (auto [g, to] : { std::pair<Glide*, float> { &lowCut, std::log (s.lowCut) }, { &highCut, std::log (s.highCut) } })
            filters |= move (*g, to, k);

        // Narrower: the middle comes up as the sides go, so what's heard stays as loud.
        const float middle = std::sqrt (2.0f / (1.0f + sides * sides));
        move (midGain, middle, k);
        move (sideGain, middle * sides, k);
        move (dry, dryGain (s.mix), k);
        move (wet, wetGain (s.mix), k);

        const double seconds = std::exp ((double) decay.end), perSample = -6.907755278982137 / (seconds * rate);

        if (fades || filters)
        {
            const double lowG = warp (lowCorner (std::exp (lowCut.end))), highG = warp (highCorner (std::exp (highCut.end)));
            const double along = sizeFade.busy() ? std::min (1.0, (double) sizeFade.value + sizeFade.step * tick) : 1.0;

            // The loop's are read before they're written, a sample later than they say.
            std::array<double, channels> none {}, round;

            for (size_t c = 0; c < channels; ++c)
                round[c] = c < swung ? 1.0 + swing.end : 1.0;

            for (size_t j = 0; j < numStages; ++j)
                lines[j].fadeBy (perSample, lowDamp.end, highDamp.end, lowG, highG, along, j == loop ? round : none, fresh);

            stepping = true;
        }
        else if (stepping)
        {
            for (auto& l : lines)
                l.hold();

            stepping = false;
        }

        // What goes in, against how long it goes round for (see tailPower), and what's lost on the way through the
        // spreading, which is a lot when the decay is short for the size: made up for, by 20 dB at most.
        if (fades)
        {
            std::array<double, numStages> kept {};
            const double sizePower = 2.0 * perSample * s.sizeMs * 0.001 * rate;

            for (size_t j = 0; j < numStages; ++j)
                for (const auto part : delayTable()[j])
                    kept[j] += std::exp (sizePower * part) / channels;

            const auto makeUp = [] (double power) { return 1.0 / std::max (power, 0.01); };
            tailAim = (float) std::sqrt (tailPower (seconds) * (1.0 - kept[loop]) * makeUp (kept[spread1] * kept[spread2] * kept[spread3] * kept[spread4]));
            earlyAim = (float) std::sqrt (makeUp (kept[spread1] * kept[earlyTaps])) * earlyFull;
        }

        move (tailGain, tailAim, k);
        move (earlyGain, s.early * 0.01f * earlyAim, k);

        if (filters)
            for (size_t c = 0; c < 2; ++c)
            {
                cuts[0].highPass (c, warp (std::exp (lowCut.end)));
                cuts[1].lowPass (c, warp (std::exp (highCut.end)));
            }

        // The modulation: four slow sines at unrelated speeds, never pulling a line shorter than it is.
        constexpr double speeds[swung] { 0.43, 0.59, 0.71, 0.83 }; // Hz

        for (size_t c = 0; c < swung; ++c)
        {
            if (fresh)
                offset[c] = swingAt (c);
            else
                offset[c] = offsetEnd[c];

            phases[c] += speeds[c] * tick / rate;
            phases[c] -= std::floor (phases[c]);
            offsetEnd[c] = swingAt (c);
            offsetStep[c] = (offsetEnd[c] - offset[c]) / (float) tick;
        }

        fresh = false;
    }

    float swingAt (size_t c) const { return std::max (0.0f, swing.end * (float) (1.0 + std::sin (6.283185307179586 * phases[c]))); }

    bool move (Glide& g, float to, float k)
    {
        if (fresh)
        {
            g.jump (to);
            g.end = to;
            return true;
        }

        return g.towards (to, k);
    }

    static float next (Glide& g) { return g.value += g.step; }

    template <bool sizing>
    void run (float* l, float* r, int samples)
    {
        for (int i = 0; i < samples; ++i)
        {
            const float inL = l[i], inR = r != nullptr ? r[i] : inL;
            float fade = 1.0f;

            if constexpr (sizing)
                fade = sizeFade.value += sizeFade.step;

            // Pre-delay. Something that isn't a number would go round for ever, so it stays out.
            preAt = (preAt + 1) & preMask;
            pre[0][preAt] = std::abs (inL) < 1.0e6f ? inL : 0.0f;
            pre[1][preAt] = std::abs (inR) < 1.0e6f ? inR : 0.0f;
            std::array<float, 2> x { pre[0][(preAt - (size_t) preTo) & preMask], pre[1][(preAt - (size_t) preTo) & preMask] };

            if (preFade.busy())
            {
                const float f = preFade.value += preFade.step;

                for (size_t c = 0; c < 2; ++c)
                {
                    const float old = pre[c][(preAt - (size_t) preFrom) & preMask];
                    x[c] = old + (x[c] - old) * f;
                }
            }

            x[0] *= 0.5f, x[1] *= 0.5f; // the spread to 8 has 4 times the energy
            Frame a, b, back;
            stereo.stereoToMulti (x, a);
            pass (lines[spread1], a, fade);
            mix (a);

            b = a; // the early reflections: once more delayed, not spread further, so they stay apart
            pass (lines[earlyTaps], b, fade);

            pass (lines[spread2], a, fade);
            mix (a);

            // Round the loop, with one channel handed on to another each time.
            auto& round = lines[loop];
            round.read (back, fade);

            for (size_t c = 0; c < swung; ++c)
                back[c] = round.readBetween (c, offset[c] += offsetStep[c], fade);

            round.damp (back);
            Householder::inPlace (back);
            const float in = next (tailGain);

            for (size_t c = 0; c < channels; ++c)
                a[c] = a[c] * in + back[(c + 5) & 7];

            round.write (a);

            pass (lines[spread3], a, fade);
            mix (a);
            pass (lines[spread4], a, fade);

            const float early = next (earlyGain);

            for (size_t c = 0; c < channels; ++c)
                a[c] += b[c] * early;

            std::array<float, 2> out;
            stereo.multiToStereo (a, out);
            cuts[0].run (out);
            cuts[1].run (out);

            const float mid = (out[0] + out[1]) * 0.5f * next (midGain), side = (out[0] - out[1]) * 0.5f * next (sideGain);
            const float d = next (dry), w = next (wet);

            if (r != nullptr)
            {
                l[i] = inL * d + (mid + side) * w;
                r[i] = inR * d + (mid - side) * w;
            }
            else
            {
                // One speaker: what stereo at width 0 would give each side.
                l[i] = inL * d + (out[0] + out[1]) * 0.70710678f * w;
            }
        }
    }

    static void pass (Lines& l, Frame& x, float fade)
    {
        l.write (x);
        l.read (x, fade);
        l.damp (x);
    }

    double rate = 48000.0;
    std::array<Lines, numStages> lines;
    std::array<std::vector<float>, 2> pre;
    size_t preMask = 0, preAt = 0;
    int preFrom = 0, preTo = 0;
    float size = 0.0f, preDelay = 0.0f;
    Fade sizeFade, preFade;
    int fadeTicks = 1, left = 0;
    float follow = 1.0f;
    bool fresh = true, stepping = false;
    float tailAim = 0.0f, earlyAim = 0.0f;

    Glide decay, earlyGain, lowCut, highCut, lowDamp, highDamp, midGain, sideGain, dry, wet, swing, tailGain; // decay and cuts: natural logs
    std::array<double, swung> phases {};
    std::array<float, swung> offset {}, offsetEnd {}, offsetStep {};
    std::array<Filters<2>, 2> cuts;
    signalsmith::mix::StereoMultiMixer<float, channels> stereo;
};
} // namespace taw::stock::reverb
