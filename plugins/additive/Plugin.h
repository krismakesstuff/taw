#pragma once

#include "Dsp.h"
#include "StockPlugin.h"

namespace taw::stock
{
class AdditivePlugin final : public StockPlugin
{
public:
    AdditivePlugin();

    void prepare (double sampleRate, int maxBlock) override;
    void process (juce::AudioBuffer<float>&, const juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void reset() override { resetWanted = true; }
    double getTailLengthSeconds() const override;
    std::unique_ptr<juce::Component> createDisplay() override;
    int displayHeight() const override { return 170; }

    additive::Settings settings() const; // the controls as they are; any thread
    const additive::Engine& engine() const { return synth; }

private:
    using Raw = const std::atomic<float>*;

    struct OscParams
    {
        Raw wave, partials, tilt, oddEven, stretch, coarse, fine, level;
    };

    struct Times
    {
        Raw attack, decay, sustain, release;
    };

    OscParams osc[additive::oscillators];
    Raw brightness, brightEnv;
    Times amp, bright;
    Raw lfoRate, lfoDepth, lfoTo, unison, detune, spread, voices, glide, velocity, output;

    additive::Engine synth;
    std::atomic<bool> resetWanted { false };
};
} // namespace taw::stock
