#pragma once

#include <juce_dsp/juce_dsp.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

// The sound of taw Additive: every note is a sum of sines, up to 64 for each of two oscillators.
//
//   Recipe    what a wave is made of: each partial's level, frequency ratio and phase
//   Shape     a recipe after Partials, Tilt, Odd/Even and Stretch
//   levelsAt  a shape at one pitch and brightness: what each partial sounds at. Those near
//             the top of the hearing range or the sample rate's fade out, so nothing aliases
//   Engine    voices, envelopes, the LFO, MIDI
//
// Levels and frequencies are worked out every 32 samples (at 48 kHz) and levels run in straight
// lines between; the sines themselves are rotations, several at once, restarted from exact phases
// each time, so they neither drift nor grow however long the note.
namespace taw::stock::additive
{
constexpr int maxPartials = 64, oscillators = 2, maxUnison = 4, maxVoices = 16, waves = 8;
constexpr float silent = 3.0e-6f; // a partial under this (-110 dB) isn't worth playing

enum Wave { sineWave, triangleWave, sawWave, squareWave, pulseWave, organWave, bellWave, vocalWave };
enum LfoTo { toPitch, toBrightness, toLevel };

// What the controls say, in the units they're shown in, except levels (gains).
struct Settings
{
    struct Osc
    {
        int wave = sawWave;
        float partials = 32.0f, tilt = 0.0f, oddEven = 0.0f, stretch = 0.0f, coarse = 0.0f, fine = 0.0f, level = 0.5f;
    };

    struct Times
    {
        float attack = 5.0f, decay = 300.0f, sustain = 80.0f, release = 200.0f; // ms, sustain %
    };

    Osc osc[oscillators];
    float brightness = 100.0f, brightEnv = 0.0f;
    Times amp, bright;
    float lfoRate = 5.0f, lfoDepth = 0.0f;
    int lfoTo = toPitch, unison = 1, voices = 8;
    float detune = 12.0f, spread = 50.0f, glide = 0.0f, velocity = 70.0f, output = 1.0f;
};

using Partials = std::array<float, maxPartials>;

//==============================================================================
struct Recipe
{
    alignas (32) Partials level {}, ratio {}, phase {}; // phase in cycles: 0 a sine, 0.25 a cosine
    float power = 0.0f;                                 // the levels' squares, summed
};

inline const std::array<Recipe, waves>& recipes()
{
    static const auto made = []
    {
        std::array<Recipe, waves> all;

        // Close to the lower partials of a tuned church bell: a minor third (1.2), a fifth
        // and an octave over the note, then a widening series. (No hum an octave below: the note
        // played is partial 1.)
        constexpr float bellRatio[] { 1.0f, 1.2f, 1.5f, 2.0f, 2.51f, 2.66f, 3.01f, 4.1f, 5.43f, 6.79f, 8.21f };
        constexpr float bellLevel[] { 1.0f, 0.75f, 0.3f, 0.9f, 0.3f, 0.3f, 0.45f, 0.35f, 0.28f, 0.22f, 0.17f };
        // Drawbars: 8', 4', 2 2/3', 2', 1 3/5', 1 1/3', 1', and a little above.
        constexpr float organLevel[] { 1.0f, 0.8f, 0.7f, 0.5f, 0.25f, 0.35f, 0.0f, 0.4f, 0.0f, 0.1f, 0.0f, 0.15f, 0.0f, 0.0f, 0.0f, 0.15f };

        for (int i = 0; i < maxPartials; ++i)
        {
            const auto n = (size_t) i;
            const auto k = (float) (i + 1);
            const bool odd = i % 2 == 0;

            for (auto& r : all)
                r.ratio[n] = k;

            all[sineWave].level[n] = i == 0 ? 1.0f : 0.0f;
            all[triangleWave].level[n] = odd ? 1.0f / (k * k) : 0.0f;
            all[triangleWave].phase[n] = i % 4 == 2 ? 0.5f : 0.0f;
            all[sawWave].level[n] = 1.0f / k;
            all[squareWave].level[n] = odd ? 1.0f / k : 0.0f;

            const auto pulse = (i + 1) % 4 == 0 ? 0.0f : std::sin (juce::MathConstants<float>::pi * k * 0.25f);
            all[pulseWave].level[n] = std::abs (pulse) / k;
            all[pulseWave].phase[n] = pulse < 0.0f ? 0.75f : 0.25f;

            all[organWave].level[n] = i < (int) std::size (organLevel) ? organLevel[i] : 0.0f;

            const bool listed = i < (int) std::size (bellRatio);
            const auto above = (float) (i - 10); // past the list, near evenly spaced but never in tune
            all[bellWave].ratio[n] = listed ? bellRatio[i] : 8.21f + above * 1.45f + 0.2f * std::sin (above * 2.4f);
            all[bellWave].level[n] = listed ? bellLevel[i] : 0.17f * std::pow (11.0f / k, 1.5f);
            all[bellWave].phase[n] = std::fmod (k * 0.618034f, 1.0f);

            all[vocalWave].level[n] = 1.0f / k; // the throat; formant() is the mouth
        }

        for (auto& r : all)
            for (const auto l : r.level)
                r.power += l * l;

        return all;
    }();

    return made;
}

// The mouth's resonances for an open "ah", which stay put whatever the note: a gain by frequency.
class Formant
{
public:
    Formant()
    {
        constexpr float centre[] { 700.0f, 1150.0f, 2700.0f, 3500.0f }, half[] { 75.0f, 90.0f, 130.0f, 170.0f }, gain[] { 1.0f, 0.65f, 0.4f, 0.25f };

        for (size_t i = 0; i < table.size(); ++i)
        {
            const auto f = (float) i * spacing;
            table[i] = 0.02f;

            for (int k = 0; k < 4; ++k)
            {
                const auto x = (f - centre[k]) / half[k];
                table[i] += gain[k] / std::sqrt (1.0f + x * x);
            }
        }
    }

