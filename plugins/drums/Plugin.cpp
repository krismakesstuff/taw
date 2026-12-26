#include "Display.h"
#include "Dsp.h"
#include "PluginData.h"

namespace taw::stock
{
namespace
{
std::vector<Param> parameters()
{
    using Unit = Param::Unit;
    const auto tune = [] (const char* id, const char* name, const char* section) { return number (id, name, section, -12.0f, 12.0f, 0.0f, Unit::semitones); };
    const auto level = [] (const char* id, const char* name, const char* section, float def = 0.0f) { return db (id, name, section, -40.0f, 6.0f, def).offAtMin(); };
    const auto model = [] (const char* id, const char* name, const char* section) { return choice (id, name, section, { "808", "909" }, 0); };

    // In the order drawn: each pair of sections fills a row of the window.
    return {
        model ("kick_model", "Kick Model", "Kick"),
        hz ("kick_tune", "Kick Tune", "Kick", 30.0f, 100.0f, 50.0f),
        percent ("kick_sweep", "Kick Sweep", "Kick", 50.0f),
        ms ("kick_decay", "Kick Decay", "Kick", 80.0f, 6000.0f, 900.0f),
        percent ("kick_click", "Kick Click", "Kick", 40.0f),
        percent ("kick_drive", "Kick Drive", "Kick", 10.0f),
        level ("kick_level", "Kick Level", "Kick"),

        tune ("cow_tune", "Cowbell Tune", "Percussion"),
        level ("cow_level", "Cowbell Level", "Percussion"),
        level ("mar_level", "Maracas Level", "Percussion"),

        model ("snare_model", "Snare Model", "Snare"),
        tune ("snare_tune", "Snare Tune", "Snare"),
        percent ("snare_tone", "Snare Tone", "Snare", 50.0f),
        percent ("snare_snappy", "Snare Snappy", "Snare", 50.0f),
        ms ("snare_decay", "Snare Decay", "Snare", 50.0f, 2000.0f, 300.0f),
        level ("snare_level", "Snare Level", "Snare"),

        model ("rim_model", "Rim Model", "Rim"),
        tune ("rim_tune", "Rim Tune", "Rim"),
        level ("rim_level", "Rim Level", "Rim"),
        level ("clave_level", "Clave Level", "Rim"),

        model ("clap_model", "Clap Model", "Clap"),
        percent ("clap_tone", "Clap Tone", "Clap", 50.0f),
        ms ("clap_spread", "Clap Spread", "Clap", 4.0f, 30.0f, 10.0f),
        ms ("clap_decay", "Clap Decay", "Clap", 50.0f, 3000.0f, 350.0f),
        level ("clap_level", "Clap Level", "Clap"),

        model ("tom_model", "Tom Model", "Tom"),
        tune ("tom_tune", "Tom Tune", "Tom"),
        percent ("tom_tone", "Tom Tone", "Tom", 30.0f),
        ms ("tom_decay", "Tom Decay", "Tom", 80.0f, 3000.0f, 500.0f),
        level ("tom_level", "Tom Level", "Tom"),

        model ("hat_model", "Hat Model", "Hat"),
        tune ("hat_tune", "Hat Tune", "Hat"),
        percent ("hat_tone", "Hat Tone", "Hat", 50.0f),
        ms ("ch_decay", "Closed Hat Decay", "Hat", 15.0f, 500.0f, 90.0f),
        ms ("oh_decay", "Open Hat Decay", "Hat", 100.0f, 4000.0f, 700.0f),
        level ("ch_level", "Closed Hat Level", "Hat"),
        level ("oh_level", "Open Hat Level", "Hat"),

        tune ("conga_tune", "Conga Tune", "Conga"),
        ms ("conga_decay", "Conga Decay", "Conga", 50.0f, 2000.0f, 350.0f),
        level ("conga_level", "Conga Level", "Conga"),

        model ("cym_model", "Cymbal Model", "Cymbal"),
        tune ("cym_tune", "Cymbal Tune", "Cymbal"),
        ms ("crash_decay", "Crash Decay", "Cymbal", 200.0f, 10000.0f, 2500.0f),
        ms ("ride_decay", "Ride Decay", "Cymbal", 200.0f, 6000.0f, 1500.0f),
        level ("crash_level", "Crash Level", "Cymbal"),
        level ("ride_level", "Ride Level", "Cymbal"),

        percent ("vel", "Velocity Amount", "Kit", 70.0f),
        percent ("width", "Width", "Kit", 30.0f),
        percent ("drive", "Drive", "Kit", 0.0f),
        db ("output", "Output", "Kit", -24.0f, 12.0f, 0.0f),
    };
}
} // namespace

class DrumsPlugin final : public StockPlugin
{
public:
    DrumsPlugin() : StockPlugin ({ "taw Drums", true, false, taw_data::presets_json, taw_data::presets_jsonSize }, parameters()) {}

    void prepare (double sampleRate, int) override { engine.prepare (sampleRate); }
    void reset() override { engine.reset(); }

