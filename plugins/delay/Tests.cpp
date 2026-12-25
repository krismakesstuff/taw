#include "Dsp.h"
#include "Tester.h"

namespace taw::stock
{
namespace
{
constexpr double rate = 48000.0;
using Audio = juce::AudioBuffer<float>;

// The host's clock.
struct Clock final : juce::AudioPlayHead
{
    explicit Clock (double b, bool gives = true) : bpm (b), answers (gives) {}

    juce::Optional<PositionInfo> getPosition() const override
    {
        if (! answers)
            return {};

        PositionInfo p;

        if (bpm > 0.0)
            p.setBpm (bpm);

        return p;
    }

    double bpm;
    bool answers;
};

// A plugin with nothing between the input and its repeats: filters out, wet only.
struct Bare
{
    explicit Bare (const juce::String& lines, Clock* clock = nullptr, double sampleRate = rate, int channels = 2, int block = 512)
        : rig (sampleRate, block, channels)
    {
        rig->setPlayHead (clock);
        type ("low cut 20; high cut 20k; mix 100; " + lines);
    }

    void type (const juce::String& lines)
    {
        for (const auto& line : juce::StringArray::fromTokens (lines, ";", {}))
            ok = rig.type (line.trim()) && ok;
    }

    Rig rig;
    bool ok = true;
};

Audio impulse (double seconds, float left = 0.25f, float right = 0.25f, double sampleRate = rate, int channels = 2)
{
    Audio b (channels, (int) (seconds * sampleRate));
    b.clear();
    b.setSample (0, 0, left);

    if (channels > 1)
        b.setSample (1, 0, right);

    return b;
}

// The samples that aren't silent.
std::vector<int> hits (const Audio& b, int channel, float over = 1.0e-6f)
{
    std::vector<int> found;

    for (int i = 0; i < b.getNumSamples(); ++i)
        if (std::abs (b.getSample (channel, i)) > over)
            found.push_back (i);

    return found;
}

int firstHit (const Audio& b, int channel)
{
    const auto all = hits (b, channel);
    return all.empty() ? -1 : all.front();
}

double gainDb (double x) { return juce::Decibels::gainToDecibels (std::abs (x), -200.0); }

// The biggest second difference: a click is a corner in the wave, a sine's own bend is known.
double sharpest (const Audio& b, int from, int to, int channel = 0)
{
    double most = 0.0;

    for (int i = from + 1; i < to - 1; ++i)
        most = std::max (most, std::abs ((double) b.getSample (channel, i - 1) - 2.0 * b.getSample (channel, i) + b.getSample (channel, i + 1)));

    return most;
}

double correlation (const Audio& b, int from, int length)
{
    double ll = 0.0, rr = 0.0, lr = 0.0;

    for (int i = from; i < from + length; ++i)
    {
        const double l = b.getSample (0, i), r = b.getSample (1, i);
        ll += l * l, rr += r * r, lr += l * r;
    }

    return lr / std::sqrt (ll * rr + 1.0e-30);
}

//==============================================================================
void checkTimes (Tester& t)
{
    for (const double sampleRate : { 22050.0, 48000.0, 96000.0 })
        for (const double ms : { 1.0, 12.5, 375.0, 2000.0 })
        {
            Bare b ("sync off; time left " + juce::String (ms) + "; feedback 0", nullptr, sampleRate);
            auto audio = impulse (2.2, 0.25f, 0.25f, sampleRate);
            b.rig.run (audio);
            const auto want = juce::roundToInt (ms * 0.001 * sampleRate);
            const auto l = hits (audio, 0), r = hits (audio, 1);
            const auto who = juce::String (ms) + " ms at " + juce::String (sampleRate);
            t.check (b.ok && l.size() == 1 && r == l && l.front() == want, who + ": one repeat, on sample " + juce::String (want) + ", not " + juce::String (firstHit (audio, 0)));
            t.near (audio.getSample (0, want), 0.25, 1.0e-6, who + ": as loud as it went in");
        }

    const auto beats = [] (const juce::String& name)
    {
        const auto whole = 4.0 / name.fromFirstOccurrenceOf ("/", false, false).retainCharacters ("0123456789").getDoubleValue();
        return whole * (name.endsWithChar ('d') ? 1.5 : name.endsWithChar ('t') ? 2.0 / 3.0 : 1.0);
    };

    // Every division as typed, at a tempo that divides evenly into none of the others' samples.
    Clock clock (133.0);
    double before = 0.0;

    for (const auto& d : delay::divisions)
    {
        Bare b ("div l " + juce::String (d.name) + "; feedback 0", &clock);
        t.check (b.ok && b.rig->textOf (b.rig->indexOf ("div_l")) == d.name, juce::String (d.name) + " can be typed, and is that one");
        t.near (d.beats, beats (d.name), 1.0e-12, juce::String (d.name) + " in quarter notes");
        t.check (d.beats > before, juce::String (d.name) + " is longer than the one before");
        before = d.beats;
        auto audio = impulse (3.0);
        b.rig.run (audio);
        const auto want = juce::roundToInt (beats (d.name) * 60.0 / 133.0 * rate);
        t.check (firstHit (audio, 0) == want && firstHit (audio, 1) == want, juce::String (d.name) + " at 133 bpm is " + juce::String (want) + " samples, not " + juce::String (firstHit (audio, 0)));
    }

    struct Case { double bpm; const char* division; double seconds; };

    for (const auto& c : { Case { 120.0, "1/4", 0.5 }, Case { 60.0, "1/8d", 0.75 }, Case { 174.0, "1/16", 60.0 / 174.0 / 4.0 }, Case { 40.0, "1/1d", 9.0 }, Case { 20.0, "1/1d", 12.0 } })
    {
        Clock at (c.bpm);
        Bare b ("div l " + juce::String (c.division) + "; feedback 0", &at);
        auto audio = impulse (c.seconds + 0.1);
        b.rig.run (audio);
        t.near (firstHit (audio, 0), std::round (c.seconds * rate), 0.0, juce::String (c.division) + " at " + juce::String (c.bpm) + " bpm (12 s is the longest)");
    }

    // No play head, one with no position, one with no tempo: 120.
    Clock silent (0.0, false), noTempo (0.0);

    for (auto* head : { (Clock*) nullptr, &silent, &noTempo })
    {
        Bare b ("div l 1/4; feedback 0", head);
        auto audio = impulse (0.6);
        b.rig.run (audio);
        t.near (firstHit (audio, 0), 24000, 0.0, "with no tempo it's 120 bpm");
    }

    // The tempo changes while it runs.
    {
        Clock moving (120.0);
        Bare b ("div l 1/4; feedback 0", &moving);
        auto audio = impulse (0.6);
        b.rig.run (audio);
        moving.bpm = 100.0;
        Audio quiet (2, 4800);
        quiet.clear();
        b.rig.run (quiet);
        audio = impulse (0.7);
        b.rig.run (audio);
        t.near (firstHit (audio, 0), 28800, 0.0, "a quarter follows the tempo from 120 to 100 bpm");
    }

    // Link, on and off, in both kinds of time.
    const auto pair = [&] (const juce::String& lines, int left, int right)
    {
        Clock at (120.0);
        Bare b (lines + "; feedback 0", &at);
        auto audio = impulse (1.1);
        b.rig.run (audio);
        t.near (firstHit (audio, 0), left, 0.0, lines + ": left");
        t.near (firstHit (audio, 1), right, 0.0, lines + ": right");
    };
    pair ("sync off; link on; time left 200; time right 300", 9600, 9600);
    pair ("sync off; link off; time left 200; time right 300", 9600, 14400);
    pair ("sync on; link on; div l 1/8; div r 1/4", 12000, 12000);
    pair ("sync on; link off; div l 1/8; div r 1/4", 12000, 24000);

    // Typed by its size, and the block's size doesn't matter.
    for (const int block : { 1, 37, 4096 })
    {
        Bare b ("sync off; time left 10; feedback 50", nullptr, rate, 2, block), same ("sync off; time left 10; feedback 50");
        auto x = noise (rate, 0.3, -12.0f), y = x;
        b.rig.run (x);
        same.rig.run (y);
        bool equal = true;

        for (int i = 0; i < x.getNumSamples(); ++i)
            equal = equal && juce::exactlyEqual (x.getSample (0, i), y.getSample (0, i)) && juce::exactlyEqual (x.getSample (1, i), y.getSample (1, i));

        t.check (equal, "the same in blocks of " + juce::String (block));
    }
}

void checkFeedback (Tester& t)
{
    // Each repeat, exactly: clean, and nothing between them.
    for (const double percent : { 25.0, 50.0, 80.0, 100.0 })
    {
        Bare b ("sync off; time left 50; feedback " + juce::String (percent));
        auto audio = impulse (0.5);
        b.rig.run (audio);
        const auto all = hits (audio, 0, 1.0e-7f);
        t.check (all.size() == 9 && all.front() == 2400 && all.back() == 9 * 2400, juce::String (percent) + "% feedback: a repeat every 50 ms and nothing else");

        for (int n = 1; n <= 9; ++n)
            t.near (gainDb (audio.getSample (0, n * 2400)) - gainDb (0.25), (n - 1) * 20.0 * std::log10 (percent * 0.01), 0.001,
                    juce::String (percent) + "% feedback, repeat " + juce::String (n) + " in dB");
    }

    // Quiet sound comes round as the feedback says, however much drive.
    for (const double drive : { 0.0, 50.0, 100.0 })
    {
        Bare b ("sync off; time left 50; feedback 50; drive " + juce::String (drive));
        auto audio = impulse (0.3, 0.001f, 0.001f);
        b.rig.run (audio);
        t.near (gainDb (audio.getSample (0, 4800)) - gainDb (audio.getSample (0, 2400)), -6.02, 0.02, "quiet, 50% is -6 dB a repeat with drive at " + juce::String (drive) + "%");
    }

    // A clean loop: a sine at -12 dB has no harmonics. Drive makes odd ones, more as it goes up.
    double last = -200.0;

    for (const double drive : { 0.0, 20.0, 50.0, 100.0 })
    {
        Bare b ("sync off; time left 50; feedback 50; drive " + juce::String (drive));
        auto audio = sine (rate, 1000.0, 2.0, -12.0f);
        b.rig.run (audio);
        const auto one = toneDb (audio, rate, 1000.0, 48000, 48000), third = toneDb (audio, rate, 3000.0, 48000, 48000) - one;

        if (drive <= 0.0)
        {
            t.check (third < -100.0, "no drive: the third harmonic is under -100 dB (" + juce::String (third, 1) + ")");
            t.near (one, -12.0 + 20.0 * std::log10 (1.0 / 0.5), 0.05, "50 ms repeats of 1 kHz add up in phase");
        }
        else
            t.check (third > last + 3.0 && third > -60.0, juce::String (drive) + "% drive: more third harmonic (" + juce::String (third, 1) + " dB)");

        last = third;
    }

    // 110% for a minute of loud sound: held. Turned down, it dies away.
    for (const auto* how : { "drive 0", "drive 100", "mode ping; drive 30", "low cut 100; high cut 8k; mod depth 100" })
    {
        Bare b ("sync off; time left 120; feedback 110; " + juce::String (how));
        double most = -200.0;
        Audio block;

        for (int second = 0; second < 60; ++second)
        {
            block = noise (rate, 1.0, 0.0f, 2, second + 1);
            b.rig.run (block);
            most = std::max (most, peakDb (block, 0, block.getNumSamples()));
        }

        t.check (most < 17.0 && std::isfinite (most), juce::String (how) + ", 110% for a minute at full scale: peaks at " + juce::String (most, 1) + " dB");

        // Alone, it goes on sounding, no louder than the clip.
        for (int second = 0; second < 5; ++second)
        {
            block.clear();
            b.rig.run (block);
        }

        const auto alone = peakDb (block, 0, block.getNumSamples());
        t.check (alone > -20.0 && alone < 10.1, juce::String (how) + ", 110% with no input holds at " + juce::String (alone, 1) + " dB");

        b.type ("feedback 50");

        for (int second = 0; second < 4; ++second)
        {
            block.clear();
            b.rig.run (block);
        }

        // Ten repeats and more a second at -6 dB each.
        t.check (peakDb (block, 0, block.getNumSamples()) < -100.0, juce::String (how) + ", turned down to 50% it dies away");
    }

    // Even a quiet sound grows at 110%, and at 100% it stays.
    {
        Bare b ("sync off; time left 50; feedback 110");
        auto audio = impulse (1.0, 0.01f, 0.01f);
        b.rig.run (audio);
        t.near (gainDb (audio.getSample (0, 19 * 2400)) - gainDb (0.01), 18 * 20.0 * std::log10 (1.1), 0.01, "110% is +0.83 dB a repeat while it's quiet");
    }
}

void checkPingPong (Tester& t)
{
    // Left only in, right only in: both start on the left at half, then alternate.
    for (const bool fromLeft : { true, false })
    {
        Bare b ("sync off; link off; time left 40; time right 60; mode ping; feedback 50");
        auto audio = impulse (0.4, fromLeft ? 0.5f : 0.0f, fromLeft ? 0.0f : 0.5f);
        b.rig.run (audio);
        const auto l = hits (audio, 0), r = hits (audio, 1);
        const int first = 1920, both = 4800;
        const std::vector<int> wantL { first, first + both, first + 2 * both, first + 3 * both }, wantR { both, 2 * both, 3 * both };
        t.check (l == wantL && r == wantR, "ping-pong: left at 40, 140, 240, 340 ms, right at 100, 200, 300");
        t.near (audio.getSample (0, first), 0.25, 1.0e-6, "ping-pong: both inputs are summed to the left");
        t.near (audio.getSample (1, both), 0.125, 1.0e-6, "ping-pong: then the right, one feedback down");
        t.near (audio.getSample (0, first + both), 0.0625, 1.0e-6, "ping-pong: then the left, two down");
    }

    // Stereo keeps each side to itself.
    Bare b ("sync off; time left 40; feedback 50");
    auto audio = impulse (0.4, 0.5f, 0.0f);
    b.rig.run (audio);
    t.check (hits (audio, 1).empty() && hits (audio, 0).size() == 9, "stereo: the left's repeats stay on the left");

    // One channel hears every repeat of a ping-pong.
    Bare one ("sync off; time left 40; mode ping; feedback 50", nullptr, rate, 1);
    auto mono = impulse (0.21, 0.5f, 0.0f, rate, 1);
    one.rig.run (mono);
    t.check (hits (mono, 0) == std::vector<int> { 1920, 3840, 5760, 7680, 9600 }, "ping-pong in mono: every repeat");
    t.near (mono.getSample (0, 3840), 0.25, 1.0e-6, "ping-pong in mono: the second is 6 dB down");
}

void checkFilters (Tester& t)
{
    // Repeat n has been through n times: a 12 dB/oct Butterworth's loss, times n.
    const auto lossAt = [&] (const juce::String& line, double hz, double expected)
    {
        Bare b ("sync off; time left 300; feedback 100; " + line);
        Audio audio (2, (int) (1.6 * rate));
        audio.clear();
        const auto burst = sine (rate, hz, 0.25, -20.0f);

        for (int c = 0; c < 2; ++c)
        {
            audio.copyFrom (c, 0, burst, c, 0, burst.getNumSamples());
            audio.applyGainRamp (c, 0, 2400, 0.0f, 1.0f);
            audio.applyGainRamp (c, burst.getNumSamples() - 2400, 2400, 1.0f, 0.0f);
        }

        b.rig.run (audio);

        for (int n = 1; n <= 4; ++n)
            t.near (toneDb (audio, rate, hz, n * 14400 + 4800, 4800), -20.0 + n * expected, 0.1 + 0.04 * n, line + ", " + juce::String (hz) + " Hz, repeat " + juce::String (n));
    };

    // The filter's own curve, with the bilinear transform's bend of the frequency.
    const auto bent = [] (double hz) { return std::tan (juce::MathConstants<double>::pi * hz / rate); };
    const auto high = [&] (double cut, double hz) { return -10.0 * std::log10 (1.0 + std::pow (bent (hz) / bent (cut), 4.0)); };
    const auto low = [&] (double cut, double hz) { return -10.0 * std::log10 (1.0 + std::pow (bent (cut) / bent (hz), 4.0)); };

    lossAt ("high cut 2k", 2000.0, -3.01);
    lossAt ("high cut 2k", 3000.0, high (2000.0, 3000.0));
    lossAt ("high cut 2k", 200.0, high (2000.0, 200.0));
    lossAt ("low cut 500", 500.0, -3.01);
    lossAt ("low cut 500", 300.0, low (500.0, 300.0));
    lossAt ("low cut 500", 5000.0, low (500.0, 5000.0));

    // At the ends of their ranges they're out: nothing is lost, even in 40 trips.
    Bare b ("sync off; time left 20; feedback 100");
    auto audio = impulse (0.81);
    b.rig.run (audio);
    t.near (audio.getSample (0, 40 * 960), 0.25, 1.0e-6, "with the filters open, the 40th repeat is the first");
}

void checkMix (Tester& t)
{
    const auto in = noise (rate, 1.0, -6.0f);

    // Dry only, whatever else is set.
    {
        Bare b ("mix 0; feedback 90; drive 100; mod depth 100; width 0; mode ping; high cut 1k");
        auto audio = in;
        b.rig.run (audio);
        bool same = true;

        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < in.getNumSamples(); ++i)
                same = same && juce::exactlyEqual (audio.getSample (c, i), in.getSample (c, i));

        t.check (same, "mix 0% is the input, bit for bit");
        t.check (b.rig->getLatencySamples() == 0, "no latency");
    }

