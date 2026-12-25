#include "OpenPresets.h"
#include "ParamLanguage.h"
#include "StockPlugins.h"

#include <filesystem>
#include <set>

namespace taw::openpresets
{
namespace
{
constexpr juce::int64 maxManifestBytes = 16 * 1024 * 1024, maxPresetBytes = 64 * 1024 * 1024;
constexpr int maxNesting = 32, maxManifests = 5000, maxPresetsInFile = 50000;
constexpr size_t presetHeaderBytes = 48; // "VST3", a version, the class ID, where the list is

std::filesystem::path nativePath (const juce::File& f)
{
#if JUCE_WINDOWS
    return std::filesystem::path (f.getFullPathName().toWideCharPointer());
#else
    return std::filesystem::path (f.getFullPathName().toRawUTF8());
#endif
}

juce::File fileOf (const std::filesystem::path& p)
{
#if JUCE_WINDOWS
    return juce::File (juce::String (p.wstring().c_str()));
#else
    return juce::File (juce::String::fromUTF8 (p.string().c_str()));
#endif
}

// Text for a terminal and an agent: no control characters (an escape sequence in a name would
// run in the terminal) and nothing that reorders the line around it.
juce::String clean (const juce::String& text)
{
    juce::String out;

    for (auto p = text.getCharPointer(); ! p.isEmpty();)
    {
        const auto c = p.getAndAdvance();
        const bool control = c < 32 || (c >= 127 && c < 160) || (c >= 0x200b && c <= 0x200f) || (c >= 0x2028 && c <= 0x202e)
                             || (c >= 0x2066 && c <= 0x2069) || c == 0xfeff;
        out << (control ? juce::juce_wchar (' ') : c);
    }

    return out.trim();
}

// JUCE's parser goes one call deeper for each bracket, so a file of nothing but brackets would
// run it out of stack.
bool nestsTooDeep (const juce::String& json)
{
    int depth = 0;
    bool inString = false;

    for (auto p = json.getCharPointer(); ! p.isEmpty();)
    {
        const auto c = p.getAndAdvance();

        if (inString)
        {
            if (c == '\\' && ! p.isEmpty())
                ++p;
            else if (c == '"')
                inString = false;
        }
        else if (c == '"')
            inString = true;
        else if (c == '{' || c == '[')
        {
            if (++depth > maxNesting)
                return true;
        }
        else if (c == '}' || c == ']')
            --depth;
    }

    return false;
}

// A folder name from a plugin's or vendor's name: what file systems don't take, as "_".
juce::String folderName (const juce::String& name)
{
    auto out = name.trim();

    for (const auto c : juce::String ("\\/:*?\"<>|"))
        out = out.replaceCharacter (c, '_');

    out = out.trimCharactersAtEnd (". ");
    return out.isEmpty() ? juce::String ("_") : out;
}

struct Reader
{
    juce::String why;

    bool fail (const juce::String& where, const juce::String& what)
    {
        if (why.isEmpty())
            why = where + ": " + what;

        return false;
    }

    // A required piece of text. (One of nothing but control characters is empty too.)
    bool text (const juce::var& v, const char* name, const juce::String& where, juce::String& out, bool optional = false)
    {
        const auto& t = v[name];

        if (t.isVoid() && optional)
            return true;

        out = clean (t.toString());
        return (t.isString() && out.isNotEmpty()) || fail (where, juce::String (name) + " must be text");
    }

    bool texts (const juce::var& v, const char* name, const juce::String& where, juce::StringArray& out, bool optional)
    {
        const auto& list = v[name];

        if (list.isVoid() && optional)
            return true;

        if (list.isArray() && (optional || list.size() > 0))
        {
            for (const auto& t : *list.getArray())
            {
                const auto s = clean (t.toString());

                if (! t.isString() || s.isEmpty())
                    return fail (where, juce::String (name) + " must be a list of text");

                out.add (s);
            }

            return true;
        }

        return fail (where, juce::String (name) + " must be a list of text");
    }

