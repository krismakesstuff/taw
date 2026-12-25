#include "Display.h"
#include "PluginData.h"

namespace taw::stock
{
namespace
{
juce::StringArray divisionNames()
{
    juce::StringArray names;

    for (const auto& d : delay::divisions)
        names.add (d.name);

    return names;
}

std::vector<Param> delayParams()
{
    const auto names = divisionNames();
    const int dottedEighth = names.indexOf ("1/8d");

    return { toggle ("sync", "Sync", "Times", true),
             ms ("time_l", "Time Left", "Times", 1.0f, 2000.0f, 375.0f),
             ms ("time_r", "Time Right", "Times", 1.0f, 2000.0f, 375.0f),
             choice ("div_l", "Division Left", "Times", names, dottedEighth),
             choice ("div_r", "Division Right", "Times", names, dottedEighth),
             toggle ("link", "Link Left and Right", "Times", true),
             percent ("feedback", "Feedback", "Repeats", 35.0f, 0.0f, 110.0f),
             choice ("mode", "Mode", "Repeats", { "stereo", "ping-pong" }, 0),
             hz ("low_cut", "Low Cut", "Each Repeat", 20.0f, 2000.0f, 100.0f),
             hz ("high_cut", "High Cut", "Each Repeat", 500.0f, 20000.0f, 8000.0f),
             percent ("drive", "Drive", "Each Repeat", 0.0f),
             hz ("mod_rate", "Mod Rate", "Modulation", 0.05f, 10.0f, 0.5f),
             percent ("mod_depth", "Mod Depth", "Modulation", 0.0f),
             percent ("width", "Width", "Output", 100.0f),
             percent ("mix", "Mix", "Output", 30.0f) };
}
} // namespace

class DelayPlugin final : public StockPlugin
{
public:
    DelayPlugin()
        : StockPlugin ({ "taw Delay", false, false, taw_data::presets_json, taw_data::presets_jsonSize }, delayParams()) {}

    void prepare (double sampleRate, int) override { engine.prepare (sampleRate); }
    void reset() override { engine.reset(); }

    void process (juce::AudioBuffer<float>& audio, const juce::AudioBuffer<float>&, juce::MidiBuffer&) override
    {
        const auto bpm = hostTempo();
        tempo = (float) bpm;

        delay::Settings s;
        std::tie (s.left, s.right) = times (bpm > 0.0 ? bpm : delay::tempoWithoutHost);
        s.feedback = feedback * 0.01f;
        s.pingPong = mode >= 0.5f;
        s.lowCut = lowCut;
        s.highCut = highCut;
        s.drive = drive * 0.01f;
        s.modRate = modRate;
        s.modDepth = modDepth * 0.01f;
        s.width = width * 0.01f;
        s.mix = mix * 0.01f;

        engine.set (s);
        engine.process (audio.getWritePointer (0), audio.getNumChannels() > 1 ? audio.getWritePointer (1) : nullptr, audio.getNumSamples());
    }

    // Until the repeats are 60 dB down. For ever when they don't fall, or take over an hour to.
    double getTailLengthSeconds() const override
    {
        const auto bpm = (double) tempo.load();
        const auto [l, r] = times (bpm > 0.0 ? bpm : delay::tempoWithoutHost);
        const auto each = (double) feedback * 0.01;
        const auto falls = each <= 0.0 ? 0.0 : each >= 1.0 ? std::numeric_limits<double>::infinity() : std::ceil (std::log (0.001) / std::log (each));
        const auto tail = std::max (l, r) * (1.0 + falls) + 0.01;
        return tail < 3600.0 ? tail : std::numeric_limits<double>::infinity();
    }

    std::unique_ptr<juce::Component> createDisplay() override { return std::make_unique<DelayDisplay> (*this, tempo); }
    int displayHeight() const override { return 196; }

private:
    // 0 when the host has no tempo to give, or there's no host.
    double hostTempo() const
    {
        if (auto* head = getPlayHead())
            if (const auto position = head->getPosition())
                if (const auto bpm = position->getBpm(); bpm && std::isfinite (*bpm) && *bpm > 0.0)
                    return *bpm;

        return 0.0;
    }

    std::pair<double, double> times (double bpm) const
    {
        const bool synced = sync >= 0.5f, linked = link >= 0.5f;
        const auto one = [&] (const std::atomic<float>& time, const std::atomic<float>& division)
        { return synced ? delay::secondsFor (juce::roundToInt (division.load()), bpm) : (double) time * 0.001; };

        const auto left = one (timeL, divL);
        return { left, linked ? left : one (timeR, divR) };
    }

    const std::atomic<float>&sync = raw ("sync"), &timeL = raw ("time_l"), &timeR = raw ("time_r"), &divL = raw ("div_l"), &divR = raw ("div_r"),
                            &link = raw ("link"), &feedback = raw ("feedback"), &mode = raw ("mode"), &lowCut = raw ("low_cut"), &highCut = raw ("high_cut"),
                            &drive = raw ("drive"), &modRate = raw ("mod_rate"), &modDepth = raw ("mod_depth"), &width = raw ("width"), &mix = raw ("mix");

    delay::Engine engine;
    std::atomic<float> tempo { 0.0f }; // the host's, for the display and the tail
};
} // namespace taw::stock

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new taw::stock::DelayPlugin(); }
