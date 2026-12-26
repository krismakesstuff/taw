#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_graphics/juce_graphics.h>

#include <array>
#include <atomic>
#include <optional>
#include <vector>

// What a piece of audio sounds like, in numbers and as a picture: for mixing without hearing (an
// agent), or for seeing what you hear. `analyse` in taw, `taw --analyse <file>` in a shell, and
// get_analysis for agents (docs/design.md, "Analysis").
namespace taw
{
struct Analysis
{
    static constexpr int numBands = 9;
    static const std::array<const char*, numBands>& bandNames(); // "20-60", ... "8k+", in Hz

    // A stretch to measure on its own: a song's section.
    struct Section
    {
        juce::String name;
        double from = 0.0, to = 0.0; // seconds into the audio
        std::optional<double> beat;  // where it starts in the session
    };

    // Levels in dBFS, a full-scale sine being -3 dB RMS; -120 is silence.
    struct Part
    {
        Section section;
        double rmsDb = -120.0, peakDb = -120.0;
        double correlation = 1.0; // left and right: 1 mono, 0 unrelated, below 0 trouble in mono
        double centroidHz = 0.0;  // brightness
        std::array<double, numBands> bandsDb {};
    };

    juce::String title;
    double seconds = 0.0, sampleRate = 0.0;
    double lufs = -120.0; // integrated loudness (ITU-R BS.1770, gated)
    Part whole;
    std::vector<Part> parts;
    juce::Image picture; // the spectrogram

    juce::String summary() const; // one line
    juce::String table() const;   // a row a part, for a terminal
    juce::var json() const;
};

// Measures an audio file on its own thread. picture: also draw the spectrogram, and write it there.
class AnalysisJob final : public juce::Thread
{
public:
    AnalysisJob (juce::File audio, juce::String title, std::vector<Analysis::Section>, juce::File picture);
    ~AnalysisJob() override { stopThread (10000); }

    bool isDone() const { return done.load(); }
    float progress() const { return progressValue.load(); }

    // Valid once done
    const juce::String& errorMessage() const { return error; }
    const Analysis& result() const { return analysis; }

    void run() override;

private:
    juce::String measure();

    juce::File audio, picture;
    Analysis analysis;
    juce::String error;
    std::atomic<float> progressValue { 0.0f };
    std::atomic<bool> done { false };
};

// taw --analyse <audio file> [picture.png]
int analyseFile (const juce::StringArray& args);
int analysisTest (const juce::File& scratch); // taw --analysistest <dir> (AnalysisTests.cpp)
} // namespace taw
