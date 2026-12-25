// taw_stock_verify <plugin.vst3> <presets folder> <factory.openpresets.json>
//
// Loads a built stock plugin as any VST3 host does, then every preset its OpenPresets file lists,
// from the .vstpreset the file names, and checks each one arrives: that the host accepts the file
// (its class ID is this plugin's), and that the sound's settings change to the preset's, and
// are the same again after another preset's been loaded.

#include <juce_audio_processors/juce_audio_processors.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace
{
// The same settings, give or take a float's rounding on the way through real units and back.
bool same (const std::vector<float>& a, const std::vector<float>& b)
{
    return std::equal (a.begin(), a.end(), b.begin(), b.end(), [] (float x, float y) { return std::abs (x - y) < 1.0e-6f; });
}

// Lets the messages waiting (a plugin telling its host about changes) be delivered.
void settle (int ms)
{
    juce::Timer::callAfterDelay (ms, [] { juce::MessageManager::getInstance()->stopDispatchLoop(); });
    juce::MessageManager::getInstance()->runDispatchLoop();
}

std::vector<float> values (juce::AudioPluginInstance& p)
{
    std::vector<float> v;

    for (auto* x : p.getParameters())
        v.push_back (x->getValue());

    return v;
}
} // namespace

int main (int argc, char** argv)
{
    const juce::ScopedJuceInitialiser_GUI gui;

    if (argc < 4)
        return std::puts ("taw_stock_verify <plugin.vst3> <presets folder> <factory.openpresets.json>"), 2;

    const auto here = juce::File::getCurrentWorkingDirectory();
    const auto manifest = juce::JSON::parse (here.getChildFile (juce::String::fromUTF8 (argv[3])));
    const auto folder = here.getChildFile (juce::String::fromUTF8 (argv[2]));
    juce::VST3PluginFormat format;
    juce::OwnedArray<juce::PluginDescription> found;
    format.findAllTypesForFile (found, here.getChildFile (juce::String::fromUTF8 (argv[1])).getFullPathName());

    if (found.isEmpty())
        return std::printf ("FAILED: no plugin in %s\n", argv[1]), 1;

    juce::String error;
    const auto plugin = format.createInstanceFromDescription (*found[0], 48000.0, 512, error);

    if (plugin == nullptr)
        return std::printf ("FAILED: %s\n", error.toRawUTF8()), 1;

    plugin->prepareToPlay (48000.0, 512);
    int failures = 0, loaded = 0;
    std::vector<std::vector<float>> first;
    juce::AudioBuffer<float> audio (juce::jmax (2, plugin->getTotalNumInputChannels(), plugin->getTotalNumOutputChannels()), 512);
    juce::MidiBuffer midi;

    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < manifest["presets"].size(); ++i)
        {
            const auto& p = manifest["presets"][i];
            juce::MemoryBlock data;
            folder.getChildFile (p["load"][0]["path"].toString()).loadFileAsData (data);
            auto* client = plugin->getVST3Client();
            const bool ok = client != nullptr && client->setPreset (data);
            audio.clear();
            plugin->processBlock (audio, midi);
            settle (5);
            const auto now = values (*plugin);

            if (! ok)
                std::printf ("FAILED: %s: the host refused the file\n", p["id"].toString().toRawUTF8()), ++failures;
            else if (pass == 0)
            {
                for (const auto& other : first)
                    if (same (other, now))
                        std::printf ("FAILED: %s: the same settings as another preset\n", p["id"].toString().toRawUTF8()), ++failures;

                first.push_back (now);
                ++loaded;
            }
            else if (! same (first[(size_t) i], now))
                std::printf ("FAILED: %s: different the second time\n", p["id"].toString().toRawUTF8()), ++failures;
        }

    std::printf ("%s %s: %d presets loaded by a VST3 host, %d failed\n", found[0]->name.toRawUTF8(), found[0]->version.toRawUTF8(), loaded, failures);
    plugin->releaseResources();
    return failures > 0 || loaded == 0 ? 1 : 0;
}
