#include "StockPlugin.h"

#include "../../src/ParamLanguage.h"
#include "StockEditor.h"

namespace taw::stock
{
namespace
{
const juce::Identifier presetKey ("preset");
} // namespace

juce::AudioProcessor::BusesProperties StockPlugin::buses (const Info& info)
{
    BusesProperties b;
    const auto stereo = juce::AudioChannelSet::stereo();

    if (! info.instrument)
        b = b.withInput ("Input", stereo, true);

    b = b.withOutput ("Output", stereo, true);
    return info.sidechain ? b.withInput ("Sidechain", stereo, false) : b;
}

StockPlugin::StockPlugin (Info i, std::vector<Param> p)
    : AudioProcessor (buses (i)), info (std::move (i)), list (std::move (p))
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    for (const auto& d : list)
        layout.add (d.make());

    tree = std::make_unique<juce::AudioProcessorValueTreeState> (*this, nullptr, "STATE", std::move (layout));

    for (const auto& d : list)
        host.push_back (tree->getParameter (d.id));

    parsePresets();
}

StockPlugin::~StockPlugin() = default;

juce::AudioProcessorEditor* StockPlugin::createEditor() { return new StockEditor (*this); }

const std::atomic<float>& StockPlugin::raw (const juce::String& id) const
{
    auto* v = tree->getRawParameterValue (id);
    jassert (v != nullptr);
    static const std::atomic<float> none { 0.0f };
    return v != nullptr ? *v : none;
}

int StockPlugin::indexOf (const juce::String& id) const
{
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i].id == id)
            return (int) i;

    return -1;
}

//==============================================================================
bool StockPlugin::isBusesLayoutSupported (const BusesLayout& l) const
{
    const auto mono = juce::AudioChannelSet::mono(), stereo = juce::AudioChannelSet::stereo();
    const auto out = l.getMainOutputChannelSet();

    if (info.instrument)
        return out == stereo;

    if (info.sidechain && l.inputBuses.size() > 1)
        if (const auto key = l.getChannelSet (true, 1); ! key.isDisabled() && key != mono && key != stereo)
            return false;

    return (out == mono || out == stereo) && l.getMainInputChannelSet() == out;
}

void StockPlugin::prepareToPlay (double sampleRate, int maxBlock)
{
    prepare (sampleRate, juce::jmax (1, maxBlock));
}

void StockPlugin::processBlock (juce::AudioBuffer<float>& block, juce::MidiBuffer& midi)
{
    const juce::ScopedNoDenormals noDenormals;

    if (block.getNumSamples() == 0)
        return;

    if (info.instrument)
        block.clear();

    auto main = getBusBuffer (block, false, 0);
    const auto key = info.sidechain && getBusCount (true) > 1 && getBus (true, 1)->isEnabled() ? getBusBuffer (block, true, 1)
                                                                                                : juce::AudioBuffer<float>();
    process (main, key, midi);
}

//==============================================================================
void StockPlugin::getStateInformation (juce::MemoryBlock& out)
{
    juce::XmlElement xml ("TAWPLUGIN");
    xml.setAttribute ("version", 1);

    if (presetId.isNotEmpty())
        xml.setAttribute (presetKey, presetId);

    // By id and in real units, so a range can widen later without moving old sounds.
    for (size_t i = 0; i < list.size(); ++i)
        xml.createNewChildElement ("P")->setAttribute ("id", list[i].id);

    for (size_t i = 0; i < list.size(); ++i)
        xml.getChildElement ((int) i)->setAttribute ("v", juce::String (get ((int) i), 6));

    copyXmlToBinary (xml, out);
}

void StockPlugin::setStateInformation (const void* data, int size)
{
    const auto xml = getXmlFromBinary (data, size);

    if (xml == nullptr || ! xml->hasTagName ("TAWPLUGIN"))
        return;

    Step s;

    for (const auto& d : list) // one the state doesn't know (made by an older version): its default
        s.values.push_back (d.def);

    for (const auto* p : xml->getChildWithTagNameIterator ("P"))
        if (const auto i = indexOf (p->getStringAttribute ("id")); i >= 0)
            s.values[(size_t) i] = juce::jlimit (list[(size_t) i].min, list[(size_t) i].max, (float) p->getDoubleAttribute ("v", (double) list[(size_t) i].def));

    s.preset = xml->getStringAttribute (presetKey);
    apply (s);
}

//==============================================================================
float StockPlugin::get (int index) const { return param (index).convertFrom0to1 (param (index).getValue()); }
juce::String StockPlugin::textOf (int index) const { return list[(size_t) index].text (get (index)); }

StockPlugin::Step StockPlugin::now() const
{
    Step s;

    for (size_t i = 0; i < list.size(); ++i)
        s.values.push_back (get ((int) i));

    s.preset = presetId;
    return s;
}