    bool method (const juce::var& v, const juce::String& where, std::vector<Method>& out)
    {
        const auto type = v["type"].toString();
        Method m;

        if (! v["type"].isString())
            return fail (where, "a load method without a type");

        if (type == "file")
        {
            m.type = Method::Type::file;
            juce::String location;

            if (! text (v, "format", where, m.format) || ! text (v, "location", where, location))
                return false;

            // Kept exactly as written: cleaning could turn a refused path into another one.
            m.path = v["path"].toString();

            if (location != "standard" && location != "manifest")
                return fail (where, "location must be standard or manifest");

            if (! v["path"].isString() || ! safePath (m.path))
                return fail (where, "unsafe path " + clean (m.path).substring (0, 80).quoted());

            m.besideManifest = location == "manifest";
        }
        else if (type == "parameter")
        {
            m.type = Method::Type::parameter;
            const auto& value = v["normalized_value"];

            if (! text (v, "name", where, m.name))
                return false;

            if (! (value.isDouble() || value.isInt() || value.isInt64()) || ! ((double) value >= 0.0 && (double) value <= 1.0))
                return fail (where, "normalized_value must be from 0 to 1");

            m.value = (float) (double) value;
            m.vst3Param = clean (v["ids"]["vst3"].toString());
        }
        else if (type == "manual")
        {
            m.type = Method::Type::manual;

            if (! texts (v, "steps", where, m.steps, false))
                return false;
        }
        else
            return true; // a way this version doesn't know: skipped, as the spec says

        out.push_back (std::move (m));
        return true;
    }

