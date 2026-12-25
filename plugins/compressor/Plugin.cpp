#include "Display.h"
#include "Dsp.h"
#include "PluginData.h"
#include "StockPlugin.h"

namespace taw::stock
{
namespace
{
// Parameters as agreed in docs/plan-stock-plugins.md, section 2.
std::vector<Param> parameters()
{
    return {
        db ("threshold", "Threshold", "Curve", -60.0f, 0.0f, -20.0f),
        number ("ratio", "Ratio", "Curve", 1.0f, 20.0f, 4.0f, Param::Unit::ratio).mid (4.0f),
        db ("knee", "Knee", "Curve", 0.0f, 24.0f, 6.0f),
        ms ("attack", "Attack", "Timing", 0.1f, 200.0f, 10.0f),
        ms ("release", "Release", "Timing", 5.0f, 2000.0f, 120.0f),
        // 19 is "off", so that 20 Hz can be set.
        hz ("sc_hpf", "Detector Low Cut", "Detector", 19.0f, 500.0f, 19.0f).offAtMin(),
        choice ("sidechain", "Sidechain", "Detector", { "internal", "external" }, 0),
        db ("makeup", "Makeup", "Output", -12.0f, 24.0f, 0.0f),
        toggle ("auto_makeup", "Auto Makeup", "Output", false),
        percent ("mix", "Mix", "Output", 100.0f),
    };
}

class CompressorPlugin final : public StockPlugin
{
public:
    CompressorPlugin()
        : StockPlugin ({ "taw Compressor", false, true, taw_data::presets_json, taw_data::presets_jsonSize }, parameters())
    {
    }

    void prepare (double sampleRate, int maxBlock) override
    {
        // The host turns the sidechain on or off while the audio is stopped, then prepares again.
        keyConnected = getBusCount (true) > 1 && getBus (true, 1)->isEnabled();
        compressor.prepare (sampleRate, maxBlock, settings());
        setLatencySamples (0);
    }

    void process (juce::AudioBuffer<float>& audio, const juce::AudioBuffer<float>& sidechain, juce::MidiBuffer&) override
    {
        compressor.process (audio, sidechain, settings(), history);
    }

    std::unique_ptr<juce::Component> createDisplay() override
    {
        return std::make_unique<compressor::Display> (*this, history, [this] { return settings(); }, [this] { return keyConnected.load(); });
    }

    int displayHeight() const override { return 230; }

private:
    // Any thread.
    compressor::Settings settings() const
    {
        compressor::Settings s;
        s.curve = { threshold.load(), ratio.load(), knee.load() };
        s.attackMs = attack.load();
        s.releaseMs = release.load();
        s.lowCutHz = lowCut.load() > 19.001f ? lowCut.load() : 0.0f;
        s.makeupDb = makeup.load();
        s.autoMakeup = autoMakeup.load() >= 0.5f;
        s.mix = mix.load() * 0.01f;
        s.external = external.load() >= 0.5f;
        return s;
    }

    const std::atomic<float>&threshold { raw ("threshold") }, &ratio { raw ("ratio") }, &knee { raw ("knee") }, &attack { raw ("attack") },
        &release { raw ("release") }, &lowCut { raw ("sc_hpf") }, &makeup { raw ("makeup") }, &autoMakeup { raw ("auto_makeup") },
        &mix { raw ("mix") }, &external { raw ("sidechain") };

    compressor::Compressor compressor;
    compressor::History history;
    std::atomic<bool> keyConnected { false };
};
} // namespace
} // namespace taw::stock

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new taw::stock::CompressorPlugin(); }
