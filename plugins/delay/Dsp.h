#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

// The delay's sound, by itself: two delay lines, each with drive, a low cut and a high cut on the
// way out, fed back to itself (stereo) or to the other (ping-pong) through a soft clip.
namespace taw::stock::delay
{
// Allocated for this much. The longest division, 1/1 dotted, is 6 beats: 12 s holds it down to
// 30 bpm, and anything longer is held at 12 s.
constexpr double longest = 12.0, shortest = 0.001;
constexpr double tempoWithoutHost = 120.0;

struct Division
{
    const char* name;
    double beats; // quarter notes
};

// Shortest to longest, so that up is always longer. The order is for ever: sessions hold the index.
constexpr std::array<Division, 18> divisions { {
    { "1/32t", 1.0 / 12.0 }, { "1/32", 0.125 }, { "1/16t", 1.0 / 6.0 }, { "1/32d", 0.1875 }, { "1/16", 0.25 }, { "1/8t", 1.0 / 3.0 },
    { "1/16d", 0.375 }, { "1/8", 0.5 }, { "1/4t", 2.0 / 3.0 }, { "1/8d", 0.75 }, { "1/4", 1.0 }, { "1/2t", 4.0 / 3.0 },
    { "1/4d", 1.5 }, { "1/2", 2.0 }, { "1/1t", 8.0 / 3.0 }, { "1/2d", 3.0 }, { "1/1", 4.0 }, { "1/1d", 6.0 } } };

inline double secondsFor (int division, double bpm)
{
    const auto beats = divisions[(size_t) std::clamp (division, 0, (int) divisions.size() - 1)].beats;
    return std::clamp (beats * 60.0 / bpm, shortest, longest);
}

struct Settings
{
    double left = 0.375, right = 0.375; // seconds
    float feedback = 0.35f;             // 1.1: 110%
    bool pingPong = false;
    float lowCut = 100.0f, highCut = 8000.0f; // Hz; 20 and 20000 take the filter out
    float drive = 0.0f;                 // 0 to 1, as are the rest
    float modRate = 0.5f;               // Hz
    float modDepth = 0.0f;
    float width = 1.0f, mix = 0.3f;
};

// How far the modulation moves the time, in seconds either way: 5 ms at full depth, and less above
// about 2 Hz, where 5 ms would bend the pitch by more than a semitone (2 pi x rate x this).
inline double modSeconds (float depth, float rate)
{
    return (double) depth * std::min (0.005, 0.06 / (juce::MathConstants<double>::twoPi * (double) rate));
}

// Straight up to half scale (-6 dBFS), then bends towards full scale and never passes it. In the
// loop it leaves ordinary levels alone and holds feedback over 100%.
inline float softClip (float x)
{
    const auto a = std::abs (x);
    return a <= 0.5f ? x : std::copysign (0.5f + 0.5f * std::tanh ((a - 0.5f) * 2.0f), x);
}

// One line: whole samples are read as they were written; between them, six-point Lagrange.
class Line
{
public:
    void prepare (int longestSamples)
    {
        size = longestSamples + points + 1;
        data.assign ((size_t) (size + points), 0.0f);
        at = 0;
    }

    void clear()
    {
        std::fill (data.begin(), data.end(), 0.0f);
        at = 0;
    }

    // delay: samples before the one about to be written, at least 3.
    float read (double delay) const
    {
        const auto whole = (int) delay;
        const auto f = (float) (delay - whole); // this much older than `whole`

        if (juce::exactlyEqual (f, 0.0f))
            return data[(size_t) wrap (at - whole)];

        // Oldest to newest: whole + 3 to whole - 2 samples back.
        const auto* p = data.data() + wrap (at - whole - 3);
        const float a = f + 2.0f, b = f + 1.0f, d = f - 1.0f, e = f - 2.0f, h = f - 3.0f;
        const float ab = a * b, de = d * e, fh = f * h;

        return p[0] * (ab * f * de / 120.0f) - p[1] * (ab * fh * d / 24.0f) + p[2] * (ab * fh * e / 12.0f)
             - p[3] * (ab * de * h / 12.0f) + p[4] * (a * fh * de / 24.0f) - p[5] * (b * fh * de / 120.0f);
    }

    void write (float x)
    {
        // Feedback would keep a NaN or an infinity from the host for ever.
        const auto safe = std::abs (x) < 1.0e6f ? x : 0.0f;
        data[(size_t) at] = safe;

        if (at < points) // again past the end, so a read across it needs no wrapping
            data[(size_t) (size + at)] = safe;

        if (++at == size)
            at = 0;
    }

private:
    static constexpr int points = 6;