    float operator() (float f) const
    {
        const auto x = juce::jlimit (0.0f, (float) (table.size() - 2), f / spacing);
        const auto i = (size_t) x;
        return table[i] + (table[i + 1] - table[i]) * (x - (float) i);
    }

private:
    static constexpr float spacing = 10.0f;
    std::array<float, 2202> table;
};

inline const Formant& formant()
{
    static const Formant f;
    return f;
}

inline const Partials& octavesUp() // log2 of each partial's number
{
    static const auto made = []
    {
        Partials t;

        for (size_t i = 0; i < t.size(); ++i)
            t[i] = std::log2 ((float) (i + 1));

        return t;
    }();

    return made;
}

//==============================================================================
// Stretch: a partial at ratio r moves to r ^ (1 + stretch / 400). The first stays; at +100% the
// second goes from an octave to an octave and a quarter up, at -100% to three quarters.
inline float stretched (float ratio, float percent) { return std::pow (ratio, 1.0f + percent * 0.0025f); }

struct Shape
{
    alignas (32) Partials level {}, ratio {}, phase {};
    float power = 0.0f;                   // the levels' squares, summed
    float least = 0.0f;                   // power isn't made up beyond this
    float octaves = 0.0f, lowest = 0.0f;  // how many partials, and the lowest of them, as octaves up
    float vocal = 0.0f;                   // 0 to 1: how much the formants count
    int top = 0;                          // partials from here on are silent (a multiple of 8)

    void set (const Settings::Osc& s)
    {
        const auto& r = recipes()[(size_t) juce::jlimit (0, waves - 1, s.wave)];
        const float oddGain = 1.0f - juce::jmax (0.0f, s.oddEven * 0.01f), evenGain = 1.0f + juce::jmin (0.0f, s.oddEven * 0.01f);
        power = 0.0f;

        for (size_t i = 0; i < level.size(); ++i)
        {
            const auto counted = juce::jlimit (0.0f, 1.0f, s.partials - (float) i);
            // Tilt goes by the ratio before stretching: 6.02 dB an octave is a factor of 2 per doubling.
            level[i] = r.level[i] * counted * (i % 2 == 0 ? oddGain : evenGain) * std::pow (r.ratio[i], s.tilt / 6.0206f);
            ratio[i] = stretched (r.ratio[i], s.stretch);
            power += level[i] * level[i];
        }

        least = juce::jmax (r.power * 0.01f, power * 1.0e-4f);
        octaves = std::log2 (juce::jmax (1.0f, s.partials));
        lowest = juce::jmin (octaves, juce::jmax (0.0f, s.oddEven * 0.01f)); // with only evens, that's the second
        vocal = s.wave == vocalWave ? 1.0f : 0.0f;
        findTop();

        // Sines all in step make a sharp peak when many are equally strong, as they are when
        // tilted up. Schroeder's phases (each partial's by the power below it) spread the peak out.
        // None at a tilt of 0 or less, where the waves keep the shapes they're known by.
        const auto disperse = juce::jlimit (0.0f, 1.0f, s.tilt / 6.0f);
        double below = 0.0, turn = 0.0;

        for (size_t i = 0; i < level.size(); ++i)
        {
            const auto p = r.phase[i] - disperse * (float) (turn - std::floor (turn));
            phase[i] = p - std::floor (p);
            below += (double) (level[i] * level[i] / juce::jmax (1.0e-12f, power));
            turn += below;
        }
    }

