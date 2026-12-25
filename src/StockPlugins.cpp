#include "StockPlugins.h"
#include "OpenPresets.h"
#include "Session.h"

namespace taw::stock
{
namespace
{
// The class IDs in a bundle's moduleinfo.json. It has commas a strict JSON reader won't take, and
// only these are wanted, so they're picked out of the text.
juce::StringArray classIds (const juce::File& bundle)
{
    juce::StringArray ids;
    const auto info = bundle.getChildFile ("Contents/Resources/moduleinfo.json");

    if (info.getSize() > 1024 * 1024)
        return ids;

    auto text = info.loadFileAsString();

    while (text.contains ("\"CID\""))
    {
        text = text.fromFirstOccurrenceOf ("\"CID\"", false, false);
        const auto id = text.fromFirstOccurrenceOf ("\"", false, false).upToFirstOccurrenceOf ("\"", false, false).toUpperCase();

        if (id.length() == 32)
            ids.add (id);
    }

    return ids;
}

juce::File userPlugins()
{
    // As the VST3 spec has them, for one user.
#if JUCE_MAC
    return juce::File::getSpecialLocation (juce::File::userHomeDirectory).getChildFile ("Library/Audio/Plug-Ins/VST3");
#elif JUCE_WINDOWS
    return juce::File::getSpecialLocation (juce::File::windowsLocalAppData).getChildFile ("Programs/Common/VST3");
#else
    return juce::File::getSpecialLocation (juce::File::userHomeDirectory).getChildFile (".vst3");
#endif
}

bool sameContents (const juce::File& a, const juce::File& b)
{
    if (a.isDirectory() != b.isDirectory())
        return false;

    if (! a.isDirectory())
        return a.hasIdenticalContentTo (b);

    const auto inA = a.findChildFiles (juce::File::findFilesAndDirectories, false);

    return inA.size() == b.getNumberOfChildFiles (juce::File::findFilesAndDirectories)
           && std::all_of (inA.begin(), inA.end(), [&] (const auto& f) { return sameContents (f, b.getChildFile (f.getFileName())); });
}

// A whole new copy beside it first, then the two change places, so there's always one that works.
bool replaceBundle (const juce::File& from, const juce::File& to)
{
    const auto fresh = to.getSiblingFile (to.getFileName() + ".taw-new"), old = to.getSiblingFile (to.getFileName() + ".taw-old");
    fresh.deleteRecursively();
    old.deleteRecursively();

    if (! from.copyDirectoryTo (fresh) || (to.exists() && ! to.moveFileTo (old)))
    {
        fresh.deleteRecursively();
        return false;
    }

    if (! fresh.moveFileTo (to))
    {
        old.moveFileTo (to);
        fresh.deleteRecursively();
        return false;
    }

    old.deleteRecursively();
    return true;
}

struct Installer
{
    int copied = 0, already = 0, left = 0, failed = 0;

    // What this has written before, by path: a preset file that isn't as taw left it is the
    // user's now (saved over from a DAW).
    juce::File receipt = configFolder().getChildFile ("installed-plugins.json");
    juce::var wrote = juce::JSON::parse (receipt);

    Installer()
    {
        if (! wrote.isObject())
            wrote = juce::var (new juce::DynamicObject());
    }

    static void line (const char* what, const juce::File& f, const juce::String& why = {})
    {
        std::printf ("  %-10s %s%s\n", what, f.getFullPathName().toRawUTF8(), why.isNotEmpty() ? (" (" + why + ")").toRawUTF8() : "");
    }

    void bundle (const juce::File& from, const juce::File& to)
    {
        if (to.isSymbolicLink())
            return ++left, line ("left", to, "it's a link");

        if (to.exists() && ! samePlugin (from, to))
            return ++left, line ("left", to, "it isn't taw's");

        if (to.exists() && sameContents (from, to))
            return ++already, line ("there", to);

        const bool was = to.exists();

        if (! to.getParentDirectory().createDirectory() || ! replaceBundle (from, to))
            return ++failed, line ("FAILED", to, "couldn't be written; is a DAW using it?");

        ++copied;
        line (was ? "updated" : "installed", to);
    }

    // Enough to tell a file from an edited one (FNV-1a).
    static juce::String hash (const juce::File& f)
    {
        juce::MemoryBlock data;
        f.loadFileAsData (data);
        juce::uint64 h = 14695981039346656037ull;

        for (const auto c : data)
            h = (h ^ (juce::uint8) c) * 1099511628211ull;

        return juce::String::toHexString ((juce::int64) h);
    }

    void file (const juce::File& from, const juce::File& to)
    {
        const auto path = to.getFullPathName();

        if (to.exists() && ! to.isSymbolicLink() && sameContents (from, to))
        {
            ++already;
            wrote.getDynamicObject()->setProperty (path, hash (to));
            return;
        }

        if (to.isSymbolicLink() || to.isDirectory() || (to.exists() && wrote[juce::Identifier (path)].toString() != hash (to)))
            return ++left, line ("left", to, "it isn't as taw made it");

        if (! to.getParentDirectory().createDirectory() || ! from.copyFileTo (to))
            return ++failed, line ("FAILED", to, "couldn't be written");

        ++copied;
        wrote.getDynamicObject()->setProperty (path, hash (to));
    }

    // Everything under a folder, to the same places under another.
    void tree (const char* what, const juce::File& from, const juce::File& to)
    {
        const int before = copied, had = already;

        for (const auto& f : from.findChildFiles (juce::File::findFiles, true))
            file (f, to.getChildFile (f.getRelativePathFrom (from)));

        std::printf ("  %s: %d copied, %d there already, in %s\n", what, copied - before, already - had, to.getFullPathName().toRawUTF8());
    }
};
} // namespace

juce::File folder()
{
    const auto beside = juce::File::getSpecialLocation (juce::File::currentExecutableFile).getSiblingFile ("plugins");
    return beside.isDirectory() ? beside : juce::File();
}

bool samePlugin (const juce::File& a, const juce::File& b)
{
    const auto ids = classIds (a);
    return ! ids.isEmpty() && ids == classIds (b);
}

int install()
{
    const auto from = folder();

    if (from == juce::File())
    {
        std::puts ("no plugins folder beside taw: this build came without them");
        return 1;
    }

    Installer in;
    auto bundles = from.findChildFiles (juce::File::findFilesAndDirectories, false, "*.vst3");
    bundles.sort();

    for (const auto& b : bundles)
        in.bundle (b, userPlugins().getChildFile (b.getFileName()));

    // The current user's folders, as the reader looks in them.
    const auto places = openpresets::Places::standard();
    in.tree ("presets", from.getChildFile ("Presets"), places.presets.front());
    in.tree ("preset descriptions (OpenPresets)", from.getChildFile ("OpenPresets"), places.manifests.back());

    if (configFolder().createDirectory())
        in.receipt.replaceWithText (juce::JSON::toString (in.wrote));

    std::printf ("%d copied, %d there already, %d left as they were, %d failed\n", in.copied, in.already, in.left, in.failed);

    if (in.copied > 0)
        std::puts ("Other DAWs find the plugins the next time they scan.");

    return in.failed > 0 ? 1 : 0;
}
} // namespace taw::stock
