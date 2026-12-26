#include "Analysis.h"

#include <cmath>
#include <cstdio>
#include <functional>

// taw --analysistest <dir>: the measurements against sounds whose answers are known.
namespace taw
{
int analysisTest (const juce::File& scratch)
{
    scratch.createDirectory();
    int failures = 0;

    auto check = [&] (bool ok, const juce::String& what)
    {
        std::printf ("%s %s\n", ok ? "ok     " : "FAILED ", what.toRawUTF8());
        failures += ok ? 0 : 1;
    };
    auto within = [&] (double value, double wanted, double slack, const juce::String& what)
    { check (std::abs (value - wanted) <= slack, what + ": " + juce::String (value, 2) + " (wanted " + juce::String (wanted, 2) + ")"); };

    // A file of what sound (seconds, channel) gives, in 32-bit float.
    auto write = [&] (const juce::String& name, double seconds, double rate, int channels, const std::function<double (double, int)>& sound)
    {
        const auto file = scratch.getChildFile (name + ".wav");
        file.deleteFile();
        juce::AudioBuffer<float> b (channels, juce::roundToInt (seconds * rate));

        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < b.getNumSamples(); ++i)
                b.setSample (c, i, (float) sound (i / rate, c));

        std::unique_ptr<juce::OutputStream> out = std::make_unique<juce::FileOutputStream> (file);

        if (auto w = juce::WavAudioFormat().createWriterFor (out, juce::AudioFormatWriterOptions{}.withSampleRate (rate).withNumChannels (channels).withBitsPerSample (32)
                                                                      .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint)))
            w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());

        return file;
    };
    auto sine = [] (double hz, double t) { return std::sin (juce::MathConstants<double>::twoPi * hz * t); };
    auto analyse = [] (const juce::File& f, std::vector<Analysis::Section> sections = {}, const juce::File& picture = {})
    {
        AnalysisJob job (f, "test", std::move (sections), picture);
        job.run();
        return std::pair { job.result(), job.errorMessage() };
    };

    // EBU Tech 3341: a stereo 1 kHz sine at -23 dBFS is -23 LUFS, at any sample rate.
    for (const double rate : { 44100.0, 48000.0, 96000.0 })
    {
        const auto level = std::pow (10.0, -23.0 / 20.0);
        const auto [a, error] = analyse (write ("loud", 5.0, rate, 2, [&] (double t, int) { return level * sine (1000.0, t); }));
        within (a.lufs, -23.0, 0.1, "LUFS at " + juce::String (rate, 0) + " Hz" + error);
        within (a.whole.rmsDb, -26.01, 0.02, "its RMS");
        within (a.whole.peakDb, -23.0, 0.02, "its peak");
        within (a.whole.centroidHz, 1000.0, 5.0, "its brightness");
        within (a.whole.correlation, 1.0, 0.001, "both sides the same");
    }

    // The gate: silence after a sound doesn't make it quieter.
    {
        const auto a = analyse (write ("gated", 20.0, 48000.0, 2, [&] (double t, int) { return t < 5.0 ? 0.1 * sine (1000.0, t) : 0.0; })).first;
        within (a.lufs, -20.0, 0.2, "LUFS leaves silence out");
    }

    // A sine in each band is in that band, at its level, and nowhere else near it.
    const double inside[] { 40.0, 90.0, 180.0, 350.0, 700.0, 1400.0, 2800.0, 5600.0, 11000.0 };

    for (size_t b = 0; b < std::size (inside); ++b)
    {
        const auto a = analyse (write ("band", 2.0, 48000.0, 2, [&] (double t, int) { return 0.5 * sine (inside[b], t); })).first;
        double others = -200.0;

        for (size_t o = 0; o < a.whole.bandsDb.size(); ++o)
            if (o != b)
                others = std::max (others, a.whole.bandsDb[o]);

        within (a.whole.bandsDb[b], -9.03, 0.3, juce::String (inside[b], 0) + " Hz is in " + Analysis::bandNames()[b]);
        check (others < a.whole.bandsDb[b] - 15.0, "...and not in the others (" + juce::String (others, 1) + ")");
    }

    // Sections: each measured on its own. Sides: mono files, one side only, one upside down.
    {
        const auto a = analyse (write ("parts", 6.0, 48000.0, 2, [&] (double t, int) { return t < 3.0 ? 0.5 * sine (100.0, t) : 0.05 * sine (3000.0, t); }),
                                { { "Low", 0.0, 3.0, {} }, { "High", 3.0, 6.0, 12.0 }, { "Past the end", 5.0, 60.0, {} } }).first;
        check (a.parts.size() == 3, "three parts");
        within (a.parts[0].rmsDb, -9.03, 0.05, "the first's level");
        within (a.parts[1].rmsDb, -29.03, 0.05, "the second's");
        within (a.parts[1].bandsDb[6], -29.03, 0.5, "...in its band");
        within (a.parts[2].section.to, 6.0, 0.001, "one past the end stops there");
        const auto json = a.json();
        check (json["parts"][1]["name"].toString() == "High" && std::abs ((double) json["parts"][1]["beat"] - 12.0) < 0.001 && json["bands_hz"].size() == json["parts"][1]["bands_db"].size(), "the JSON has them");
        check (a.table().contains ("High") && a.table().contains ("LUFS"), "so does the table");

        within (analyse (write ("mono", 1.0, 48000.0, 1, [&] (double t, int) { return 0.5 * sine (500.0, t); })).first.whole.rmsDb, -9.03, 0.05, "a mono file is on both sides");
        within (analyse (write ("flip", 1.0, 48000.0, 2, [&] (double t, int c) { return (c == 0 ? 0.5 : -0.5) * sine (500.0, t); })).first.whole.correlation, -1.0, 0.001, "upside down: -1");
        within (analyse (write ("side", 1.0, 48000.0, 2, [&] (double t, int c) { return c == 0 ? 0.5 * sine (500.0, t) : 0.0; })).first.whole.correlation, 0.0, 0.001, "one side only: 0");
    }

    // The picture: a sine is a bright line at its pitch, only while it plays.
    {
        const auto png = scratch.getChildFile ("picture.png");
        png.deleteFile();
        const auto [a, error] = analyse (write ("picture", 8.0, 48000.0, 2, [&] (double t, int) { return t < 4.0 ? 0.5 * sine (1000.0, t) : 0.0; }), { { "On", 0.0, 4.0, {} }, { "Off", 4.0, 8.0, {} } }, png);
        const auto read = juce::ImageFileFormat::loadFrom (png);
        check (error.isEmpty() && read.isValid() && read.getWidth() == a.picture.getWidth(), "the picture's written" + error);

        auto brightest = [&] (int x)
        {
            int best = -1;
            float most = 0.3f;

            for (int y = 60; y < read.getHeight() - 40; ++y)
                if (const auto v = read.getPixelAt (x, y).getBrightness(); v > most)
                    most = v, best = y;

            return best;
        };
        const auto want = 48 + 520 - juce::roundToInt (std::log (1000.0 / 30.0) / std::log (20000.0 / 30.0) * 520.0);
        check (std::abs (brightest (300) - want) <= 7, "a 1 kHz line at 1k (row " + juce::String (brightest (300)) + ", wanted " + juce::String (want) + ")");
        check (read.getPixelAt (950, 300).getBrightness() < 0.15f, "dark after it stops");
    }

    // The awkward ones.
    {
        const auto png = scratch.getChildFile ("short.png");
        check (analyse (write ("short", 0.002, 48000.0, 2, [&] (double t, int) { return sine (1000.0, t); }), {}, png).second.isEmpty() && png.existsAsFile(), "a file of 96 samples");
        const auto [quiet, error] = analyse (write ("silence", 1.0, 48000.0, 2, [] (double, int) { return 0.0; }), {}, png);
        check (error.isEmpty() && quiet.whole.rmsDb <= -119.0 && quiet.json()["lufs"].isVoid(), "silence: " + quiet.summary());
        check (analyse (scratch.getChildFile ("none.wav")).second.isNotEmpty(), "a file that isn't there");
        scratch.getChildFile ("text.wav").replaceWithText ("not audio");
        check (analyse (scratch.getChildFile ("text.wav")).second.isNotEmpty(), "one that isn't audio");
    }

    std::printf ("%s\n", failures == 0 ? "all ok" : "FAILURES");
    return failures;
}
} // namespace taw
