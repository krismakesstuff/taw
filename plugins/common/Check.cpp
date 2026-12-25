// The check program built beside each stock plugin (taw_<plugin>_check), from the same code:
//
//   test                      the shared checks below, then the plugin's own (Tests.cpp)
//   window <out.png>          a picture of its window
//   presets <folder> [json]   writes its .vstpreset files, by category, and to json its
//                             OpenPresets file, from presets.json and presets.descriptions.json

#include "../../src/ParamLanguage.h"
#include "StockEditor.h"
#include "Tester.h"

#include <cstdlib>
#include <new>
#include <set>

// Allocations while the plugin is processing are counted: there should be none.
static thread_local bool watchAllocations = false;
static std::atomic<int> allocations { 0 };

static void* counted (std::size_t n)
{
    if (watchAllocations)
        ++allocations;

    if (auto* p = std::malloc (n > 0 ? n : 1))
        return p;

    throw std::bad_alloc();
}

void* operator new (std::size_t n) { return counted (n); }
void* operator new[] (std::size_t n) { return counted (n); }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, std::size_t) noexcept { std::free (p); }
void operator delete[] (void* p, std::size_t) noexcept { std::free (p); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();

namespace taw::stock
{
Rig::Rig (double sampleRate, int block, int channels, bool sidechain)
    : plugin (dynamic_cast<StockPlugin*> (createPluginFilter())), rate (sampleRate), blockSize (block)
{
    auto layout = plugin->getBusesLayout();

    if (! plugin->acceptsMidi())
    {
        const auto set = channels == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo();
        layout.inputBuses.getReference (0) = set;
        layout.outputBuses.getReference (0) = set;

        if (layout.inputBuses.size() > 1)
            layout.inputBuses.getReference (1) = sidechain ? juce::AudioChannelSet::stereo() : juce::AudioChannelSet::disabled();
    }

    if (! plugin->setBusesLayout (layout))
        std::puts ("FAILED: the plugin refused its layout");

    plugin->setRateAndBufferSizeDetails (rate, blockSize);
    plugin->prepareToPlay (rate, blockSize);
}

bool Rig::type (const juce::String& line)
{
    const auto r = plugin->run (line);

    if (! r.ok)
        std::printf ("  \"%s\": %s\n", line.toRawUTF8(), r.text.toRawUTF8());

    return r.ok;
}

void Rig::run (juce::AudioBuffer<float>& audio, const juce::AudioBuffer<float>* key)
{
    const int in = plugin->getMainBusNumInputChannels();
    juce::AudioBuffer<float> block (juce::jmax (plugin->getTotalNumInputChannels(), plugin->getTotalNumOutputChannels()), blockSize);
    juce::MidiBuffer midi;

    for (int at = 0; at < audio.getNumSamples(); at += blockSize)
    {
        const int n = juce::jmin (blockSize, audio.getNumSamples() - at);
        block.clear();

        for (int c = 0; c < in; ++c)
            block.copyFrom (c, 0, audio, juce::jmin (c, audio.getNumChannels() - 1), at, n);

        if (key != nullptr)
            for (int c = in; c < plugin->getTotalNumInputChannels(); ++c)
                block.copyFrom (c, 0, *key, juce::jmin (c - in, key->getNumChannels() - 1), at, n);

        juce::AudioBuffer<float> part (block.getArrayOfWritePointers(), block.getNumChannels(), n);
        watchAllocations = true;
        plugin->processBlock (part, midi);
        watchAllocations = false;

        for (int c = 0; c < juce::jmin (audio.getNumChannels(), plugin->getTotalNumOutputChannels()); ++c)
            audio.copyFrom (c, at, block, c, 0, n);
    }
}

juce::AudioBuffer<float> Rig::play (double seconds, const juce::MidiBuffer& events)
{
    juce::AudioBuffer<float> out (2, (int) (seconds * rate));
    juce::MidiBuffer midi;
    midi.ensureSize (4096);
    out.clear();

    for (int at = 0; at < out.getNumSamples(); at += blockSize)
    {
        const int n = juce::jmin (blockSize, out.getNumSamples() - at);
        midi.clear();
        midi.addEvents (events, at, n, -at);
        float* channels[] { out.getWritePointer (0, at), out.getWritePointer (1, at) };
        juce::AudioBuffer<float> part (channels, 2, n);
        watchAllocations = true;
        plugin->processBlock (part, midi);
        watchAllocations = false;
    }

    return out;
}

juce::AudioBuffer<float> Rig::runAligned (const juce::AudioBuffer<float>& audio)
{
    const int n = audio.getNumSamples(), late = plugin->getLatencySamples();
    juce::AudioBuffer<float> longer (audio.getNumChannels(), n + late), out (audio.getNumChannels(), n);
    longer.clear();

    for (int c = 0; c < audio.getNumChannels(); ++c)
        longer.copyFrom (c, 0, audio, c, 0, n);

    run (longer);

    for (int c = 0; c < audio.getNumChannels(); ++c)
        out.copyFrom (c, 0, longer, c, late, n);

    return out;
}

juce::AudioBuffer<float> sine (double rate, double hz, double seconds, float gainDb, int channels)
{
    juce::AudioBuffer<float> b (channels, (int) (seconds * rate));
    const auto gain = juce::Decibels::decibelsToGain (gainDb);

    for (int i = 0; i < b.getNumSamples(); ++i)
        for (int c = 0; c < channels; ++c)
            b.setSample (c, i, gain * (float) std::sin (juce::MathConstants<double>::twoPi * hz * i / rate));

    return b;
}

juce::AudioBuffer<float> noise (double rate, double seconds, float gainDb, int channels, int seed)
{
    juce::AudioBuffer<float> b (channels, (int) (seconds * rate));
    juce::Random random (seed);
    const auto gain = juce::Decibels::decibelsToGain (gainDb);

    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < b.getNumSamples(); ++i)
            b.setSample (c, i, gain * (random.nextFloat() * 2.0f - 1.0f));

    return b;
}

double rmsDb (const juce::AudioBuffer<float>& b, int from, int length, int channel)
{
    return juce::Decibels::gainToDecibels ((double) b.getRMSLevel (channel, from, length), -200.0);
}

double peakDb (const juce::AudioBuffer<float>& b, int from, int length)
{
    return juce::Decibels::gainToDecibels ((double) b.getMagnitude (from, length), -200.0);
}

double toneDb (const juce::AudioBuffer<float>& b, double rate, double hz, int from, int length, int channel)
{
    double re = 0.0, im = 0.0, sum = 0.0;

    for (int i = 0; i < length; ++i)
    {
        const double w = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / length), x = w * b.getSample (channel, from + i);
        const double a = juce::MathConstants<double>::twoPi * hz * i / rate;
        re += x * std::cos (a), im += x * std::sin (a), sum += w;
    }

    return juce::Decibels::gainToDecibels (2.0 * std::sqrt (re * re + im * im) / sum, -200.0);
}

