#pragma once

#include "Session.h"

#include <atomic>
#include <map>

// copy session: a whole new folder with real copies of a session (App::copySession), or one .zip
// of it for another machine, Windows or Mac; and opening such a zip (App::openSessionZip).
namespace taw
{
// The files a copy of a session is made of, and its session.json: decided on the message
// thread (it reads the tree and the plugins), written by a SessionCopyJob on its own thread.
struct SessionCopyPlan
{
    struct Item
    {
        juce::File from;
        juce::String to; // its path in the copy, forward slashes
    };

    std::vector<Item> files;
    std::vector<std::pair<juce::String, juce::MemoryBlock>> made; // written from memory: plugin states as they are now, session.json
    juce::int64 bytes = 0;
    int gathered = 0; // a zip's: files from outside the folder, now inside it (external/)
};

namespace sessioncopy
{
// The paths a session tree holds: a CLIP's file, a sample track's sample, the session's
// videoFile and bounceFolder (each relative to the session folder, or absolute), and a
// plugin's pluginState (relative to the session file's own folder). sampleFrom (where a sample
// was copied from, for the browser to find it in the library) isn't played: copies leave it.
bool looksAbsolute (const juce::String& path); // here, or on the other system (D:\x, \\server\x, /Users/x)
juce::File resolve (const juce::File& base, const juce::String& path);
// A path from another machine (D:\Projects\Song\audio\a.wav on a Mac, say) found under base by
// its tail (audio/a.wav). {} when nothing there matches.
juce::File findTail (const juce::File& base, const juce::String& path);

// What a copy of the session at location takes: the folder's files but not what's one session
// file's own (locks, unsaved\, backups\, bounces, the take journal, the other session files and
// their folders), its own plugin states, credits and history, and the unsaved edits (withWork).
// tree: the session as it is now, named as the copy; its paths are rewritten here, inside the
// folder made relative (a zip: what's outside gathered into external\ and made relative too,
// all with forward slashes). states: plugin states as they are now, by their path.
SessionCopyPlan plan (const juce::File& location, juce::ValueTree tree, bool withWork, bool zip,
                      const std::vector<std::pair<juce::String, juce::MemoryBlock>>& states);

// After unpacking: each session file's paths made to work here (backslashes to forward
// slashes; a path from another machine found in the folder by its tail). How many changed.
int fixPaths (const juce::File& location);

// A zip entry that would land outside the folder it's unpacked into: ../, an absolute path, a
// drive, a link.
bool safeEntry (const juce::ZipFile::ZipEntry&);
} // namespace sessioncopy

// A .zip with a session.json in it (at the top, or in one folder).
bool isSessionZip (const juce::File& zip);

// Unpacks a session's zip into intoFolder/<its name> (<name> 2 if that's taken) and fixes its
// paths. Nothing is unpacked when an entry would land outside it (zip-slip).
struct Unpacked
{
    juce::File location;
    juce::String error, note;
};
Unpacked unpackSessionZip (const juce::File& zip, const juce::File& intoFolder);

int copySessionTest (const juce::File& scratch); // taw --copysessiontest <dir> (SessionCopyTests.cpp)
int zipTest (const juce::File& scratch);         // taw --ziptest <dir>

// Writes a plan to a new folder or a .zip (under root/ in it), on its own thread. Cancelled or
// failed, it leaves nothing half made.
class SessionCopyJob : private juce::Thread
{
public:
    SessionCopyJob (SessionCopyPlan, juce::File destination, bool zip, juce::String root);
    ~SessionCopyJob() override;

    void start() { startThread(); }
    void cancel() { signalThreadShouldExit(); }
    float progress() const { return plan.bytes > 0 ? (float) ((double) done.load() / (double) plan.bytes) : (isDone() ? 1.0f : 0.0f); }
    bool isDone() const { return finished.load(); }
    bool succeeded() const { return isDone() && error.isEmpty(); }
    juce::String errorMessage() const { return isDone() ? error : juce::String(); }
    const juce::File& destination() const { return dest; }
    juce::int64 bytes() const { return plan.bytes; }
    int gathered() const { return plan.gathered; }

    const bool zip;
    const juce::String root; // the copy's name
    juce::File source;       // the session it's a copy of (its location)

private:
    void run() override;
    bool copyFolder();
    bool writeZip();
    friend struct CountingStream;

    SessionCopyPlan plan;
    juce::File dest;
    juce::String error;
    std::atomic<juce::int64> done { 0 };
    std::atomic<bool> finished { false };
};
} // namespace taw