void StockPlugin::apply (const Step& s)
{
    for (size_t i = 0; i < list.size(); ++i)
        if (const auto v = param ((int) i).convertTo0to1 (s.values[i]); ! juce::exactlyEqual (v, param ((int) i).getValue()))
            param ((int) i).setValueNotifyingHost (v);

    presetId = s.preset;
}

void StockPlugin::remember()
{
    undoSteps.push_back (now());
    redoSteps.clear();

    if (undoSteps.size() > 200)
        undoSteps.erase (undoSteps.begin());
}

void StockPlugin::beginDrag (int index)
{
    if (dragging++ == 0)
        remember();

    param (index).beginChangeGesture();
}

void StockPlugin::endDrag (int index)
{
    param (index).endChangeGesture();
    dragging = juce::jmax (0, dragging - 1);
}

void StockPlugin::set (int index, float value)
{
    const auto& d = list[(size_t) index];
    auto& p = param (index);
    const auto v = p.convertTo0to1 (juce::jlimit (d.min, d.max, value));

    if (juce::exactlyEqual (v, p.getValue()))
        return;

    if (dragging > 0)
    {
        p.setValueNotifyingHost (v);
        return;
    }

    remember();
    p.beginChangeGesture();
    p.setValueNotifyingHost (v);
    p.endChangeGesture();
}

void StockPlugin::nudge (int index, double steps)
{
    const auto& d = list[(size_t) index];
    using Unit = Param::Unit;

    if (d.kind != Param::Kind::number)
        return set (index, get (index) + (steps > 0 ? 1.0f : -1.0f) * (float) juce::jmax (1.0, std::abs (steps)));

    switch (d.unit)
    {
        case Unit::db:
        case Unit::percent:
        case Unit::cents:
        case Unit::semitones:
            return set (index, get (index) + (float) steps * (d.max - d.min <= 2.0f ? 0.05f : 1.0f));

        case Unit::none:
        case Unit::hz:
        case Unit::ms:
        case Unit::seconds:
        case Unit::ratio:
        case Unit::times:
        case Unit::perSecond:
        case Unit::dbPerOct:
        default:
            // Whole numbers (voices, partials) by one; the rest a fiftieth of the knob.
            if (d.decimals == 0)
                return set (index, get (index) + (float) steps);

            return set (index, param (index).convertFrom0to1 (juce::jlimit (0.0f, 1.0f, param (index).getValue() + (float) steps * 0.02f)));
    }
}

bool StockPlugin::undo()
{
    if (undoSteps.empty())
        return false;

    redoSteps.push_back (now());
    const auto s = undoSteps.back();
    undoSteps.pop_back();
    apply (s);
    return true;
}

bool StockPlugin::redo()
{
    if (redoSteps.empty())
        return false;

    undoSteps.push_back (now());
    const auto s = redoSteps.back();
    redoSteps.pop_back();
    apply (s);
    return true;
}

//==============================================================================
// presets.json: { "presets": [ { "id", "name", "category", "values": { "threshold": -20,
// "mode": "ping-pong" } } ] }. Values in real units, or as text a person would type.
void StockPlugin::parsePresets()
{
    if (info.presets == nullptr)
        return;

    const auto json = juce::JSON::parse (juce::String::fromUTF8 (info.presets, info.presetsSize));

    if (const auto* all = json["presets"].getArray())
        for (const auto& j : *all)
        {
            Preset p { j["id"].toString(), j["name"].toString(), j["category"].toString(), {} };

            if (const auto* values = j["values"].getDynamicObject())
                for (const auto& [key, v] : values->getProperties())
                {
                    const auto i = indexOf (key.toString());
                    jassert (i >= 0); // the check program reports these

                    if (i < 0)
                        continue;

                    const auto value = v.isString() ? list[(size_t) i].value (v.toString()) : std::optional<float> ((float) (double) v);
                    jassert (value.has_value());

                    if (value)
                        p.values[key.toString()] = *value;
                }

            bank.push_back (std::move (p));
        }
}

bool StockPlugin::loadPreset (const juce::String& id)
{
    for (const auto& p : bank)
        if (p.id == id)
        {
            Step s;

            for (const auto& d : list)
            {
                const auto v = p.values.find (d.id);
                s.values.push_back (v != p.values.end() ? v->second : d.def);
            }

            s.preset = id;
            remember();
            apply (s);
            return true;
        }

    return false;
}

int StockPlugin::currentPreset() const
{
    for (size_t i = 0; i < bank.size(); ++i)
        if (bank[i].id == presetId)
            return (int) i;

    return -1;
}

bool StockPlugin::presetChanged() const
{
    const auto at = currentPreset();

    if (at < 0)
        return false;

    for (size_t i = 0; i < list.size(); ++i)
    {
        const auto& values = bank[(size_t) at].values;
        const auto v = values.find (list[i].id);
        const auto want = param ((int) i).convertTo0to1 (v != values.end() ? v->second : list[i].def);

        if (std::abs (want - param ((int) i).getValue()) > 1.0e-4f)
            return true;
    }

    return false;
}

