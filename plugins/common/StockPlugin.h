#pragma once

#include "Params.h"

#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <map>
#include <optional>
#include <unordered_map>

// What every stock plugin is built on (docs/plan-stock-plugins.md): its parameters declared in a
// list, presets embedded as JSON, the typed command language, undo, state, and a window laid out
// from the list. A plugin adds its DSP and, if it likes, a display.
namespace taw::stock
{
struct Preset
{
    juce::String id, name, category;
    std::map<juce::String, float> values; // by parameter id, in real units; the rest are defaults
};

struct Reply
{
    bool ok = true;
    juce::String text;
};

class StockPlugin : public juce::AudioProcessor
{
public:
    struct Info
    {
        juce::String name;         // "taw EQ"
        bool instrument = false;
        bool sidechain = false;    // a second input, "Sidechain", off until the host turns it on
        const char* presets = nullptr; // presets.json, embedded
        int presetsSize = 0;
    };

    StockPlugin (Info, std::vector<Param>);
    ~StockPlugin() override;

    // For the plugin to write ------------------------------------------------------------------
    // Message thread, audio stopped. Call setLatencySamples here (or from the message thread).
    virtual void prepare (double sampleRate, int maxBlock) = 0;

    // Audio thread: in place, 1 or 2 channels (an instrument: 2, cleared). sidechain: its channels,
    // or none when the host has it off. No allocation, locks or logging. Denormals are off.
    virtual void process (juce::AudioBuffer<float>& audio, const juce::AudioBuffer<float>& sidechain, juce::MidiBuffer&) = 0;
    void reset() override {}

    // Drawn above the controls (a curve, a meter); none by default. Height in displayHeight.
    virtual std::unique_ptr<juce::Component> createDisplay() { return nullptr; }
    virtual int displayHeight() const { return 180; }

    // A typed line of the plugin's own ("reset max"), asked before the shared ones: nothing when
    // it isn't one. For what its display does that isn't a parameter. Message thread.
    virtual std::optional<Reply> command (const juce::String& line) { juce::ignoreUnused (line); return std::nullopt; }

    // Parameters -------------------------------------------------------------------------------
    // Look one up once (in the constructor) and keep the reference: reading it is one atomic load,
    // in real units, from any thread. An id that isn't there stops a debug build.
    const std::atomic<float>& raw (const juce::String& id) const;

    const std::vector<Param>& params() const { return list; }
    int indexOf (const juce::String& id) const; // -1: none

    // Message thread. set is one undo step, and tells the host, unless between begin and end
    // (a drag), which are one step together.
    float get (int index) const;
    void set (int index, float value);
    void beginDrag (int index);
    void endDrag (int index);
    void nudge (int index, double steps); // a step: 1 dB, a semitone, 1%, the next choice...
    juce::String textOf (int index) const;

    // Presets ----------------------------------------------------------------------------------
    const std::vector<Preset>& presets() const { return bank; }
    bool loadPreset (const juce::String& id); // one undo step
    int currentPreset() const;                // -1: none loaded
    bool presetChanged() const;               // edited since it was loaded

    // The command language: one line, as taw's (help lists it). Message thread.
    Reply run (const juce::String& line);
    bool undo();
    bool redo();

    // AudioProcessor ---------------------------------------------------------------------------
    const juce::String getName() const final { return info.name; }
    bool acceptsMidi() const final { return info.instrument; }
    bool producesMidi() const final { return false; }
    double getTailLengthSeconds() const override { return 0.0; } // reverb and delay say
    int getNumPrograms() final { return 1; } // presets load by file (OpenPresets), not by program number
    int getCurrentProgram() final { return 0; }
    void setCurrentProgram (int) final {}
    const juce::String getProgramName (int) final { return {}; }
    void changeProgramName (int, const juce::String&) final {}
    bool hasEditor() const final { return true; }
    juce::AudioProcessorEditor* createEditor() final;
    bool isBusesLayoutSupported (const BusesLayout&) const final;
    void prepareToPlay (double sampleRate, int maxBlock) final;
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) final;
    void getStateInformation (juce::MemoryBlock&) final;
    void setStateInformation (const void*, int) final;

private:
    using Snapshot = std::vector<float>;
    struct Step
    {
        Snapshot values;
        juce::String preset;
    };

    static BusesProperties buses (const Info&);
    Step now() const;
    void apply (const Step&);
    void remember();
    void parsePresets();
    juce::RangedAudioParameter& param (int index) const { return *host[(size_t) index]; }

    const Info info;
    const std::vector<Param> list;
    std::vector<juce::RangedAudioParameter*> host; // in list's order; the processor owns them
    std::unique_ptr<juce::AudioProcessorValueTreeState> tree;
    std::vector<Preset> bank;
    juce::String presetId;
    std::vector<Step> undoSteps, redoSteps;
    int dragging = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StockPlugin)
};
} // namespace taw::stock
