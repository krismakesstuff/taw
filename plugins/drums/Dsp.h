#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

// The sound of taw Drums, without the plugin around it: a drum machine's kit, every sound made from
// oscillators, noise and filters as it plays. No samples.
//
// Most drums come in two models. The first follows the analog machines of 1980: ringing resonators
// (here, sines that die away) and, for anything metal, six square waves at unrelated pitches. The
// second follows the harder ones of 1983: driven sines that fall further in pitch, and more noise. Their
// hats and cymbals were recordings; here they're made too, from square waves multiplied together.
//
// It's in their manner, not a model of their circuits: the pitches and times are close to what's commonly
// given for them, then set by measuring. It hasn't been compared with the machines themselves.
//
// A hit takes its settings as it starts and keeps them, so turning a knob never clicks: only levels,
// width, drive and output move while something sounds. Times are how long a sound takes to fall 60 dB.
namespace taw::drum
{
enum Drum { kick, snare, rim, clap, closedHat, openHat, lowTom, midTom, highTom, crash, ride, cowbell, lowConga, midConga, highConga, clave, maracas, drums };

struct Named
{
    const char* name;
    int note; // the one to show; drumOf has the others
};

inline constexpr std::array<Named, (size_t) drums> names { {
    { "Kick", 36 }, { "Snare", 38 }, { "Rim", 37 }, { "Clap", 39 }, { "Closed Hat", 42 }, { "Open Hat", 46 },
    { "Low Tom", 41 }, { "Mid Tom", 45 }, { "High Tom", 48 }, { "Crash", 49 }, { "Ride", 51 }, { "Cowbell", 56 },
    { "Low Conga", 64 }, { "Mid Conga", 63 }, { "High Conga", 62 }, { "Clave", 75 }, { "Maracas", 70 } } };

// General MIDI's drum map, for the ones there are. -1: nothing on that key.
inline int drumOf (int note)
{
    switch (note)
    {
        case 35: case 36: return kick;
        case 37: return rim;
        case 38: case 40: return snare;
        case 39: return clap;
        case 42: case 44: return closedHat;
        case 46: return openHat;
        case 41: case 43: return lowTom;
        case 45: case 47: return midTom;
        case 48: case 50: return highTom;
        case 49: case 52: case 55: case 57: return crash;
        case 51: case 53: case 59: return ride;
        case 56: return cowbell;
        case 62: return highConga;
        case 63: return midConga;
        case 64: return lowConga;
        case 70: return maracas;
        case 75: return clave;
        default: return -1;
    }
}

// Amounts are 0 to 1, tunes in semitones (the kick's in Hz), times in ms, levels as gains.
struct Settings
{
    struct { bool second = false; float hz = 50.0f, sweep = 0.5f, decay = 900.0f, click = 0.4f, drive = 0.1f; } kick;
    struct { bool second = false; float tune = 0.0f, tone = 0.5f, snappy = 0.5f, decay = 300.0f; } snare;
    struct { bool second = false; float tune = 0.0f; } rim;
    struct { bool second = false; float tone = 0.5f, spread = 10.0f, decay = 350.0f; } clap;
    struct { bool second = false; float tune = 0.0f, tone = 0.5f, closed = 90.0f, open = 700.0f; } hat;
    struct { bool second = false; float tune = 0.0f, tone = 0.3f, decay = 500.0f; } tom;
    struct { bool second = false; float tune = 0.0f, crash = 2500.0f, ride = 1500.0f; } cymbal;
    struct { float tune = 0.0f, decay = 350.0f; } conga;
    float cowbellTune = 0.0f;
    std::array<float, (size_t) drums> level {};
    float velocity = 0.7f, width = 0.3f, drive = 0.0f, output = 1.0f;
};

class Random // xorshift: a few instructions, and the same every time
{
public:
    explicit Random (std::uint32_t seed = 1) : state (seed * 2654435761u | 1u) {}

