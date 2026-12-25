#pragma once

#include "Tables.h"

#include <atomic>
#include <cstdint>

#if JUCE_INTEL
 #include <emmintrin.h>
#elif JUCE_ARM && JUCE_64BIT
 #include <arm_neon.h>
#endif

// The sound of taw Grain, without the plugin around it: voices, each a cloud of short grains read
// from a wavetable, then a filter and an envelope.
//
// A grain reads the table at its voice's pitch for its length, under a window that fades in and out.
// Grains are in step with the note (each is lined up with it at its own middle), so with no pitch
// spread a cloud is a steady tone and not a beating one; pitch spread, octaves and reverse pull them
// out of step, and the level allows for how far.
namespace taw::grain
{
enum class Filter { off, lowPass, bandPass, highPass };

struct Adsr
{
    float attack = 0.0f, decay = 0.0f, sustain = 1.0f, release = 0.0f; // ms, and 0 to 1
};

// In the units given; amounts are 0 to 1 (or -1 to 1).
struct Settings
{
    int table = 0, voices = 8;
    float position = 0.0f, positionSpread = 0.0f;
    float size = 80.0f, density = 25.0f, jitter = 0.0f, shape = 0.0f; // ms, grains a second
    float pitchSpread = 0.0f, octaves = 0.0f, reverse = 0.0f, panSpread = 0.0f; // semitones
    float transpose = 0.0f; // semitones
    Filter filter = Filter::off;
    float cutoff = 20000.0f, resonance = 0.0f; // Hz
    Adsr amp, mod;
    float envToPosition = 0.0f, envToCutoff = 0.0f;
    float lfoRate = 1.0f, lfoToPosition = 0.0f, lfoToCutoff = 0.0f; // Hz
    float velocity = 0.0f, gain = 1.0f;
};

// Four points of one frame blended with the same four of the next, then the cubic through them
// (Catmull-Rom) at x between the middle two. Nearly all the synth's time goes here, so it's done four
// at a time where that's to be had; the last branch says plainly what the others do.
inline float cubic (const float* a, const float* b, float blend, float x)
{
#if JUCE_INTEL
    const auto from = _mm_loadu_ps (a), y = _mm_add_ps (from, _mm_mul_ps (_mm_sub_ps (_mm_loadu_ps (b), from), _mm_set1_ps (blend)));
    const auto at = _mm_set1_ps (x);
    auto w = _mm_add_ps (_mm_mul_ps (at, _mm_setr_ps (-0.5f, 1.5f, -1.5f, 0.5f)), _mm_setr_ps (1.0f, -2.5f, 2.0f, -0.5f));
    w = _mm_add_ps (_mm_mul_ps (at, w), _mm_setr_ps (-0.5f, 0.0f, 0.5f, 0.0f));
    w = _mm_mul_ps (y, _mm_add_ps (_mm_mul_ps (at, w), _mm_setr_ps (0.0f, 1.0f, 0.0f, 0.0f)));
    w = _mm_add_ps (w, _mm_movehl_ps (w, w));
    return _mm_cvtss_f32 (_mm_add_ss (w, _mm_shuffle_ps (w, w, 1)));
#elif JUCE_ARM && JUCE_64BIT
    alignas (16) static constexpr float c[4][4] { { -0.5f, 1.5f, -1.5f, 0.5f }, { 1.0f, -2.5f, 2.0f, -0.5f }, { -0.5f, 0.0f, 0.5f, 0.0f }, { 0.0f, 1.0f, 0.0f, 0.0f } };
    const auto from = vld1q_f32 (a), y = vaddq_f32 (from, vmulq_n_f32 (vsubq_f32 (vld1q_f32 (b), from), blend));
    auto w = vaddq_f32 (vmulq_n_f32 (vld1q_f32 (c[0]), x), vld1q_f32 (c[1]));
    w = vaddq_f32 (vmulq_n_f32 (w, x), vld1q_f32 (c[2]));
    w = vaddq_f32 (vmulq_n_f32 (w, x), vld1q_f32 (c[3]));
    return vaddvq_f32 (vmulq_f32 (y, w));
#else
    const auto y = [&] (int i) { return a[i] + (b[i] - a[i]) * blend; };
    return y (1) + 0.5f * x * (y (2) - y (0) + x * (2.0f * y (0) - 5.0f * y (1) + 4.0f * y (2) - y (3) + x * (3.0f * (y (1) - y (2)) + y (3) - y (0))));
#endif
}

class Random // xorshift: a few instructions, and the same every time
{
public:
    void seed (std::uint32_t s) { state = s * 2654435761u | 1u; }