    bool preset (const juce::var& v, const juce::String& where, Preset& p)
    {
        if (! v.isObject())
            return fail (where, "not an object");

        if (! text (v, "id", where, p.id))
            return false;

        const auto at = "preset " + p.id.substring (0, 60).quoted();

        if (! text (v, "name", at, p.name) || ! text (v, "description", at, p.description) || ! text (v, "source", at, p.source)
            || ! text (v, "author", at, p.author, true) || ! text (v, "category", at, p.category, true)
            || ! texts (v, "tags", at, p.tags, false) || ! texts (v, "requires", at, p.requires_, true))
            return false;

        if (p.description.length() > 500)
            return fail (at, "description is over 500 characters");

        if (! juce::StringArray { "author", "audio", "patch" }.contains (p.source))
            return fail (at, "source must be author, audio or patch");

        for (const auto& t : p.tags)
            if (! t.containsOnly ("abcdefghijklmnopqrstuvwxyz0123456789-") || t.startsWithChar ('-') || t.endsWithChar ('-') || t.contains ("--"))
                return fail (at, "tag " + t.substring (0, 40).quoted() + " isn't lowercase and hyphenated");

        if (const auto& macros = v["macros"]; ! macros.isVoid())
        {
            if (! macros.isArray())
                return fail (at, "macros must be a list");

            for (const auto& m : *macros.getArray())
            {
                juce::String name, effect;

                if (! text (m, "name", at + " macro", name) || ! text (m, "effect", at + " macro", effect))
                    return false;

                p.macros.push_back ({ name, effect });
            }
        }

        if (! v["load"].isArray() || v["load"].size() == 0)
            return fail (at, "load must be a list of ways to load it");

        for (const auto& m : *v["load"].getArray())
            if (! method (m, at, p.load))
                return false;

        return true;
    }
};
} // namespace

bool safePath (const juce::String& path)
{
    if (path.isEmpty() || path.length() > 1000 || path.containsAnyOf ("\\:"))
        return false;

    for (auto p = path.getCharPointer(); ! p.isEmpty();)
        if (const auto c = p.getAndAdvance(); c < 32 || c == 127)
            return false;

    // An empty part is a slash at either end, or two together. Windows drops dots and spaces at
    // the end of a name, so ".. " is ".." there.
    for (const auto& part : juce::StringArray::fromTokens (path, "/", {}))
        if (part.trimCharactersAtEnd (". ").isEmpty())
            return false;

    return true;
}

juce::File insideOnly (const juce::File& base, const juce::String& path, juce::String& why)
{
    if (! safePath (path))
    {
        why = "unsafe path";
        return {};
    }

    std::error_code error;
    const auto root = std::filesystem::canonical (nativePath (base), error);
    const auto file = error ? std::filesystem::path() : std::filesystem::canonical (nativePath (base.getChildFile (path)), error);

    if (error || ! std::filesystem::is_regular_file (file, error) || error)
    {
        why = "not found";
        return {};
    }

    if (std::mismatch (root.begin(), root.end(), file.begin(), file.end()).first != root.end())
    {
        why = "it's a link to somewhere outside its folder";
        return {};
    }

    return fileOf (file);
}

int juceId (const juce::String& vst3ClassId)
{
    // The four numbers of the ID as it's written, whichever order a system keeps its bytes in.
    juce::uint32 value = 0;

    for (int i = 0; i < 4; ++i)
        value = value * 31 + (juce::uint32) vst3ClassId.substring (i * 8, i * 8 + 8).getHexValue32();

    return (int) value;
}

juce::StringArray kinds() { return { "instrument", "audio-effect", "midi-effect" }; }

std::vector<Preset> parse (const juce::String& json, juce::String& why)
{
    juce::var root;

    if (nestsTooDeep (json))
        why = "nested too deep";
    else if (const auto r = juce::JSON::parse (json, root); r.failed())
        why = "not JSON (" + r.getErrorMessage() + ")";
    else if (! root.isObject())
        why = "not a JSON object";
    else if (const auto version = root["openpresets"].toString(); version != "0.1")
        why = version.isEmpty() ? juce::String ("no openpresets version") : "OpenPresets " + clean (version).substring (0, 20) + ", which this taw doesn't read (0.1)";
    else if (! root["plugin"].isObject() || ! root["presets"].isArray())
        why = "no plugin, or no presets";
    else if (root["presets"].size() > maxPresetsInFile)
        why = "more than " + juce::String (maxPresetsInFile) + " presets";

    if (why.isNotEmpty())
        return {};

    Reader read;
    Preset base;
    juce::String pluginVersion;
    const auto& plugin = root["plugin"];
    const auto& ids = plugin["ids"];

    if (! read.text (plugin, "name", "plugin", base.plugin) || ! read.text (plugin, "vendor", "plugin", base.vendor)
        || ! read.text (plugin, "version", "plugin", pluginVersion) || ! read.text (plugin, "kind", "plugin", base.kind))
    {
        why = read.why;
        return {};
    }

    base.vst3 = ids["vst3"].toString().toUpperCase();

    if (! kinds().contains (base.kind))
        why = "plugin: kind must be " + kinds().joinIntoString (", ", 0, 2) + " or " + kinds()[2];
    else if (base.vst3.isNotEmpty() && (base.vst3.length() != 32 || ! base.vst3.containsOnly ("0123456789ABCDEF")))
        why = "plugin: ids.vst3 must be 32 hex digits";
    else if (base.vst3.isEmpty() && ! ids["au"].isObject() && ! ids["aax"].isObject())
        why = "plugin: no ids";

    std::vector<Preset> out;
    std::set<juce::String> seen;

    for (int i = 0; i < root["presets"].size() && why.isEmpty(); ++i)
    {
        auto p = base;

        if (! read.preset (root["presets"][i], "preset " + juce::String (i + 1), p))
            why = read.why;
        else if (! seen.insert (p.id).second)
            why = "preset " + p.id.substring (0, 60).quoted() + ": id is used more than once";
        else
            out.push_back (std::move (p));
    }

    return why.isEmpty() ? out : std::vector<Preset>();
}

//==============================================================================
Places Places::standard()
{
    Places p;
    const auto special = [] (juce::File::SpecialLocationType t) { return juce::File::getSpecialLocation (t); };
    const auto user = special (juce::File::userApplicationDataDirectory), common = special (juce::File::commonApplicationDataDirectory);

#if JUCE_MAC
    // JUCE's are ~/Library and /Library.
    p.manifests = { common.getChildFile ("Application Support/OpenPresets"), user.getChildFile ("Application Support/OpenPresets") };
    p.presets = { user.getChildFile ("Audio/Presets"), common.getChildFile ("Audio/Presets") };
#elif JUCE_WINDOWS
    p.manifests = { common.getChildFile ("OpenPresets"), user.getChildFile ("OpenPresets") }; // %PROGRAMDATA%, %APPDATA%
    p.presets = { special (juce::File::userDocumentsDirectory).getChildFile ("VST3 Presets"), common.getChildFile ("VST3 Presets") };
#else
    juce::ignoreUnused (user, common);
    const auto home = special (juce::File::userHomeDirectory);
    const auto xdg = juce::SystemStats::getEnvironmentVariable ("XDG_DATA_HOME", {});
    p.manifests = { juce::File ("/usr/share/openpresets"),
                    juce::File::isAbsolutePath (xdg) ? juce::File (xdg).getChildFile ("openpresets") : home.getChildFile (".local/share/openpresets") };
    p.presets = { home.getChildFile (".vst3/presets"), juce::File ("/usr/share/vst3/presets"), juce::File ("/usr/local/share/vst3/presets") };
#endif

    if (const auto beside = stock::folder(); beside != juce::File())
    {
        p.bundledManifests = beside.getChildFile ("OpenPresets");
        p.bundledPresets = beside.getChildFile ("Presets");
    }

    return p;
}

void Library::refresh (bool now)
{
    const auto ms = juce::Time::getMillisecondCounterHiRes();

    if (! now && ms - lastLook < 1000.0)
        return;

    lastLook = ms;

    // <root>/<vendor>/<plugin>/<file>, and no deeper: a loop of links can't hold it up.
    std::vector<std::pair<juce::File, bool>> found;
    auto look = [&] (const juce::File& root, bool bundled)
    {
        if (root == juce::File() || ! root.isDirectory())
            return;

        for (const auto& vendor : root.findChildFiles (juce::File::findDirectories, false))
            for (const auto& plugin : vendor.findChildFiles (juce::File::findDirectories, false))
            {
                auto manifests = plugin.findChildFiles (juce::File::findFiles, false, "*.openpresets.json");
                manifests.sort();

                for (const auto& f : manifests)
                    if ((int) found.size() < maxManifests)
                        found.push_back ({ f, bundled });
            }
    };

    look (places.bundledManifests, true);

    for (const auto& root : places.manifests)
        look (root, false);

    std::map<juce::String, Read> next;
    bool changed = found.size() != files.size();

    for (const auto& [file, bundled] : found)
    {
        const auto path = file.getFullPathName();
        Read r;
        r.modified = file.getLastModificationTime();
        r.size = file.getSize();

        if (const auto old = files.find (path); old != files.end() && old->second.modified == r.modified && old->second.size == r.size)
        {
            next[path] = std::move (old->second);
            continue;
        }

        changed = true;

        if (r.size > maxManifestBytes)
            r.why = "over " + juce::String (maxManifestBytes / (1024 * 1024)) + " MB";
        else
            r.presets = parse (file.loadFileAsString(), r.why);

        for (auto& p : r.presets)
        {
            p.manifest = file;
            p.bundled = bundled;
        }

        next[path] = std::move (r);
    }

    files = std::move (next);

    if (! changed)
        return;

    presets.clear();
    bad.clear();
    std::map<std::pair<juce::String, juce::String>, size_t> where; // plugin and id: its place in presets

    for (const auto& [file, bundled] : found)
    {
        const auto& r = files[file.getFullPathName()];

        if (r.why.isNotEmpty())
            bad.push_back ({ file, r.why });

        for (const auto& p : r.presets)
        {
            const std::pair key (p.vst3.isNotEmpty() ? p.vst3 : p.vendor + "/" + p.plugin, p.id);

            if (const auto had = where.find (key); had != where.end())
                presets[had->second] = p; // the later folder's wins, in the earlier one's place
            else
            {
                where[key] = presets.size();
                presets.push_back (p);
            }
        }
    }
}

std::vector<const Preset*> Library::forPlugin (const juce::PluginDescription& d) const
{
    std::vector<const Preset*> out;

    if (d.pluginFormatName == "VST3")
        for (const auto& p : presets)
            if (p.vst3.isNotEmpty() && juceId (p.vst3) == d.uniqueId)
                out.push_back (&p);

    return out;
}

namespace
{
bool isPlugin (const Preset& p, const juce::String& asked, bool whole)
{
    return p.vst3.equalsIgnoreCase (asked)
           || (whole ? p.plugin.equalsIgnoreCase (asked) || (p.vendor + " " + p.plugin).equalsIgnoreCase (asked)
                     : (p.vendor + " " + p.plugin).containsIgnoreCase (asked));
}
} // namespace

std::vector<const Preset*> Library::search (const juce::String& words, const juce::String& pluginIn, const juce::String& kind,
                                            const juce::StringArray& tags, int limit, int& total) const
{
    struct Hit { const Preset* preset; int words, score; };
    std::vector<Hit> hits;
    const auto plugin = pluginIn.trim();
    juce::StringArray asked;

    // "a warm pad for verses": the little words say nothing.
    for (const auto& piece : lang::detail::pieces (words))
        if (! juce::StringArray { "a", "an", "and", "the", "for", "of", "on", "in", "with", "to", "that", "or", "sound", "preset" }.contains (piece.text))
            asked.addIfNotAlreadyThere (piece.text);

    for (const auto& p : presets)
    {
        if ((plugin.isNotEmpty() && ! isPlugin (p, plugin, false)) || (kind.isNotEmpty() && p.kind != kind))
            continue;

        if (std::any_of (tags.begin(), tags.end(), [&] (const auto& t) { return ! p.tags.contains (t, true); }))
            continue;

        Hit h { &p, 0, 0 };
        const auto tagText = p.tags.joinIntoString (" ");

        for (const auto& w : asked)
        {
            const int score = (lang::hasWords (p.name, w) ? 6 : 0) + (lang::hasWords (tagText, w) ? 5 : 0) + (lang::hasWords (p.category, w) ? 3 : 0)
                              + (lang::hasWords (p.plugin, w) ? 2 : 0) + (lang::hasWords (p.description, w) ? 2 : 0);
            h.words += score > 0 ? 1 : 0;
            h.score += score;
        }

        if (asked.isEmpty() || h.words > 0)
            hits.push_back (h);
    }

    std::stable_sort (hits.begin(), hits.end(), [] (const Hit& a, const Hit& b)
                      { return a.words != b.words ? a.words > b.words : a.score > b.score; });
    total = (int) hits.size();
    std::vector<const Preset*> out;

    for (size_t i = 0; i < hits.size() && (int) i < limit; ++i)
        out.push_back (hits[i].preset);

    return out;
}

const Preset* Library::find (const juce::String& pluginIn, const juce::String& id, juce::String& why) const
{
    const auto plugin = pluginIn.trim();
    std::vector<const Preset*> found;

    for (const bool whole : { true, false })
        if (found.empty())
            for (const auto& p : presets)
                if (p.id == id && (plugin.isEmpty() || isPlugin (p, plugin, whole)))
                    found.push_back (&p);

    if (found.size() == 1)
        return found.front();

    if (found.empty())
    {
        why = "no preset " + id.quoted() + (plugin.isNotEmpty() ? " for a plugin called " + plugin.quoted() : juce::String()) + " (search_presets finds them)";
        return nullptr;
    }

    juce::StringArray plugins;

    for (const auto* p : found)
        plugins.addIfNotAlreadyThere (p->vendor + " " + p->plugin + " (" + p->vst3 + ")");

    why = "which plugin's? " + plugins.joinIntoString (", ");
    return nullptr;
}

juce::File Library::locate (const Preset& p, const Method& m, juce::String& why) const
{
    if (m.type != Method::Type::file || m.format != "vst3")
    {
        why = "taw loads VST3 presets";
        return {};
    }

    if (! m.path.endsWithIgnoreCase (".vstpreset"))
    {
        why = "not a .vstpreset";
        return {};
    }

    if (m.besideManifest)
        return insideOnly (p.manifest.getParentDirectory(), m.path, why);

    // taw's own presets come from beside taw first, so they're the version its plugins are.
    auto roots = places.presets;

    if (places.bundledPresets != juce::File())
        roots.insert (p.bundled ? roots.begin() : roots.end(), places.bundledPresets);

    for (const auto& root : roots)
    {
        juce::String problem;

        if (const auto f = insideOnly (root.getChildFile (folderName (p.vendor)).getChildFile (folderName (p.plugin)), m.path, problem); f != juce::File())
            return f;

        if (why.isEmpty() || problem != "not found")
            why = problem;
    }

    return {};
}

std::optional<juce::MemoryBlock> Library::read (const Preset& p, const Method& m, juce::String& why) const
{
    const auto file = locate (p, m, why);

    if (file == juce::File())
        return {};

    why.clear();
    juce::MemoryBlock data;

    if (file.getSize() > maxPresetBytes)
        why = "over " + juce::String (maxPresetBytes / (1024 * 1024)) + " MB";
    else if (! file.loadFileAsData (data))
        why = "couldn't be read";
    else if (data.getSize() < presetHeaderBytes || std::memcmp (data.getData(), "VST3", 4) != 0)
        why = "not a VST3 preset";
    else if (! juce::String::fromUTF8 (static_cast<const char*> (data.getData()) + 8, 32).equalsIgnoreCase (p.vst3))
        why = "a preset for another plugin";

    return why.isEmpty() ? std::optional<juce::MemoryBlock> (std::move (data)) : std::nullopt;
}

bool Library::hasFile (const Preset& p) const
{
    juce::String why;
    return std::any_of (p.load.begin(), p.load.end(), [&] (const auto& m)
                        { return m.type == Method::Type::file && locate (p, m, why) != juce::File(); });
}
} // namespace taw::openpresets
