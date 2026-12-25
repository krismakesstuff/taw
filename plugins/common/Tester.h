#pragma once

#include "StockPlugin.h"

#include <cstdio>

// For a plugin's own tests (Tests.cpp), run by its check program after the ones every stock
// plugin gets (Check.cpp).
namespace taw::stock
{
struct Tester
{
    int failures = 0, passed = 0;

    void check (bool ok, const juce::String& what)
    {
        ++(ok ? passed : failures);

        if (! ok)
            std::printf ("FAILED: %s\n", what.toRawUTF8());
    }

    void near (double got, double want, double within, const juce::String& what)
    {
        check (std::abs (got - want) <= within, what + ": " + juce::String (got, 3) + ", expected " + juce::String (want, 3) + " +/- " + juce::String (within, 3));
    }
};

// Runs a plugin offline as a host would.
struct Rig
{
    explicit Rig (double sampleRate = 48000.0, int block = 512, int channels = 2, bool sidechain = false);

    StockPlugin& operator*() const { return *plugin; }
    StockPlugin* operator->() const { return plugin.get(); }

    // Runs a typed line; false (and says so) if the plugin refused it.
    bool type (const juce::String& line);

    // In place, any length, cut into blocks. key: the sidechain (Rig made with sidechain).
    void run (juce::AudioBuffer<float>& audio, const juce::AudioBuffer<float>* key = nullptr);

    // An instrument: this much sound, with these messages at the samples given.
    juce::AudioBuffer<float> play (double seconds, const juce::MidiBuffer& = {});

    // audio, delayed by what the plugin reports taken off: the same length, lined up.
    juce::AudioBuffer<float> runAligned (const juce::AudioBuffer<float>& audio);

    std::unique_ptr<StockPlugin> plugin;
    const double rate;
    const int blockSize;
};

juce::AudioBuffer<float> sine (double rate, double hz, double seconds, float gainDb, int channels = 2);
juce::AudioBuffer<float> noise (double rate, double seconds, float gainDb, int channels = 2, int seed = 1);
double rmsDb (const juce::AudioBuffer<float>&, int from, int length, int channel = 0);
double peakDb (const juce::AudioBuffer<float>&, int from, int length);
double toneDb (const juce::AudioBuffer<float>&, double rate, double hz, int from, int length, int channel = 0); // one frequency's peak level

// Each plugin's Tests.cpp has this.
void pluginTests (Tester&);
} // namespace taw::stock
