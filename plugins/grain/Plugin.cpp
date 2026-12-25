#include "Display.h"
#include "Dsp.h"
#include "GrainWaves.h"
#include "PluginData.h"

namespace taw::stock
{
namespace
{
std::vector<Param> parameters()
{
    const auto time = [] (const char* id, const char* name, const char* section, float def) { return ms (id, name, section, 0.0f, 10000.0f, def).mid (500.0f); };
    using Unit = Param::Unit;

    return {
        choice ("table", "Wavetable", "Wavetable", grain::Bank::names(), 0),
        percent ("position", "Position", "Wavetable", 0.0f),
        percent ("pos_spread", "Position Spread", "Wavetable", 10.0f),
        number ("coarse", "Coarse", "Wavetable", -36.0f, 36.0f, 0.0f, Unit::semitones).places (0),
        number ("fine", "Fine", "Wavetable", -100.0f, 100.0f, 0.0f, Unit::cents),

        choice ("flt_type", "Filter Type", "Filter", { "off", "low-pass", "band-pass", "high-pass" }, 1),
        hz ("cutoff", "Cutoff", "Filter", 20.0f, 20000.0f, 20000.0f),
        percent ("reso", "Resonance", "Filter", 10.0f),

        ms ("size", "Grain Size", "Grains", 5.0f, 500.0f, 80.0f),
        number ("density", "Density", "Grains", 1.0f, 100.0f, 25.0f, Unit::perSecond).mid (15.0f),
        percent ("jitter", "Timing Jitter", "Grains", 30.0f),
        percent ("shape", "Grain Shape", "Grains", 20.0f),
        number ("pitch_spread", "Pitch Spread", "Grains", 0.0f, 12.0f, 0.1f, Unit::semitones).mid (1.0f),
        percent ("octaves", "Octave Scatter", "Grains", 0.0f),
        percent ("reverse", "Reverse Chance", "Grains", 0.0f),
        percent ("pan_spread", "Pan Spread", "Grains", 50.0f),

        number ("voices", "Voices", "Voices", 1.0f, 16.0f, 8.0f).places (0),
        percent ("vel", "Velocity Amount", "Voices", 70.0f),

        time ("amp_a", "Amp Attack", "Amp", 50.0f),
        time ("amp_d", "Amp Decay", "Amp", 500.0f),
        percent ("amp_s", "Amp Sustain", "Amp", 80.0f),
        time ("amp_r", "Amp Release", "Amp", 500.0f),

        time ("mod_a", "Mod Attack", "Mod", 5.0f),
        time ("mod_d", "Mod Decay", "Mod", 500.0f),
        percent ("mod_s", "Mod Sustain", "Mod", 0.0f),
        time ("mod_r", "Mod Release", "Mod", 200.0f),
        percent ("env_pos", "Mod Env to Position", "Mod", 0.0f, -100.0f, 100.0f),
        percent ("env_cut", "Mod Env to Cutoff", "Mod", 0.0f, -100.0f, 100.0f),

        hz ("lfo_rate", "LFO Rate", "LFO", 0.01f, 20.0f, 0.2f),
        percent ("lfo_pos", "LFO to Position", "LFO", 0.0f),
        percent ("lfo_cut", "LFO to Cutoff", "LFO", 0.0f),

        db ("output", "Output", "Output", -24.0f, 12.0f, 0.0f),
    };
}

// The tables: about 15 MB, made once and shared by every instance in the host.
struct SharedBank : grain::Bank
{
    SharedBank() : Bank (taw_grain_data::Waves_bin, taw_grain_data::Waves_binSize) {}
};
} // namespace

class GrainPlugin final : public StockPlugin
{
public:
    GrainPlugin()
        : StockPlugin ({ "taw Grain", true, false, taw_data::presets_json, taw_data::presets_jsonSize }, parameters())
    {
    }

    void prepare (double sampleRate, int) override { engine->prepare (sampleRate); }
    void reset() override { engine->reset(); }
    double getTailLengthSeconds() const override { return ampRelease * 0.001; }

    void process (juce::AudioBuffer<float>& audio, const juce::AudioBuffer<float>&, juce::MidiBuffer& midi) override
    {
        const auto part = [] (const std::atomic<float>& percent) { return percent * 0.01f; };
        grain::Settings s;
        s.table = juce::roundToInt (table.load());
        s.voices = juce::roundToInt (voices.load());
        s.position = part (position), s.positionSpread = part (positionSpread);
        s.size = size, s.density = density, s.jitter = part (jitter), s.shape = part (shape);
        s.pitchSpread = pitchSpread, s.octaves = part (octaves), s.reverse = part (reverse), s.panSpread = part (panSpread);
        s.transpose = std::round (coarse) + fine * 0.01f;
        s.filter = (grain::Filter) juce::roundToInt (filterType.load());
        s.cutoff = cutoff, s.resonance = part (resonance);
        s.amp = { ampAttack, ampDecay, part (ampSustain), ampRelease };
        s.mod = { modAttack, modDecay, part (modSustain), modRelease };
        s.envToPosition = part (envToPosition), s.envToCutoff = part (envToCutoff);
        s.lfoRate = lfoRate, s.lfoToPosition = part (lfoToPosition), s.lfoToCutoff = part (lfoToCutoff);
        s.velocity = part (velocity);
        s.gain = juce::Decibels::decibelsToGain (output.load());
        engine->process (audio.getWritePointer (0), audio.getWritePointer (1), audio.getNumSamples(), midi, s);
    }

    std::unique_ptr<juce::Component> createDisplay() override { return std::make_unique<grain::Display> (*this, *bank, engine->snapshot); }
    int displayHeight() const override { return 200; }

private:
    using Value = const std::atomic<float>&;
    Value table = raw ("table"), position = raw ("position"), positionSpread = raw ("pos_spread"), coarse = raw ("coarse"), fine = raw ("fine");
    Value size = raw ("size"), density = raw ("density"), jitter = raw ("jitter"), shape = raw ("shape"), pitchSpread = raw ("pitch_spread"),
          octaves = raw ("octaves"), reverse = raw ("reverse"), panSpread = raw ("pan_spread");
    Value filterType = raw ("flt_type"), cutoff = raw ("cutoff"), resonance = raw ("reso");
    Value ampAttack = raw ("amp_a"), ampDecay = raw ("amp_d"), ampSustain = raw ("amp_s"), ampRelease = raw ("amp_r");
    Value modAttack = raw ("mod_a"), modDecay = raw ("mod_d"), modSustain = raw ("mod_s"), modRelease = raw ("mod_r");
    Value envToPosition = raw ("env_pos"), envToCutoff = raw ("env_cut");
    Value lfoRate = raw ("lfo_rate"), lfoToPosition = raw ("lfo_pos"), lfoToCutoff = raw ("lfo_cut");
    Value voices = raw ("voices"), velocity = raw ("vel"), output = raw ("output");

    juce::SharedResourcePointer<SharedBank> bank;
    // On the heap: its voices' grains are about 200 KB, and hosts and tests may hold the plugin on a stack.
    const std::unique_ptr<grain::Engine> engine = std::make_unique<grain::Engine> (*bank);
};
} // namespace taw::stock

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new taw::stock::GrainPlugin(); }