    // Some of the way to another shape, so nothing clicks; true once it's there. Phases are only
    // used when a note starts.
    bool approach (const Shape& to, float amount)
    {
        float most = 0.0f;
        power = 0.0f;

        for (size_t i = 0; i < level.size(); ++i)
        {
            const auto l = to.level[i] - level[i], r = to.ratio[i] - ratio[i];
            most = juce::jmax (most, std::abs (l), std::abs (r) * 0.01f);
            level[i] += l * amount;
            ratio[i] += r * amount;
            power += level[i] * level[i];
        }

        for (auto part : { &Shape::octaves, &Shape::lowest, &Shape::vocal, &Shape::least })
        {
            const auto d = to.*part - this->*part;
            most = juce::jmax (most, std::abs (d));
            this->*part += d * amount;
        }

        phase = to.phase;

        if (most < 1.0e-5f)
        {
            *this = to;
            return true;
        }

        findTop();
        return false;
    }

private:
    void findTop()
    {
        top = maxPartials;

        while (top > 0 && level[(size_t) top - 1] < 1.0e-7f)
            --top;

        top = (top + 7) / 8 * 8;
    }
};

// Partials fade out over the last tenth below this, and there are none above.
inline float topFrequency (double sampleRate) { return juce::jmin (22000.0f, (float) (sampleRate * 0.48)); }

// Brightness fades partials from the top: all of them at 1, only the first at 0. Between, the
// edge moves evenly in octaves, and the octave above it fades. Returns by how much to scale level.
inline void levelsAt (const Shape& s, float hz, float brightness, float topHz, Partials& level, Partials& frequency)
{
    const auto& up = octavesUp();
    const auto top = (size_t) s.top;
    const float edge = s.lowest + (s.octaves - s.lowest) * brightness, perHz = 10.0f / topHz;
    alignas (32) Partials own, power;

    for (size_t i = 0; i < top; ++i)
        frequency[i] = s.ratio[i] * hz;

    for (size_t i = 0; i < top; ++i)
        own[i] = s.level[i];

    if (s.vocal > 0.0f)
        for (size_t i = 0; i < top; ++i)
            own[i] *= 1.0f + s.vocal * (formant() (frequency[i]) - 1.0f);

    for (size_t i = 0; i < top; ++i)
    {
        const float x = juce::jmin (1.0f, juce::jmax (0.0f, (topHz - frequency[i]) * perHz)), high = x * x * (3.0f - 2.0f * x);
        const float b = juce::jmin (1.0f, juce::jmax (0.0f, 1.0f - up[i] + edge)), kept = b * b * (3.0f - 2.0f * b);
        power[i] = own[i] * own[i] * high;
        level[i] = own[i] * high * kept;
    }

    float sums[8] {};

    for (size_t i = 0; i < top; i += 8)
        for (size_t k = 0; k < 8; ++k)
            sums[k] += power[i + k];

    float sum = 0.0f;

    for (const auto x : sums)
        sum += x;

    // Every recipe as loud as the next, however it's reshaped and wherever it's played (before
    // brightness, which should be heard to darken). An RMS of 0.32 at full level.
    const float scale = 0.32f * juce::MathConstants<float>::sqrt2 / std::sqrt (juce::jmax (sum, s.least, 1.0e-12f));

    for (size_t i = 0; i < top; ++i)
        level[i] *= scale;
}

//==============================================================================
// sin and cos of phases given in 2^-32ths of a cycle. Half the angle by its series (good to
// 1e-7), then doubled: no branches, so the compiler does several at once.
inline void sinCos (const std::int32_t* phase, float* sines, float* cosines, int count)
{
    for (int i = 0; i < count; ++i)
    {
        const float x = (float) phase[i] * (3.14159265f / 4294967296.0f), xx = x * x; // -pi/2 to pi/2
        const float s = x * (1.0f + xx * (-1.6666667e-1f + xx * (8.3333333e-3f + xx * (-1.9841270e-4f + xx * (2.7557319e-6f - xx * 2.5052108e-8f)))));
        const float c = 1.0f + xx * (-0.5f + xx * (4.1666667e-2f + xx * (-1.3888889e-3f + xx * (2.4801587e-5f + xx * (-2.7557319e-7f + xx * 2.0876757e-9f)))));
        sines[i] = 2.0f * s * c;
        cosines[i] = 1.0f - 2.0f * s * s;
    }
}

// Attack in a straight line, decay and release curving (five time constants, aimed a little past
// the end so they arrive in the time given). Starts from wherever it is, so nothing jumps.
struct Envelope
{
    enum Stage { off, attack, decay, sustain, release };

    struct Rates
    {
        double up = 1.0, down = 0.0, away = 0.0, hold = 1.0, settle = 1.0;

        void set (const Settings::Times& t, double perSecond)
        {
            // Zero is a millisecond or so: quick enough to be a click by intent, not by accident.
            const auto count = [perSecond] (float ms, double least) { return juce::jmax (1.0, perSecond * juce::jmax (least, (double) ms * 0.001)); };
            up = 1.0 / count (t.attack, 0.0005);
            down = std::exp (-5.0 / count (t.decay, 0.001));
            away = std::exp (-5.0 / count (t.release, 0.002));
            hold = (double) t.sustain * 0.01;
            settle = juce::jmin (1.0, 1.0 / (0.005 * perSecond));
        }
    };

    static constexpr double past = 0.0067836549; // e^-5 / (1 - e^-5)

    void start() { stage = attack; }

    void letGo()
    {
        if (stage != off)
            stage = release, from = level;
    }

