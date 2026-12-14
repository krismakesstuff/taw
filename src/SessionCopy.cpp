// copy session (a new folder with real copies, or one .zip for another machine) and opening a
// session's zip. SessionCopy.h says what each part does.

#include "App.h"
#include "Safety.h"

#if TAW_HUB
 #include "HubDevice.h"
#endif

namespace taw
{
namespace sessioncopy
{
static juce::String slashed (const juce::String& path) { return path.replaceCharacter ('\\', '/'); }

static juce::String relative (const juce::File& f, const juce::File& base)
{
    return f.getRelativePathFrom (base).replaceCharacter (juce::File::getSeparatorChar(), '/');
}

bool looksAbsolute (const juce::String& path)
{
    const auto p = path.trim();

    return juce::File::isAbsolutePath (p) || p.startsWithChar ('/') || p.startsWithChar ('\\') || p.startsWithChar ('~')
           || (p.length() >= 3 && juce::CharacterFunctions::isLetter (p[0]) && p[1] == ':' && (p[2] == '\\' || p[2] == '/'));
}

juce::File resolve (const juce::File& base, const juce::String& path)
{
    const auto p = path.trim();

    if (p.isEmpty())
        return {};

    if (juce::File::isAbsolutePath (p))
        return juce::File (p);

    if (looksAbsolute (p)) // another system's: nothing here
        return {};

    return base.getChildFile (slashed (p));
}

juce::File findTail (const juce::File& base, const juce::String& path)
{
    auto parts = juce::StringArray::fromTokens (path, "\\/", "");
    parts.removeEmptyStrings();

    if (! parts.isEmpty() && parts[0].endsWithChar (':'))
        parts.remove (0); // the drive

    for (int i = 0; i < parts.size(); ++i)
    {
        juce::StringArray tail;

        for (int j = i; j < parts.size(); ++j)
            tail.add (parts[j]);

        if (tail.contains ("..") || tail.contains ("."))
            continue;

        if (const auto f = base.getChildFile (tail.joinIntoString ("/")); f.existsAsFile() && f.isAChildOf (base))
            return f;
    }

    return {};
}

SessionCopyPlan plan (const juce::File& location, juce::ValueTree tree, bool withWork, bool zip,
                      const std::vector<std::pair<juce::String, juce::MemoryBlock>>& states)
{
    SessionCopyPlan out;
    const auto folder = Session::folderOf (location), own = Session::ownFolderOf (location);
    const bool named = Session::isNamedFile (location);
    std::map<juce::String, juce::File> entries; // its path in the copy -> where it's read from

    auto addAll = [&] (const juce::File& dir, const juce::String& prefix)
    {
        for (const auto& f : dir.findChildFiles (juce::File::findFiles, true))
            if (f.getFileName() != ".taw-lock")
                entries[prefix + relative (f, dir)] = f;
    };

    // The folder's own files and folders (audio, cams, samples...), but not what's one session
    // file's own: locks, unsaved changes, backups, bounces, the take journal, the other session
    // files and their folders. A named session file's plugin states, credits and history are in
    // its own folder; the ones at the top are session.json's.
    const auto bounces = folder.getChildFile (slashed (tree[ids::bounceFolder].toString()));

    for (const auto& c : folder.findChildFiles (juce::File::findFilesAndDirectories, false))
    {
        const auto n = c.getFileName();

        if (n == ".taw-lock" || n == "unsaved" || n == "backups" || n == "bounces" || c == bounces || n == "session.json"
            || n.startsWith ("session.json.damaged-") || n == "recording.json" || Session::isNamedFile (c)
            || n.containsIgnoreCase (juce::String (Session::fileSuffix) + ".damaged-") || (c.isDirectory() && n.endsWithIgnoreCase (".session"))
            || n.endsWithIgnoreCase (".part"))
            continue;

        if (named && (n == "plugins" || n == "credits.txt" || n == "history.log"))
            continue;

        if (c.isDirectory())
            addAll (c, n + "/");
        else
            entries[n] = c;
    }

    if (named)
    {
        if (const auto p = own.getChildFile ("plugins"); p.isDirectory())
            addAll (p, "plugins/");

        for (const auto* n : { "credits.txt", "history.log" })
            if (const auto f = own.getChildFile (n); f.existsAsFile())
                entries[n] = f;
    }

    // Plugin states written while editing (a plugin removed, its window closed), over the saved ones.
    if (const auto work = own.getChildFile ("unsaved"); withWork && work.isDirectory())
        for (const auto& f : work.findChildFiles (juce::File::findFiles, true))
            if (f.getParentDirectory() != work)
                entries[relative (f, work)] = f;

    // From outside the folder, into a zip: external/<its name> (external/2/<its name> for
    // another file of the same name).
    std::map<juce::String, juce::String> gatheredAs; // full path -> its path in the copy

    auto gather = [&] (const juce::File& f, const juce::String& under)
    {
        if (const auto it = gatheredAs.find (f.getFullPathName()); it != gatheredAs.end())
            return it->second;

        auto to = under + f.getFileName();

        for (int n = 2; entries.count (to) > 0; ++n)
            to = under + juce::String (n) + "/" + f.getFileName();

        entries[to] = f;
        gatheredAs[f.getFullPathName()] = to;
        ++out.gathered;
        return to;
    };

    // A path the copy reads relative to base (the folder; a plugin state's, its own folder).
    auto rewrite = [&] (const juce::String& path, const juce::File& base, const juce::String& gatherUnder)
    {
        if (path.trim().isEmpty())
            return path;

        if (const auto f = resolve (base, path); f != juce::File() && f.isAChildOf (base))
        {
            const auto rel = relative (f, base);

            if (f.existsAsFile() && entries.count (rel) == 0)
                entries[rel] = f; // in a place the copy leaves out (bounces\, say): this one's used

            return rel;
        }
        else if (! zip)
        {
            return path; // outside the folder: the copy is on this machine too
        }
        else if (f.existsAsFile())
        {
            return gather (f, gatherUnder);
        }

        // Not here: a path from another machine, perhaps, of something that is in the folder.
        if (const auto t = findTail (base, path); t != juce::File())
        {
            const auto rel = relative (t, base);

            if (entries.count (rel) == 0)
                entries[rel] = t;

            return rel;
        }

        return looksAbsolute (path) ? path : slashed (path);
    };

    std::function<void (juce::ValueTree)> walk = [&] (juce::ValueTree n)
    {
        for (const auto& id : { ids::file, ids::sample, ids::videoFile })
            if (n.hasProperty (id))
                if (const auto p = n[id].toString(), q = rewrite (p, folder, "external/"); q != p)
                    n.setProperty (id, q, nullptr);

        if (n.hasProperty (ids::pluginState))
            if (const auto p = n[ids::pluginState].toString(), q = rewrite (p, own, "plugins/external/"); q != p)
                n.setProperty (ids::pluginState, q, nullptr);

        for (int i = 0; i < n.getNumChildren(); ++i)
            walk (n.getChild (i));
    };
    walk (tree);

    // The bounce folder: inside the folder, relative; elsewhere it stays on this machine (a
    // zip's: bounces, in the session, since that place won't be on the next machine).
    if (const auto p = tree[ids::bounceFolder].toString(); p.isNotEmpty())
    {
        if (const auto f = resolve (folder, p); f != juce::File() && (f == folder || f.isAChildOf (folder)))
            tree.setProperty (ids::bounceFolder, f == folder ? juce::String (".") : relative (f, folder), nullptr);
        else if (zip)
            tree.setProperty (ids::bounceFolder, "bounces", nullptr);
    }

    // The plugins as they are now, over what's saved; then the session itself.
    for (const auto& [path, data] : states)
    {
        const auto to = slashed (path);
        entries.erase (to);
        out.made.emplace_back (to, data);
    }

    const auto json = juce::JSON::toString (treeToVar (tree), juce::JSON::FormatOptions{}.withSpacing (juce::JSON::Spacing::multiLine)) + "\n";
    entries.erase ("session.json");
    out.made.emplace_back ("session.json", juce::MemoryBlock (json.toRawUTF8(), json.getNumBytesAsUTF8()));

    for (const auto& [to, from] : entries)
    {
        out.files.push_back ({ from, to });
        out.bytes += from.getSize();
    }

    for (const auto& m : out.made)
        out.bytes += (juce::int64) m.second.getSize();

    return out;
}

int fixPaths (const juce::File& location)
{
    const auto file = Session::fileOf (location);
    auto tree = varToTree (juce::JSON::parse (file));

    if (! tree.hasType (ids::SESSION))
        return 0;

    const auto folder = Session::folderOf (location), own = Session::ownFolderOf (location);
    int changed = 0;

    auto fixed = [] (const juce::String& p, const juce::File& base)
    {
        if (p.trim().isEmpty())
            return p;

        if (looksAbsolute (p))
        {
            if (juce::File::isAbsolutePath (p) && juce::File (p).existsAsFile())
                return p; // it's on this machine

            if (const auto t = findTail (base, p); t != juce::File())
                return relative (t, base);

            return p; // missing: taw says so when it opens
        }

        return slashed (p);
    };

    std::function<void (juce::ValueTree)> walk = [&] (juce::ValueTree n)
    {
        for (const auto& id : { ids::file, ids::sample, ids::videoFile, ids::pluginState })
            if (n.hasProperty (id))
                if (const auto p = n[id].toString(), q = fixed (p, id == ids::pluginState ? own : folder); q != p)
                {
                    n.setProperty (id, q, nullptr);
                    ++changed;
                }

        for (int i = 0; i < n.getNumChildren(); ++i)
            walk (n.getChild (i));
    };
    walk (tree);

    // A bounce folder from another machine: bounces, in the session.
    if (const auto p = tree[ids::bounceFolder].toString(); p.isNotEmpty())
    {
        if (looksAbsolute (p) && ! (juce::File::isAbsolutePath (p) && juce::File (p).isDirectory()))
        {
            tree.setProperty (ids::bounceFolder, "bounces", nullptr);
            ++changed;
        }
        else if (! looksAbsolute (p) && slashed (p) != p)
        {
            tree.setProperty (ids::bounceFolder, slashed (p), nullptr);
            ++changed;
        }
    }

    if (changed > 0)
        file.replaceWithText (juce::JSON::toString (treeToVar (tree), juce::JSON::FormatOptions{}.withSpacing (juce::JSON::Spacing::multiLine)) + "\n");

    return changed;
}

bool safeEntry (const juce::ZipFile::ZipEntry& e)
{
    const auto n = slashed (e.filename);

    if (e.isSymbolicLink || n.isEmpty() || n.startsWithChar ('/') || (n.length() >= 2 && n[1] == ':'))
        return false;

    for (const auto& part : juce::StringArray::fromTokens (n, "/", ""))
        if (part == ".." || part.containsChar (':'))
            return false;

    return true;
}
} // namespace sessioncopy

//==============================================================================
// The shallowest session.json in a zip: its folder is the session ("" for the top). False when
// there's none.
static bool findSessionRoot (const juce::ZipFile& zip, juce::String& root)
{
    int best = -1;

    for (int i = 0; i < zip.getNumEntries(); ++i)
    {
        const auto n = zip.getEntry (i)->filename.replaceCharacter ('\\', '/');

        if (n.startsWith ("__MACOSX/") || ! n.fromLastOccurrenceOf ("/", false, false).equalsIgnoreCase ("session.json"))
            continue;

        const auto depth = n.length() - n.removeCharacters ("/").length();

        if (best < 0 || depth < best)
        {
            best = depth;
            root = n.dropLastCharacters (12); // "session.json"
        }
    }

    return best >= 0;
}

bool isSessionZip (const juce::File& file)
{
    if (! file.existsAsFile() || ! file.hasFileExtension ("zip"))
        return false;

    juce::ZipFile zip (file);
    juce::String root;
    return findSessionRoot (zip, root) && root.length() - root.removeCharacters ("/").length() <= 1;
}

Unpacked unpackSessionZip (const juce::File& file, const juce::File& intoFolder)
{
    Unpacked out;
    juce::ZipFile zip (file);

    if (zip.getNumEntries() == 0)
    {
        out.error = file.getFileName() + " isn't a zip taw can read";
        return out;
    }

    // Every entry stays inside, or nothing is unpacked.
    for (int i = 0; i < zip.getNumEntries(); ++i)
        if (! sessioncopy::safeEntry (*zip.getEntry (i)))
        {
            out.error = L"won't unpack " + file.getFileName() + ": " + zip.getEntry (i)->filename.quoted()
                        + " would land outside the folder it's unpacked to";
            return out;
        }

    juce::String root;

    if (! findSessionRoot (zip, root))
    {
        out.error = file.getFileName() + L" has no session.json in it \x00b7 not a taw session";
        return out;
    }

    const auto rootName = root.dropLastCharacters (1).fromLastOccurrenceOf ("/", false, false);
    const auto name = juce::File::createLegalFileName (rootName.isNotEmpty() ? rootName : file.getFileNameWithoutExtension()).trim();
    auto dest = intoFolder.getChildFile (name.isNotEmpty() ? name : juce::String ("session"));

    for (int n = 2; dest.exists(); ++n)
        dest = intoFolder.getChildFile (name + " " + juce::String (n));

    if (dest.getFileName() != name)
        out.note = L" \x00b7 as " + dest.getFileName() + " (" + name + " is there already)";

    if (! dest.createDirectory())
    {
        out.error = "couldn't make " + dest.getFullPathName();
        return out;
    }

    auto fail = [&] (const juce::String& why)
    {
        dest.deleteRecursively();
        out.error = why;
        return out;
    };

    for (int i = 0; i < zip.getNumEntries(); ++i)
    {
        const auto* e = zip.getEntry (i);
        const auto n = e->filename.replaceCharacter ('\\', '/');

        if (! n.startsWith (root) || n.startsWith ("__MACOSX/"))
            continue;

        const auto rel = n.substring (root.length());

        if (rel.isEmpty())
            continue;

        const auto target = dest.getChildFile (rel);

        if (! target.isAChildOf (dest))
            return fail ("won't unpack " + n.quoted() + ": it would land outside " + dest.getFullPathName());

        if (rel.endsWithChar ('/'))
        {
            target.createDirectory();
            continue;
        }

        if (target.getFileName() == ".taw-lock")
            continue; // whoever had it open there doesn't here

        std::unique_ptr<juce::InputStream> in (zip.createStreamForEntry (i));

        if (in == nullptr || ! target.getParentDirectory().createDirectory())
            return fail ("couldn't unpack " + n);

        juce::FileOutputStream os (target);

        if (os.failedToOpen() || os.writeFromInputStream (*in, -1) < 0)
            return fail ("couldn't write " + target.getFullPathName());

        os.flush();

        if (os.getStatus().failed())
            return fail ("couldn't write " + target.getFullPathName() + ": " + os.getStatus().getErrorMessage());

        target.setLastModificationTime (e->fileTime);
    }

    for (const auto& where : Session::allIn (dest))
        sessioncopy::fixPaths (where);

    out.location = dest;
    return out;
}

//==============================================================================
// Reads a file (opened when first read, so a session of thousands of takes doesn't hold them
// all open at once) and counts what's read for the bar; a cancel makes it fail.
struct CountingStream : public juce::InputStream
{
    CountingStream (juce::File f, SessionCopyJob& j) : file (std::move (f)), job (j) {}
    CountingStream (const juce::MemoryBlock& data, SessionCopyJob& j) : job (j) { in = std::make_unique<juce::MemoryInputStream> (data, true); }

