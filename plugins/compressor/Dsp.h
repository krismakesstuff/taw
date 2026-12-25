#pragma once

#include <juce_dsp/juce_dsp.h>

#include <array>
#include <atomic>
#include <cmath>

// A feed-forward compressor: the level of what the detector hears, in dB, through a static curve
// to a gain reduction in dB, smoothed by attack and release, applied to every channel alike.
// The curve and the order (smooth the reduction, in dB) are the ones recommended in Giannoulis,
// Massberg and Reiss, "Digital Dynamic Range Compressor Design", JAES 60(6), 2012. No latency.
namespace taw::stock::compressor
{
// The static curve: how much a steady level is turned down.
struct Curve
{
    float threshold = -20.0f, ratio = 4.0f, knee = 6.0f;

    // In dB, positive. The knee is a parabola across threshold +/- knee/2 that meets the straight
    // lines on both sides at the same height and slope.
    float reduction (float levelDb) const
    {
        const float over = levelDb - threshold, slope = 1.0f - 1.0f / ratio;

        if (over <= -0.5f * knee)
            return 0.0f;

        if (over < 0.5f * knee)
            return slope * juce::square (over + 0.5f * knee) / (2.0f * knee);

        return slope * over;
    }

    // Auto Makeup: half of what the curve takes off a full-scale signal, in dB. A fixed estimate:
    // it follows threshold, ratio and knee, never the sound, so it can't pump. Half, because most
    // music sits below full scale and is turned down less than its peaks are. (-20 dB, 4:1: +7.5 dB)
    float autoMakeup() const { return 0.5f * reduction (0.0f); }
};

// What the window draws: the detector's level and the reduction, the most in each 10 ms. A ring
// the audio thread writes and any number of windows read, without locks.
class History
{
public:
    static constexpr int size = 512;

    void write (float levelDb, float reductionDb)
    {
        const auto at = count.load (std::memory_order_relaxed);
        levels[at % size].store (levelDb, std::memory_order_relaxed);
        reductions[at % size].store (reductionDb, std::memory_order_relaxed);
        count.store (at + 1, std::memory_order_release);
    }

    juce::uint32 written() const { return count.load (std::memory_order_acquire); }
    float level (juce::uint32 index) const { return levels[index % size].load (std::memory_order_relaxed); }
    float reduction (juce::uint32 index) const { return reductions[index % size].load (std::memory_order_relaxed); }

private:
    std::array<std::atomic<float>, size> levels {}, reductions {};
    std::atomic<juce::uint32> count { 0 };
};

struct Settings
{
    Curve curve;
    float attackMs = 10.0f, releaseMs = 120.0f;
    float lowCutHz = 0.0f; // of the detector; 0: off
    float makeupDb = 0.0f;
    bool autoMakeup = false;
    float mix = 1.0f;
    bool external = false; // the detector hears the key
};

class Compressor
{
public:
    static constexpr float silenceDb = -120.0f;

    void prepare (double sampleRate, int maxBlock, const Settings& s)
    {
        rate = sampleRate;
        lowCut.prepare ({ sampleRate, (juce::uint32) maxBlock, 2 });
        lowCut.setType (juce::dsp::StateVariableTPTFilterType::highpass);
        lowCut.setResonance (juce::MathConstants<float>::sqrt2 * 0.5f); // Butterworth, 12 dB/oct
        lowCutHz = 0.0f;
        columnLength = juce::jmax (1, juce::roundToInt (sampleRate * 0.01));

        for (auto* v : { &threshold, &ratio, &knee, &makeup, &mix })
            v->reset (sampleRate, 0.02);

        aim (s);

        for (auto* v : { &threshold, &ratio, &knee, &makeup, &mix })
            v->setCurrentAndTargetValue (v->getTargetValue());

        reset();
    }