    float next() // 0 to 1
    {
        state ^= state << 13, state ^= state >> 17, state ^= state << 5;
        return (float) (state >> 8) * (1.0f / 16777216.0f);
    }

    float either() { return next() * 2.0f - 1.0f; } // -1 to 1

private:
    std::uint32_t state = 1;
};

// Straight up, then curves down to the sustain and to nothing, each in the time set.
class Envelope
{
public:
    void start() { stage = Stage::attack, from = value, along = 0.0f; } // from the level it's at
    void release() { if (stage != Stage::done) stage = Stage::release, from = value, along = 0.0f; }
    void stop() { stage = Stage::done, value = 0.0f; }
    bool done() const { return stage == Stage::done; }
    float now() const { return value; }

    float advance (const Adsr& a, float ms)
    {
        while (ms > 0.0f)
        {
            if (stage == Stage::done)
                return value = 0.0f;

            if (stage == Stage::sustain)
                return value = a.sustain;

            // The shortest that doesn't click.
            const float length = juce::jmax (stage == Stage::release ? 3.0f : 1.0f, stage == Stage::attack ? a.attack : stage == Stage::decay ? a.decay : a.release);
            const float step = juce::jmin (ms, (1.0f - along) * length);
            along += step / length;
            ms -= step;

            const bool over = along >= 0.99999f;
            const float target = stage == Stage::attack ? 1.0f : stage == Stage::decay ? a.sustain : 0.0f;
            const float curve = over ? 1.0f : stage == Stage::attack ? along : (1.0f - std::exp (-5.0f * along)) / (1.0f - std::exp (-5.0f));
            value = from + (target - from) * curve;

            if (over)
            {
                stage = stage == Stage::attack ? Stage::decay : stage == Stage::decay ? Stage::sustain : Stage::done;
                from = value, along = 0.0f;
            }
        }

        return value;
    }

private:
    enum class Stage { attack, decay, sustain, release, done } stage = Stage::done;
    float value = 0.0f, from = 0.0f, along = 0.0f; // along the stage, 0 to 1
};

// The grains sounding now, for the display: each is one word, so a reader never sees half of one.
struct Snapshot
{
    static constexpr int most = 192;
    std::atomic<int> count { 0 };
    std::atomic<float> position { -1.0f }; // the latest note's, modulated; -1: none playing
    std::array<std::atomic<std::uint32_t>, (size_t) most> grains {};

    struct Grain
    {
        float position, pan, level; // 0 to 1, -1 to 1, 0 to 1
        bool reversed;
    };

    static std::uint32_t pack (const Grain& g)
    {
        const auto bits = [] (float x, float top) { return (std::uint32_t) (juce::jlimit (0.0f, 1.0f, x) * top + 0.5f); };
        return bits (g.position, 4095.0f) | bits (g.pan * 0.5f + 0.5f, 511.0f) << 12 | bits (g.level, 1023.0f) << 21 | (g.reversed ? 1u << 31 : 0u);
    }

    static Grain unpack (std::uint32_t w)
    {
        return { (float) (w & 4095u) / 4095.0f, (float) (w >> 12 & 511u) / 255.5f - 1.0f, (float) (w >> 21 & 1023u) / 1023.0f, w >> 31 != 0 };
    }
};

class Engine
{
public:
    static constexpr int mostVoices = 16;
    // At most 100 grains a second of half a second each overlap 50 deep, and jitter moves them by up
    // to an interval: a voice never has more than 52. The pool has room for all of them.
    static constexpr int mostGrains = 64;

    explicit Engine (const Bank& b) : bank (b) {}

    void prepare (double sampleRate)
    {
        rate = sampleRate;
        // Up to here a frame's top harmonic may go: past the middle of the spectrum where what folds
        // back stays above 20 kHz.
        highest = juce::jmax (rate * 0.5, juce::jmin (rate - 20000.0, 28000.0));
        reset();
    }