    float next() // -1 to 1
    {
        state ^= state << 13, state ^= state >> 17, state ^= state << 5;
        return (float) (state >> 8) * (2.0f / 16777216.0f) - 1.0f;
    }

private:
    std::uint32_t state;
};

// Something that falls by the same share every sample.
struct Fall
{
    float value = 0.0f, by = 0.0f;

    void start (float from, float ms, double rate) { value = from, by = (float) std::exp (-6.907755 / juce::jmax (1.0, (double) ms * 0.001 * rate)); }
    float next() { const auto v = value; value *= by; return v; }
};

// A state variable filter, two poles (A. Simper's trapezoidal one).
struct Filter
{
    float g = 0.0f, k = 1.0f, a = 0.0f, one = 0.0f, two = 0.0f;
    float low = 0.0f, band = 0.0f, high = 0.0f; // band: 0 dB at its middle

    void set (float hz, float q, double rate)
    {
        g = (float) std::tan (juce::MathConstants<double>::pi * juce::jlimit (10.0, rate * 0.45, (double) hz) / rate);
        k = 1.0f / q;
        a = 1.0f / (1.0f + g * (g + k));
    }

    void push (float x)
    {
        const float v3 = x - two, v1 = a * (one + g * v3), v2 = two + g * v1;
        one = 2.0f * v1 - one, two = 2.0f * v2 - two;
        low = v2, band = k * v1, high = x - k * v1 - v2;
    }
};

struct Sine
{
    double phase = 0.0; // in turns

    float next (double step)
    {
        const auto y = (float) std::sin (juce::MathConstants<double>::twoPi * phase);
        phase += step;
        phase -= std::floor (phase);
        return y;
    }
};

struct Square // its edges rounded over two samples (polyBLEP), or the metal would alias into tones
{
    double phase = 0.0, step = 0.0;

    float next()
    {
        const auto edge = [this] (double p)
        {
            if (p < step)
                return p /= step, p + p - p * p - 1.0;
            if (p > 1.0 - step)
                return p = (p - 1.0) / step, p * p + p + p + 1.0;

            return 0.0;
        };

        const auto half = phase < 0.5 ? phase + 0.5 : phase - 0.5;
        const auto y = (phase < 0.5 ? 1.0 : -1.0) + edge (phase) - edge (half);
        phase += step;
        phase -= std::floor (phase);
        return (float) y;
    }
};

inline float semitones (float st) { return std::exp2 (st / 12.0f); }

// One hit of one drum.
class Hit
{
public:
    bool on = false;
    int drum = 0;

    void start (int which, int note, float velocity, const Settings& s, double sampleRate, std::uint32_t seed)
    {
        *this = Hit();
        on = true;
        drum = which;
        rate = sampleRate;
        random = Random (seed);
        const float v = juce::jlimit (0.0f, 1.0f, velocity);
        gain = 1.0f - s.velocity + s.velocity * std::pow (v, 1.6f);
        hard = 1.0f - 0.5f * s.velocity * (1.0f - v); // softer hits are duller too

        switch (which)
        {
            case kick:      startKick (s); break;
            case snare:     startSnare (s); break;
            case rim:       startRim (s); break;
            case clap:      startClap (s); break;
            case closedHat: startHat (s, note == 44 ? s.hat.closed * 0.6f : s.hat.closed); break;
            case openHat:   startHat (s, s.hat.open); break;
            case lowTom:    startTom (s, s.tom.second ? 84.0f : 90.0f); break;
            case midTom:    startTom (s, s.tom.second ? 121.0f : 131.0f); break;
            case highTom:   startTom (s, s.tom.second ? 169.0f : 184.0f); break;
            case crash:     startCymbal (s, false, false); break;
            case ride:      startCymbal (s, true, note == 53); break;
            case cowbell:   startCowbell (s); break;
            case lowConga:  startConga (s, 185.0f); break;
            case midConga:  startConga (s, 262.0f); break;
            case highConga: startConga (s, 371.0f); break;
            case clave:     amp.start (1.0f, 70.0f, rate); break;
            case maracas:   amp.start (1.0f, 75.0f, rate); filter[0].set (6200.0f, 0.8f, rate); break;
            default:        on = false; break;
        }
    }