    // Wet only: silence until the first repeat, and then exactly the input.
    {
        Bare b ("sync off; time left 250; feedback 0");
        auto audio = in;
        b.rig.run (audio);
        bool silent = true, same = true;

        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < in.getNumSamples(); ++i)
                if (i < 12000)
                    silent = silent && juce::exactlyEqual (audio.getSample (c, i), 0.0f);
                else
                    same = same && juce::exactlyEqual (audio.getSample (c, i), in.getSample (c, i - 12000));

        t.check (silent, "mix 100% has no dry sound");
        t.check (same, "one clean repeat is the input, bit for bit");
    }

    Bare b ("sync off; time left 250; feedback 0; mix 30");
    auto audio = impulse (0.3, 0.5f, 0.5f);
    b.rig.run (audio);
    t.near (audio.getSample (0, 0), 0.35, 1.0e-6, "mix 30%: 70% dry");
    t.near (audio.getSample (0, 12000), 0.15, 1.0e-6, "mix 30%: 30% wet");

    // Width.
    for (const auto* mode : { "stereo", "ping" })
    {
        Bare narrow ("sync off; link off; time left 90; time right 130; feedback 60; mod depth 60; width 0; mode " + juce::String (mode));
        auto x = in;
        narrow.rig.run (x);
        double apart = 0.0;

        for (int i = 0; i < x.getNumSamples(); ++i)
            apart = std::max (apart, (double) std::abs (x.getSample (0, i) - x.getSample (1, i)));

        t.check (apart < 1.0e-6 && rmsDb (x, 24000, 24000) > -40.0, juce::String (mode) + ": width 0 is mono");
    }