    double next (const Rates& r)
    {
        switch (stage)
        {
            case attack:
                if ((level += r.up) >= 1.0 - 1.0e-9)
                    level = 1.0, stage = decay;
                break;

            case decay:
            {
                const auto aim = r.hold - (1.0 - r.hold) * past;

                if ((level = aim + (level - aim) * r.down) <= r.hold)
                    level = r.hold, stage = sustain;
                break;
            }

            case sustain:
                level += (r.hold - level) * r.settle;
                break;

            case release:
            {
                const auto aim = -from * past;

                if ((level = aim + (level - aim) * r.away) <= 1.0e-7)
                    level = 0.0, stage = off;
                break;
            }

            case off:
            default:
                level = 0.0;
                break;
        }

        return level;
    }

    Stage stage = off;
    double level = 0.0, from = 0.0;
};

//==============================================================================
// What the display draws: the newest note's partials as they sound now. Written by the audio
// thread, read by the window; a frame half old and half new does no harm.
struct Picture
{
    std::array<std::atomic<float>, maxPartials * oscillators> level {}, ratio {}; // ratio: to the note's own frequency
    std::atomic<int> voices { 0 };
};

class Engine
{
public:
    Engine()
    {
        // Made now, so the audio thread never makes them.
        recipes();
        formant();
        octavesUp();
        prepare (48000.0);
    }

    void prepare (double sampleRate)
    {
        rate = sampleRate;
        topHz = topFrequency (rate);
        step = rate < 30000.0 ? 16 : rate < 70000.0 ? 32 : 64;
        smoothing = 1.0f - std::exp ((float) (-step / (0.008 * rate)));
        fadeStep = outputSmoothing = (float) (1.0 / (0.005 * rate));
        reset();
    }

    void reset()
    {
        for (auto& v : slots)
            v.active = false;

        heldSince.fill (0);
        idle = true;
        pedal = false;
        bend = wheel = 0.0f;
        lfoPhase = 0.0;
        lastKey = -1;
        newest = nullptr;
        left = 0;
        outputNow = -1.0f;
        picture.voices = 0;
    }

    // Adds nothing: left and right are written over.
    void process (const Settings& s, const juce::MidiBuffer& midi, float* l, float* r, int count)
    {
        settings = s;
        juce::FloatVectorOperations::clear (l, count);
        juce::FloatVectorOperations::clear (r, count);
        int at = 0;

        for (const auto m : midi)
        {
            const auto when = juce::jlimit (at, count, m.samplePosition);
            render (l + at, r + at, when - at);
            at = when;
            handle (m.data, m.numBytes);
        }

        render (l + at, r + at, count - at);

        if (outputNow < 0.0f)
            outputNow = s.output;

        for (int i = 0; i < count; ++i)
        {
            outputNow += (s.output - outputNow) * outputSmoothing;
            l[i] *= outputNow;
            r[i] *= outputNow;
        }

        picture.voices.store (running(), std::memory_order_relaxed);
    }

    int running() const // voices making sound, those fading out included
    {
        int n = 0;

        for (const auto& v : slots)
            n += v.active ? 1 : 0;

        return n;
    }

    int sounding() const // voices that count towards Voices
    {
        int n = 0;

        for (const auto& v : slots)
            n += v.active && ! v.dying ? 1 : 0;

        return n;
    }

    bool playing (int key) const
    {
        return std::any_of (slots.begin(), slots.end(), [key] (const auto& v) { return v.active && ! v.dying && v.key == key; });
    }

    Picture picture;

private:
    static constexpr int slotCount = maxVoices * 2; // as many again for notes fading out after being stolen
    static constexpr int most = maxPartials * oscillators;
    using Lanes = juce::dsp::SIMDRegister<float>;

    struct alignas (32) Voice
    {
        // By partial, all of them: where each is, whether or not it's being played.
        std::uint32_t phase[maxUnison][oscillators][maxPartials], move[maxUnison][oscillators][maxPartials];
        float level[oscillators][maxPartials];

        // The ones being played, packed together: a rotating point each (its height is the sine),
        // the turn per sample, and the level with its change per sample.
        alignas (32) float x[maxUnison][most], y[maxUnison][most], turnX[maxUnison][most], turnY[maxUnison][most];
        alignas (32) float gain[most], slope[most];
        std::uint8_t place[most];
        int packed = 0, moved = 0;
        int tops[oscillators] {};

        Envelope amp, bright;
        double pitch = 60.0, target = 60.0, glide = 0.0; // semitones, and per sample
        float velocity = 1.0f, velocityNow = 1.0f, fade = 1.0f;
        std::uint64_t started = 0, released = 0;
        int key = 60;
        bool active = false, dying = false, held = false, pedalled = false, fresh = true;
    };

    //==============================================================================
    void handle (const juce::uint8* d, int bytes)
    {
        if (bytes < 2)
            return;

        const int kind = d[0] & 0xf0, a = d[1] & 0x7f, b = bytes > 2 ? d[2] & 0x7f : 0;

        if (kind == 0x90 && b > 0)
            noteOn (a, (float) b / 127.0f);
        else if (kind == 0x80 || kind == 0x90)
            noteOff (a);
        else if (kind == 0xe0)
            bend = juce::jlimit (-1.0f, 1.0f, (float) ((b << 7 | a) - 8192) / 8191.0f) * 2.0f;
        else if (kind == 0xb0)
            controller (a, b);
    }