    juce::InputStream& source()
    {
        if (in == nullptr)
            in = file.createInputStream();

        if (in == nullptr)
            in = std::make_unique<juce::MemoryInputStream> (nullptr, 0, false), failed = true;

        return *in;
    }

    juce::int64 getTotalLength() override { return source().getTotalLength(); }
    bool isExhausted() override { return source().isExhausted(); }
    juce::int64 getPosition() override { return source().getPosition(); }
    bool setPosition (juce::int64 p) override { return source().setPosition (p); }

    int read (void* dest, int bytes) override
    {
        if (job.threadShouldExit() || (source(), failed))
            return -1;

        const auto n = source().read (dest, bytes);
        job.done += juce::jmax (0, n);
        return n;
    }

    juce::File file;
    SessionCopyJob& job;
    std::unique_ptr<juce::InputStream> in;
    bool failed = false;
};

SessionCopyJob::SessionCopyJob (SessionCopyPlan p, juce::File destination, bool asZip, juce::String rootName)
    : juce::Thread ("taw copy session"), zip (asZip), root (std::move (rootName)), plan (std::move (p)), dest (std::move (destination))
{
}

SessionCopyJob::~SessionCopyJob()
{
    stopThread (30000);
}

void SessionCopyJob::run()
{
    const bool ok = zip ? writeZip() : copyFolder();

    if (! ok && error.isEmpty())
        error = threadShouldExit() ? juce::String ("cancelled") : "couldn't write " + dest.getFullPathName();

    finished = true;
}

bool SessionCopyJob::copyFolder()
{
    if (! dest.createDirectory())
    {
        error = "couldn't make " + dest.getFullPathName();
        return false;
    }

    auto fail = [this] (const juce::String& why)
    {
        dest.deleteRecursively();
        error = why;
        return false;
    };

    juce::HeapBlock<char> buffer (1 << 20);

    for (const auto& item : plan.files)
    {
        if (threadShouldExit())
            return fail ("cancelled");

        const auto target = dest.getChildFile (item.to);
        juce::FileInputStream in (item.from);

        if (! target.getParentDirectory().createDirectory() || in.failedToOpen())
            return fail ("couldn't copy " + item.from.getFullPathName());

        {
            juce::FileOutputStream os (target);

            if (os.failedToOpen())
                return fail ("couldn't write " + target.getFullPathName());

            for (;;)
            {
                if (threadShouldExit())
                    return fail ("cancelled");

                const auto n = in.read (buffer, 1 << 20);

                if (n <= 0)
                    break;

                if (! os.write (buffer, (size_t) n))
                    return fail ("couldn't write " + target.getFullPathName() + L" (the disk full?)");

                done += n;
            }

            os.flush();

            if (os.getStatus().failed())
                return fail ("couldn't write " + target.getFullPathName() + ": " + os.getStatus().getErrorMessage());
        }

        target.setLastModificationTime (item.from.getLastModificationTime()); // so what changes later can be told apart
    }

    for (const auto& [to, data] : plan.made)
    {
        const auto target = dest.getChildFile (to);

        if (! target.getParentDirectory().createDirectory() || ! target.replaceWithData (data.getData(), data.getSize()))
            return fail ("couldn't write " + target.getFullPathName());

        done += (juce::int64) data.getSize();
    }

    return true;
}

bool SessionCopyJob::writeZip()
{
    // Pictures and compressed sound gain nothing from deflating: stored as they are.
    auto level = [] (const juce::String& path)
    {
        static const juce::StringArray stored { "mkv", "mp4", "mov", "m4v", "webm", "mp3", "m4a", "aac", "ogg", "opus", "flac", "zip", "jpg", "jpeg", "png" };
        return stored.contains (path.fromLastOccurrenceOf (".", false, false).toLowerCase()) ? 0 : 1;
    };

    juce::ZipFile::Builder builder;
    const auto prefix = root + "/";

    for (const auto& item : plan.files)
        builder.addEntry (std::make_unique<CountingStream> (item.from, *this), level (item.to), prefix + item.to, item.from.getLastModificationTime());

    for (const auto& [to, data] : plan.made)
        builder.addEntry (std::make_unique<CountingStream> (data, *this), level (to), prefix + to, juce::Time::getCurrentTime());

    const auto part = dest.getSiblingFile (dest.getFileName() + ".part");
    part.deleteFile();
    bool ok = false;

    {
        juce::FileOutputStream os (part);

        if (os.failedToOpen())
        {
            error = "couldn't write " + part.getFullPathName();
            return false;
        }

        ok = builder.writeToStream (os, nullptr);
        os.flush();
        ok = ok && os.getStatus().wasOk();
    }

    if (! ok || threadShouldExit() || ! part.moveFileTo (dest))
    {
        part.deleteFile();
        error = threadShouldExit() ? juce::String ("cancelled") : "couldn't write " + dest.getFullPathName();
        return false;
    }

    return true;
}

//==============================================================================
static juce::String megabytes (juce::int64 bytes)
{
    return bytes >= (juce::int64) 1 << 30 ? juce::String ((double) bytes / (double) (1 << 30), 1) + " GB"
                                          : juce::String (juce::jmax<juce::int64> (1, (bytes + (1 << 19)) >> 20)) + " MB";
}

// Why a name can't be a folder's or file's here (or on the other system), "" when it can.
static juce::String badName (const juce::String& name)
{
    if (name.isEmpty() || name == "." || name == "..")
        return "a session needs a name";

    for (auto c : name)
        if (c < 32 || c == 0x7f)
            return name.quoted() + " has a control character in it";

    if (name.containsAnyOf ("\\/:*?\"<>|"))
        return name.quoted() + L" can't be a folder's name \x00b7 no \\ / : * ? \" < > |";

    if (name.endsWithChar ('.') || name.endsWithChar (' '))
        return name.quoted() + L" can't end in a dot or a space";

    const auto stem = name.upToFirstOccurrenceOf (".", false, false).trim().toUpperCase();
    const juce::StringArray reserved { "CON", "PRN", "AUX", "NUL" };

    if (reserved.contains (stem) || (stem.length() == 4 && (stem.startsWith ("COM") || stem.startsWith ("LPT")) && juce::CharacterFunctions::isDigit (stem[3])))
        return name.quoted() + " is a name Windows keeps for itself";

    return {};
}

// The plugins' states as they are now, by their path.
std::vector<std::pair<juce::String, juce::MemoryBlock>> App::currentPluginStates() const
{
    std::vector<std::pair<juce::String, juce::MemoryBlock>> states;

    for (const auto& in : hosted)
        if (const auto path = in.node[ids::pluginState].toString(); in.slot != nullptr && path.isNotEmpty() && ! juce::File::isAbsolutePath (path))
            states.emplace_back (path, in.slot->getState());

    return states;
}

Result App::copySession (const juce::String& arg)
{
    if (session == nullptr)
        return Result::fail ("no session open");

    auto a = arg.trim();
    bool asZip = false;

    if (a.equalsIgnoreCase ("zip"))
        asZip = true, a.clear();
    else if (a.endsWithIgnoreCase (" zip"))
        asZip = true, a = a.dropLastCharacters (4).trim();

    a = a.unquoted().trim();

    if (a.isEmpty() && ! asZip)
        return Result::fail (L"copy session <name, or a full path>: a new folder with copies of everything \x00b7 copy session zip: one .zip of it, for another machine");

    if (copyJob != nullptr)
        return Result::fail ((copyJob->zip ? "zipping " : "copying ") + copyJob->root + L" already (" + juce::String (juce::roundToInt (copyJob->progress() * 100.0f)) + "%)");

    if (recording)
        return Result::fail ("stop recording first");

    if (opening != nullptr || closing != nullptr)
        return Result::fail ("wait for the session to finish opening or closing");

    const bool isPath = juce::File::isAbsolutePath (a);

    if (! isPath && a.containsAnyOf ("\\/"))
        return Result::fail (L"a name, or a full path (D:\\Projects\\Song copy) \x00b7 not a part of one");

    const auto beside = session->folder().getParentDirectory();
    juce::File dest;

    if (! asZip)
        dest = isPath ? juce::File (a) : beside.getChildFile (a);
    else if (isPath)
        dest = a.endsWithIgnoreCase (".zip") ? juce::File (a) : juce::File (a + ".zip");
    else
        dest = beside.getChildFile ((a.isEmpty() ? session->name() : a) + ".zip");

    const auto name = asZip ? dest.getFileNameWithoutExtension() : dest.getFileName();

    if (const auto why = badName (name); why.isNotEmpty())
        return Result::fail (why);

    if (dest.exists())
        return Result::fail (dest.getFullPathName() + L" is there already \x00b7 pick another name");

    if (! dest.getParentDirectory().isDirectory())
        return Result::fail ("there's no folder " + dest.getParentDirectory().getFullPathName());

    if (dest == session->folder() || dest.isAChildOf (session->folder()))
        return Result::fail ("not inside the session's own folder");

    // The session as it is now, unsaved edits and all, named as the copy.
    credits.flush (Credits::human());
    auto tree = session->tree().createCopy();
    tree.setProperty (ids::name, name, nullptr);
    auto p = sessioncopy::plan (session->location(), tree, interactive, asZip, currentPluginStates());

    // juce::ZipFile writes the classic format: under 4 GB in all.
    if (asZip && p.bytes > (juce::int64) 4000 * 1000 * 1000)
        return Result::fail ("too big for a zip (" + megabytes (p.bytes) + L"; a zip holds under 4 GB) \x00b7 copy session " + name
                             + " makes a folder, to move as it is");

    const auto bytes = p.bytes;
    const auto gathered = p.gathered;
    copyJob = std::make_unique<SessionCopyJob> (std::move (p), dest, asZip, name);
    copyJob->source = session->location();
    copyJob->start();

    if (asZip)
        return Result::good ("zipping " + session->name() + " to " + dest.getFullPathName() + " (" + megabytes (bytes)
                             + (gathered > 0 ? ", with " + juce::String (gathered) + " file" + (gathered == 1 ? "" : "s") + " from outside its folder" : juce::String())
                             + L") \x00b7 in the background \x00b7 taw stays here");

    return Result::good ("copying " + session->name() + " to " + dest.getFullPathName() + " (" + megabytes (bytes)
                         + L") \x00b7 in the background \x00b7 taw carries on in the copy when it's done");
}

void App::pollCopySession()
{
    if (copyJob == nullptr || ! copyJob->isDone())
        return;

    auto& job = *copyJob;
    const auto dest = job.destination();

    if (! job.succeeded())
    {
        say (Result::fail ((job.zip ? "zipping " : "copying ") + job.root + " didn't finish: " + job.errorMessage() + L" \x00b7 nothing was left half made"));
        copyJob.reset();
        return;
    }

    if (job.zip)
    {
        if (session != nullptr)
            credits.note (Credits::human(), "zipped as " + dest.getFullPathName());

        say (Result::good ("zipped " + job.root + " (" + megabytes (dest.getSize()) + ") " + dest.getFullPathName()
                           + L" \x00b7 on another machine: taw " + dest.getFileName().quoted() + ", or open it from the session screen"));
        copyJob.reset();
        return;
    }

    // The session it's a copy of has closed (or another opened): the copy's made, that's all.
    if (session == nullptr || session->location() != job.source)
    {
        say (Result::good ("copied to " + dest.getFullPathName() + " (" + megabytes (job.bytes()) + ")"));
        copyJob.reset();
        return;
    }

    // taw moves into the copy at a quiet moment.
    if (recording || opening != nullptr || closing != nullptr || bounce != nullptr || import != nullptr)
        return;

    // What changed while it copied (a take, a plugin state, a sample) goes over too; then the
    // session as it is now is the copy's session.json, and taw works there.
    const auto from = session->location(), fromOwn = session->ownFolder();
    const auto oldName = session->tree()[ids::name];
    const auto oldShown = session->name();
    const auto states = currentPluginStates();
    session->tree().removeListener (this);
    session->tree().setProperty (ids::name, job.root, nullptr);
    const auto now = sessioncopy::plan (from, session->tree(), interactive, false, states); // the paths inside the folder made relative, as the copy's

    for (const auto& item : now.files)
    {
        const auto target = dest.getChildFile (item.to);

        if (! target.existsAsFile() || target.getSize() != item.from.getSize() || target.getLastModificationTime() != item.from.getLastModificationTime())
        {
            target.getParentDirectory().createDirectory();
            item.from.copyFileTo (target);
        }
    }

    for (const auto& [to, data] : now.made)
        if (to != "session.json")
        {
            dest.getChildFile (to).getParentDirectory().createDirectory();
            dest.getChildFile (to).replaceWithData (data.getData(), data.getSize());
        }

    juce::String error;
    const bool moved = session->moveTo (dest, error) && session->save();

    if (! moved)
    {
        session->moveTo (from, error);
        session->tree().setProperty (ids::name, oldName, nullptr);
        session->tree().addListener (this);
        say (Result::fail ("copied to " + dest.getFullPathName() + L", but taw couldn't move into it (" + error + L") \x00b7 still in " + oldShown));
        copyJob.reset();
        return;
    }

    session->tree().addListener (this);

    // The original as it was last saved: the edits it was holding are the copy's now.
    fromOwn.getChildFile ("unsaved").deleteRecursively();

    for (auto& in : hosted)
        if (in.slot != nullptr)
            for (const auto& [path, data] : states)
                if (path == in.node[ids::pluginState].toString())
                {
                    in.savedState = data;
                    in.touched = false;
                }

    credits.watch (session->tree(), session->ownFolder(), session->undo());
    credits.note (Credits::human(), "copied from " + oldShown + " (" + Session::fileOf (from).getFullPathName() + ")");
    unsaved = false;
    savedThisVisit = true;
    camMapDirty = true;

    if (! background)
    {
        rememberSession (dest);
        safety::markRunning (dest);
#if TAW_HUB
        hub::setClientName (session->name(), dest.getFullPathName());
#endif
    }

    say (Result::good ("copied to " + dest.getFullPathName() + " (" + megabytes (job.bytes()) + L") \x00b7 working in the copy now \x00b7 "
                       + oldShown + " stays as it was last saved"));
    copyJob.reset();
}

Result App::openSessionZip (const juce::File& zip)
{
    if (session != nullptr)
        return Result::fail (L"close this session first \x00b7 then open the zip from the session screen");

    if (opening != nullptr || closing != nullptr)
        return Result::fail ("wait for the session to finish opening or closing");

    if (! zip.existsAsFile())
        return Result::fail ("there's no " + zip.getFullPathName());

    const auto into = sessionsFolder != juce::File() && sessionsFolder.isDirectory()       ? sessionsFolder
                      : newSessionParent != juce::File() && newSessionParent.isDirectory() ? newSessionParent
                                                                                           : zip.getParentDirectory();

    showWaiting ("UNPACKING", zip.getFileName(), "into " + into.getFullPathName());
    const auto unpacked = unpackSessionZip (zip, into);
    doneWaiting();

    if (unpacked.error.isNotEmpty())
        return Result::fail (unpacked.error);

    startOpening (unpacked.location);

    if (session == nullptr)
        return Result::fail ("unpacked to " + unpacked.location.getFullPathName() + ", but it didn't open: " + message);

    return Result::good ("unpacked " + zip.getFileName() + " to " + unpacked.location.getFullPathName() + unpacked.note);
}
} // namespace taw
