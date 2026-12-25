#pragma once

#include "Midi.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <bitset>
#include <optional>

namespace taw
{
// taw's own title bar, for plugin windows and the MIDI editor: the theme's colours, a name on the
// left, a status on the right (who has the keyboard), minimise and close. A window using
// windowLook() says what goes in it by being one of these.
struct TitledWindow
{
    virtual ~TitledWindow() = default;
    virtual juce::String titleName() const = 0;
    virtual juce::String titleStatus() const = 0;
    virtual bool titleLit() const = 0; // a line of the accent along the bottom (it has the keyboard)
};

juce::LookAndFeel& windowLook();

// One hosted plugin and everything the audio thread needs to drive it: its MIDI buffer, the
// notes the timeline started (so a stop or jump can end them), the keys held from the
// controller, and an output buffer.
//
// This is the seam for moving plugins out of process later: taw only ever talks to a plugin
// through these calls, so a proxy that forwards them to a sandbox process can replace it.
class PluginSlot final : private juce::AudioPlayHead
{
public:
    PluginSlot (std::unique_ptr<juce::AudioPluginInstance>, juce::PluginDescription);
    ~PluginSlot() override;

    // message thread ------------------------------------------------------------
    // Safe while the audio thread is calling render: it outputs silence until this finishes.
    void prepare (double sampleRate, int maxBlock);
    void setNonRealtime (bool);

    // Sidechain: a second input (a compressor's key). Turning it on re-prepares the plugin, so
    // only when it changes; safe while the audio thread runs, as prepare is.
    bool hasSidechain() const;
    bool sidechainOn() const;
    bool setSidechain (bool on);

    juce::MemoryBlock getState();
    void setState (const juce::MemoryBlock&);

    // Its parameters, for automation: the ones it lets a host automate, by index, with the ID
    // that stays put across versions (VST3) and the name it shows.
    struct Parameter
    {
        int index;
        juce::String id, name;
    };
    std::vector<Parameter> parameters() const;
    std::vector<Parameter> settable() const; // and the ones it doesn't (a lookahead): for setting by hand
    int findParameter (const juce::String& id) const; // its index, or -1
    float getParameter (int index) const;             // 0 to 1
    juce::String parameterText (int index, float value) const; // as the plugin shows it ("1.2 kHz")

    juce::AudioProcessorParameter* parameter (int index) const; // nullptr: no such one

    // Any thread (automation sets it from the audio thread): goes with the next block.
    void setParameter (int index, float value);

    // Settings changed by a command or an agent. A plugin hears of a parameter with its next
    // block of audio, so when none is coming (no device: taw --exec, a closed session) getState
    // gives it a silent one first, or the change would be missing from what's saved.
    void change (int index, float value);
    juce::String classId() const;                      // the VST3 class ID, 32 hex digits ("" for others)
    bool loadPreset (const juce::MemoryBlock& vstpreset); // false: it wouldn't take it (it's as it was)

    const juce::PluginDescription& description() const { return desc; }
    int latency() const { return plugin->getLatencySamples(); } // samples it delays its output by
    int numOutputs() const { return plugin->getTotalNumOutputChannels(); }
    juce::String name() const { return desc.name; }

    bool hasEditor() const;
    bool editorShowing() const;
    void showEditor (const juce::String& title);
    void closeEditor();
    bool editorWantsToClose() const; // its close button was pressed; the owner calls closeEditor
    void* editorHandle() const;      // its native window (nullptr when closed)
    void markKeyboard (bool held);   // its title says when it's keeping the keyboard
    bool takeTitleDoubleClick();     // its title bar was double-clicked since last asked
    juce::Image editorSnapshot();    // the window as drawn (taw --windowtest)

    // The plugin windows' title bars follow taw's theme.
    struct WindowColours
    {
        juce::Colour bg, text, dim, accent;
    };
    static void setWindowColours (const WindowColours&);
    static const WindowColours& windowColours();

    struct EditorWindow;

    // audio thread (or a bounce thread) ---------------------------------------------
    // Plays [pos, pos + n) into left/right (added). Rolling: the sequence plays; any transport
    // jump ends what it started. live: what the controller sent this block (armed tracks only);
    // when a track stops listening, the keys still held are released.
    void render (const Sequence&, const HostTransport&, int n, const MidiMsg* live, int numLive, float* left, float* right);