    void reset()
    {
        for (auto& v : voices)
            v = Voice();

        started = 0;
        heldSince.fill (0);
        lfoPhase = 0.0;
        bend = wheel = 0.0f;
        pedal = false;
        settled = false;
        snapshot.count = 0;
        snapshot.position = -1.0f;
    }

    // left and right are written over. Any length; events at samples within it.
    void process (float* left, float* right, int length, const juce::MidiBuffer& midi, const Settings& settings)
    {
        set = settings;
        int at = 0;
        auto event = midi.cbegin();

        while (at < length)
        {
            for (; event != midi.cend() && (*event).samplePosition <= at; ++event)
                handle ((*event).data, (*event).numBytes);

            const int until = event != midi.cend() ? juce::jmin (length, (*event).samplePosition) : length;

            while (at < until)
            {
                const int n = juce::jmin (chunk, until - at);
                render (left + at, right + at, n);
                at += n;
            }
        }

        for (; event != midi.cend(); ++event)
            handle ((*event).data, (*event).numBytes);

        if ((sinceSnapshot += length) > rate / 40.0)
        {
            sinceSnapshot = 0;
            takeSnapshot();
        }
    }

    int activeVoices() const { return (int) std::count_if (voices.begin(), voices.end(), [] (const Voice& v) { return v.on; }); }

    int activeGrains() const
    {
        int n = 0;

        for (const auto& v : voices)
            n += v.on ? v.count : 0;

        return n;
    }

    Snapshot snapshot;

private:
    static constexpr int chunk = 32; // samples between updates of everything that isn't a grain; ramps between

    struct Grain
    {
        const Bank::Table* table = nullptr;
        std::uint32_t phase = 0;
        double ratio = 1.0;         // of the note's pitch; negative: reversed
        int age = 0, length = 0;
        int delay = 0;              // samples into this chunk before it starts
        int level = 0;              // the bandwidth it's reading
        float fade = 1.0f;          // 1 / the length of its fades
        float position = 0.0f, travel = 0.0f;
        float left = 1.0f, right = 1.0f;
    };

    struct Voice
    {
        bool on = false, held = false, sustained = false;
        int note = 0;
        std::uint32_t order = 0;
        float level = 1.0f, levelNow = 1.0f; // from the velocity, and on its way there
        float fading = 1.0f, fadeStep = 0.0f; // stolen: down to nothing in a few ms
        Envelope amp, mod;
        Random random;
        std::uint32_t phase = 0;    // the note's, an octave down, so octave-down grains have one to follow
        double wait = 0.0;          // until the next grain, in the average time between them
        float lastJitter = 0.0f;
        float position = 0.0f, gain = 0.0f, gainNorm = 0.0f, g = 0.0f;
        std::array<std::array<float, 2>, 2> state {}; // the filter's, by channel
        int count = 0;
        std::array<Grain, (size_t) mostGrains> grains;
    };

    // Values that would click or zip if they jumped.
    struct Smooth
    {
        float position, positionSpread, transpose, cutoff, damping, trim, sustain, modSustain, envToPosition, envToCutoff, lfoToPosition, lfoToCutoff, gain, wheel, bend;
        std::array<float, 4> mix; // how much of dry, low, band, high
    };

    //==============================================================================
    void handle (const juce::uint8* d, int bytes)
    {
        const int kind = bytes > 0 ? d[0] & 0xf0 : 0;

        if (bytes < 3 || kind < 0x80 || kind == 0xf0)
            return;

        if (kind == 0x90 && d[2] > 0)
            noteOn (d[1], (float) d[2] / 127.0f);
        else if (kind == 0x80 || kind == 0x90)
            noteOff (d[1]);
        else if (kind == 0xe0)
            bend = (float) ((d[1] | d[2] << 7) - 8192) / 8192.0f * 2.0f;
        else if (kind == 0xb0)
        {
            if (d[1] == 1)
                wheel = (float) d[2] / 127.0f;
            else if (d[1] == 64)
            {
                pedal = d[2] >= 64;

                if (! pedal)
                    for (auto& v : voices)
                        if (std::exchange (v.sustained, false) && ! v.held)
                            letGo (v);
            }
            else if (d[1] == 120) // all sound off
            {
                heldSince.fill (0);

                for (auto& v : voices)
                    fadeOut (v, 5.0f);
            }
            else if (d[1] == 121) // reset controllers
            {
                bend = wheel = 0.0f;
                const juce::uint8 up[] { 0xb0, 64, 0 };
                handle (up, 3);
            }
            else if (d[1] >= 123) // all notes off
            {
                heldSince.fill (0);

                for (auto& v : voices)
                    if (std::exchange (v.held, false) | std::exchange (v.sustained, false)) // not one already on its way out
                        letGo (v);
            }
        }
    }