    Bare half ("sync off; time left 100; feedback 0; width 50");
    auto side = impulse (0.2, 0.5f, 0.0f);
    half.rig.run (side);
    t.near (side.getSample (0, 4800), 0.375, 1.0e-6, "width 50%: three quarters stays");
    t.near (side.getSample (1, 4800), 0.125, 1.0e-6, "width 50%: a quarter crosses");
}

void checkSmoothness (Tester& t)
{
    // A 200 Hz sine at -6 dB bends by this much a sample; a jump of even 0.01 would be thirty times it.
    const double own = 0.5 * std::pow (juce::MathConstants<double>::twoPi * 200.0 / rate, 2.0);

    struct Case { const char *before, *after; };

    for (const auto& c : { Case { "sync off; time left 300; feedback 0", "time left 187.3" }, Case { "sync off; time left 20; feedback 0", "time left 1900" },
                           Case { "div l 1/4; feedback 0", "div l 1/8t" }, Case { "div l 1/4; feedback 0", "sync off" }, Case { "link off; div l 1/8; div r 1/4; feedback 0", "link on" },
                           Case { "sync off; time left 101; feedback 0", "mode ping" }, Case { "sync off; time left 101; feedback 0", "width 0" },
                           Case { "sync off; time left 101; feedback 0", "mix 0" }, Case { "sync off; time left 101; feedback 40", "feedback 0" },
                           Case { "sync off; time left 101; feedback 0", "high cut 500" }, Case { "sync off; time left 101; feedback 0", "low cut 300" },
                           Case { "sync off; time left 101; feedback 0; mod rate 0.5", "mod depth 100" } })
    {
        Clock clock (120.0);
        Bare b (c.before, &clock);
        auto settle = sine (rate, 200.0, 2.0, -6.0f);
        b.rig.run (settle);
        b.type (c.after);
        auto audio = sine (rate, 200.0, 2.0, -6.0f); // 400 whole turns: carries straight on
        b.rig.run (audio);
        const auto loop = juce::String (c.before).contains ("feedback 40") ? 1.0 / 0.6 : 1.0;

        // From just after the change to the end of the fade.
        for (int channel = 0; channel < 2; ++channel)
            t.check (sharpest (audio, 0, 9600, channel) < own * 2.0 * loop, juce::String (c.before) + " -> " + c.after + ": no click (" + juce::String (sharpest (audio, 0, 9600, channel) / own, 2) + " of the sine's own bend)");
    }

    // The time dragged and the tempo swept, a new one every block.
    Clock clock (120.0);
    Bare b ("div l 1/8; feedback 0", &clock);
    auto settle = sine (rate, 200.0, 2.0, -6.0f);
    b.rig.run (settle);
    double worst = 0.0;
    auto wave = sine (rate, 200.0, 2.0, -6.0f);

    for (int at = 0; at + 480 <= wave.getNumSamples(); at += 480)
    {
        clock.bpm = 120.0 + 40.0 * std::sin (at * 1.0e-4);
        float* channels[] { wave.getWritePointer (0, at), wave.getWritePointer (1, at) };
        Audio part (channels, 2, 480);
        b.rig.run (part);
    }

    worst = sharpest (wave, 0, wave.getNumSamples() - 480);
    t.check (worst < own * 1.6, "a tempo that sweeps: no clicks (" + juce::String (worst / own, 2) + ")");

    // After the change it's the new time, to the sample.
    Bare after ("sync off; time left 300; feedback 0");
    auto quiet = Audio (2, 4800);
    quiet.clear();
    after.rig.run (quiet);
    after.type ("time left 100");
    quiet.clear();
    after.rig.run (quiet);
    auto audio = impulse (0.5);
    after.rig.run (audio);
    t.check (hits (audio, 0) == std::vector<int> { 4800 }, "after a change the repeat is on the new time's sample");
}