    double getTailLengthSeconds() const override
    {
        return 0.001 * juce::jmax (juce::jmax (kickDecay.load(), snareDecay.load(), clapDecay.load()), juce::jmax (tomDecay.load(), openDecay.load(), congaDecay.load()),
                                   juce::jmax (crashDecay.load(), rideDecay.load(), 550.0f)); // the cowbell's, which has no knob
    }

    void process (juce::AudioBuffer<float>& audio, const juce::AudioBuffer<float>&, juce::MidiBuffer& midi) override
    {
        const auto part = [] (Value amount) { return amount.load() * 0.01f; };
        const auto second = [] (Value model) { return model.load() >= 0.5f; };
        const auto gain = [] (Value level) { return juce::Decibels::decibelsToGain (level.load(), -39.99f); };
        drum::Settings s;
        s.kick = { second (kickModel), kickTune, part (kickSweep), kickDecay, part (kickClick), part (kickDrive) };
        s.snare = { second (snareModel), snareTune, part (snareTone), part (snareSnappy), snareDecay };
        s.rim = { second (rimModel), rimTune };
        s.clap = { second (clapModel), part (clapTone), clapSpread, clapDecay };
        s.hat = { second (hatModel), hatTune, part (hatTone), closedDecay, openDecay };
        s.tom = { second (tomModel), tomTune, part (tomTone), tomDecay };
        s.cymbal = { second (cymbalModel), cymbalTune, crashDecay, rideDecay };
        s.conga = { congaTune, congaDecay };
        s.cowbellTune = cowbellTune;

        using namespace drum;
        s.level[kick] = gain (kickLevel), s.level[snare] = gain (snareLevel), s.level[rim] = gain (rimLevel), s.level[clap] = gain (clapLevel);
        s.level[closedHat] = gain (closedLevel), s.level[openHat] = gain (openLevel);
        s.level[lowTom] = s.level[midTom] = s.level[highTom] = gain (tomLevel);
        s.level[crash] = gain (crashLevel), s.level[ride] = gain (rideLevel), s.level[cowbell] = gain (cowbellLevel);
        s.level[lowConga] = s.level[midConga] = s.level[highConga] = gain (congaLevel);
        s.level[clave] = gain (claveLevel), s.level[maracas] = gain (maracasLevel);

        s.velocity = part (velocity), s.width = part (width), s.drive = part (drive);
        s.output = juce::Decibels::decibelsToGain (output.load());
        engine.process (audio.getWritePointer (0), audio.getWritePointer (1), audio.getNumSamples(), midi, s);
    }

    std::unique_ptr<juce::Component> createDisplay() override { return std::make_unique<drum::Display> (engine.pads); }
    int displayHeight() const override { return 64; }

private:
    using Value = const std::atomic<float>&;
    Value kickModel = raw ("kick_model"), kickTune = raw ("kick_tune"), kickSweep = raw ("kick_sweep"), kickDecay = raw ("kick_decay"), kickClick = raw ("kick_click"),
          kickDrive = raw ("kick_drive"), kickLevel = raw ("kick_level");
    Value snareModel = raw ("snare_model"), snareTune = raw ("snare_tune"), snareTone = raw ("snare_tone"), snareSnappy = raw ("snare_snappy"),
          snareDecay = raw ("snare_decay"), snareLevel = raw ("snare_level");
    Value rimModel = raw ("rim_model"), rimTune = raw ("rim_tune"), rimLevel = raw ("rim_level"), claveLevel = raw ("clave_level");
    Value clapModel = raw ("clap_model"), clapTone = raw ("clap_tone"), clapSpread = raw ("clap_spread"), clapDecay = raw ("clap_decay"), clapLevel = raw ("clap_level");
    Value tomModel = raw ("tom_model"), tomTune = raw ("tom_tune"), tomTone = raw ("tom_tone"), tomDecay = raw ("tom_decay"), tomLevel = raw ("tom_level");
    Value hatModel = raw ("hat_model"), hatTune = raw ("hat_tune"), hatTone = raw ("hat_tone"), closedDecay = raw ("ch_decay"), openDecay = raw ("oh_decay"),
          closedLevel = raw ("ch_level"), openLevel = raw ("oh_level");
    Value congaTune = raw ("conga_tune"), congaDecay = raw ("conga_decay"), congaLevel = raw ("conga_level");
    Value cymbalModel = raw ("cym_model"), cymbalTune = raw ("cym_tune"), crashDecay = raw ("crash_decay"), rideDecay = raw ("ride_decay"),
          crashLevel = raw ("crash_level"), rideLevel = raw ("ride_level");
    Value cowbellTune = raw ("cow_tune"), cowbellLevel = raw ("cow_level"), maracasLevel = raw ("mar_level");
    Value velocity = raw ("vel"), width = raw ("width"), drive = raw ("drive"), output = raw ("output");

    drum::Engine engine;
};
} // namespace taw::stock

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new taw::stock::DrumsPlugin(); }
