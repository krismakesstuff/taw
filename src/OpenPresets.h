#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <map>
#include <optional>
#include <vector>

// Reading OpenPresets files (github.com/krismakesstuff/openpresets, version 0.1): lists of a
// plugin's presets saying what each sounds like and how to load it. Message thread; no plugins
// here (PluginParams.cpp loads what this finds). Everything in a file is somebody else's text: it's
// checked, cleaned of control characters, kept as data, and never lets a path out of its folder.
namespace taw::openpresets
{
// One way to load a preset, as the file lists them, best first.
struct Method
{
    enum class Type { file, parameter, manual };

    Type type = Type::manual;
    juce::String format, path;    // file: "vst3", "au", "aax"; relative, with forward slashes
    bool besideManifest = false;  // file: in the file's own folder, else the standard preset folder
    juce::String name, vst3Param; // parameter: as the host shows it, and its VST3 ID ("" when not given)
    float value = 0.0f;           // parameter: 0 to 1
    juce::StringArray steps;      // manual: where to click
};

struct Preset
{
    juce::String id, name, description, source, author, category;
    juce::String plugin, vendor, kind; // kind: "instrument", "audio-effect" or "midi-effect"
    juce::String vst3; // the plugin's VST3 class ID, 32 hex digits, upper case ("" when it has none)
    bool bundled = false; // bundled: from the plugins that come with taw
    juce::StringArray tags, requires_;
    std::vector<std::pair<juce::String, juce::String>> macros; // name, effect
    std::vector<Method> load;
    juce::File manifest;
};

// Where the files are looked for, and presets' own files: the current user's first.
struct Places
{
    std::vector<juce::File> manifests; // each holds <vendor>/<plugin>/*.openpresets.json; later ones win
    std::vector<juce::File> presets;   // each holds <vendor>/<plugin>/<path> (VST3's standard preset folders)
    juce::File bundledManifests, bundledPresets; // beside taw (none: no plugins folder there)

    static Places standard(); // this system's
};

class Library
{
public:
    explicit Library (Places p = Places::standard()) : places (std::move (p)) {}

    // Reads what's new or changed since last time (at most once a second: it's called at each use).
    void refresh (bool now = false);

    // The current user's copy of a preset wins over the same id for all users, and that over taw's.
    const std::vector<Preset>& all() const { return presets; }
    std::vector<const Preset*> forPlugin (const juce::PluginDescription&) const; // the installed plugin's own

    // The best matches for some words: the name, the tags, the category and the description.
    // plugin: part of its name, or its class ID. tags: it must have each. total: how many matched.
    std::vector<const Preset*> search (const juce::String& words, const juce::String& plugin, const juce::String& kind,
                                       const juce::StringArray& tags, int limit, int& total) const;
    // The one a plugin (its name or class ID) and an id name; nullptr with why.
    const Preset* find (const juce::String& plugin, const juce::String& id, juce::String& why) const;

    // The .vstpreset a file method names, checked (inside its folder even through links, a sane
    // size, for this plugin). None: why says.
    std::optional<juce::MemoryBlock> read (const Preset&, const Method&, juce::String& why) const;
    bool hasFile (const Preset&) const; // a file method whose file is there

    // Files that weren't valid, and why.
    struct Skipped { juce::File file; juce::String why; };
    const std::vector<Skipped>& skipped() const { return bad; }

private:
    struct Read // a file as last read
    {
        juce::Time modified;
        juce::int64 size = 0;
        std::vector<Preset> presets;
        juce::String why; // not valid
    };

    juce::File locate (const Preset&, const Method&, juce::String& why) const;

    Places places;
    std::map<juce::String, Read> files; // by path
    std::vector<Preset> presets;
    std::vector<Skipped> bad;
    double lastLook = -1.0e9;
};

juce::StringArray kinds(); // of plugin, as the files name them

// One file's contents: its presets, or why it isn't valid.
std::vector<Preset> parse (const juce::String& json, juce::String& why);

// Whether a path may be used at all: relative, forward slashes, no "..".
bool safePath (const juce::String& path);
// base/path, if it's a file really inside base (links followed); else none, and why.
juce::File insideOnly (const juce::File& base, const juce::String& path, juce::String& why);

// A VST3 class ID as the number JUCE keeps of it (PluginDescription::uniqueId), so a file can
// be matched to an installed plugin without loading it.
int juceId (const juce::String& vst3ClassId);
} // namespace taw::openpresets