void checkModulation (Tester& t)
{
    // Depth 0: the rate changes nothing at all.
    Bare slow ("sync off; time left 80; feedback 60; mod depth 0; mod rate 0.05"), fast ("sync off; time left 80; feedback 60; mod depth 0; mod rate 10");
    auto a = noise (rate, 1.0, -12.0f), b = a;
    slow.rig.run (a);
    fast.rig.run (b);
    bool same = true;

    for (int i = 0; i < a.getNumSamples(); ++i)
        same = same && juce::exactlyEqual (a.getSample (0, i), b.getSample (0, i)) && juce::exactlyEqual (a.getSample (1, i), b.getSample (1, i));

    t.check (same, "mod depth 0 is static, bit for bit");

    // Measured from clicks 20 ms apart: how far each repeat strays, in ms, against the LFO's sine.
    const auto strays = [&] (const juce::String& lines, int channel)
    {
        Bare m ("sync off; time left 100; feedback 0; " + lines);
        Audio clicks (2, (int) (4.0 * rate));
        clicks.clear();

        for (int i = 0; i < clicks.getNumSamples(); i += 960)
            for (int c = 0; c < 2; ++c)
                for (int k = 0; k < 16; ++k) // a small smooth bump: its centre can be found between samples
                    if (i + k < clicks.getNumSamples())
                        clicks.setSample (c, i + k, 0.25f * (float) std::pow (std::sin (juce::MathConstants<double>::pi * k / 16.0), 2.0));

        m.rig.run (clicks);
        std::vector<double> out;

        for (int i = 4800 + 960; i + 960 < clicks.getNumSamples(); i += 960)
        {
            double sum = 0.0, moment = 0.0;

            for (int k = -400; k < 400; ++k)
            {
                const double x = clicks.getSample (channel, i + 8 + k);
                sum += x, moment += x * k;
            }

            out.push_back (moment / sum / rate * 1000.0);
        }

        return out;
    };

    const auto l = strays ("mod depth 100; mod rate 0.5", 0), r = strays ("mod depth 100; mod rate 0.5", 1), half = strays ("mod depth 50; mod rate 0.5", 0);
    const auto [low, high] = std::minmax_element (l.begin(), l.end());
    t.near (*high, 5.0, 0.1, "full depth: 5 ms later");
    t.near (*low, -5.0, 0.1, "full depth: 5 ms earlier");
    t.near (*std::max_element (half.begin(), half.end()), 2.5, 0.1, "half depth: 2.5 ms");

    double most = 0.0;

    for (size_t i = 0; i < l.size(); ++i) // sine and cosine: their squares add up to the depth's
        most = std::max (most, std::abs (std::hypot (l[i], r[i]) - 5.0));

    t.check (most < 0.2, "the right is a quarter turn from the left (" + juce::String (most, 3) + " ms off at worst)");

    const auto quick = strays ("mod depth 100; mod rate 8", 0);
    t.near (*std::max_element (quick.begin(), quick.end()), 0.06 / (juce::MathConstants<double>::twoPi * 8.0) * 1000.0, 0.1, "at 8 Hz the depth is held to about a semitone's bend");

    // Between samples a tone keeps its level.
    for (const double hz : { 1000.0, 8000.0 })
    {
        Bare m ("sync off; time left 100; feedback 0; mod depth 20; mod rate 0.05");
        auto tone = sine (rate, hz, 2.0, -12.0f);
        m.rig.run (tone);
        t.near (rmsDb (tone, 48000, 48000), -15.01, 0.1, "modulated, " + juce::String (hz) + " Hz keeps its level");
    }
}