    void controller (int number, int value)
    {
        const auto each = [this] (auto&& f)
        {
            for (auto& v : slots)
                if (v.active && ! v.dying)
                    f (v);
        };

        switch (number)
        {
            case 1:
                wheel = (float) value / 127.0f;
                break;

            case 64:
                pedal = value >= 64;

                if (! pedal)
                    each ([this] (Voice& v) { if (std::exchange (v.pedalled, false)) letGo (v); });
                break;

            case 120: // all sound off
                heldSince.fill (0);
                each ([] (Voice& v) { v.dying = true; });
                break;

            case 121: // reset controllers
                bend = wheel = 0.0f;
                controller (64, 0);
                break;

            case 123: // all notes off, whatever the pedal says: this is what a host sends on stop
                heldSince.fill (0);
                each ([this] (Voice& v) { if (v.held || v.pedalled) letGo (v); });
                break;

            default:
                break;
        }
    }

    void letGo (Voice& v)
    {
        v.held = v.pedalled = false;
        v.released = ++clock;
        v.amp.letGo();
        v.bright.letGo();
    }

    // Released first, then those only the pedal holds, then held; the longest so in each.
    Voice* toSteal()
    {
        Voice* best = nullptr;
        const auto rank = [] (const Voice& v) { return v.held ? 2 : v.pedalled ? 1 : 0; };
        const auto age = [] (const Voice& v) { return v.held || v.pedalled ? v.started : v.released; };

        for (auto& v : slots)
            if (v.active && ! v.dying)
                if (best == nullptr || rank (v) < rank (*best) || (rank (v) == rank (*best) && age (v) < age (*best)))
                    best = &v;

        return best;
    }

    void trimTo (int count)
    {
        for (int n = sounding(); n > count; --n)
            toSteal()->dying = true; // out over 5 ms, in its own slot, while the new note starts in another
    }

    Voice& freeSlot()
    {
        Voice* quietest = nullptr;

        for (auto& v : slots)
        {
            if (! v.active)
                return v;

            if (v.dying && (quietest == nullptr || v.fade < quietest->fade))
                quietest = &v;
        }

        return *quietest; // 16 at most aren't dying, so there is one
    }

    int voiceLimit() const { return juce::jlimit (1, maxVoices, settings.voices); }

    void glideTo (Voice& v, int key, double from)
    {
        const auto samples = (double) settings.glide * 0.001 * rate;
        v.key = lastKey = key;
        v.target = key;
        v.pitch = samples >= 1.0 ? from : v.target;
        v.glide = samples >= 1.0 ? (v.target - v.pitch) / samples : 0.0;
    }

    void noteOn (int key, float velocity)
    {
        heldSince[(size_t) key] = ++clock;

        if (idle)
        {
            globals (true);
            idle = false;
            left = 0;
        }

        // Where a glide starts: where the last note has got to.
        const double from = newest != nullptr && newest->active ? newest->pitch : lastKey >= 0 ? (double) lastKey : (double) key;
        Voice* v = nullptr;

        // A key already sounding is struck again on its own voice, from the level it's at. With
        // one voice, that's any key: it moves to the new note.
        for (auto& s : slots)
            if (s.active && ! s.dying && (s.key == key || voiceLimit() == 1) && (v == nullptr || s.started > v->started))
                v = &s;

        if (v == nullptr)
        {
            trimTo (voiceLimit() - 1);
            v = &freeSlot();
            begin (*v);
        }

        v->velocity = velocity;

        if (v->fresh)
            v->velocityNow = velocity;

        v->held = true;
        v->pedalled = false;
        v->started = ++clock;
        v->amp.start();
        v->bright.start();
        newest = v;
        glideTo (*v, key, from);

        if (v->fresh && left > 0)
            control (*v, left);
    }

    void begin (Voice& v)
    {
        v.active = v.fresh = true;
        v.dying = false;
        v.fade = 1.0f;
        v.amp = v.bright = {};
        v.moved = v.packed = 0;

        // The first of a unison starts at the wave's beginning, so every note's attack is the
        // same; the others are spread around the cycle, never quite alike, so they don't peak together.
        for (int u = 0; u < maxUnison; ++u)
            for (int o = 0; o < oscillators; ++o)
            {
                const auto start = u == 0 ? 0.0f : (float) u * 0.618034f + (o == 0 ? 0.0f : 0.31f) + random.nextFloat() * 0.2f;

                for (size_t i = 0; i < (size_t) maxPartials; ++i)
                {
                    const auto p = shapes[o].phase[i] + start * shapes[o].ratio[i];
                    v.phase[u][o][i] = (std::uint32_t) (std::int64_t) ((double) (p - std::floor (p)) * 4294967296.0);
                    v.move[u][o][i] = 0;
                }
            }
    }

