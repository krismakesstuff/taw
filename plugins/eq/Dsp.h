#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <cmath>
#include <vector>

// taw EQ's sound: two Butterworth cuts and four bands, each a chain of second-order sections.
//
// A section is a state-variable filter with trapezoidal integrators (the "TPT" form; equations as
// in Andrew Simper's paper "Solving the continuous SVF equations using trapezoidal integration").
// Its response is the same as the usual bilinear biquad's (JUCE's and the RBJ cookbook's), but its
// state can't grow however fast its coefficients move, so it can be swept without clicks.
namespace taw::stock::eq
{
constexpr int numBands = 4;

enum class Type { bell, lowShelf, highShelf, notch };

struct Band
{
    bool on = true;
    Type type = Type::bell;
    float freq = 1000.0f, gain = 0.0f, q = 0.71f;
};

struct Cut
{
    bool on = false;
    float freq = 80.0f;
    int sections = 2; // 1, 2 or 4: 12, 24 or 48 dB/oct
};

struct Settings
{
    Cut low, high;
    std::array<Band, (size_t) numBands> bands;
    float output = 0.0f;
};

// What a section does, in terms that can be glided between without anything odd on the way: out =
// m0 * in + c1 * band + m2 * low, with band peaking at 1 whatever the Q. (1, 0, 0) leaves the
// signal alone, so on and off, the type and the slope all glide like the rest.
struct Shape
{
    double logG = 0.0, logK = 0.0; // the frequency, warped (tan (pi f / rate)), and 1 / Q
    double m0 = 1.0, c1 = 0.0, m2 = 0.0;

    bool flat() const { return juce::exactlyEqual (m0, 1.0) && juce::exactlyEqual (c1, 0.0) && juce::exactlyEqual (m2, 0.0); }

    // Gain in dB at the frequency whose tan (pi f / rate) is t.
    double db (double t) const
    {
        if (flat())
            return 0.0;

        const double w = t * std::exp (-logG), k = std::exp (logK);
        const double re = 1.0 - w * w, im = k * w;
        const double numRe = m0 * re + m2, numIm = m0 * im + c1 * k * w;
        return 10.0 * std::log10 (juce::jmax (1.0e-30, (numRe * numRe + numIm * numIm) / juce::jmax (1.0e-30, re * re + im * im)));
    }
};

// Above this much of the sample rate a frequency is held there: tan goes to infinity at a half.
constexpr double highest = 0.49;

inline double warp (double freq, double rate) { return std::tan (juce::MathConstants<double>::pi * juce::jlimit (1.0e-6, highest, freq / rate)); }

// A shelf rings at its corner as Q rises: +18 dB at Q 18 would be a hump of over 40 dB. Q goes no
// higher than this for shelves; bells and notches use all of it.
constexpr double shelfQ = 2.0;

inline Shape shapeOf (const Band& b, double rate)
{
    Shape s;
    const double a = std::pow (10.0, (double) b.gain / 40.0); // the square root of the gain
    s.logG = std::log (warp (b.freq, rate));
    s.logK = -std::log (b.type == Type::lowShelf || b.type == Type::highShelf ? juce::jmin (shelfQ, (double) b.q) : (double) b.q);

    if (! b.on)
        return s;

    switch (b.type)
    {
        case Type::bell:
            s.logK -= std::log (a);
            s.c1 = a * a - 1.0;
            break;
        case Type::lowShelf:
            s.logG -= 0.5 * std::log (a);
            s.c1 = a - 1.0;
            s.m2 = a * a - 1.0;
            break;
        case Type::highShelf:
            s.logG += 0.5 * std::log (a);
            s.m0 = a * a;
            s.c1 = (1.0 - a) * a;
            s.m2 = 1.0 - a * a;
            break;
        case Type::notch:
        default:
            s.c1 = -1.0;
            break;
    }

    return s;
}

constexpr int cutSections = 4; // enough for 48 dB/oct

// One section of a Butterworth cut: its poles are spread evenly round a half circle, so the
// sections differ only in Q. Those past the slope chosen do nothing.
inline Shape shapeOf (const Cut& c, bool low, int section, double rate)
{
    Shape s;
    const int used = juce::jlimit (1, cutSections, c.sections), i = juce::jmin (section, used - 1);
    s.logG = std::log (warp (c.freq, rate));
    s.logK = std::log (2.0 * std::cos (juce::MathConstants<double>::pi * (2 * i + 1) / (4.0 * used)));

    if (! c.on || section >= used)
        return s;

    if (low)
        s.c1 = -1.0, s.m2 = -1.0; // what's left without the band and the low: the high
    else
        s.m0 = 0.0, s.m2 = 1.0;

    return s;
}

// Every section, in the order the sound goes through them.
constexpr int numSections = 2 * cutSections + numBands;
constexpr int firstBand = cutSections, firstHighCut = cutSections + numBands;
using Shapes = std::array<Shape, (size_t) numSections>;

inline Shapes shapesOf (const Settings& s, double rate)
{
    Shapes all;

    for (int i = 0; i < cutSections; ++i)
    {
        all[(size_t) i] = shapeOf (s.low, true, i, rate);
        all[(size_t) (firstHighCut + i)] = shapeOf (s.high, false, i, rate);
    }

    for (int i = 0; i < numBands; ++i)
        all[(size_t) (firstBand + i)] = shapeOf (s.bands[(size_t) i], rate);

    return all;
}

//==============================================================================
class Section
{
public:
    static constexpr int period = 16; // samples between one point of a glide and the next

