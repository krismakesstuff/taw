#include "Display.h"
#include "Dsp.h"
#include "PluginData.h"

namespace taw::stock
{
class LimiterPlugin final : public StockPlugin, private juce::AudioProcessorParameter::Listener, private juce::Timer
{
public:
    LimiterPlugin()
        : StockPlugin ({ "taw Limiter", false, false, taw_data::presets_json, taw_data::presets_jsonSize },
                       {
                           db ("gain", "Input Gain", "Level", -12.0f, 24.0f, 0.0f),
                           db ("ceiling", "Ceiling", "Level", -24.0f, 0.0f, -1.0f),
                           choice ("lookahead", "Lookahead", "Time", { "1 ms", "2 ms", "5 ms", "10 ms" }, 2).noAutomation(),
                           ms ("release", "Release", "Time", 1.0f, 1000.0f, 100.0f),
                           percent ("link", "Stereo Link", "Detector", 100.0f),
                           toggle ("true_peak", "True Peak", "Detector", true).noAutomation(),
                       }),
          gain (raw ("gain")), ceiling (raw ("ceiling")), release (raw ("release")), link (raw ("link")),
          lookaheadAt (indexOf ("lookahead")), truePeakAt (indexOf ("true_peak"))
    {
        for (const int i : { lookaheadAt, truePeakAt })
            getParameters()[i]->addListener (this);

        startTimerHz (10);
    }

    ~LimiterPlugin() override
    {
        stopTimer();

        for (const int i : { lookaheadAt, truePeakAt })
            getParameters()[i]->removeListener (this);
    }

    void prepare (double sampleRate, int) override
    {
        rate = sampleRate;
        limiter.prepare (sampleRate, getMainBusNumInputChannels());
        columnLength = juce::jmax (1, juce::roundToInt (sampleRate / LimiterHistory::perSecond));
        columnAt = 0;
        column = {};
        changeSetup();
    }

    void process (juce::AudioBuffer<float>& audio, const juce::AudioBuffer<float>&, juce::MidiBuffer&) override { limit (audio, false); }

    // Bypassed by the host: as late as ever, so what's lined up with it stays lined up.
    using juce::AudioProcessor::processBlockBypassed;

    void processBlockBypassed (juce::AudioBuffer<float>& block, juce::MidiBuffer&) override
    {
        const juce::ScopedNoDenormals noDenormals;
        auto main = getBusBuffer (block, false, 0);
        limit (main, true);
    }

    void reset() override { clearAsked = true; } // from any thread

    std::unique_ptr<juce::Component> createDisplay() override { return std::make_unique<LimiterDisplay> (*this, history); }
    int displayHeight() const override { return 220; }

    std::optional<Reply> command (const juce::String& line) override
    {
        if (! line.equalsIgnoreCase ("reset max"))
            return std::nullopt;

        history.resetLowest();
        return Reply { true, "max reduction reset" };
    }

private:
    // A host's 0 to 1 and back leaves 0 dB a hair off, which would keep the audio from passing
    // through bit for bit: to the nearest thousandth of a dB.
    static float level (const std::atomic<float>& db)
    {
        return juce::Decibels::decibelsToGain (std::round (db.load() * 1000.0f) * 0.001f);
    }

    void limit (juce::AudioBuffer<float>& audio, bool bypassed)
    {
        if (clearAsked.exchange (false))
            limiter.clear();

        limiter::Limiter::Settings s;
        s.gain = level (gain);
        s.ceiling = level (ceiling);
        s.link = link.load() * 0.01f;
        s.releaseMs = release.load();
        s.bypassed = bypassed;
        // Not from the parameters: what the host was last told.
        const int now = setup.load();
        s.setup = { now / 2, now % 2 == 1 };

        for (int at = 0; at < audio.getNumSamples();)
        {
            const int n = juce::jmin (audio.getNumSamples() - at, columnLength - columnAt);
            limiter.process (audio.getArrayOfWritePointers(), at, n, s, column);
            at += n;
            columnAt += n;

            if (columnAt >= columnLength)
            {
                if (bypassed)
                    column.out = column.in, column.gain = 1.0f;

                history.add ({ column.in, column.out, column.gain });
                history.lower (column.gain);
                column = {};
                columnAt = 0;
            }
        }
    }

    // Lookahead and true peak change the latency, which only the message thread may report. The
    // audio thread goes by `setup`, set here together with the report, so the two always agree.
    void changeSetup()
    {
        late = false;

        if (rate <= 0.0)
            return; // prepare will

        const limiter::Setup s { juce::roundToInt (get (lookaheadAt)), get (truePeakAt) >= 0.5f };
        setup = s.lookahead * 2 + (s.truePeak ? 1 : 0);
        setLatencySamples (limiter::Engine::latency (rate, s));
    }

    void parameterValueChanged (int, float) override
    {
        if (juce::MessageManager::existsAndIsCurrentThread())
            changeSetup();
        else
            late = true; // a host setting it from the audio thread: posting a message there could wait
    }

    void parameterGestureChanged (int, bool) override {}

    void timerCallback() override
    {
        if (late)
            changeSetup();
    }

    const std::atomic<float>&gain, &ceiling, &release, &link;
    const int lookaheadAt, truePeakAt;
    double rate = 0.0;
    limiter::Limiter limiter;
    std::atomic<int> setup { 5 };
    std::atomic<bool> late { false }, clearAsked { false };

    LimiterHistory history;
    limiter::Limiter::Meter column;
    int columnLength = 960, columnAt = 0;
};
} // namespace taw::stock

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new taw::stock::LimiterPlugin(); }