    void noteOff (int key)
    {
        heldSince[(size_t) key] = 0;

        for (auto& v : slots)
        {
            if (! v.active || v.dying || ! v.held || v.key != key)
                continue;

            // One voice, and another key still down: back to the last of those, without a new attack.
            if (voiceLimit() == 1)
                if (const auto last = std::max_element (heldSince.begin(), heldSince.end()); *last > 0)
                {
                    glideTo (v, (int) (last - heldSince.begin()), v.pitch);
                    return;
                }

            if (pedal)
                v.held = false, v.pedalled = true;
            else
                letGo (v);
        }
    }

    //==============================================================================
    // What all the voices share, once a step. at once: nothing is sounding, so nothing need be smooth.
    void globals (bool atOnce)
    {
        const auto& s = settings;

        for (int o = 0; o < oscillators; ++o)
        {
            const auto& now = s.osc[o];
            auto& was = shapedFrom[o];

            if (atOnce || was.wave != now.wave || changed (was.partials, now.partials) || changed (was.tilt, now.tilt)
                || changed (was.oddEven, now.oddEven) || changed (was.stretch, now.stretch))
            {
                targets[o].set (now);
                was = now;
                settled[o] = false;
            }

            if (atOnce)
                shapes[o] = targets[o];
            else if (! settled[o])
                settled[o] = shapes[o].approach (targets[o], smoothing);

            oscLevel[o] += (now.level - oscLevel[o]) * (atOnce ? 1.0f : smoothing);

            if (oscLevel[o] < 1.0e-6f)
                oscLevel[o] = 0.0f;

            oscTune[o] = std::exp2 ((double) now.coarse / 12.0 + (double) now.fine / 1200.0);
        }

        brightness += (s.brightness * 0.01f - brightness) * (atOnce ? 1.0f : smoothing);
        velocityAmount += (s.velocity * 0.01f - velocityAmount) * (atOnce ? 1.0f : smoothing);
        ampRates.set (s.amp, rate);
        brightRates.set (s.bright, rate / step);

        // One LFO for every note. The mod wheel adds up to 30% to its depth.
        const auto depth = juce::jmin (1.0f, s.lfoDepth * 0.01f + wheel * 0.3f);
        const auto turn = (float) std::sin (juce::MathConstants<double>::twoPi * lfoPhase);
        lfoDepthNow += (depth - lfoDepthNow) * (atOnce ? 1.0f : smoothing);
        lfoPitch = s.lfoTo == toPitch ? turn * lfoDepthNow * 2.0f : 0.0f;           // semitones either way
        lfoBright = s.lfoTo == toBrightness ? turn * lfoDepthNow * 0.5f : 0.0f;     // half the knob either way
        const auto tremolo = s.lfoTo == toLevel ? 1.0f - lfoDepthNow * (0.5f + 0.5f * turn) : 1.0f; // down only
        lfoLevel += (tremolo - lfoLevel) * (atOnce ? 1.0f : juce::jmin (1.0f, smoothing * 4.0f));
        bendNow += (bend - bendNow) * (atOnce ? 1.0f : juce::jmin (1.0f, smoothing * 2.0f));

        // Unison voices sit evenly from detune below to detune above, and across the width, so
        // that neither side is higher than the other.
        const int count = juce::jlimit (1, maxUnison, s.unison);
        constexpr float across[4][4] { { 0.0f, 0.0f, 0.0f, 0.0f }, { -1.0f, 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 1.0f, 0.0f }, { -1.0f, 0.3333333f, -0.3333333f, 1.0f } };

        for (int u = 0; u < maxUnison; ++u)
        {
            const auto off = u < count && count > 1 ? 2.0 * u / (count - 1) - 1.0 : 0.0;

            if (u < count)
                tune[u] = std::exp2 (off * (double) s.detune / 1200.0);

            const auto angle = (across[count - 1][u] * s.spread * 0.01f + 1.0f) * juce::MathConstants<float>::pi * 0.25f;
            const auto g = u < count ? juce::MathConstants<float>::sqrt2 / std::sqrt ((float) count) : 0.0f;
            const float want[2] { g * std::cos (angle), g * std::sin (angle) };

            for (int c = 0; c < 2; ++c)
            {
                auto& p = pan[u][c];
                p.now = atOnce ? want[c] : p.next;
                p.next = atOnce || std::abs (p.next - want[c]) < 1.0e-5f ? want[c] : p.next + (want[c] - p.next) * smoothing;
            }

            inUse[u] = pan[u][0].now + pan[u][1].now + pan[u][0].next + pan[u][1].next > 1.0e-5f;
        }
    }

    static bool changed (float a, float b) { return ! juce::exactlyEqual (a, b); }