    int wrap (int i) const { return i < 0 ? i + size : i; }

    std::vector<float> data;
    int size = 0, at = 0;
};

// Where a line is read. A new time is crossfaded to over 40 ms, not glided to: the pitch stays put
// when the tempo or division changes. A time that changes during a fade waits for the fade's end.
class Tap
{
public:
    void prepare (double rate) { step = 1.0 / (0.04 * rate); }
    void jump (double samples) { now = next = wanted = samples; }
    void set (double samples) { wanted = samples; }

    float read (const Line& line, double wobble)
    {
        if (juce::exactlyEqual (now, next))
        {
            if (juce::exactlyEqual (wanted, now))
                return line.read (moved (now, wobble));

            next = wanted;
            fade = 0.0;
        }

        fade += step;
        const auto blend = (float) (0.5 - 0.5 * std::cos (juce::MathConstants<double>::pi * std::min (1.0, fade)));
        const auto a = line.read (moved (now, wobble)), b = line.read (moved (next, wobble));

        if (fade >= 1.0)
            now = next;

        return a + blend * (b - a);
    }

private:
    // Never more than half the time either way, so a short delay can't be moved past nothing.
    static double moved (double samples, double wobble) { return samples + std::clamp (wobble, -0.5 * samples, 0.5 * samples); }

    double now = 0.0, next = 0.0, wanted = 0.0, fade = 0.0, step = 0.0;
};

// 12 dB/oct Butterworth, low or high cut, whose frequency can move while it runs (a trapezoidal
// state variable filter, after Andrew Simper's published equations). Its gain is never over 1, so
// it can't make the loop grow.
struct Filter
{
    struct Shape
    {
        float a1 = 1.0f, a2 = 0.0f, a3 = 0.0f;

        explicit Shape (float g = 0.0f) : a1 (1.0f / (1.0f + g * (g + k))), a2 (g * a1), a3 (g * a2) {}
    };

    static constexpr float k = juce::MathConstants<float>::sqrt2;

    float low (float x, const Shape& s) { return run (x, s).second; }

    float high (float x, const Shape& s)
    {
        const auto [band, lowPass] = run (x, s);
        return x - k * band - lowPass;
    }

    void clear() { one = two = 0.0f; }

private:
    std::pair<float, float> run (float x, const Shape& s)
    {
        const auto v3 = x - two;
        const auto v1 = s.a1 * one + s.a2 * v3;
        const auto v2 = two + s.a2 * one + s.a3 * v3;
        one = 2.0f * v1 - one;
        two = 2.0f * v2 - two;
        return { v1, v2 };
    }

    float one = 0.0f, two = 0.0f;
};

class Engine
{
public:
    void prepare (double sampleRate)
    {
        rate = sampleRate;

        for (auto& s : sides)
        {
            s.line.prepare ((int) std::ceil ((longest + 0.01) * rate));
            s.tap.prepare (rate);
        }

        for (auto* v : { &feedback, &swap, &lowG, &lowIn, &highG, &highIn, &drive, &makeup, &depth, &width, &mix })
            v->reset (rate, 0.03);

        depth.reset (rate, 0.4); // moving the time bends the pitch: ease into it

        reset();
    }

    // Silence in the lines; the next settings apply at once.
    void reset()
    {
        for (auto& s : sides)
        {
            s.line.clear();
            s.low.clear();
            s.high.clear();
        }

        phase = 0.0;
        fresh = true;
    }

