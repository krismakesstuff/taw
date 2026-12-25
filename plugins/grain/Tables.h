#pragma once

#include <juce_dsp/juce_dsp.h>

#include <array>
#include <cmath>
#include <complex>
#include <iterator>
#include <vector>

// The wavetables of taw Grain: half are made here, half come from Waves.bin (tools/build_waves.py).
// Each frame is one cycle. Every frame of a table has its harmonics in the same phases and the same
// RMS level, so blending neighbours neither cancels nor changes the loudness.
//
// Each frame is kept at several bandwidths, half an octave apart, so that a note of any pitch has one
// that holds everything audible and folds nothing back below 20 kHz.
namespace taw::grain
{
class Bank
{
public:
    static constexpr int levels = 18, mostHarmonics = 512;

    struct Table
    {
        int frames = 0;
        std::array<std::vector<float>, (size_t) levels> data; // frames one after another, each stride (level) long
        std::vector<float> picture;                           // each frame in pictureSize points, peak 1, for the display
    };

    static constexpr int pictureSize = 128;

    static juce::StringArray names()
    {
        return { "Saw to Square", "Pulse Width", "Harmonic Sweep", "Vowels", "FM", "Hard Sync",
                 "Voice", "Strings", "Reeds", "Organ", "Piano", "Hand Drawn" };
    }

    static int harmonics (int level) // 512 down to 1
    {
        static constexpr int all[] { 512, 362, 256, 181, 128, 90, 64, 45, 32, 22, 16, 11, 8, 5, 4, 3, 2, 1 };
        static_assert (std::size (all) == (size_t) levels);
        return all[level];
    }

    // At least 4 points for each cycle of the highest harmonic, usually 8 or more: read with a cubic.
    static int sizeBits (int level)
    {
        const int h = harmonics (level);
        return h > 181 ? 11 : h > 90 ? 10 : h > 45 ? 9 : 8;
    }

    // A sample before the cycle and two after, for the cubic.
    static int stride (int level) { return (1 << sizeBits (level)) + 3; }

    Bank (const void* waves, int size)
    {
        for (int t = 0; t < 6; ++t)
            tables.push_back (build (made (t)));

        const auto* bytes = static_cast<const juce::uint8*> (waves);
        const int count = size > 0 ? bytes[0] : 0;
        int at = 1 + count;

        for (int t = 0; t < count && at <= size; ++t)
        {
            std::vector<Spectrum> frames;

            for (int f = 0; f < bytes[1 + t] && at + stored <= size; ++f, at += stored)
            {
                Spectrum s;

                for (int h = 0; h < stored; ++h)
                    if (const auto b = bytes[at + h]; b > 0)
                        s[(size_t) h] = { 0.0f, std::pow (10.0f, ((float) b - 255.0f) * 0.375f / 20.0f) };

                frames.push_back (s);
            }

            tables.push_back (build (frames));
        }

        jassert ((int) tables.size() == names().size());
    }

    const Table& operator[] (int i) const { return tables[(size_t) juce::jlimit (0, (int) tables.size() - 1, i)]; }
    int size() const { return (int) tables.size(); }

private:
    static constexpr int stored = 255; // harmonics a frame in Waves.bin

    // Harmonics 1 to 512: how much cosine (real) and sine (imaginary).
    struct Spectrum : std::array<std::complex<float>, (size_t) mostHarmonics>
    {
        Spectrum() { fill ({}); }
    };

    static std::vector<Spectrum> made (int which)
    {
        constexpr float pi = juce::MathConstants<float>::pi;
        const int frames = which == 0 ? 16 : which == 5 ? 64 : 32;
        std::vector<Spectrum> out;

        for (int f = 0; f < frames; ++f)
        {
            const float x = (float) f / (float) (frames - 1);
            Spectrum s;

            if (which == 4) // FM: a sine bent by another at three times its pitch, more and more
                s = analyse ([x] (float p) { return std::sin (2.0f * pi * p + 5.0f * x * std::sin (6.0f * pi * p)); });
            else if (which == 5) // hard sync: a saw restarted each cycle; fading over the cycle keeps the note's own pitch in it
                s = analyse ([r = std::pow (8.0f, x)] (float p) { return (2.0f * (p * r - std::floor (p * r)) - 1.0f) * (1.0f - p); });
            else
                for (int i = 0; i < mostHarmonics; ++i)
                {
                    const auto n = (float) (i + 1);

                    if (which == 0) // the even harmonics fade out
                        s[(size_t) i] = { 0.0f, (i % 2 == 0 ? 1.0f : 1.0f - x) / n };
                    else if (which == 1) // 50% to 3%
                        s[(size_t) i] = { std::sin (pi * n * (0.5f - 0.47f * x)) / n, 0.0f };
                    else if (which == 2) // a hump of harmonics climbing from the 1st to the 32nd, over a quiet fundamental
                    {
                        const float octaves = std::log2 (n) - 5.0f * x;
                        s[(size_t) i] = { 0.0f, std::exp (-4.0f * octaves * octaves) + (i == 0 ? 0.25f : 0.0f) };
                    }
                    else
                        s[(size_t) i] = { 0.0f, vowel (x, 130.0f * n) + 0.1f / (n * n) };
                }

            out.push_back (s);
        }

        return out;
    }