    static void letGo (Voice& v)
    {
        if (v.on)
            v.amp.release(), v.mod.release();
    }

    void fadeOut (Voice& v, float ms) const
    {
        v.held = v.sustained = false;
        v.fadeStep = juce::jmax (v.fadeStep, (float) (1000.0 / (ms * rate)));
    }

    void noteOff (int note)
    {
        heldSince[(size_t) note] = 0;

        for (auto& v : voices)
            if (counts (v) && v.held && v.note == note)
            {
                // One voice, and another key still down: back to the last of those, without a new attack.
                if (voiceLimit() == 1)
                    if (const auto last = std::max_element (heldSince.begin(), heldSince.end()); *last > 0)
                    {
                        v.note = (int) (last - heldSince.begin());
                        return;
                    }

                v.held = false;

                if (pedal)
                    v.sustained = true;
                else
                    letGo (v);
            }
    }

    // Playing, and not already on the way out to make room.
    static bool counts (const Voice& v) { return v.on && v.fadeStep <= 0.0f; }

    // The next to go: one let go of before one held, and the oldest of those.
    Voice* nextToSteal()
    {
        Voice* pick = nullptr;
        const auto rank = [] (const Voice& v) { return v.held ? 2 : v.sustained ? 1 : 0; };

        for (auto& v : voices)
            if (counts (v) && (pick == nullptr || rank (v) < rank (*pick) || (rank (v) == rank (*pick) && v.order < pick->order)))
                pick = &v;

        return pick;
    }

    void makeRoom (int most)
    {
        for (auto playing = (int) std::count_if (voices.begin(), voices.end(), counts); playing > most; --playing)
            fadeOut (*nextToSteal(), 5.0f);
    }

    int voiceLimit() const { return juce::jlimit (1, mostVoices, set.voices); }

    void noteOn (int note, float velocity)
    {
        const auto order = ++started;
        const float level = 1.0f - set.velocity * (1.0f - velocity * velocity);
        heldSince[(size_t) note] = order;

        // One voice: it moves to the new key, and its envelopes start again from where they are.
        if (voiceLimit() == 1)
        {
            makeRoom (1);

            for (auto& v : voices)
                if (counts (v))
                {
                    v.held = true, v.sustained = false;
                    v.note = note, v.order = order, v.level = level;
                    v.amp.start(), v.mod.start();

                    if (set.density * set.size < 1000.0f) // there may be no grain sounding to carry it
                        v.wait = 0.0;

                    return;
                }
        }

        for (auto& v : voices) // the same key again: the one before makes way
            if (counts (v) && v.note == note)
                fadeOut (v, 10.0f);

        makeRoom (voiceLimit() - 1);

        // Twice as many voices as can play, so those fading out have somewhere to do it. Only more
        // than 16 steals within 5 ms use one that's still fading: the quietest.
        Voice* v = nullptr;

        for (auto& x : voices)
            if (v == nullptr || (v->on && (! x.on || x.fading * x.gain < v->fading * v->gain)))
                if (! counts (x))
                    v = &x;

        if (v == nullptr)
            return;

        if (activeVoices() == 0)
            lfoPhase = 0.0;

        settle();
        v->on = v->held = true;
        v->sustained = false;
        v->note = note;
        v->order = order;
        v->level = v->levelNow = level;
        v->fading = 1.0f, v->fadeStep = 0.0f;
        v->amp = v->mod = {};
        v->amp.start(), v->mod.start();
        v->random.seed (order * 31u + (std::uint32_t) note);
        v->phase = 0;
        v->wait = 0.0, v->lastJitter = 0.0f;
        v->gain = 0.0f;
        v->state = {};
        v->count = 0;
        v->position = positionOf (*v);
        v->g = tuning (*v);
        const auto hz = frequency (*v);
        v->gainNorm = normalise (hz);

        // One grain starts now. If grains overlap, those that would be part way through had the note
        // been going are there too, so the note is at full level at once and the attack is the
        // envelope's, however long the grains.
        const double interval = rate / set.density;
        const int length = grainLength();

        if (interval < length)
            for (int k = 1; k <= mostGrains - 8; ++k)
            {
                const auto age = (int) (interval * (k - 0.5f * set.jitter * v->random.either()));

                if (interval * (k - 0.5) >= length)
                    break;

                if (age > 0 && age < length)
                    spawn (*v, hz, 0, age);
            }
    }