    // A voice's next few samples: how loud each partial will be by then, and how fast it turns.
    void control (Voice& v, int samples)
    {
        for (int o = 0; o < oscillators; ++o)
            for (int u = 0; u < maxUnison; ++u)
            {
                const auto by = (std::uint32_t) v.moved;
                auto* phase = v.phase[u][o];
                const auto* move = v.move[u][o];

                for (int i = 0; i < v.tops[o]; ++i)
                    phase[i] += move[i] * by;
            }

        v.moved = samples;

        if (samples == step) // else the first part of a step, which starts where it is
            v.bright.next (brightRates);

        v.velocityNow += (v.velocity - v.velocityNow) * juce::jmin (1.0f, smoothing * 2.0f);

        const auto before = v.pitch;
        v.pitch += v.glide * samples;

        if (v.glide > 0.0 ? v.pitch >= v.target : v.pitch <= v.target)
            v.pitch = v.target, v.glide = 0.0;
        else if (juce::exactlyEqual (v.glide, 0.0))
            v.pitch = v.target;

        const auto middle = (before + v.pitch) * 0.5 + (double) bendNow + (double) lfoPitch;
        const auto hz = 440.0 * std::exp2 ((middle - 69.0) / 12.0);
        const auto bright = juce::jlimit (0.0f, 1.0f, brightness + settings.brightEnv * 0.01f * (float) v.bright.level + lfoBright);
        const auto loud = (1.0f - velocityAmount + velocityAmount * v.velocityNow * v.velocityNow) * lfoLevel;

        alignas (32) Partials level[oscillators], frequency[oscillators];
        int packed = 0;

        for (int o = 0; o < oscillators; ++o)
        {
            const auto was = v.tops[o];
            v.tops[o] = oscLevel[o] > 0.0f ? shapes[o].top : 0;
            const auto top = juce::jmax (was, v.tops[o]);
            level[o].fill (0.0f);

            if (v.tops[o] > 0)
                levelsAt (shapes[o], (float) (hz * oscTune[o]), bright, topHz, level[o], frequency[o]);

            for (int i = v.tops[o]; i < top; ++i)
                frequency[o][(size_t) i] = juce::jmin (topHz, shapes[o].ratio[(size_t) i] * (float) (hz * oscTune[o]));

            v.tops[o] = top;
            const auto scale = loud * oscLevel[o];
            const auto perSample = 1.0f / (float) samples;

            for (int i = 0; i < top; ++i)
            {
                auto to = level[o][(size_t) i] * scale;
                to = to < silent ? 0.0f : to;
                const auto from = v.fresh || i >= was ? (v.fresh ? to : 0.0f) : v.level[o][i];
                v.level[o][i] = to;

                if (from + to > 0.0f)
                {
                    v.gain[packed] = from;
                    v.slope[packed] = (to - from) * perSample;
                    v.place[packed++] = (std::uint8_t) (o * maxPartials + i);
                }
            }

            // Once faded, those above the shape's top needn't be followed.
            v.tops[o] = oscLevel[o] > 0.0f ? shapes[o].top : 0;
            followed[o] = top;
        }

        v.packed = (packed + 15) / 16 * 16; // whole registers; the rest are silent

        for (int i = packed; i < v.packed; ++i)
            v.gain[i] = v.slope[i] = 0.0f, v.place[i] = 0;

        const auto perCycle = 4294967296.0 / rate;

        for (int u = 0; u < maxUnison; ++u)
        {
            if (! inUse[u])
                continue;

            for (int o = 0; o < oscillators; ++o)
            {
                const auto by = (float) (perCycle * tune[u]);
                auto* move = v.move[u][o];
                const auto* f = frequency[o].data();

                for (int i = 0; i < followed[o]; ++i)
                    move[i] = (std::uint32_t) (std::int32_t) juce::jmin (f[i] * by, 2147483000.0f);
            }

            alignas (32) std::int32_t phase[most], move[most];

            for (int i = 0; i < v.packed; ++i)
            {
                phase[i] = (std::int32_t) (&v.phase[u][0][0])[v.place[i]];
                move[i] = (std::int32_t) (&v.move[u][0][0])[v.place[i]];
            }

            sinCos (phase, v.y[u], v.x[u], v.packed);
            sinCos (move, v.turnY[u], v.turnX[u], v.packed);
        }

        v.fresh = false;

        if (&v == newest && --untilPicture <= 0)
        {
            untilPicture = juce::jmax (1, (int) (rate * 0.012) / step);

            for (size_t i = 0; i < (size_t) most; ++i)
            {
                const auto o = i / maxPartials, k = i % maxPartials;
                const bool there = (int) k < v.tops[o];
                picture.level[i].store (there ? level[o][k] * oscLevel[o] * lfoLevel * (float) v.amp.level : 0.0f, std::memory_order_relaxed);
                picture.ratio[i].store (shapes[o].ratio[k] * (float) oscTune[o], std::memory_order_relaxed);
            }
        }
    }

    //==============================================================================
    void render (float* l, float* r, int count)
    {
        while (count > 0)
        {
            if (idle)
            {
                turnLfo (count);
                return;
            }

            if (left == 0)
            {
                trimTo (voiceLimit());
                globals (false);

                for (auto& v : slots)
                    if (v.active)
                        control (v, step);

                left = step;
            }

            const int n = juce::jmin (count, left);
            bool any = false;

            for (auto& v : slots)
                if (v.active)
                {
                    play (v, l, r, n);
                    any = any || v.active;
                }

            turnLfo (n);
            idle = ! any;
            left -= n;
            l += n;
            r += n;
            count -= n;
        }
    }

