#include "Display.h"
#include "PluginData.h"

namespace taw::stock
{
static std::vector<Param> reverbParams()
{
    using Unit = Param::Unit;

    return {
        ms ("predelay", "Pre-delay", "Space", 0.0f, 250.0f, 10.0f),
        ms ("size", "Size", "Space", 10.0f, 200.0f, 80.0f),
        number ("decay", "Decay", "Space", 0.1f, 30.0f, 2.0f, Unit::seconds).mid (2.0f),
        percent ("early", "Early Reflections", "Space", 50.0f),
        percent ("mod", "Modulation", "Space", 20.0f),
        hz ("low_cut", "Low Cut", "Tone", 10.0f, 500.0f, 80.0f),
        hz ("high_cut", "High Cut", "Tone", 1000.0f, 20000.0f, 12000.0f),
        number ("low_damp", "Low Damping", "Tone", 1.0f, 10.0f, 1.5f, Unit::times).mid (2.5f),
        number ("high_damp", "High Damping", "Tone", 1.0f, 10.0f, 2.5f, Unit::times).mid (2.5f),
        percent ("width", "Width", "Output", 100.0f),
        percent ("mix", "Mix", "Output", 25.0f),
    };
}

class Reverb final : public StockPlugin
{
public:
    Reverb() : StockPlugin ({ "taw Reverb", false, false, taw_data::presets_json, taw_data::presets_jsonSize }, reverbParams()) {}

    void prepare (double sampleRate, int) override { engine.prepare (sampleRate); }
    void reset() override { engine.clear(); }

    void process (juce::AudioBuffer<float>& audio, const juce::AudioBuffer<float>&, juce::MidiBuffer&) override
    {
        engine.process (values.now(), audio.getWritePointer (0), audio.getNumChannels() > 1 ? audio.getWritePointer (1) : nullptr, audio.getNumSamples());
    }

    // From the input's end until 60 dB down. The size: the last of it is spread over about that long.
    double getTailLengthSeconds() const override
    {
        const auto s = values.now();
        return (double) s.decay + (s.preDelayMs + s.sizeMs) * 0.001;
    }

    std::unique_ptr<juce::Component> createDisplay() override { return std::make_unique<reverb::Display> (*this); }
    int displayHeight() const override { return 210; }

private:
    const reverb::Values values { *this };
    reverb::Engine engine;
};
} // namespace taw::stock

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new taw::stock::Reverb(); }