    void snap (const Shape& s)
    {
        now = halfway = target = s;
        c = to = coefs (s);
        moving = ramping = false;
        clear();
    }

    void aim (const Shape& s)
    {
        if (! busy() && now.flat()) // it can't be heard: start where it's wanted, not where it was
        {
            now.logG = s.logG, now.logK = s.logK;
            halfway = now;
            c = to = coefs (now);
            clear();

            if (s.flat())
                return;
        }

        target = s;
        moving = true;
        arrived = false;
    }

    // Every `period` samples while anything's busy. amount: how much of the way to go this time.
    // Two smoothers, one after the other, so a glide starts gently too: one alone sets off at full
    // speed, and on a big jump that corner can be heard.
    void step (double amount)
    {
        if (std::exchange (ramping, false))
        {
            c = to;

            if (arrived)
            {
                moving = false;

                if (now.flat())
                    clear();
            }
        }

        if (! moving)
            return;

        arrived = true;

        for (const auto part : { &Shape::logG, &Shape::logK, &Shape::m0, &Shape::c1, &Shape::m2 })
        {
            halfway.*part += (target.*part - halfway.*part) * amount;
            now.*part += (halfway.*part - now.*part) * amount;
            arrived = arrived && std::abs (target.*part - now.*part) < 1.0e-6 && std::abs (target.*part - halfway.*part) < 1.0e-6;
        }

        if (arrived)
            now = halfway = target;

        to = coefs (now);
        const double part = 1.0 / period;
        change = { (to.g - c.g) * part, (to.k - c.k) * part, (to.m0 - c.m0) * part, (to.m1 - c.m1) * part, (to.m2 - c.m2) * part };
        ramping = true;
    }

    bool busy() const { return moving || ramping; }

    void process (double* const* channels, int numChannels, int n)
    {
        if (! ramping && now.flat())
            return;

        if (ramping)
        {
            for (int ch = 0; ch < numChannels; ++ch)
            {
                auto v = c;

                for (int i = 0; i < n; ++i)
                {
                    v.g += change.g, v.k += change.k, v.m0 += change.m0, v.m1 += change.m1, v.m2 += change.m2;
                    channels[ch][i] = tick (channels[ch][i], state[(size_t) ch], v, 1.0 / (1.0 + v.g * (v.g + v.k)));
                }
            }

            c.g += change.g * n, c.k += change.k * n, c.m0 += change.m0 * n, c.m1 += change.m1 * n, c.m2 += change.m2 * n;
            return;
        }

        const auto v = c;
        const double a1 = 1.0 / (1.0 + v.g * (v.g + v.k));

        for (int ch = 0; ch < numChannels; ++ch)
        {
            auto s = state[(size_t) ch];

            for (int i = 0; i < n; ++i)
                channels[ch][i] = tick (channels[ch][i], s, v, a1);

            state[(size_t) ch] = s;
        }
    }

    // If something not a number came in, forget it, or it would never leave.
    void heal()
    {
        for (const auto& s : state)
            if (! std::isfinite (s.a + s.b))
                return clear();
    }

    void clear() { state = {}; }

private:
    struct Coefs { double g = 1.0, k = 1.0, m0 = 1.0, m1 = 0.0, m2 = 0.0; };
    struct State { double a = 0.0, b = 0.0; };

    static Coefs coefs (const Shape& s)
    {
        const double k = std::exp (s.logK);
        return { std::exp (s.logG), k, s.m0, s.c1 * k, s.m2 };
    }

    static double tick (double in, State& s, const Coefs& v, double a1)
    {
        const double a2 = v.g * a1, a3 = v.g * a2;
        const double x = in - s.b, band = a1 * s.a + a2 * x, low = s.b + a2 * s.a + a3 * x;
        s.a = 2.0 * band - s.a;
        s.b = 2.0 * low - s.b;
        return v.m0 * in + v.m1 * band + v.m2 * low;
    }