    //==============================================================================
    int grainLength() const { return juce::jmax (8, (int) (set.size * 0.001 * rate)); }

    // Never under 1 ms a side, so hard grains don't click.
    float fadeLength() const
    {
        const auto length = (float) grainLength();
        return juce::jmin (length * 0.5f, juce::jmax ((float) (rate * 0.001), length * 0.5f * (1.0f - 0.95f * set.shape)));
    }

    // What to divide a voice by so its level doesn't depend on how many grains overlap. In step, n
    // grains add up to n times one; out of step, to its square root. Pitch spread moves a grain out
    // of step with the note away from its middle, by more for higher notes and longer grains.
    // Below one grain at a time each keeps the level it has when they just meet: sparse grains are
    // events, not a quiet tone.
    float normalise (double hz) const
    {
        const float seconds = (float) (grainLength() / rate), fades = 2.0f * fadeLength() / (float) grainLength();
        const float overlap = juce::jmax (1.0f, set.density * seconds);
        const float mean = 1.0f - fades * 0.5f, square = 1.0f - fades * 22.0f / 35.0f; // of the window
        const float apart = mean * 2.0f * (float) hz * (std::exp2 (set.pitchSpread / 12.0f) - 1.0f) * seconds;
        const float same = 1.0f - set.octaves * 2.0f / 3.0f, moved = set.octaves / 3.0f;
        const float together = (1.0f - set.reverse) * (1.0f - set.reverse) * (same * same + 2.0f * moved * moved) / (1.0f + apart * apart);
        const float inStep = juce::jmax (overlap * overlap * mean * mean, overlap * square);
        return 1.0f / std::sqrt (together * inStep + (1.0f - together) * overlap * square);
    }

    double frequency (const Voice& v) const
    {
        return juce::jmin (rate, 440.0 * std::exp2 ((v.note - 69 + (double) (now.transpose + now.bend)) / 12.0));
    }

    float positionOf (const Voice& v) const
    {
        const float knob = now.position + now.wheel * (1.0f - now.position); // the wheel goes from the knob to the end
        return juce::jlimit (0.0f, 1.0f, knob + now.envToPosition * v.mod.now() + now.lfoToPosition * 0.5f * lfo);
    }

    // The filter's coefficient. The modulations move the knob: 100% is all of its travel.
    float tuning (const Voice& v) const
    {
        const float knob = juce::jlimit (0.0f, 1.0f, now.cutoff + now.envToCutoff * v.mod.now() + now.lfoToCutoff * 0.5f * lfo);
        const double hz = juce::jmin (20.0 * std::pow (1000.0, (double) knob), rate * 0.45);
        return (float) std::tan (juce::MathConstants<double>::pi * hz / rate);
    }