    // Oo, oh, ah, eh, ee: three resonances each, as a voice at about C3 has them.
    static float vowel (float x, float hz)
    {
        static constexpr float formants[5][3] { { 300, 870, 2240 }, { 570, 840, 2410 }, { 730, 1090, 2440 }, { 530, 1840, 2480 }, { 270, 2290, 3010 } };
        static constexpr float widths[3] { 90, 110, 160 }, gains[3] { 1.0f, 0.6f, 0.35f };
        const int from = juce::jmin (3, (int) (x * 4.0f));
        const float between = x * 4.0f - (float) from;
        float sum = 0.0f;

        for (int i = 0; i < 3; ++i)
        {
            const float centre = formants[from][i] * std::pow (formants[from + 1][i] / formants[from][i], between);
            const float away = (hz - centre) / widths[i];
            sum += gains[i] / (1.0f + away * away);
        }

        return sum;
    }

    template <typename Wave>
    static Spectrum analyse (Wave&& wave)
    {
        constexpr int order = 13, n = 1 << order;
        static const juce::dsp::FFT fft (order);
        std::vector<float> d ((size_t) n * 2, 0.0f);

        for (int i = 0; i < n; ++i)
            d[(size_t) i] = wave ((float) i / (float) n);

        fft.performRealOnlyForwardTransform (d.data(), true);
        Spectrum s;

        for (int h = 1; h <= mostHarmonics; ++h)
            s[(size_t) h - 1] = { d[(size_t) h * 2], -d[(size_t) h * 2 + 1] };

        return s;
    }

    static Table build (std::vector<Spectrum> spectra)
    {
        Table t;
        t.frames = (int) spectra.size();

        for (auto& s : spectra) // every frame at an RMS of 1
        {
            float power = 0.0f;

            for (const auto& c : s)
                power += std::norm (c) * 0.5f;

            for (auto& c : s)
                c /= std::sqrt (juce::jmax (power, 1.0e-12f));
        }

        for (int level = 0; level < levels; ++level)
        {
            const int bits = sizeBits (level), n = 1 << bits, step = stride (level);
            const juce::dsp::FFT fft (bits);
            std::vector<float> d ((size_t) n * 2);
            auto& data = t.data[(size_t) level];
            data.resize ((size_t) (step * t.frames));

            for (int f = 0; f < t.frames; ++f)
            {
                std::fill (d.begin(), d.end(), 0.0f);

                for (int h = 1; h <= harmonics (level); ++h)
                {
                    const auto c = spectra[(size_t) f][(size_t) h - 1] * (float) n * 0.5f;
                    d[(size_t) h * 2] = c.real(), d[(size_t) h * 2 + 1] = -c.imag();
                    d[(size_t) (n - h) * 2] = c.real(), d[(size_t) (n - h) * 2 + 1] = c.imag();
                }

                fft.performRealOnlyInverseTransform (d.data());
                auto* to = data.data() + f * step;
                std::copy_n (d.begin(), n, to + 1);
                to[0] = to[n], to[n + 1] = to[1], to[n + 2] = to[2];
            }
        }

        // Drawn from a level with 32 harmonics: 256 points, every other one.
        constexpr int drawn = 8;
        static_assert (pictureSize == 128);

        for (int f = 0; f < t.frames; ++f)
        {
            const auto* from = t.data[drawn].data() + f * stride (drawn) + 1;
            float peak = 1.0e-6f;

            for (int i = 0; i < 256; ++i)
                peak = juce::jmax (peak, std::abs (from[i]));

            for (int i = 0; i < pictureSize; ++i)
                t.picture.push_back (from[i * 2] / peak);
        }

        return t;
    }

    std::vector<Table> tables;
};
} // namespace taw::grain
