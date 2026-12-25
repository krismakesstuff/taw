#include "Plugin.h"

#include "Display.h"
#include "PluginData.h"

namespace taw::stock
{
namespace
{
std::vector<Param> parameters()
{
    std::vector<Param> list;

    for (const juce::String which : { "A", "B" })
    {
        const auto id = which.toLowerCase() + "_", name = which + " ", section = "Osc " + which;
        const bool first = which == "A";
        list.push_back (choice (id + "wave", name + "Wave", section, { "sine", "triangle", "saw", "square", "pulse 25%", "organ", "bell", "vocal" },
                                first ? additive::sawWave : additive::sineWave));
        list.push_back (number (id + "partials", name + "Partials", section, 1.0f, (float) additive::maxPartials, 32.0f).places (0));
        list.push_back (number (id + "tilt", name + "Tilt", section, -12.0f, 12.0f, 0.0f, Param::Unit::dbPerOct));
        list.push_back (percent (id + "oddeven", name + "Odd/Even", section, 0.0f, -100.0f, 100.0f));
        list.push_back (percent (id + "stretch", name + "Stretch", section, 0.0f, -100.0f, 100.0f).places (1));
        list.push_back (number (id + "coarse", name + "Coarse", section, -36.0f, 36.0f, 0.0f, Param::Unit::semitones).places (0));
        list.push_back (number (id + "fine", name + "Fine", section, -100.0f, 100.0f, 0.0f, Param::Unit::cents));
        list.push_back (db (id + "level", name + "Level", section, -60.0f, 0.0f, first ? -6.0f : -60.0f).offAtMin());
    }

    const auto envelope = [&list] (const juce::String& id, const juce::String& name, const juce::String& section, float a, float d, float s, float r)
    {
        list.push_back (ms (id + "a", name + " Attack", section, 0.0f, 10000.0f, a));
        list.push_back (ms (id + "d", name + " Decay", section, 0.0f, 10000.0f, d));
        list.push_back (percent (id + "s", name + " Sustain", section, s));
        list.push_back (ms (id + "r", name + " Release", section, 0.0f, 10000.0f, r));
    };

    list.push_back (percent ("brightness", "Brightness", "Brightness", 100.0f));
    list.push_back (percent ("bright_env", "Brightness Env Amount", "Brightness", 0.0f, -100.0f, 100.0f));
    envelope ("br_", "Brightness", "Brightness", 5.0f, 500.0f, 50.0f, 200.0f);
    envelope ("amp_", "Amp", "Amp", 5.0f, 300.0f, 80.0f, 200.0f);

    list.push_back (hz ("lfo_rate", "LFO Rate", "LFO", 0.05f, 20.0f, 5.0f));
    list.push_back (percent ("lfo_depth", "LFO Depth", "LFO", 0.0f));
    list.push_back (choice ("lfo_dest", "LFO Destination", "LFO", { "pitch", "brightness", "level" }, additive::toPitch));

    list.push_back (number ("unison", "Unison", "Voices", 1.0f, (float) additive::maxUnison, 1.0f).places (0));
    list.push_back (number ("detune", "Unison Detune", "Voices", 0.0f, 100.0f, 12.0f, Param::Unit::cents));
    list.push_back (percent ("spread", "Unison Spread", "Voices", 50.0f));
    list.push_back (number ("voices", "Voices", "Voices", 1.0f, (float) additive::maxVoices, 8.0f).places (0));
    list.push_back (ms ("glide", "Glide", "Voices", 0.0f, 2000.0f, 0.0f));
    list.push_back (percent ("vel", "Velocity Amount", "Voices", 70.0f));

    list.push_back (db ("output", "Output", "Output", -24.0f, 12.0f, 0.0f));
    return list;
}
} // namespace

AdditivePlugin::AdditivePlugin()
    : StockPlugin ({ JucePlugin_Name, true, false, taw_data::presets_json, taw_data::presets_jsonSize }, parameters())
{
    const auto find = [this] (const juce::String& id) { return &raw (id); };
    const auto times = [&find] (const juce::String& id) { return Times { find (id + "a"), find (id + "d"), find (id + "s"), find (id + "r") }; };

    for (int o = 0; o < additive::oscillators; ++o)
    {
        const juce::String p (o == 0 ? "a_" : "b_");
        osc[o] = { find (p + "wave"), find (p + "partials"), find (p + "tilt"), find (p + "oddeven"),
                   find (p + "stretch"), find (p + "coarse"), find (p + "fine"), find (p + "level") };
    }

    brightness = find ("brightness"), brightEnv = find ("bright_env");
    amp = times ("amp_"), bright = times ("br_");
    lfoRate = find ("lfo_rate"), lfoDepth = find ("lfo_depth"), lfoTo = find ("lfo_dest");
    unison = find ("unison"), detune = find ("detune"), spread = find ("spread"), voices = find ("voices");
    glide = find ("glide"), velocity = find ("vel"), output = find ("output");
}

additive::Settings AdditivePlugin::settings() const
{
    additive::Settings s;
    const auto whole = [] (Raw r) { return juce::roundToInt (r->load()); };
    const auto times = [] (const Times& t) { return additive::Settings::Times { *t.attack, *t.decay, *t.sustain, *t.release }; };

    for (int o = 0; o < additive::oscillators; ++o)
    {
        const auto& p = osc[o];
        const auto level = p.level->load();
        s.osc[o] = { whole (p.wave), std::round (p.partials->load()), *p.tilt, *p.oddEven, *p.stretch, std::round (p.coarse->load()), *p.fine,
                     level <= -59.99f ? 0.0f : juce::Decibels::decibelsToGain (level) };
    }

    s.brightness = *brightness, s.brightEnv = *brightEnv;
    s.amp = times (amp), s.bright = times (bright);
    s.lfoRate = *lfoRate, s.lfoDepth = *lfoDepth, s.lfoTo = whole (lfoTo);
    s.unison = whole (unison), s.detune = *detune, s.spread = *spread, s.voices = whole (voices);
    s.glide = *glide, s.velocity = *velocity, s.output = juce::Decibels::decibelsToGain (output->load());
    return s;
}

void AdditivePlugin::prepare (double sampleRate, int) { synth.prepare (sampleRate); }

void AdditivePlugin::process (juce::AudioBuffer<float>& audio, const juce::AudioBuffer<float>&, juce::MidiBuffer& midi)
{
    if (resetWanted.exchange (false))
        synth.reset();

    synth.process (settings(), midi, audio.getWritePointer (0), audio.getWritePointer (1), audio.getNumSamples());
}

double AdditivePlugin::getTailLengthSeconds() const { return (double) amp.release->load() * 0.001 + 0.01; }

std::unique_ptr<juce::Component> AdditivePlugin::createDisplay() { return std::make_unique<additive::Display> (*this); }
} // namespace taw::stock

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new taw::stock::AdditivePlugin(); }