    void spawn (Voice& v, double hz, int delay, int age)
    {
        if (v.count >= mostGrains)
            return;

        auto& r = v.random;
        auto& g = v.grains[(size_t) v.count++];
        g.table = &bank[set.table];
        g.length = grainLength();
        g.age = age;
        g.delay = delay;
        g.fade = 1.0f / fadeLength();
        g.level = 0;

        // At 100% down an octave, as it is, and up an octave are as likely as each other.
        const float dice = r.next() * 3.0f;
        const int octave = dice < set.octaves ? -1 : dice < set.octaves * 2.0f ? 1 : 0;
        const bool reversed = r.next() < set.reverse;
        const double pitch = std::exp2 (octave + (double) (set.pitchSpread * r.either()) / 12.0);
        g.ratio = reversed ? -pitch : pitch;

        // In step with the note when it's half way through.
        const int toMiddle = delay + g.length / 2 - age;
        const auto middle = v.phase + half (hz) * (std::uint32_t) toMiddle;
        g.phase = (middle << (octave + 1)) - increment (hz, g.ratio) * (std::uint32_t) (toMiddle - delay);

        // It drifts through the table as it plays, half as far as they're spread: up, or down if it's
        // reversed. Without that a reversed single cycle would hardly sound different.
        g.position = now.positionSpread * r.either();
        g.travel = now.positionSpread * (reversed ? -0.5f : 0.5f);

        const float angle = (1.0f + set.panSpread * r.either()) * juce::MathConstants<float>::pi * 0.25f;
        g.left = std::cos (angle) * juce::MathConstants<float>::sqrt2;
        g.right = set.panSpread > 0.0f ? std::sin (angle) * juce::MathConstants<float>::sqrt2 : g.left;
    }

    std::uint32_t half (double hz) const { return (std::uint32_t) (std::int64_t) std::llround (hz * 0.5 / rate * 4294967296.0); }
    std::uint32_t increment (double hz, double ratio) const { return (std::uint32_t) (std::int64_t) std::llround ((double) half (hz) * 2.0 * ratio); }

    // Bounces off the ends of the table.
    static float fold (float x)
    {
        x = std::abs (x);
        x -= 2.0f * std::floor (x * 0.5f);
        return x > 1.0f ? 2.0f - x : x;
    }

    //==============================================================================
    Smooth targets() const
    {
        // Resonance: Q from 0.5 to 12. Turned down a little as it rises, so the peak isn't all extra level.
        const float q = 0.5f * std::pow (24.0f, set.resonance);
        Smooth s { set.position, set.positionSpread, set.transpose, std::log (juce::jlimit (20.0f, 20000.0f, set.cutoff) / 20.0f) / std::log (1000.0f),
                   1.0f / q, std::sqrt (juce::jmin (1.0f, 0.7071f / q)), set.amp.sustain, set.mod.sustain, set.envToPosition, set.envToCutoff, set.lfoToPosition, set.lfoToCutoff,
                   set.gain, wheel, bend, {} };
        s.mix[(size_t) set.filter] = 1.0f;
        return s;
    }

    void settle() // nothing sounding: there's nothing to smooth
    {
        if (settled && activeVoices() > 0)
            return;

        now = targets();
        settled = true;
        lfo = (float) std::sin (lfoPhase * juce::MathConstants<double>::twoPi);
    }

    void follow (int n)
    {
        const auto to = targets();
        const float k = 1.0f - std::exp (-(float) n / (float) (rate * 0.008));
        const auto move = [k] (float& x, float target) { x += (target - x) * k; };
        move (now.position, to.position), move (now.positionSpread, to.positionSpread), move (now.cutoff, to.cutoff);
        move (now.damping, to.damping), move (now.trim, to.trim), move (now.sustain, to.sustain), move (now.modSustain, to.modSustain);
        move (now.envToPosition, to.envToPosition), move (now.envToCutoff, to.envToCutoff);
        move (now.lfoToPosition, to.lfoToPosition), move (now.lfoToCutoff, to.lfoToCutoff);
        move (now.gain, to.gain), move (now.wheel, to.wheel), move (now.bend, to.bend);
        now.transpose = to.transpose; // steps, as keys do; the waves carry on where they are

        for (size_t i = 0; i < now.mix.size(); ++i)
        {
            move (now.mix[i], to.mix[i]);

            if (std::abs (now.mix[i] - to.mix[i]) < 1.0e-4f)
                now.mix[i] = to.mix[i];
        }
    }

    void render (float* left, float* right, int n)
    {
        std::fill_n (left, n, 0.0f);
        std::fill_n (right, n, 0.0f);

        if (! settled || activeVoices() == 0)
        {
            settle();
            return;
        }

        makeRoom (voiceLimit());
        const auto before = now;
        follow (n);
        lfoPhase += set.lfoRate * n / rate;
        lfoPhase -= std::floor (lfoPhase);
        lfo = (float) std::sin (lfoPhase * juce::MathConstants<double>::twoPi);

        for (auto& v : voices)
            if (v.on)
                render (v, before, left, right, n);
    }