    // Audio thread, before each block. Everything moves smoothly to where it's told.
    void set (const Settings& s)
    {
        // Whole samples: a repeat is then a copy, not an interpolation that dulls a little each
        // time round. It's off by 1/96000 s at the most.
        const auto samples = [this] (double seconds) { return std::max (6.0, std::round (std::clamp (seconds, shortest, longest) * rate)); };
        const auto warp = [this] (float hz) { return (float) std::tan (juce::MathConstants<double>::pi * std::min ((double) hz / rate, 0.45)); };
        // The drive's curve: x / sqrt (1 + (g x)^2), g from 0 to 10, slowly at first.
        const auto g = 10.0f * std::pow (s.drive, 1.5f);

        const std::array<double, 2> times { samples (s.left), samples (s.right) };

        for (size_t i = 0; i < 2; ++i)
            fresh ? sides[i].tap.jump (times[i]) : sides[i].tap.set (times[i]);

        aim (feedback, s.feedback);
        aim (swap, s.pingPong ? 1.0f : 0.0f);
        aim (lowG, warp (s.lowCut));
        aim (highG, warp (s.highCut));
        aim (lowIn, s.lowCut > 20.01f ? 1.0f : 0.0f);
        aim (highIn, s.highCut < 19990.0f && (double) s.highCut < 0.45 * rate ? 1.0f : 0.0f);
        aim (drive, g);
        aim (makeup, std::pow (1.0f + g * g, 0.25f));
        aim (depth, (float) (modSeconds (s.modDepth, s.modRate) * rate));
        aim (width, s.width);
        aim (mix, s.mix);
        turn = juce::MathConstants<double>::twoPi * (double) s.modRate / rate;
        fresh = false;
    }

    // In place. right: null when mono.
    void process (float* left, float* right, int count)
    {
        for (int i = 0; i < count; ++i)
        {
            const float inL = left[i], inR = right != nullptr ? right[i] : inL;
            const auto deep = (double) depth.getNextValue();
            double wobbleL = 0.0, wobbleR = 0.0;

            if (deep > 0.0)
            {
                wobbleL = deep * std::sin (phase);
                wobbleR = deep * std::cos (phase); // a quarter turn ahead, so the sides move apart
            }

            if (phase += turn; phase >= juce::MathConstants<double>::twoPi)
                phase -= juce::MathConstants<double>::twoPi;

            if (lowG.isSmoothing() || highG.isSmoothing())
            {
                lowShape = Filter::Shape (lowG.getNextValue());
                highShape = Filter::Shape (highG.getNextValue());
            }

            const auto low = lowIn.getNextValue(), high = highIn.getNextValue(), hot = drive.getNextValue();

            const auto colour = [&] (Side& s, double wobble)
            {
                auto x = s.tap.read (s.line, wobble);

                // Bends loud sound only: quiet sound passes at a gain of 1 whatever the drive, so
                // the feedback stays what it says.
                x /= std::sqrt (1.0f + hot * hot * x * x);
                x += low * (s.low.high (x, lowShape) - x);
                return x + high * (s.high.low (x, highShape) - x);
            };

            const auto wetL = colour (sides[0], wobbleL), wetR = colour (sides[1], wobbleR);
            const auto back = feedback.getNextValue(), cross = swap.getNextValue();
            const auto mid = 0.5f * (inL + inR);

            // Ping-pong: everything goes in on the left, and each side feeds the other.
            sides[0].line.write (inL + cross * (mid - inL) + softClip (back * (wetL + cross * (wetR - wetL))));
            sides[1].line.write (inR - cross * inR + softClip (back * (wetR + cross * (wetL - wetR))));

            // Drive takes the peaks down; this brings the level back, outside the loop.
            const auto up = makeup.getNextValue(), narrow = 0.5f * (1.0f - width.getNextValue()) * (wetR - wetL), wet = mix.getNextValue();

            if (right != nullptr)
            {
                left[i] = inL + wet * (up * (wetL + narrow) - inL);
                right[i] = inR + wet * (up * (wetR - narrow) - inR);

                if (wet >= 1.0f)
                    left[i] = up * (wetL + narrow), right[i] = up * (wetR - narrow);
            }
            else
            {
                // Mono hears both sides of a ping-pong, and in stereo mode the left's time.
                const auto sum = up * (wetL + cross * wetR);
                left[i] = wet >= 1.0f ? sum : inL + wet * (sum - inL);
            }
        }
    }

private:
    using Smooth = juce::SmoothedValue<float>;

    struct Side
    {
        Line line;
        Tap tap;
        Filter low, high;
    };

    void aim (Smooth& v, float to)
    {
        if (fresh)
            v.setCurrentAndTargetValue (to);
        else
            v.setTargetValue (to);

        if (fresh && &v == &lowG)
            lowShape = Filter::Shape (to);
        if (fresh && &v == &highG)
            highShape = Filter::Shape (to);
    }

    std::array<Side, 2> sides;
    Smooth feedback, swap, lowG, lowIn, highG, highIn, drive, makeup, depth, width, mix;
    Filter::Shape lowShape, highShape;
    double rate = 48000.0, phase = 0.0, turn = 0.0;
    bool fresh = true;
};
} // namespace taw::stock::delay