//==============================================================================
Reply StockPlugin::run (const juce::String& lineIn)
{
    const auto line = lineIn.trim();
    const auto verb = line.upToFirstOccurrenceOf (" ", false, false).toLowerCase();
    const auto rest = line.fromFirstOccurrenceOf (" ", false, false).trim();
    const juce::String dot (juce::String::fromUTF8 (" \xc2\xb7 "));

    if (line.isEmpty())
        return {};

    if (const auto own = command (line))
        return *own;

    if (verb == "help" || verb == "?")
        return { true, "<parameter> <value>" + dot + "<parameter> up|down [n]" + dot + "reset [parameter]" + dot + "params [words]" + dot
                           + "preset <words>|next|prev" + dot + "presets [words]" + dot + "undo" + dot + "redo" };

    if (verb == "undo" && rest.isEmpty())
        return undo() ? Reply { true, "undone" } : Reply { false, "nothing to undo" };

    if (verb == "redo" && rest.isEmpty())
        return redo() ? Reply { true, "redone" } : Reply { false, "nothing to redo" };

    if (verb == "presets" || (verb == "preset" && rest.isEmpty()))
    {
        juce::StringArray names;

        for (const auto& p : bank)
            if (lang::hasWords (p.name + " " + p.category, rest))
                names.add (p.name);

        return names.isEmpty() ? Reply { false, "no presets matching " + rest.quoted() } : Reply { true, names.joinIntoString (dot) };
    }

    if (verb == "preset")
    {
        if (bank.empty())
            return { false, "no presets" };

        int pick = -1;
        const auto n = (int) bank.size(), at = currentPreset();

        if (rest.equalsIgnoreCase ("next") || rest.equalsIgnoreCase ("prev"))
            pick = at < 0 ? 0 : (at + (rest.equalsIgnoreCase ("next") ? 1 : n - 1)) % n;

        for (int i = 0; i < n && pick < 0; ++i)
            if (bank[(size_t) i].name.equalsIgnoreCase (rest) || bank[(size_t) i].id.equalsIgnoreCase (rest))
                pick = i;

        for (int i = 0; i < n && pick < 0; ++i)
            if (lang::hasWords (bank[(size_t) i].name + " " + bank[(size_t) i].category, rest))
                pick = i;

        if (pick < 0)
            return { false, "no preset matching " + rest.quoted() + dot + "presets lists them" };

        loadPreset (bank[(size_t) pick].id);
        return { true, "preset " + bank[(size_t) pick].name };
    }

    if (verb == "params")
    {
        juce::StringArray out;

        for (size_t i = 0; i < list.size(); ++i)
            if (lang::hasWords (list[i].name + " " + list[i].id, rest))
                out.add (list[i].name + " " + textOf ((int) i));

        return out.isEmpty() ? Reply { false, "no parameter matching " + rest.quoted() } : Reply { true, out.joinIntoString (dot) };
    }

    std::vector<lang::Named> names;

    for (const auto& d : list)
        names.push_back ({ d.id, d.name });

    if (verb == "reset")
    {
        if (rest.isEmpty())
        {
            remember();
            Step s;

            for (const auto& d : list)
                s.values.push_back (d.def);

            apply (s);
            return { true, "everything at its default" };
        }

        const auto m = lang::match (names, rest);

        if (m.index < 0)
            return { false, m.error };

        set (m.index, list[(size_t) m.index].def);
        return { true, list[(size_t) m.index].name + " " + textOf (m.index) };
    }

    const auto m = lang::match (names, line);

    if (m.index < 0)
        return { false, m.error + (m.error.startsWith ("no ") ? dot + "params lists them, help the rest" : juce::String()) };

    const auto& d = list[(size_t) m.index];

    if (m.rest.isEmpty()) // named alone: what it is, and what it takes
        return { true, d.name + " " + textOf (m.index) + dot
                           + (d.kind == Param::Kind::choice ? d.choices.joinIntoString (", ")
                              : d.kind == Param::Kind::toggle ? juce::String ("on, off")
                                                              : d.text (d.min) + " to " + d.text (d.max)) };

    if (const auto step = lang::step (m.rest))
    {
        if (step->amount && d.kind == Param::Kind::number)
            set (m.index, get (m.index) + (float) (step->direction * *step->amount));
        else
            nudge (m.index, step->direction * step->amount.value_or (1.0));
    }
    else if (const auto v = d.value (m.rest))
        set (m.index, *v);
    else
        return { false, d.name + " doesn't take " + m.rest.quoted() + dot
                            + (d.kind == Param::Kind::choice ? d.choices.joinIntoString (", ") : d.text (d.min) + " to " + d.text (d.max)) };

    return { true, d.name + " " + textOf (m.index) };
}
} // namespace taw::stock