    void render (Voice& v, const Smooth& before, float* left, float* right, int n)
    {
        const double hz = frequency (v);
        const float ms = (float) (1000.0 * n / rate);
        auto amp = set.amp, mod = set.mod;
        amp.sustain = now.sustain, mod.sustain = now.modSustain;

        const float positionWas = v.position, gWas = v.g, gainWas = v.gain;
        v.amp.advance (amp, ms), v.mod.advance (mod, ms);
        v.position = positionOf (v);
        v.g = tuning (v);
        v.gainNorm += (normalise (hz) - v.gainNorm) * (1.0f - std::exp (-ms / 30.0f));
        v.fading = juce::jmax (0.0f, v.fading - v.fadeStep * (float) n);
        v.levelNow += (v.level - v.levelNow) * (1.0f - std::exp (-ms / 8.0f));
        // 0.14: one note at the defaults peaks around -12 dB, and sustains at -22 RMS.
        v.gain = 0.14f * v.levelNow * v.amp.now() * v.gainNorm * v.fading * now.gain;

        // Grains due in this chunk.
        const double interval = rate / set.density, span = n / interval;

        while (v.wait < span)
        {
            spawn (v, hz, juce::jlimit (0, n - 1, (int) (v.wait * interval)), 0);
            const float jitter = 0.5f * set.jitter * v.random.either();
            v.wait += juce::jmax (0.0f, 1.0f + jitter - v.lastJitter);
            v.lastJitter = jitter;
        }

        v.wait -= span;

        std::array<float, (size_t) chunk> l {}, r {};

        for (int i = 0; i < v.count;)
        {
            auto& g = v.grains[(size_t) i];
            read (g, hz, positionWas, v.position, l.data(), r.data(), n);

            if (g.age >= g.length)
                g = v.grains[(size_t) --v.count];
            else
                ++i;
        }

        v.phase += half (hz) * (std::uint32_t) n;

        if (now.mix[0] < 1.0f || before.mix[0] < 1.0f)
        {
            filter (v.state[0], l.data(), n, gWas, v.g, before);
            filter (v.state[1], r.data(), n, gWas, v.g, before);
        }

        const float step = (v.gain - gainWas) / (float) n;

        for (int i = 0; i < n; ++i)
        {
            const float gain = gainWas + step * (float) (i + 1);
            left[i] += l[(size_t) i] * gain;
            right[i] += r[(size_t) i] * gain;
        }

        if (v.amp.done() || v.fading <= 0.0f)
        {
            v.on = v.held = v.sustained = false;
            v.count = 0;
        }
    }

    // A state-variable filter, trapezoidal (Zavalishin's TPT form, as Simper writes it): it stays
    // stable however fast its cutoff moves, which here is every sample.
    void filter (std::array<float, 2>& state, float* x, int n, float gFrom, float gTo, const Smooth& before) const
    {
        const float step = 1.0f / (float) n;
        const auto ramp = [step] (float a, float b, int i) { return a + (b - a) * step * (float) (i + 1); };
        float s1 = state[0], s2 = state[1];

        for (int i = 0; i < n; ++i)
        {
            const float g = ramp (gFrom, gTo, i), k = ramp (before.damping, now.damping, i), trim = ramp (before.trim, now.trim, i);
            const float a1 = 1.0f / (1.0f + g * (g + k)), a2 = g * a1, a3 = g * a2;
            const float v3 = x[i] - s2, band = a1 * s1 + a2 * v3, low = s2 + a2 * s1 + a3 * v3;
            s1 = 2.0f * band - s1;
            s2 = 2.0f * low - s2;
            const float high = x[i] - k * band - low;
            // The band's peak is at 0 dB whatever the resonance.
            x[i] = ramp (before.mix[0], now.mix[0], i) * x[i] + ramp (before.mix[2], now.mix[2], i) * k * band
                   + trim * (ramp (before.mix[1], now.mix[1], i) * low + ramp (before.mix[3], now.mix[3], i) * high);
        }

        state = { s1, s2 };
    }