//==============================================================================
namespace
{
bool finite (const juce::AudioBuffer<float>& b, float most)
{
    for (int c = 0; c < b.getNumChannels(); ++c)
        for (int i = 0; i < b.getNumSamples(); ++i)
            if (const auto x = b.getSample (c, i); ! std::isfinite (x) || std::abs (x) > most)
                return false;

    return true;
}

juce::MidiBuffer chord (double rate, double seconds)
{
    juce::MidiBuffer m;

    for (int note : { 48, 60, 64, 67 })
    {
        m.addEvent (juce::MidiMessage::noteOn (1, note, (juce::uint8) 100), 0);
        m.addEvent (juce::MidiMessage::noteOff (1, note), (int) (seconds * rate));
    }

    return m;
}

void checkParams (Tester& t)
{
    Rig rig;
    std::set<juce::String> ids, names;
    std::vector<lang::Named> named;

    for (const auto& p : rig->params())
        named.push_back ({ p.id, p.name });

    for (size_t i = 0; i < named.size(); ++i)
    {
        const auto& p = rig->params()[i];
        const auto who = p.id + " (" + p.name + ")";
        t.check (ids.insert (p.id).second, who + ": the id is used twice");
        t.check (names.insert (p.name.toLowerCase()).second, who + ": the name is used twice");
        t.check (p.id.isNotEmpty() && p.id.containsOnly ("abcdefghijklmnopqrstuvwxyz0123456789_"), who + ": ids are a-z, 0-9 and _");
        t.check (p.def >= p.min && p.def <= p.max && p.min < p.max, who + ": its default is outside its range");
        t.check (lang::match (named, p.name + " 1").index == (int) i, who + ": typing its name doesn't find it");
        t.check (lang::match (named, p.id + " 1").index == (int) i, who + ": typing its id doesn't find it");
        t.near (rig->get ((int) i), p.def, std::abs (p.def) * 1.0e-3 + 1.0e-3, who + " starts at its default");

        // What it shows can be typed back, and lands where it was (as near as it's shown).
        for (const float f : { 0.0f, 0.13f, 0.5f, 0.81f, 1.0f })
        {
            auto v = p.min + (p.max - p.min) * f;

            if (p.kind != Param::Kind::number)
                v = std::round (v);

            const auto back = p.value (p.text (v));
            t.check (back.has_value() && std::abs (*back - v) <= std::max (0.051f, std::abs (v) * 0.011f) * (p.decimals == 0 || p.unit == Param::Unit::percent || p.unit == Param::Unit::cents ? 11.0f : 1.0f),
                     who + ": " + p.text (v) + " doesn't read back");
        }
    }
}

void checkState (Tester& t)
{
    Rig a, b;
    juce::Random random (5);

    for (int i = 0; i < (int) a->params().size(); ++i)
    {
        const auto& p = a->params()[(size_t) i];
        a->set (i, p.kind == Param::Kind::number ? p.min + (p.max - p.min) * random.nextFloat() : (float) random.nextInt ((int) p.max + 1));
    }

    juce::MemoryBlock state;
    a->getStateInformation (state);
    b->setStateInformation (state.getData(), (int) state.getSize());

    for (int i = 0; i < (int) a->params().size(); ++i)
        t.near (b->get (i), a->get (i), std::abs (a->get (i)) * 1.0e-4 + 1.0e-4, "state brings back " + a->params()[(size_t) i].id);

    b->setStateInformation ("rubbish", 7); // no crash, no change
    t.near (b->get (0), a->get (0), std::abs (a->get (0)) * 1.0e-4 + 1.0e-4, "a state that isn't ours changes nothing");

    const auto before = a->get (0);
    const auto& first = a->params().front();
    a->set (0, before > (first.min + first.max) * 0.5f ? first.min : first.max);
    t.check (a->undo(), "undo");
    t.near (a->get (0), before, std::abs (before) * 1.0e-4 + 1.0e-4, "undo puts the value back");
}

void checkPresets (Tester& t, const juce::var& source)
{
    Rig rig;
    std::set<juce::String> ids;
    t.check (! rig->presets().empty(), "there are presets");

    if (const auto* all = source["presets"].getArray())
    {
        t.check (all->size() == (int) rig->presets().size(), "every preset loaded");

        for (const auto& j : *all)
            if (const auto* values = j["values"].getDynamicObject())
                for (const auto& [key, v] : values->getProperties())
                {
                    const auto who = "preset " + j["id"].toString() + ": " + key.toString();
                    const auto i = rig->indexOf (key.toString());
                    t.check (i >= 0, who + " isn't a parameter");

                    if (i < 0)
                        continue;

                    const auto& p = rig->params()[(size_t) i];
                    t.check (v.isString() ? p.value (v.toString()).has_value() : (double) v >= (double) p.min - 1.0e-6 && (double) v <= (double) p.max + 1.0e-6,
                             who + ": " + v.toString() + " isn't a value it takes");
                }
    }

    for (const auto& p : rig->presets())
    {
        t.check (ids.insert (p.id).second, "preset id " + p.id + " is used twice");
        t.check (p.name.isNotEmpty() && p.category.isNotEmpty(), "preset " + p.id + " has a name and a category");
        t.check (rig->run ("preset " + p.name).ok && rig->currentPreset() >= 0 && rig->presets()[(size_t) rig->currentPreset()].id == p.id && ! rig->presetChanged(),
                 "preset " + p.name + " loads by name");
    }
}

// Sound at every preset and at random settings: finite, bounded, no allocations, and quiet once
// the input stops.
void checkSound (Tester& t)
{
    allocations = 0;
    juce::Random random (11);

    struct Setup { double rate; int block, channels; };
    int turn = 0;

    auto one = [&] (const Setup& s, const juce::String& what, const std::function<void (Rig&)>& setUp, bool settles)
    {
        Rig rig (s.rate, s.block, s.channels);
        setUp (rig);
        const bool instrument = rig->acceptsMidi();

        if (instrument)
        {
            const auto out = rig.play (0.7, chord (s.rate, 0.4));
            t.check (finite (out, 16.0f), what + ": the sound is finite and under +24 dB");

            if (settles)
                t.check (peakDb (out, 0, out.getNumSamples()) > -50.0, what + ": a chord can be heard");
        }
        else
        {
            auto audio = noise (s.rate, 0.5, -12.0f, s.channels, ++turn);
            rig.run (audio);
            t.check (finite (audio, 64.0f), what + ": the sound is finite and under +36 dB");
        }
    };

    const Setup setups[] { { 48000.0, 512, 2 }, { 44100.0, 64, 1 }, { 96000.0, 333, 2 }, { 48000.0, 1, 2 }, { 22050.0, 1024, 1 }, { 192000.0, 256, 2 } };

    for (const auto& s : setups)
        one (s, "defaults at " + juce::String (s.rate) + ", blocks of " + juce::String (s.block), [] (Rig&) {}, true);

    const Rig list;

    for (const auto& p : list->presets())
        one (setups[0], "preset " + p.name, [&] (Rig& r) { r->loadPreset (p.id); }, true);

    for (int i = 0; i < 40; ++i)
        one (setups[i % 3], "random settings " + juce::String (i), [&] (Rig& r)
             {
                 for (int k = 0; k < (int) r->params().size(); ++k)
                 {
                     const auto& p = r->params()[(size_t) k];
                     const auto x = random.nextInt (4) == 0 ? (random.nextBool() ? 1.0f : 0.0f) : random.nextFloat();
                     r->set (k, p.kind == Param::Kind::number ? p.min + (p.max - p.min) * x : std::round (p.max * x));
                 }
             }, false);

    // Moving everything while it plays: no blow-ups.
    {
        Rig rig;
        juce::MidiBuffer hold;
        hold.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
        bool ok = true;

        for (int i = 0; i < 100; ++i)
        {
            for (int k = 0; k < (int) rig->params().size(); ++k)
                if (random.nextInt (4) == 0 && rig->params()[(size_t) k].canAutomate)
                {
                    const auto& p = rig->params()[(size_t) k];
                    rig->set (k, p.kind == Param::Kind::number ? p.min + (p.max - p.min) * random.nextFloat() : std::round (p.max * random.nextFloat()));
                }

            auto audio = rig->acceptsMidi() ? rig.play (0.02, i % 10 == 0 ? hold : juce::MidiBuffer()) : noise (48000.0, 0.02, -12.0f, 2, i + 1);

            if (! rig->acceptsMidi())
                rig.run (audio);

            ok = ok && finite (audio, 64.0f);
        }

        t.check (ok, "the sound stays finite while the controls move");
    }

    // A host can ask for a shorter block than it prepared, and prepare again at another rate.
    {
        Rig rig;
        rig->prepareToPlay (96000.0, 128);
        juce::AudioBuffer<float> b (2, 128);
        juce::MidiBuffer m;
        b.clear();
        rig->processBlock (b, m);
        t.check (finite (b, 1.0f), "it can be prepared again");
    }

    t.check (allocations == 0, "nothing is allocated while processing (" + juce::String (allocations.load()) + " were)");

    // How much of a core it takes, at its defaults.
    {
        Rig rig;
        auto audio = noise (48000.0, 4.0, -12.0f);
        const auto began = juce::Time::getMillisecondCounterHiRes();

        if (rig->acceptsMidi())
            rig.play (4.0, chord (48000.0, 3.5));
        else
            rig.run (audio);

        std::printf ("  %.1f%% of a core at 48 kHz\n", (juce::Time::getMillisecondCounterHiRes() - began) / 40.0);
    }
}

void checkLanguage (Tester& t)
{
    Rig rig;
    t.check (rig->run ("help").ok, "help");
    t.check (rig->run ("params").ok, "params");
    t.check (rig->run ("reset").ok, "reset");
    t.check (rig->run ("preset next").ok, "preset next");
    t.check (rig->run ("undo").ok, "undo");
    t.check (! rig->run ("flibbertigibbet 3").ok, "nonsense is refused");

    for (const auto& p : rig->params())
    {
        t.check (rig->run (p.name).ok, p.name + " alone says what it is");

        if (p.kind == Param::Kind::toggle)
            for (const auto& typed : { p.name, p.id })
                for (const bool on : { true, false })
                {
                    rig->run (typed + (on ? " on" : " off"));
                    t.check ((rig->get (rig->indexOf (p.id)) >= 0.5f) == on, typed.quoted() + (on ? " on" : " off") + " switches it");
                }

        t.check (rig->run (p.name + " down").ok && rig->run (p.name + " up").ok, p.name + " goes up and down");
    }
}

void checkWindow (Tester& t)
{
    Rig rig;
    const std::unique_ptr<juce::AudioProcessorEditor> editor (rig->createEditor());
    auto& e = dynamic_cast<StockEditor&> (*editor);
    t.check (e.getWidth() <= 1200 && e.getHeight() <= 900, "the window fits a laptop (" + juce::String (e.getWidth()) + " x " + juce::String (e.getHeight()) + ")");

    const auto press = [&] (int code, juce::juce_wchar c = 0) { return e.keyPressed (juce::KeyPress (code, juce::ModifierKeys(), c)); };
    const auto type = [&] (const juce::String& s) { for (auto c : s) press ((int) c, c); };

    std::set<int> seen;

    for (size_t i = 0; i < rig->params().size(); ++i)
    {
        seen.insert (e.focusedParam());
        press (juce::KeyPress::rightKey);
    }

    t.check (seen.size() == rig->params().size(), "the right arrow reaches every control");

    // A number, by typing and by the arrows.
    for (int i = 0; i < (int) rig->params().size(); ++i)
        if (const auto& p = rig->params()[(size_t) i]; p.kind == Param::Kind::number)
        {
            type (p.id + " " + p.text (p.max));
            press (juce::KeyPress::returnKey);
            t.near (rig->get (i), p.max, std::abs (p.max) * 0.02 + 0.06, "typing a value and enter sets it");
            e.focusParam (i);
            press (juce::KeyPress::downKey);
            t.check (rig->get (i) < p.max, "the down arrow lowers it");
            press (juce::KeyPress::deleteKey);
            t.near (rig->get (i), p.def, std::abs (p.def) * 1.0e-3 + 1.0e-3, "delete puts back its default");
            break;
        }

    t.check (! press (juce::KeyPress::spaceKey, ' '), "space on an empty line is the host's");
}

void put (juce::OutputStream& out, const char* four) { out.write (four, 4); }
} // namespace