    // An effect: left/right go through it in place. While it's being prepared they pass dry.
    // keyL/keyR: what its sidechain input hears (none: silence there).
    void process (const HostTransport&, int n, float* left, float* right, const float* keyL = nullptr, const float* keyR = nullptr);

private:
    juce::Optional<PositionInfo> getPosition() const override;
    void flushChanges();
    void blockDone() // audio thread
    {
        if (changesWaiting.load() > 0)
            --changesWaiting;

        lastBlockAt = juce::Time::getMillisecondCounter();
    }

    std::atomic<int> changesWaiting { 0 };         // change(): blocks until the plugin has it for sure (one may be half done)
    std::atomic<juce::uint32> lastBlockAt { 0 };   // when that was (ms counter)

    std::unique_ptr<juce::AudioPluginInstance> plugin;
    juce::PluginDescription desc;

    juce::SpinLock processLock; // prepare holds it; render skips a block rather than wait
    bool prepared = false;
    double preparedRate = 0.0;
    int preparedBlock = 0;
    juce::AudioBuffer<float> buffer;
    juce::MidiBuffer midi;
    HostTransport transport;

    // Notes the sequence started and when they end. Audio thread only.
    struct Sounding
    {
        juce::int64 end;
        juce::uint8 channel, pitch;
    };

    std::array<Sounding, 256> sounding {};
    int numSounding = 0;
    bool sequenceSustain = false;
    juce::int64 nextPos = -1; // where a continuous play goes next; anything else is a jump

    std::bitset<16 * 128> liveHeld; // keys down from the controller
    std::bitset<16> liveSustain;
    bool anyLive = false;

    std::unique_ptr<EditorWindow> window;
};

// The plugins installed on this machine, cached in plugins.xml in the config folder. Message
// thread.
//
// Finding out what a plugin is means loading it, and some plugins crash or hang when loaded
// cold. So scanning happens in child processes (taw --scan-plugin, a few at once): a plugin
// that crashes or doesn't answer in time only takes its child down, and is skipped from then on
// ("scan retry" tries those again).
class PluginCatalog
{
public:
    PluginCatalog();
    ~PluginCatalog();

    bool hasScanned() const { return cacheFile.existsAsFile(); }
    bool knowsAny() const { return hasScanned() || list.getNumTypes() > 0; } // the ones that come with taw need no scan

    // Non-blocking: call scanStep every frame until it returns false.
    void startScan (bool retryFailed = false);
    bool isScanning() const { return scanning; }
    bool scanStep();
    juce::String scanningName() const;
    float scanProgress() const;
    const juce::StringArray& failedLastScan() const { return failed; } // plugin names that crashed or hung

    std::vector<juce::PluginDescription> instruments() const; // by name
    std::vector<juce::PluginDescription> effects() const;     // everything else, by name
    // Effects for a mono or a stereo track: where a plugin comes as "X Mono", "X Mono/Stereo" and
    // "X Stereo", only the ones that fit (a mono track: Mono and Mono/Stereo).
    std::vector<juce::PluginDescription> effectsFor (bool monoTrack) const;
    std::optional<juce::PluginDescription> findInstrument (const juce::String& query) const { return find (query, true); }
    std::optional<juce::PluginDescription> findEffect (const juce::String& query, bool monoTrack = false) const { return find (query, false, monoTrack); }
    std::optional<juce::PluginDescription> find (const juce::String& query, bool instrument, bool monoTrack = false) const;
    std::optional<juce::PluginDescription> byIdentifier (const juce::String& id) const;

    // channels: what an effect gets fed, 1 (a mono track) or 2. A mono one is asked for mono in
    // and mono out, else mono in and stereo out; anything else runs as it comes (fed both sides).
    std::shared_ptr<PluginSlot> create (const juce::PluginDescription&, double sampleRate, int maxBlock, juce::String& error,
                                        int channels = 2);

    // The child's side of a scan: describe the plugin(s) in one file into an XML file. Returns the
    // process exit code (0 when it found something).
    static int scanInThisProcess (const juce::String& pluginFile, const juce::File& out);

private:
    struct ScanJob;

    void save() const;
    void finish (ScanJob&, bool exited);
    juce::String nameOf (const juce::String& plugin) const; // a file's name, or an Audio Unit's
    bool shadowed (const juce::PluginDescription&) const;   // an Audio Unit also here as a VST3, or a second copy of taw's own
    void addStock();                                        // the plugins that come with taw

    juce::AudioPluginFormatManager formats;
    juce::KnownPluginList list;
    juce::File cacheFile;

    bool scanning = false;
    juce::StringArray pending, failed;
    juce::StringArray retryAlone; // failed alongside others: one more go, on its own, at the end
    bool alonePass = false;
    std::vector<std::unique_ptr<ScanJob>> jobs;
    int total = 0, done = 0;
};
} // namespace taw