    // Another hit takes over, or the hat closes: gone in a few ms.
    void stop (float ms)
    {
        fadeStep = juce::jmax (fadeStep, (float) (1.0 / juce::jmax (1.0, (double) ms * 0.001 * rate)));
    }

    bool stopping() const { return fadeStep > 0.0f; }

    float next()
    {
        float y = sound() * gain;
        ++age;

        if (fadeStep > 0.0f)
        {
            y *= fade;
            fade -= fadeStep;
            on = on && fade > 0.0f;
        }

        // Down 100 dB, everything that's still to come included.
        if (age > quietUntil && amp.value < 1.0e-5f && other.value < 1.0e-5f && burst.value < 1.0e-5f)
            on = false;

        return y;
    }

private:
    int samples (float ms) const { return (int) ((double) ms * 0.001 * rate); }
    double step (float hz) const { return juce::jmin (0.45, (double) hz / rate); }

    float sound()
    {
        switch (drum)
        {
            case kick:      return second ? kick2() : kick1();
            case snare:     return snares();
            case rim:       return rims();
            case clap:      return claps();
            case closedHat:
            case openHat:   return hats();
            case lowTom:
            case midTom:
            case highTom:   return toms();
            case crash:
            case ride:      return cymbals();
            case cowbell:   return cowbells();
            case lowConga:
            case midConga:
            case highConga: return amp.next() * osc[0].next (step (hz * (1.0f + fallA.next()))) * 0.40f;
            case clave:     return amp.next() * (osc[0].next (step (2500.0f)) + 0.25f * osc[1].next (step (1530.0f))) * 0.32f;
            case maracas:   return shaken();
            default:        return 0.0f;
        }
    }

    // Kick ----------------------------------------------------------------------------------------
    void startKick (const Settings& s)
    {
        const auto& k = s.kick;
        second = k.second;
        hz = k.hz;
        click = k.click * hard;
        drive = k.drive;
        push = 1.0f + 9.0f * drive * drive;
        hold = second ? samples (22.0f) : 0;
        quietUntil = hold;
        amp.start (1.0f, k.decay, rate);

        // At 50% the sweep is the machine's own.
        const float depth = k.sweep * 2.0f;

        if (second)
        {
            fallA.start (3.4f * depth, 75.0f, rate);
            fallB.start (0.55f * depth, 260.0f, rate);
            burst.start (click, 14.0f, rate);
            filter[0].set (3800.0f, 0.7f, rate);
        }
        else
        {
            fallA.start (1.5f * depth, 28.0f, rate); // the resonator's first few ms, an octave and more up
            fallB.start (0.10f * depth, 420.0f, rate); // then the sigh
            burst.start (click, 9.0f, rate);
            filter[0].set (1500.0f, 0.6f, rate);
        }
    }

    float driven (float x) const { return std::tanh (x * push) / std::tanh (push) * (1.0f - 0.25f * drive); }

    float kick1()
    {
        const float body = osc[0].next (step (hz * (1.0f + fallA.next() + fallB.next()))) * amp.next();
        filter[0].push (burst.next());
        return driven (body + filter[0].low * 0.55f) * 0.60f;
    }

    float kick2()
    {
        // A sine, squared off a little, held for a moment and then let go.
        const float turn = osc[0].next (step (hz * (1.0f + fallA.next() + fallB.next())));
        const float level = age < hold ? 1.0f : amp.next();
        const float b = burst.next();
        filter[0].push (b * (0.55f + 0.65f * random.next()));
        return driven (std::tanh (1.5f * turn) * 1.105f * level + filter[0].low * 0.9f) * 0.58f;
    }