void checkTail (Tester& t)
{
    const auto tail = [] (const juce::String& lines) { return Bare (lines).rig->getTailLengthSeconds(); };
    t.near (tail ("sync off; time left 500; feedback 0"), 0.51, 0.001, "tail: one repeat");
    t.near (tail ("sync off; time left 500; feedback 50"), 5.51, 0.001, "tail: 50% is 60 dB down after ten more");
    t.check (std::isinf (tail ("feedback 100")) && std::isinf (tail ("feedback 110")), "tail: 100% and over never ends");

    // It's true: a burst has gone by then.
    Bare b ("sync off; time left 200; feedback 70");
    const auto seconds = b.rig->getTailLengthSeconds();
    Audio audio (2, (int) ((seconds + 1.0) * rate));
    audio.clear();
    const auto burst = noise (rate, 0.1, -12.0f);

    for (int c = 0; c < 2; ++c)
        audio.copyFrom (c, 0, burst, c, 0, burst.getNumSamples());

    b.rig.run (audio);
    const auto end = (int) ((seconds + 0.1) * rate);
    t.check (peakDb (audio, end, audio.getNumSamples() - end) < -71.0, "tail: 60 dB down when it says");

    // Reset empties it, and rubbish from the host doesn't stay.
    b.rig->reset();
    audio.clear();
    b.rig.run (audio);
    t.check (peakDb (audio, 0, audio.getNumSamples()) < -199.0, "reset leaves silence");

    Bare bad ("sync off; time left 20; feedback 100; drive 50; low cut 100; high cut 5k");
    auto rubbish = impulse (0.2, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity());
    bad.rig.run (rubbish);
    auto next = noise (rate, 0.5, -12.0f);
    bad.rig.run (next);
    const auto after = peakDb (next, 0, next.getNumSamples());
    t.check (std::isfinite (after) && after > -30.0 && after < 12.0, "a NaN in the input doesn't stay in the loop");
}

