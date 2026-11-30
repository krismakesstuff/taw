#pragma once

#include "Ids.h"

#include <juce_data_structures/juce_data_structures.h>

#include <map>

namespace taw
{
// Credits: who made what is in the session, kept on the things themselves so any state of it
// (a save, a bounce) can say. Every track, clip, note, hit, controller and automation point
// carries who made it ("by": "human", or an agent's name) and, when someone else changed it
// since, who ("ed"). An agent only ever works on a request, so what it writes also points at a
// REQUEST (the session's child): the person's words, and the agent's own account of what it
// chose that they didn't say. "?" is what was there before credits were kept.
//
// It watches the session's tree and notes what's touched; flush() credits all of that to
// whoever just edited: an agent at the end of its call (inside its undo step), a person
// whenever the session is written out. Undo and redo aren't edits: what they bring back keeps
// the credit it had. A history of every edit, mixing too, goes to history.log in the session's
// folder, one line a burst of edits.
class Credits final : private juce::ValueTree::Listener
{
public:
    ~Credits() override { watch ({}, {}, nullptr); }

    static const char* human() { return "human"; }
    static const char* unknown() { return "?"; }

    struct Request
    {
        juce::String request; // the person's words
        juce::String choices; // what the agent decided itself
        bool isEmpty() const { return request.isEmpty() && choices.isEmpty(); }
    };

    // The session to keep credits in ({}: none), its folder (history.log) and its undo manager.
    // A session opened for the first time since credits were kept gets "?" on all it holds.
    void watch (juce::ValueTree sessionTree, const juce::File& folder, juce::UndoManager*);

    // Everything touched since the last flush is actor's. request: an agent's, kept as a
    // REQUEST when it made or changed something creditable.
    void flush (const juce::String& actor, const Request& request = {});
    void discard(); // what was touched was taken back (an agent's refused edit)

    void note (const juce::String& actor, const juce::String& what); // a line of history: undo, a bounce
    void tick();                                                     // once a frame: history that's gone quiet is written

    // A copy made by hand (consolidating): to's credit is from's.
    static void carry (const juce::ValueTree& from, juce::ValueTree to);

    // The session as it stands, as text: who made what, track by track, and the requests.
    static juce::String report (const juce::ValueTree& session, const juce::String& sessionName);
    // One line of it: how much is whose.
    static juce::String summary (const juce::ValueTree& session);

    static bool isCreditProperty (const juce::Identifier&);

private:
    struct Touch
    {
        enum Kind { added, removed, changed };
        Kind kind;
        juce::ValueTree node, parent;
        juce::Identifier property;
    };

    void valueTreePropertyChanged (juce::ValueTree& t, const juce::Identifier& id) override { touched ({ Touch::changed, t, t.getParent(), id }); }
    void valueTreeChildAdded (juce::ValueTree& p, juce::ValueTree& c) override { touched ({ Touch::added, c, p, {} }); }
    void valueTreeChildRemoved (juce::ValueTree& p, juce::ValueTree& c, int) override { touched ({ Touch::removed, c, p, {} }); }
    void touched (Touch);

    juce::String requestId (const juce::String& actor, const Request&); // the REQUEST for it, made if it's new
    void writeHistory();

    juce::ValueTree root;
    juce::File dir;
    juce::UndoManager* um = nullptr;
    std::vector<Touch> pending;
    bool stamping = false;

    // History waiting to be written: a burst of one actor's edits is one line.
    struct Burst
    {
        juce::String actor, request, rid;
        std::map<juce::String, std::map<juce::String, int>> counts; // where (a track's name) -> what -> how many
        std::map<juce::String, juce::StringArray> settings;         // where -> the settings changed
        double last = 0.0;                                          // ms
        bool isEmpty() const { return counts.empty() && settings.empty(); }
    };
    Burst burst;
};
} // namespace taw