    // Snare ---------------------------------------------------------------------------------------
    void startSnare (const Settings& s)
    {
        const auto& n = s.snare;
        second = n.second;
        const float t = semitones (n.tune);
        hz = (second ? 186.0f : 178.0f) * t;
        hz2 = (second ? 283.0f : 331.0f) * t;
        tone = n.tone;
        noiseLevel = n.snappy * (second ? 1.75f : 1.65f);
        bodyLevel = 1.0f - 0.4f * n.snappy;
        amp.start (1.0f, juce::jmin (n.decay, 1200.0f) * (second ? 0.62f : 0.72f), rate);
        other.start (1.0f, n.decay, rate);
        fallA.start (second ? 1.1f : 0.25f, second ? 45.0f : 20.0f, rate);
        burst.start (second ? 0.5f * hard : 0.25f * hard, 18.0f, rate);
        filter[0].set ((second ? 700.0f : 1100.0f) * semitones ((tone - 0.5f) * 14.0f), 0.7f, rate);
        filter[1].set ((second ? 9500.0f : 7500.0f) * hard * semitones ((tone - 0.5f) * 24.0f), 0.65f, rate);
    }

    float snares()
    {
        const float up = 1.0f + fallA.next(), a = amp.next();
        float shell = osc[0].next (step (hz * up)) * (1.15f - 0.5f * tone) + osc[1].next (step (hz2 * up)) * (0.35f + 0.5f * tone) * a;

        if (second)
            shell = std::tanh (1.6f * shell) * 0.8f;

        filter[0].push (random.next());
        filter[1].push (filter[0].high);
        return (shell * a * bodyLevel * 0.62f + filter[1].low * (other.next() + burst.next()) * noiseLevel) * 0.50f;
    }

    // Rim -----------------------------------------------------------------------------------------
    void startRim (const Settings& s)
    {
        second = s.rim.second;
        hz = semitones (s.rim.tune);
        amp.start (1.0f, second ? 65.0f : 48.0f, rate);
        filter[0].set (second ? 420.0f : 650.0f, 0.7f, rate);
    }

    float rims()
    {
        const float a = amp.next();
        float x = 0.0f;

        if (second)
            x = std::tanh (3.2f * a * (0.7f * osc[0].next (step (221.0f * hz)) + 0.8f * osc[1].next (step (502.0f * hz)) + 0.7f * osc[2].next (step (1006.0f * hz))));
        else
            x = std::tanh (1.8f * a * (0.45f * osc[0].next (step (456.0f * hz)) + osc[1].next (step (1669.0f * hz))));

        filter[0].push (x);
        return filter[0].high * (second ? 0.33f : 0.42f);
    }

    // Clap ----------------------------------------------------------------------------------------
    void startClap (const Settings& s)
    {
        second = s.clap.second;
        gapBetween = juce::jmax (1, samples (s.clap.spread));
        quietUntil = gapBetween * 3;
        tailMs = s.clap.decay;
        burst.start (1.0f, juce::jmax (20.0f, s.clap.spread * 4.5f), rate);
        const float middle = (second ? 1250.0f : 1010.0f) * semitones ((s.clap.tone - 0.5f) * 24.0f);
        filter[0].set (middle, second ? 1.1f : 1.6f, rate);
        filter[1].set (middle * 0.5f, 0.7f, rate);
    }

    float claps()
    {
        // Three hands, then the room.
        if (age > 0 && age < quietUntil && age % gapBetween == 0)
            burst.value = 1.0f;

        if (age == quietUntil)
            burst.value = 0.0f, other.start (0.75f, tailMs, rate);

        const float n = random.next();
        filter[0].push (n);
        filter[1].push (filter[0].band + (second ? 0.18f * n : 0.05f * n));
        return filter[1].high * (burst.next() + other.next()) * (second ? 0.85f : 1.05f);
    }

    // Metal: six squares, together (the first model) or multiplied in pairs, which fills in between
    // them until it's nearly noise (the second).
    void startMetal (float by)
    {
        static constexpr float own[] { 205.3f, 304.4f, 369.6f, 522.7f, 540.0f, 800.0f }, dense[] { 317.0f, 465.0f, 611.0f, 1047.0f, 1361.0f, 1789.0f };

        for (size_t i = 0; i < square.size(); ++i)
        {
            square[i].step = step ((second ? dense[i] : own[i]) * by);
            square[i].phase = 0.5 + 0.5 * (double) random.next();
        }
    }