// Dragging a first repeat in the picture: the time under the mouse, one undo step.
void checkDisplay (Tester& t)
{
    Clock clock (120.0);
    const auto drag = [&] (Rig& rig, bool right, double from, double to, double span)
    {
        rig->setPlayHead (&clock);
        Audio quiet (2, 512);
        quiet.clear();
        rig.run (quiet); // it learns the tempo

        const auto display = rig->createDisplay();
        display->setSize (844, rig->displayHeight());
        const auto x = [&] (double seconds) { return 34.0f + (float) (seconds / span) * (844.0f - 48.0f); };
        const auto at = [&] (double seconds, bool dragged)
        {
            const juce::Point<float> p (x (seconds), right ? 150.0f : 60.0f), down (x (from), p.y);
            const auto now = juce::Time::getCurrentTime();
            return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), p, juce::ModifierKeys::leftButtonModifier, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                     display.get(), display.get(), now, down, now, 1, dragged);
        };
        display->mouseDown (at (from, false));
        display->mouseDrag (at ((from + to) * 0.5, true));
        display->mouseDrag (at (to, true));
        display->mouseUp (at (to, true));
    };

    const auto shows = [&] (Rig& rig, const char* id, const juce::String& want, const juce::String& what)
    { const auto got = rig->textOf (rig->indexOf (id)); t.check (got == want, what + ": " + got + ", expected " + want); };

    {
        Rig rig;
        drag (rig, false, 0.375, 0.5, 2.0);
        shows (rig, "div_l", "1/4", "dragging the left's first repeat to 500 ms");
        rig->undo();
        shows (rig, "div_l", "1/8d", "a drag is one undo step");
        drag (rig, true, 0.375, 0.26, 2.0);
        shows (rig, "div_l", "1/8", "linked, the right's drags the left's to the nearest division");
    }
    {
        Rig rig;
        rig.type ("sync off");
        rig.type ("link off");
        drag (rig, true, 0.375, 0.6, 2.0);
        t.near (rig->get (rig->indexOf ("time_r")), 600.0, 0.5, "sync off: the right's repeat sets its milliseconds");
        shows (rig, "time_l", "375 ms", "and leaves the left's alone");
        rig.type ("time right 375");
        rig.type ("mode ping");
        drag (rig, true, 0.75, 0.875, 2.0);
        t.near (rig->get (rig->indexOf ("time_r")), 500.0, 0.5, "ping-pong: the right's time counts from the left's repeat");
        drag (rig, false, 1.5, 1.0, 5.0);
        shows (rig, "time_l", "375 ms", "a click where there's no first repeat does nothing");
    }
}