    // Audio in place. key: what the detector hears when external is on, 1 or 2 channels whatever
    // audio has. With none (the host has that input off) the detector hears silence, so nothing is
    // turned down: the main signal is never used in the key's place.
    void process (juce::AudioBuffer<float>& audio, const juce::AudioBuffer<float>& key, const Settings& s, History& history)
    {
        aim (s);

        // A number that isn't one, from a plugin before this one, mustn't stay in here for ever.
        if (! std::isfinite (held) || ! std::isfinite (smoothed))
            reset();

        const auto& heard = s.external ? key : audio;
        const int channels = audio.getNumChannels(), ears = juce::jmin (2, heard.getNumChannels()), n = audio.getNumSamples();

        if (s.external != wasExternal || (s.lowCutHz > 0.0f && lowCutHz <= 0.0f))
            lowCut.reset(); // what's in it is old, or another signal's

        if (s.lowCutHz > 0.0f && ! juce::exactlyEqual (s.lowCutHz, lowCutHz))
            lowCut.setCutoffFrequency (s.lowCutHz);

        wasExternal = s.external;
        lowCutHz = s.lowCutHz;
        const double attack = coefficient (s.attackMs), release = coefficient (s.releaseMs);

        for (int i = 0; i < n; ++i)
        {
            // Stereo is linked: the louder side decides, and both get the same gain.
            float peak = 0.0f;

            for (int c = 0; c < ears; ++c)
            {
                auto x = heard.getSample (c, i);

                if (lowCutHz > 0.0f)
                    x = lowCut.processSample (c, x);

                peak = juce::jmax (peak, std::abs (x));
            }

            const float level = peak > 1.0e-6f ? 20.0f * std::log10 (peak) : silenceDb;
            const Curve curve { threshold.getNextValue(), ratio.getNextValue(), knee.getNextValue() };
            const auto wanted = (double) curve.reduction (level);

            // The most reduction wanted lately, falling at the release's rate, carries it from one
            // peak of a wave to the next. Without it the smoothing below would settle well short of
            // the curve. What is applied rises to that at the attack's rate and falls with it.
            // Attack and release are both time constants: 63% of the way there, in dB.
            held = juce::jmax (wanted, held + (wanted - held) * release);
            smoothed = held > smoothed ? smoothed + (held - smoothed) * attack : held;

            const float wet = juce::Decibels::decibelsToGain (makeup.getNextValue() - (float) smoothed, -1000.0f);
            const float gain = 1.0f + mix.getNextValue() * (wet - 1.0f);

            for (int c = 0; c < channels; ++c)
                audio.getWritePointer (c)[i] *= gain;

            columnLevel = juce::jmax (columnLevel, level);
            columnReduction = juce::jmax (columnReduction, (float) smoothed);

            if (++columnAt >= columnLength)
            {
                history.write (columnLevel, columnReduction);
                startColumn();
            }
        }
    }

private:
    // Knobs glide over 20 ms, so turning one doesn't click.
    void aim (const Settings& s)
    {
        threshold.setTargetValue (s.curve.threshold);
        ratio.setTargetValue (s.curve.ratio);
        knee.setTargetValue (s.curve.knee);
        mix.setTargetValue (s.mix);

        // Auto Makeup makes up for what the signal's own level loses. A key says nothing about
        // that, and with none playing it would just be louder, so external leaves it out.
        makeup.setTargetValue (s.makeupDb + (s.autoMakeup && ! s.external ? s.curve.autoMakeup() : 0.0f));
    }

    void reset()
    {
        held = smoothed = 0.0;
        lowCut.reset();
        startColumn();
    }

    void startColumn()
    {
        columnAt = 0;
        columnLevel = silenceDb;
        columnReduction = 0.0f;
    }

    double coefficient (float ms) const { return 1.0 - std::exp (-1000.0 / ((double) ms * rate)); }

    double rate = 48000.0;
    juce::dsp::StateVariableTPTFilter<float> lowCut;
    float lowCutHz = 0.0f;
    bool wasExternal = false;
    juce::SmoothedValue<float> threshold, ratio, knee, makeup, mix;
    double held = 0.0, smoothed = 0.0; // dB. Doubles: at 192 kHz a long release moves by less than a float can hold
    int columnLength = 480, columnAt = 0;
    float columnLevel = silenceDb, columnReduction = 0.0f;
};
} // namespace taw::stock::compressor