    float metal()
    {
        std::array<float, 6> q;

        for (size_t i = 0; i < q.size(); ++i)
            q[i] = square[i].next();

        return second ? (q[0] * q[3] + q[1] * q[4] + q[2] * q[5]) * 0.33f : (q[0] + q[1] + q[2] + q[3] + q[4] + q[5]) * 0.167f;
    }

    void startHat (const Settings& s, float decay)
    {
        second = s.hat.second;
        startMetal (semitones (s.hat.tune));
        const float bright = semitones ((s.hat.tone - 0.5f) * 20.0f);
        filter[0].set ((second ? 9400.0f : 8300.0f) * bright, 0.9f, rate);
        filter[1].set ((second ? 6900.0f : 6600.0f) * bright, 0.8f, rate);
        filter[2].set (15000.0f * hard, 0.6f, rate);
        amp.start (1.0f, decay, rate);
        burst.start (second ? 0.7f : 0.25f, 14.0f, rate);
    }

    float hats()
    {
        filter[0].push (second ? metal() * 0.75f + random.next() * 0.55f : metal());
        filter[1].push (filter[0].band + filter[0].high * 0.6f);
        filter[2].push (filter[1].high);
        return filter[2].low * (amp.next() + burst.next()) * begin (0.4f) * (second ? 0.40f : 1.35f);
    }

    void startCymbal (const Settings& s, bool isRide, bool isBell)
    {
        second = s.cymbal.second;
        riding = isRide;
        const float by = semitones (s.cymbal.tune), decay = isRide ? s.cymbal.ride : s.cymbal.crash;
        startMetal (by * (isRide ? 1.26f : 1.0f));
        hz = 3170.0f * by;
        bell = (isRide ? 0.16f : 0.0f) + (isBell ? 0.40f : 0.0f);
        filter[0].set ((isRide ? 4600.0f : 3440.0f) * by, isRide ? 1.6f : 1.1f, rate);
        filter[1].set (7100.0f * by, 1.0f, rate);
        filter[2].set (isRide ? 3600.0f : 2300.0f, 0.7f, rate);
        filter[3].set (14000.0f * hard, 0.6f, rate);
        amp.start (1.0f, decay, rate);           // the low band rings longest
        other.start (1.0f, decay * 0.45f, rate); // the high one is the splash
        burst.start (isRide ? 0.5f : 0.35f, 40.0f, rate);
    }

    float cymbals()
    {
        const float x = second ? metal() * 0.8f + random.next() * (riding ? 0.22f : 0.6f) : metal() + random.next() * 0.04f;
        filter[0].push (x);
        filter[1].push (x);
        const float a = amp.next(), o = other.next(), b = burst.next();
        float y = filter[0].band * a * 0.8f + (filter[1].band + filter[1].high * 0.5f) * (o + b);

        if (bell > 0.0f)
            y += bell * a * (osc[0].next (step (hz)) + 0.6f * osc[1].next (step (hz * 1.483f)) + 0.4f * osc[2].next (step (hz * 0.662f)));

        filter[2].push (y);
        filter[3].push (filter[2].high);
        return filter[3].low * begin (0.5f) * (second ? (riding ? 0.40f : 0.42f) : 0.75f);
    }

    // Toms and percussion -------------------------------------------------------------------------
    void startTom (const Settings& s, float at)
    {
        second = s.tom.second;
        hz = at * semitones (s.tom.tune);
        tone = s.tom.tone;
        amp.start (1.0f, s.tom.decay, rate);
        other.start (1.0f, juce::jmin (s.tom.decay, 1000.0f) * 0.4f, rate);
        fallA.start (second ? 0.95f : 0.28f, second ? 90.0f : 110.0f, rate);
        filter[0].set (second ? 2400.0f : 1100.0f, 0.7f, rate);
    }