// What the descriptions say, measured through each preset at 120 bpm.
void checkPresetSound (Tester& t)
{
    struct Expect { const char* id; double left, right, perRepeatDb; bool wetOnly; };

    for (const auto& e : { Expect { "slapback", 0.115, 0.115, -21.9, false }, Expect { "dotted-eighth", 0.375, 0.375, -8.4, false }, Expect { "quarter", 0.5, 0.5, -9.9, false },
                           Expect { "eighth-against-dotted", 0.25, 0.375, -7.5, false }, Expect { "ping-pong", 0.25, 0.5, -5.2, false }, Expect { "triplet-bounce", 1.0 / 6.0, 1.0 / 3.0, -3.7, false },
                           Expect { "send-dotted-eighth", 0.375, 0.375, -7.5, true }, Expect { "send-ping-pong", 0.5, 1.0, -6.0, true } })
    {
        Clock clock (120.0);
        Rig rig;
        rig->setPlayHead (&clock);
        t.check (rig->loadPreset (e.id), juce::String (e.id) + " loads");

        // A 25 ms burst of 1 kHz: narrow enough to follow, short enough not to overlap.
        Audio audio (2, (int) (3.0 * rate));
        audio.clear();
        auto burst = sine (rate, 1000.0, 0.025, -12.0f);
        burst.applyGainRamp (0, 240, 0.0f, 1.0f);
        burst.applyGainRamp (960, 240, 1.0f, 0.0f);

        for (int c = 0; c < 2; ++c)
            audio.copyFrom (c, 0, burst, c, 0, burst.getNumSamples());

        rig.run (audio);
        const auto levelAt = [&] (double seconds, int channel) { return rmsDb (audio, juce::roundToInt (seconds * rate), 1200, channel); };
        const auto dry = levelAt (0.0, 0), first = levelAt (e.left, 0);
        const juce::String who (e.id);
        t.check (e.wetOnly ? dry < -190.0 : dry > first + 5.0, who + (e.wetOnly ? ": no dry sound" : ": the repeats sit under the dry sound"));
        t.check (first > -45.0, who + ": left's first repeat is there");
        t.check (levelAt (e.right, 1) > -50.0, who + ": right's first repeat is there");
        const bool pingPong = rig->get (rig->indexOf ("mode")) >= 0.5f;
        const auto second = levelAt (e.left * (pingPong ? 3.0 : 2.0), 0);
        t.near ((second - first) / (pingPong ? 2.0 : 1.0), e.perRepeatDb, 1.3, who + ": how fast it fades");
    }

    // The long ones and the coloured ones, with noise through them.
    const auto through = [] (const char* id, double seconds, double sound)
    {
        Rig rig;
        rig->loadPreset (id);
        rig.type ("mix 100");
        Audio audio (2, (int) (seconds * rate));
        audio.clear();
        const auto in = noise (rate, sound, -12.0f, 1, 3);

        for (int c = 0; c < 2; ++c)
            audio.copyFrom (c, 0, in, 0, 0, in.getNumSamples());

        rig.run (audio);
        return audio;
    };
    const auto dub = through ("dub", 10.0, 0.4);
    t.check (rmsDb (dub, (int) (4.5 * rate), 19200) > -50.0, "dub: still going after six repeats");
    t.check (toneDb (dub, rate, 6000.0, (int) (3.0 * rate), 19200) < toneDb (dub, rate, 600.0, (int) (3.0 * rate), 19200) - 40.0, "dub: the top is gone by the fourth");

    const auto ambient = through ("long-ambient", 14.0, 0.4);
    t.check (rmsDb (ambient, (int) (9.0 * rate), 19200) > -60.0, "long ambient: still there after nine seconds");
    t.check (std::abs (correlation (ambient, (int) (4.0 * rate), 96000)) < 0.4, "long ambient: wide");

    const auto lofi = through ("lo-fi", 2.0, 0.2);
    t.near (correlation (lofi, 12000, 48000), 1.0, 1.0e-4, "lo-fi: mono");
    t.check (toneDb (lofi, rate, 100.0, 12000, 9600) < toneDb (lofi, rate, 1000.0, 12000, 9600) - 10.0, "lo-fi: no lows");

    const auto doubled = through ("doubler", 2.0, 1.9);
    t.check (std::abs (correlation (doubled, 24000, 48000)) < 0.2, "doubler: a mono source's two copies differ (" + juce::String (correlation (doubled, 24000, 48000), 2) + ")");

    const auto wobble = through ("tape-wobble", 2.0, 0.2);
    t.check (rmsDb (wobble, 16320, 9600) > -30.0 && correlation (wobble, 16320, 9600) < 0.95, "tape wobble: the sides drift apart");

    // Preset to preset the wet level is alike, so stepping through them doesn't jump.
    const Rig list;
    juce::StringArray levels;

    for (const auto& p : list->presets())
    {
        Rig rig;
        rig->loadPreset (p.id);
        auto audio = noise (rate, 6.0, -12.0f);
        const auto in = rmsDb (audio, 192000, 96000);
        rig.run (audio);
        const auto change = rmsDb (audio, 192000, 96000) - in;
        levels.add (p.id + " " + juce::String (change, 1));
        t.check (change > -10.0 && change < 1.5, "preset " + p.id + " changes the level of steady noise by " + juce::String (change, 1) + " dB");
    }

    std::printf ("  level of steady noise through each preset, dB: %s\n", levels.joinIntoString (", ").toRawUTF8());
}
} // namespace

void pluginTests (Tester& t)
{
    checkTimes (t);
    checkFeedback (t);
    checkPingPong (t);
    checkFilters (t);
    checkMix (t);
    checkSmoothness (t);
    checkModulation (t);
    checkTail (t);
    checkDisplay (t);
    checkPresetSound (t);
}
} // namespace taw::stock