    Shape now, halfway, target;
    Coefs c, to, change;
    std::array<State, 2> state;
    bool moving = false, ramping = false, arrived = false;
};

//==============================================================================
class Eq
{
public:
    void prepare (double sampleRate, int maxBlock, const Settings& s)
    {
        rate = sampleRate;
        glide = 1.0 - std::exp (-Section::period / (0.006 * rate)); // two smoothers of 6 ms each

        for (auto& w : work)
            w.assign ((size_t) juce::jmax (Section::period, maxBlock), 0.0);

        const auto shapes = shapesOf (s, rate);

        for (size_t i = 0; i < sections.size(); ++i)
            sections[i].snap (shapes[i]);

        gain = gainTo = gainHalfway = gainTarget = juce::Decibels::decibelsToGain ((double) s.output);
        left = 0;
    }

    void set (const Settings& s) // audio thread, when something has changed
    {
        const auto shapes = shapesOf (s, rate);

        for (size_t i = 0; i < sections.size(); ++i)
            sections[i].aim (shapes[i]);

        gainTarget = juce::Decibels::decibelsToGain ((double) s.output);
    }

    void clear()
    {
        for (auto& s : sections)
            s.clear();
    }

    void process (juce::AudioBuffer<float>& audio)
    {
        const int numChannels = juce::jmin (2, audio.getNumChannels());

        for (int at = 0; at < audio.getNumSamples();)
        {
            if (left == 0)
                step();

            // While nothing glides, a whole block at once, and the next glide starts at once.
            const bool gliding = busy();
            int n = juce::jmin (audio.getNumSamples() - at, (int) work[0].size());

            if (gliding)
                n = juce::jmin (n, left);

            run (audio, numChannels, at, n);
            left = gliding ? left - n : 0;
            at += n;
        }

        for (auto& s : sections)
            s.heal();
    }

private:
    bool busy() const
    {
        for (const auto& s : sections)
            if (s.busy())
                return true;

        return ! juce::exactlyEqual (gain, gainTarget);
    }

    void step()
    {
        left = Section::period;
        gain = gainTo;

        for (auto& s : sections)
            s.step (glide);

        gainHalfway += (gainTarget - gainHalfway) * glide;
        gainTo += (gainHalfway - gainTo) * glide;

        if (std::abs (gainTarget - gainTo) < 1.0e-6 && std::abs (gainTarget - gainHalfway) < 1.0e-6)
            gainTo = gainHalfway = gainTarget;

        gainChange = (gainTo - gain) / Section::period;
    }

    void run (juce::AudioBuffer<float>& audio, int numChannels, int at, int n)
    {
        std::array<double*, 2> channels { work[0].data(), work[1].data() };

        for (int ch = 0; ch < numChannels; ++ch)
        {
            const auto* in = audio.getReadPointer (ch, at);

            for (int i = 0; i < n; ++i)
                channels[(size_t) ch][i] = (double) in[i];
        }

        for (auto& s : sections)
            s.process (channels.data(), numChannels, n);

        for (int ch = 0; ch < numChannels; ++ch)
        {
            auto* out = audio.getWritePointer (ch, at);
            auto g = gain;

            for (int i = 0; i < n; ++i)
            {
                g += gainChange;
                out[i] = (float) (channels[(size_t) ch][i] * g);
            }
        }

        gain += gainChange * n;
    }

    double rate = 48000.0, glide = 1.0;
    double gain = 1.0, gainTo = 1.0, gainHalfway = 1.0, gainTarget = 1.0, gainChange = 0.0;
    int left = 0; // samples until the next step
    std::array<Section, (size_t) numSections> sections;
    std::array<std::vector<double>, 2> work;
};

//==============================================================================
// The last of the output, for the display: the audio thread writes over the oldest, the window
// reads the newest. A read that overlaps a write is a slightly wrong picture, no more.
class Recent
{
public:
    static constexpr juce::uint32 size = 1u << 15;

    void write (const juce::AudioBuffer<float>& audio)
    {
        const int channels = juce::jmin (2, audio.getNumChannels()), n = audio.getNumSamples();
        auto at = position.load (std::memory_order_relaxed);

        for (int i = 0; i < n; ++i)
        {
            float x = 0.0f;

            for (int c = 0; c < channels; ++c)
                x += audio.getReadPointer (c)[i];

            samples[at++ % size].store (x / (float) juce::jmax (1, channels), std::memory_order_relaxed);
        }

        position.store (at, std::memory_order_release);
    }

    juce::uint32 written() const { return position.load (std::memory_order_acquire); }

    void read (float* out, int n) const // the last n (half of size at most)
    {
        auto at = written() - (juce::uint32) n;

        for (int i = 0; i < n; ++i)
            out[i] = samples[at++ % size].load (std::memory_order_relaxed);
    }

private:
    std::array<std::atomic<float>, size> samples {};
    std::atomic<juce::uint32> position { 0 };
};
} // namespace taw::stock::eq