    void turnLfo (int samples)
    {
        lfoPhase += (double) settings.lfoRate * samples / rate;
        lfoPhase -= std::floor (lfoPhase);
    }

    void play (Voice& v, float* l, float* r, int count)
    {
        float shape[64];
        int last = count;

        for (int i = 0; i < count; ++i)
        {
            if (v.dying && (v.fade -= fadeStep) <= 0.0f)
                v.fade = 0.0f, v.amp.stage = Envelope::off;

            shape[i] = (float) v.amp.next (ampRates) * v.fade;

            // Done: let go, stolen, or decayed to nothing with the key still down.
            if (v.amp.stage == Envelope::off || (v.amp.stage == Envelope::sustain && v.amp.level + ampRates.hold < 1.0e-6))
            {
                v.active = false;
                last = i;
                break;
            }
        }

        for (int u = 0; u < maxUnison; ++u)
        {
            if (! inUse[u])
                continue;

            float mono[64];
            sines (v, u, mono, last);
            const auto done = (float) (step - left), per = 1.0f / (float) step;

            for (int c = 0; c < 2; ++c)
            {
                auto* out = c == 0 ? l : r;
                const auto slope = (pan[u][c].next - pan[u][c].now) * per, from = pan[u][c].now + slope * done;

                for (int i = 0; i < last; ++i)
                    out[i] += mono[i] * shape[i] * (from + slope * (float) i);
            }
        }

        for (int i = 0; i < v.packed; ++i)
            v.gain[i] += v.slope[i] * (float) count;
    }

    // The packed sines of one unison voice, summed. Two registers of partials at a time: each
    // point turns by its angle every sample.
    static void sines (Voice& v, int u, float* out, int count)
    {
        constexpr int wide = (int) Lanes::SIMDNumElements;
        alignas (32) float sums[64 * wide];
        juce::FloatVectorOperations::clear (sums, count * wide);

        for (int at = 0; at < v.packed; at += 2 * wide)
        {
            const auto load = [at] (const float* p, int k) { return Lanes::fromRawArray (p + at + k); };
            auto x1 = load (v.x[u], 0), x2 = load (v.x[u], wide), y1 = load (v.y[u], 0), y2 = load (v.y[u], wide);
            const auto tx1 = load (v.turnX[u], 0), tx2 = load (v.turnX[u], wide), ty1 = load (v.turnY[u], 0), ty2 = load (v.turnY[u], wide);
            auto g1 = load (v.gain, 0), g2 = load (v.gain, wide);
            const auto s1 = load (v.slope, 0), s2 = load (v.slope, wide);

            for (int i = 0; i < count; ++i)
            {
                auto* sum = sums + i * wide;
                (Lanes::fromRawArray (sum) + y1 * g1 + y2 * g2).copyToRawArray (sum);
                g1 += s1;
                g2 += s2;
                const auto nx1 = x1 * tx1 - y1 * ty1, nx2 = x2 * tx2 - y2 * ty2;
                y1 = y1 * tx1 + x1 * ty1;
                y2 = y2 * tx2 + x2 * ty2;
                x1 = nx1;
                x2 = nx2;
            }

            x1.copyToRawArray (v.x[u] + at);
            x2.copyToRawArray (v.x[u] + at + wide);
            y1.copyToRawArray (v.y[u] + at);
            y2.copyToRawArray (v.y[u] + at + wide);
        }

        for (int i = 0; i < count; ++i)
        {
            float sum = 0.0f;

            for (int k = 0; k < wide; ++k)
                sum += sums[i * wide + k];

            out[i] = sum;
        }
    }

    //==============================================================================
    struct Ramp
    {
        float now = 0.0f, next = 0.0f;
    };

    Settings settings;
    double rate = 48000.0;
    float topHz = 22000.0f, smoothing = 0.1f, fadeStep = 0.01f, outputSmoothing = 0.004f;
    int step = 32, left = 0; // samples between controls, and to the next

    std::array<Voice, slotCount> slots;
    Voice* newest = nullptr;
    std::array<std::uint64_t, 128> heldSince {}; // by key; 0: up
    std::uint64_t clock = 0;
    int lastKey = -1, untilPicture = 0;
    bool idle = true, pedal = false;
    juce::Random random { 7 };

    Settings::Osc shapedFrom[oscillators];
    Shape shapes[oscillators], targets[oscillators];
    bool settled[oscillators] {};
    float oscLevel[oscillators] {};
    double oscTune[oscillators] { 1.0, 1.0 }, tune[maxUnison] { 1.0, 1.0, 1.0, 1.0 };
    Ramp pan[maxUnison][2];
    bool inUse[maxUnison] {};
    int followed[oscillators] {};
    Envelope::Rates ampRates, brightRates;
    double lfoPhase = 0.0;
    float brightness = 1.0f, velocityAmount = 0.0f, bend = 0.0f, bendNow = 0.0f, wheel = 0.0f, outputNow = -1.0f;
    float lfoDepthNow = 0.0f, lfoPitch = 0.0f, lfoBright = 0.0f, lfoLevel = 1.0f;
};
} // namespace taw::stock::additive
