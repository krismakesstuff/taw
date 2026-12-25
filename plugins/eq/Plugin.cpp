#include "Display.h"
#include "PluginData.h"

namespace taw::stock
{
namespace
{
class EqPlugin final : public StockPlugin
{
public:
    EqPlugin()
        : StockPlugin ({ "taw EQ", false, false, taw_data::presets_json, taw_data::presets_jsonSize }, eq::parameters())
    {
    }

    void prepare (double sampleRate, int maxBlock) override
    {
        last = reader.values();
        dsp.prepare (sampleRate, maxBlock, eq::Reader::settings (last));
    }

    void reset() override { dsp.clear(); }

    void process (juce::AudioBuffer<float>& audio, const juce::AudioBuffer<float>&, juce::MidiBuffer&) override
    {
        if (const auto values = reader.values(); ! eq::Reader::same (values, last))
        {
            last = values;
            dsp.set (eq::Reader::settings (values));
        }

        dsp.process (audio);
        recent.write (audio);
    }

    std::unique_ptr<juce::Component> createDisplay() override { return std::make_unique<eq::Display> (*this, recent); }
    int displayHeight() const override { return 270; }

private:
    const eq::Reader reader { *this };
    eq::Reader::Values last {};
    eq::Eq dsp;
    eq::Recent recent;
};
} // namespace
} // namespace taw::stock

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new taw::stock::EqPlugin(); }