    float toms()
    {
        const float up = 1.0f + fallA.next(), a = amp.next(), o = other.next();
        float body = osc[0].next (step (hz * up));

        if (second)
            body = std::tanh (1.4f * body) * 1.13f + tone * o * (0.55f * osc[1].next (step (hz * 1.5f * up)) + 0.35f * osc[2].next (step (hz * 2.77f * up)));

        filter[0].push (random.next());
        return (body * a + filter[0].low * o * tone * (second ? 0.9f : 0.7f)) * 0.42f;
    }

    void startConga (const Settings& s, float at)
    {
        hz = at * semitones (s.conga.tune);
        amp.start (1.0f, s.conga.decay, rate);
        fallA.start (0.12f, 45.0f, rate);
    }

    void startCowbell (const Settings& s)
    {
        const float by = semitones (s.cowbellTune);
        square[0].step = step (540.0f * by);
        square[1].step = step (800.0f * by);
        amp.start (0.45f, 550.0f, rate);
        burst.start (0.55f, 60.0f, rate);
        filter[0].set (1400.0f * by, 0.9f, rate);
        filter[1].set (450.0f * by, 0.7f, rate);
    }

    float cowbells()
    {
        filter[0].push (square[0].next() + square[1].next());
        filter[1].push (filter[0].band);
        return filter[1].high * (amp.next() + burst.next()) * begin (0.3f) * 0.32f;
    }

    float shaken()
    {
        // The beads take a moment to land.
        const int rise = samples (14.0f);
        const float swell = age < rise ? (float) age / (float) rise : 1.0f;
        filter[0].push (random.next());
        return filter[0].high * amp.next() * swell * swell * 0.70f;
    }

    float begin (float ms) const // for what doesn't start at nothing
    {
        const auto over = juce::jmax (1.0f, (float) ((double) ms * 0.001 * rate));
        return juce::jmin (1.0f, ((float) age + 1.0f) / over);
    }

    double rate = 48000.0;
    Random random;
    int age = 0, quietUntil = 0, hold = 0, gapBetween = 1;
    bool second = false, riding = false;
    float gain = 1.0f, hard = 1.0f, fade = 1.0f, fadeStep = 0.0f;
    float hz = 0.0f, hz2 = 0.0f, tone = 0.0f, click = 0.0f, drive = 0.0f, push = 1.0f, noiseLevel = 0.0f, bodyLevel = 0.0f, bell = 0.0f, tailMs = 0.0f;
    Fall amp, other, burst, fallA, fallB; // the first three are heard: a hit's over when they are
    std::array<Sine, 3> osc;
    std::array<Square, 6> square;
    std::array<Filter, 4> filter;
};

// What the window shows, and what it asks for. Written and read without locks.
struct Pads
{
    std::array<std::atomic<std::uint32_t>, (size_t) drums> hits {}; // how many so far
    std::atomic<std::uint32_t> asked { 0 };                         // a bit a drum: play it
};

class Engine
{
public:
    void prepare (double sampleRate)
    {
        rate = sampleRate;
        smoothing = (float) (1.0 - std::exp (-1.0 / (0.005 * rate)));
        reset();
    }

    void reset()
    {
        for (auto& d : hits)
            for (auto& h : d)
                h.on = false;

        settled = false;
    }

    void process (float* left, float* right, int length, const juce::MidiBuffer& midi, const Settings& settings)
    {
        set = settings;

        if (! settled)
        {
            settled = true;
            levels = set.level;
            width = set.width, drive = set.drive, output = set.output;
        }

        for (auto asked = pads.asked.exchange (0, std::memory_order_relaxed), d = 0u; d < (unsigned) drums; ++d)
            if ((asked >> d) & 1u)
                hit ((int) d, names[d].note, 0.8f);

        int at = 0;

        for (const auto event : midi)
        {
            const int until = juce::jlimit (at, length, event.samplePosition);
            render (left + at, right + at, until - at);
            at = until;
            handle (event.data, event.numBytes);
        }

        render (left + at, right + at, length - at);
    }