// VST3's class ID as Steinberg writes it (moduleinfo.json, .vstpreset, OpenPresets): the same
// text on every system, though the bytes behind it are ordered differently on Windows.
static juce::String classId()
{
    const auto id = juce::VST3Interface::jucePluginId (JucePlugin_ManufacturerCode, JucePlugin_PluginCode, juce::VST3Interface::Type::component);
    std::array<int, 16> order { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

#if JUCE_WINDOWS
    order = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
#endif

    juce::String s;

    for (const auto i : order)
        s << juce::String::toHexString ((int) (juce::uint8) id[(size_t) i]).paddedLeft ('0', 2).toUpperCase();

    return s;
}

// Steinberg's preset file: a header (class ID, where the list is), the component's state, and a
// list saying where that is. taw_stock_verify loads each through a VST3 host.
static bool writePreset (const juce::File& file, const juce::MemoryBlock& state)
{
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    juce::FileOutputStream out (file);

    if (! out.openedOk())
        return false;

    const auto size = (juce::int64) state.getSize();
    put (out, "VST3");
    out.writeInt (1);
    out.write (classId().toRawUTF8(), 32);
    out.writeInt64 (48 + size);
    out.write (state.getData(), state.getSize());
    put (out, "List");
    out.writeInt (1);
    put (out, "Comp");
    out.writeInt64 (48);
    out.writeInt64 (size);
    out.flush();
    return out.getStatus().wasOk();
}

static juce::var object (std::initializer_list<std::pair<const char*, juce::var>> props)
{
    auto* o = new juce::DynamicObject();

    for (const auto& [k, v] : props)
        o->setProperty (k, v);

    return o;
}

static int writePresets (const juce::File& folder, const juce::File& json, const juce::var& descriptions, bool compareOnly)
{
    Rig rig;
    juce::Array<juce::var> entries;
    int problems = 0, unreviewed = 0;

    for (const auto& p : rig->presets())
    {
        const auto& d = descriptions[juce::Identifier (p.id)];
        const auto path = juce::File::createLegalFileName (p.category) + "/" + juce::File::createLegalFileName (p.name) + ".vstpreset";

        if (! d.isObject() || d["description"].toString().isEmpty())
        {
            std::printf ("FAILED: no description for %s\n", p.id.toRawUTF8());
            ++problems;
            continue;
        }

        unreviewed += (bool) d["reviewed"] ? 0 : 1; // for us only: it isn't in the published file
        rig->loadPreset (p.id);
        juce::MemoryBlock state;
        rig->getStateInformation (state);

        if (! compareOnly && ! writePreset (folder.getChildFile (path), state))
        {
            std::printf ("FAILED: couldn't write %s\n", path.toRawUTF8());
            ++problems;
        }

        auto entry = object ({ { "id", p.id }, { "name", p.name }, { "author", "taw" }, { "category", p.category },
                               { "description", d["description"] }, { "tags", d["tags"] }, { "source", d["source"] } });

        if (d["macros"].isArray())
            entry.getDynamicObject()->setProperty ("macros", d["macros"]);

        entry.getDynamicObject()->setProperty ("load", juce::Array<juce::var> {
            object ({ { "type", "file" }, { "format", "vst3" }, { "location", "standard" }, { "path", path } }),
            object ({ { "type", "manual" }, { "steps", juce::Array<juce::var> { "Preset menu, at the top of the window", p.category, p.name } } }) });
        entries.add (entry);
    }

    if (const auto* o = descriptions.getDynamicObject())
        for (const auto& [id, d] : o->getProperties())
            if (std::none_of (rig->presets().begin(), rig->presets().end(), [&, key = id.toString()] (const auto& p) { return p.id == key; }))
            {
                std::printf ("FAILED: a description for %s, which isn't a preset\n", id.toString().toRawUTF8());
                ++problems;
            }

    const auto text = juce::JSON::toString (object ({ { "openpresets", "0.1" },
                                                      { "plugin", object ({ { "name", rig->getName() }, { "vendor", JucePlugin_Manufacturer }, { "version", JucePlugin_VersionString },
                                                                            { "kind", JucePlugin_IsSynth ? "instrument" : "audio-effect" },
                                                                            { "ids", object ({ { "vst3", classId() } }) } }) },
                                                      { "presets", entries } })).replace ("\r\n", "\n") + "\n";

    if (compareOnly)
    {
        if (json.loadFileAsString().replace ("\r\n", "\n") != text)
        {
            std::printf ("FAILED: %s is out of date (build the taw_presets target)\n", json.getFileName().toRawUTF8());
            ++problems;
        }
    }
    else if (json != juce::File())
    {
        json.getParentDirectory().createDirectory();
        json.replaceWithText (text, false, false, "\n");
        std::printf ("%s: %d presets, %d of their descriptions not reviewed yet\n", rig->getName().toRawUTF8(), entries.size(), unreviewed);
    }

    return problems;
}
} // namespace taw::stock