    // The next n samples of a grain, added on: between frames in a straight line, along the cycle
    // with a cubic.
    void read (Grain& g, double hz, float positionFrom, float positionTo, float* left, float* right, int n) const
    {
        const int start = std::exchange (g.delay, 0), count = juce::jmin (n - start, g.length - g.age);
        const auto along = [&g] (int age) { return g.position + g.travel * ((float) age / (float) g.length - 0.5f); };
        const auto top = (float) (g.table->frames - 1);
        const float from = fold (positionFrom + along (g.age)) * top, to = fold (positionTo + along (g.age + count)) * top;
        const float step = (to - from) / (float) count;
        const auto increase = increment (hz, g.ratio);
        const double pitch = hz * std::abs (g.ratio);

        while (g.level > 0 && Bank::harmonics (g.level - 1) * pitch <= highest)
            --g.level;

        while (g.level < Bank::levels - 1 && Bank::harmonics (g.level) * pitch > highest)
            ++g.level;

        if (pitch > highest) // nothing of it can be heard
        {
            g.age += count;
            g.phase += increase * (std::uint32_t) count;
            return;
        }

        const int bits = Bank::sizeBits (g.level), shift = 32 - bits, stride = (1 << bits) + 3, last = g.table->frames - 2;
        const auto mask = (1u << shift) - 1u;
        const float toFraction = 1.0f / (float) (1u << shift);
        const float* data = g.table->data[(size_t) g.level].data();
        auto phase = g.phase;
        std::array<float, (size_t) chunk> wave;

        for (int i = 0; i < count; ++i)
        {
            const float at = from + step * (float) i;
            const int frame = juce::jlimit (0, last, (int) at);
            const float blend = at - (float) frame;
            const float x = (float) (int) (phase & mask) * toFraction;
            const float* points = data + frame * stride + (phase >> shift);
            wave[(size_t) i] = cubic (points, points + stride, blend, x);
            phase += increase;
        }

        // The window: a smooth step up and down, flat between. Most chunks of a long, hard grain are
        // all flat. (Apart from the loop above so compilers can do it four or eight at a time.)
        const int firstLeft = g.length - g.age;

        if ((float) juce::jmin (g.age, firstLeft - count) * g.fade < 1.0f)
            for (int i = 0; i < count; ++i)
            {
                const float edge = juce::jmin (1.0f, (float) juce::jmin (g.age + i, firstLeft - i) * g.fade);
                wave[(size_t) i] *= edge * edge * (3.0f - 2.0f * edge);
            }

        juce::FloatVectorOperations::addWithMultiply (left + start, wave.data(), g.left, count);
        juce::FloatVectorOperations::addWithMultiply (right + start, wave.data(), g.right, count);

        g.phase = phase;
        g.age += count;
    }

    void takeSnapshot()
    {
        int n = 0;
        const Voice* latest = nullptr;

        for (const auto& v : voices)
        {
            if (! v.on)
                continue;

            if (counts (v) && (latest == nullptr || v.order > latest->order))
                latest = &v;

            for (int i = 0; i < v.count && n < Snapshot::most; ++i)
            {
                const auto& g = v.grains[(size_t) i];
                const float edge = juce::jmin (1.0f, (float) juce::jmin (g.age, g.length - g.age) * g.fade);
                const float at = fold (v.position + g.position + g.travel * ((float) g.age / (float) g.length - 0.5f));
                const float pan = (std::atan2 (g.right, g.left) / (juce::MathConstants<float>::pi * 0.25f)) - 1.0f;
                snapshot.grains[(size_t) n++].store (Snapshot::pack ({ at, pan, edge * std::sqrt (v.amp.now() * v.level) * v.fading, g.ratio < 0.0 }), std::memory_order_relaxed);
            }
        }

        snapshot.position.store (latest != nullptr ? latest->position : -1.0f, std::memory_order_relaxed);
        snapshot.count.store (n, std::memory_order_release);
    }

    const Bank& bank;
    Settings set;
    Smooth now {};
    std::array<Voice, (size_t) mostVoices * 2> voices;
    double rate = 48000.0, highest = 28000.0, lfoPhase = 0.0;
    float lfo = 0.0f, bend = 0.0f, wheel = 0.0f; // semitones, 0 to 1
    bool pedal = false, settled = false;
    std::uint32_t started = 0;
    std::array<std::uint32_t, 128> heldSince {}; // by key: which note-on, counted from the start; 0: up
    int sinceSnapshot = 0;
};
} // namespace taw::grain