    int sounding() const
    {
        int n = 0;

        for (const auto& d : hits)
            n += (int) std::count_if (d.begin(), d.end(), [] (const Hit& h) { return h.on; });

        return n;
    }

    Pads pads;

private:
    void handle (const juce::uint8* data, int size)
    {
        if (size < 3)
            return;

        const int kind = data[0] & 0xf0;

        // Every drum plays out whatever the note's length: note offs are let by.
        if (kind == 0x90 && data[2] > 0)
        {
            if (const int d = drumOf (data[1]); d >= 0)
                hit (d, data[1], (float) data[2] / 127.0f);
        }
        else if (kind == 0xb0 && data[1] == 120) // all sound off
        {
            for (auto& d : hits)
                for (auto& h : d)
                    h.stop (5.0f);
        }
    }

    void hit (int d, int note, float velocity)
    {
        auto& own = hits[(size_t) d];

        // One of each drum at a time, as on the machines: the last one bows out under the new.
        for (auto& h : own)
            if (h.on)
                h.stop (d == crash || d == ride ? 30.0f : 4.0f);

        if (d == closedHat)
            for (auto& h : hits[openHat])
                h.stop (8.0f);

        if (d == openHat)
            for (auto& h : hits[closedHat])
                h.stop (4.0f);

        auto* next = std::find_if (own.begin(), own.end(), [] (const Hit& h) { return ! h.on; });

        if (next == own.end())
            next = own.begin() + (int) (turn % own.size()); // a roll faster than the fades

        next->start (d, note, velocity, set, rate, ++turn);
        pads.hits[(size_t) d].fetch_add (1, std::memory_order_relaxed);
    }

    void render (float* left, float* right, int n)
    {
        // Where each sits with the width all the way up, -1 to 1. The kick, snare and clap don't move.
        static constexpr std::array<float, (size_t) drums> place { 0.0f, 0.0f, -0.35f, 0.0f, 0.5f, 0.5f, 0.7f, 0.1f, -0.6f, -0.7f, 0.75f, 0.45f, -0.5f, -0.7f, -0.85f, 0.6f, -0.75f };

        if (n <= 0)
            return;

        for (int i = 0; i < n; ++i)
        {
            width += (set.width - width) * smoothing;
            drive += (set.drive - drive) * smoothing;
            output += (set.output - output) * smoothing;
            float l = 0.0f, r = 0.0f;

            for (size_t d = 0; d < (size_t) drums; ++d)
            {
                levels[d] += (set.level[d] - levels[d]) * smoothing;
                float y = 0.0f;

                for (auto& h : hits[d])
                    if (h.on)
                        y += h.next();

                if (juce::exactlyEqual (y, 0.0f))
                    continue;

                // Towards a side: down on the other, by up to all of it.
                y *= levels[d];
                const float to = place[d] * width;
                l += y * juce::jmin (1.0f, 1.0f - to);
                r += y * juce::jmin (1.0f, 1.0f + to);
            }

            // At nothing this is a wire; above, a soft clip pushed harder and turned down to match.
            if (drive > 1.0e-4f)
            {
                const float push = 1.0f + 11.0f * drive * drive, blend = juce::jmin (1.0f, drive * 5.0f), back = 1.0f / std::sqrt (push);
                l += (std::tanh (l * push) * back - l) * blend;
                r += (std::tanh (r * push) * back - r) * blend;
            }

            left[i] += l * output * headroom;
            right[i] += r * output * headroom;
        }
    }

    static constexpr float headroom = 0.6f; // so a kick, a snare and a clap at once stay under 0 dB

    double rate = 48000.0;
    float smoothing = 0.01f, width = 0.0f, drive = 0.0f, output = 1.0f;
    bool settled = false;
    Settings set;
    std::array<float, (size_t) drums> levels {};
    std::array<std::array<Hit, 3>, (size_t) drums> hits;
    std::uint32_t turn = 0;
};
} // namespace taw::drum