int main (int argc, char** argv)
{
    using namespace taw::stock;
    const juce::ScopedJuceInitialiser_GUI gui;
    const juce::StringArray args (argv + 1, argc - 1);
    const auto here = juce::File::getCurrentWorkingDirectory();
    const juce::File source (juce::String (TAW_PLUGIN_SOURCE)); // the plugin's folder in the source tree
    const auto descriptions = juce::JSON::parse (source.getChildFile ("presets.descriptions.json"));

    if (args[0] == "test")
    {
        Tester t;
        checkParams (t);
        checkState (t);
        checkLanguage (t);
        checkPresets (t, juce::JSON::parse (source.getChildFile ("presets.json")));
        checkSound (t);
        checkWindow (t);
        t.failures += writePresets ({}, source.getChildFile ("factory.openpresets.json"), descriptions, true);
        pluginTests (t);
        std::printf ("%s: %d passed, %d failed\n", JucePlugin_Name, t.passed, t.failures);
        return t.failures > 0 ? 1 : 0;
    }

    if (args[0] == "window" && args.size() >= 2)
    {
        Rig rig;

        if (args.size() >= 3)
            rig.type (args[2]);

        // Some sound through it first, for meters.
        if (rig->acceptsMidi())
            rig.play (0.5, chord (48000.0, 1.0));
        else
        {
            auto audio = noise (48000.0, 0.5, -6.0f);
            rig.run (audio);
        }

        const std::unique_ptr<juce::AudioProcessorEditor> editor (rig->createEditor());
        juce::Timer::callAfterDelay (300, [] { juce::MessageManager::getInstance()->stopDispatchLoop(); });
        juce::MessageManager::getInstance()->runDispatchLoop();
        const auto file = here.getChildFile (args[1]);
        file.deleteFile();
        juce::FileOutputStream out (file);
        return out.openedOk() && juce::PNGImageFormat().writeImageToStream (editor->createComponentSnapshot (editor->getLocalBounds(), true, 2.0f), out) ? 0 : 1;
    }

    if (args[0] == "presets" && args.size() >= 2)
        return writePresets (here.getChildFile (args[1]), args.size() > 2 ? here.getChildFile (args[2]) : juce::File(), descriptions, false) > 0 ? 1 : 0;

    std::puts ("test | window <out.png> [command] | presets <folder> [json]");
    return 2;
}
