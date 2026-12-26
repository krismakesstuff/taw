#include "Analysis.h"

#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace taw
{
namespace
{
constexpr double silence = -120.0;
constexpr double bandEdges[Analysis::numBands + 1] = { 20, 60, 120, 250, 500, 1000, 2000, 4000, 8000, 1.0e9 };

double powerDb (double power) { return 10.0 * std::log10 (std::max (power, 1.0e-12)); }

juce::String clock (double seconds)
{
    const auto s = juce::roundToInt (seconds);
    return juce::String (s / 60) + ":" + juce::String (s % 60).paddedLeft ('0', 2);
}

// BS.1770's two filters (a shelf for the head, then a high-pass), at any sample rate.
struct Loudness
{
    struct Biquad
    {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        double x1[2] {}, x2[2] {}, y1[2] {}, y2[2] {};

        double run (int ch, double x)
        {
            const auto y = b0 * x + b1 * x1[ch] + b2 * x2[ch] - a1 * y1[ch] - a2 * y2[ch];
            x2[ch] = x1[ch], x1[ch] = x, y2[ch] = y1[ch], y1[ch] = y;
            return y;
        }
    };

    explicit Loudness (double rate) : hop (juce::jmax (1, juce::roundToInt (rate * 0.1)))
    {
        {
            const double k = std::tan (juce::MathConstants<double>::pi * 1681.974450955533 / rate), q = 0.7071752369554196;
            const double vh = std::pow (10.0, 3.999843853973347 / 20.0), vb = std::pow (vh, 0.4996667741545416), a0 = 1.0 + k / q + k * k;
            shelf.b0 = (vh + vb * k / q + k * k) / a0;
            shelf.b1 = 2.0 * (k * k - vh) / a0;
            shelf.b2 = (vh - vb * k / q + k * k) / a0;
            shelf.a1 = 2.0 * (k * k - 1.0) / a0;
            shelf.a2 = (1.0 - k / q + k * k) / a0;
        }

        const double k = std::tan (juce::MathConstants<double>::pi * 38.13547087602444 / rate), q = 0.5003270373238773, a0 = 1.0 + k / q + k * k;
        high.b1 = -2.0, high.b2 = 1.0;
        high.a1 = 2.0 * (k * k - 1.0) / a0;
        high.a2 = (1.0 - k / q + k * k) / a0;
    }

    void push (double l, double r)
    {
        const auto a = high.run (0, shelf.run (0, l)), b = high.run (1, shelf.run (1, r));
        sum += a * a + b * b;

        if (++count == hop)
        {
            tenths.push_back (sum / hop);
            sum = 0.0, count = 0;
        }
    }

    // Blocks of 400 ms, one every 100: those over -70, then those within 10 LU of their mean.
    double integrated() const
    {
        std::vector<double> blocks;

        for (size_t i = 3; i < tenths.size(); ++i)
            blocks.push_back ((tenths[i] + tenths[i - 1] + tenths[i - 2] + tenths[i - 3]) * 0.25);

        auto over = [&] (double gate)
        {
            double all = 0.0;
            int n = 0;

            for (const auto b : blocks)
                if (-0.691 + powerDb (b) > gate)
                    all += b, ++n;

            return n > 0 ? -0.691 + powerDb (all / n) : silence;
        };

        const auto first = over (-70.0);
        return first <= silence ? silence : over (std::max (-70.0, first - 10.0));
    }

    Biquad shelf, high;
    int hop, count = 0;
    double sum = 0.0;
    std::vector<double> tenths;
};

// Overlapping windowed spectra of a stream, both channels' power together. Each is given with the
// sample at its middle.
class Spectra
{
public:
    Spectra (int order, int hopSize) : fft (order), size (1 << order), hop (hopSize), window ((size_t) size), frame ((size_t) size * 2), power ((size_t) size / 2 + 1)
    {
        for (int i = 0; i < size; ++i)
            window[(size_t) i] = (float) (0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / size));

        for (auto& h : held)
            h.assign ((size_t) size / 2, 0.0f); // so the first one's middle is the first sample
    }

    template <typename Use>
    void push (const float* l, const float* r, int n, Use&& use)
    {
        held[0].insert (held[0].end(), l, l + n);
        held[1].insert (held[1].end(), r, r + n);
        size_t from = 0;

        for (; from + (size_t) size <= held[0].size(); from += (size_t) hop, middle += hop)
        {
            std::fill (power.begin(), power.end(), 0.0);

            for (const auto& h : held)
            {
                std::fill (frame.begin(), frame.end(), 0.0f);
                juce::FloatVectorOperations::multiply (frame.data(), h.data() + from, window.data(), size);
                fft.performFrequencyOnlyForwardTransform (frame.data(), true);

                for (size_t k = 0; k < power.size(); ++k)
                    power[k] += 0.5 * (double) frame[k] * (double) frame[k];
            }

            use (middle, power);
        }

        for (auto& h : held)
            h.erase (h.begin(), h.begin() + (std::ptrdiff_t) std::min (from, h.size()));
    }

    template <typename Use>
    void finish (Use&& use)
    {
        const std::vector<float> rest ((size_t) size, 0.0f);
        push (rest.data(), rest.data(), size, use);
    }

    const int& length() const { return size; }

private:
    juce::dsp::FFT fft;
    int size, hop;
    juce::int64 middle = 0;
    std::vector<float> window, frame;
    std::array<std::vector<float>, 2> held;
    std::vector<double> power;
};

// The picture ---------------------------------------------------------------------------------
constexpr int plotW = 1120, plotH = 520, left = 56, top = 48, right = 64, bottom = 30;
constexpr double lowHz = 30.0, highHz = 20000.0;
constexpr float rangeDb = 80.0f;

juce::Colour heat (float x) // 0 to 1: black, violet, red, orange, pale yellow; even steps to the eye
{
    static const std::array<juce::uint32, 7> stops { 0xff050510, 0xff2a0f54, 0xff6b176e, 0xffb0305c, 0xffe65c30, 0xfffba40a, 0xfffcfda4 };
    const auto at = juce::jlimit (0.0f, 1.0f, x) * (float) (stops.size() - 1);
    const auto i = juce::jmin ((size_t) at, stops.size() - 2);
    return juce::Colour (stops[i]).interpolatedWith (juce::Colour (stops[i + 1]), at - (float) i);
}

// cells: a column at a time, lowest pitch first, in dB.
juce::Image draw (const Analysis& a, const std::vector<float>& cells)
{
    juce::Image image (juce::Image::RGB, left + plotW + right, top + plotH + bottom, true, juce::SoftwareImageType());
    // The scale's top: the loudest there is, up to the next 10 dB.
    const auto loudest = *std::max_element (cells.begin(), cells.end());
    const auto ceiling = juce::jlimit (-60.0f, 20.0f, std::ceil (loudest / 10.0f) * 10.0f);

    {
        juce::Image::BitmapData pixels (image, juce::Image::BitmapData::writeOnly);

        for (int y = 0; y < image.getHeight(); ++y)
            for (int x = 0; x < image.getWidth(); ++x)
            {
                const int px = x - left, py = top + plotH - 1 - y;
                auto c = juce::Colour (0xff15151a);

                if (px >= 0 && px < plotW && py >= 0 && py < plotH)
                    c = heat ((cells[(size_t) (px * plotH + py)] - ceiling) / rangeDb + 1.0f);
                else if (px >= plotW + 12 && px < plotW + 22 && py >= 0 && py < plotH)
                    c = heat ((float) py / (float) (plotH - 1));

                pixels.setPixelColour (x, y, c);
            }
    }

    juce::Graphics g (image);
    const auto dim = juce::Colour (0xffa0a0a8), line = juce::Colours::white.withAlpha (0.16f);
    g.setFont (juce::FontOptions (13.0f));

    for (const auto hz : { 50, 100, 200, 500, 1000, 2000, 5000, 10000 })
    {
        const auto y = top + plotH - juce::roundToInt (std::log (hz / lowHz) / std::log (highHz / lowHz) * plotH);
        g.setColour (line);
        g.fillRect (left, y, plotW, 1);
        g.setColour (dim);
        g.drawText (hz < 1000 ? juce::String (hz) : juce::String (hz / 1000) + "k", 0, y - 8, left - 8, 16, juce::Justification::centredRight);
    }

    for (int db = 0; db <= (int) rangeDb; db += 20)
        g.drawText (juce::String (juce::roundToInt (ceiling) - db), left + plotW + 26, top - 8 + plotH * db / (int) rangeDb, right - 26, 16, juce::Justification::centredLeft);

    // Time, at a round step that leaves room for the labels.
    double step = 600.0;

    for (const auto s : { 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0 })
        if (a.seconds / s <= 14.0)
        {
            step = s;
            break;
        }

    for (int i = 0; i * step <= a.seconds && i < 200; ++i)
    {
        const auto x = left + juce::roundToInt (i * step / a.seconds * plotW);
        g.setColour (dim);
        g.fillRect (x, top + plotH, 1, 4);
        g.drawText (step >= 1.0 ? clock (i * step) : juce::String (juce::roundToInt (i * step * 1000.0)) + " ms", x - 40, top + plotH + 8, 80, 16, juce::Justification::centred);
    }

    for (const auto& p : a.parts)
    {
        const auto x0 = left + juce::roundToInt (p.section.from / a.seconds * plotW), x1 = left + juce::roundToInt (p.section.to / a.seconds * plotW);
        g.setColour (juce::Colours::white.withAlpha (0.45f));
        g.fillRect (x0, top - 18, 1, plotH + 18);
        g.setColour (juce::Colours::white);
        g.drawText (p.section.name, x0 + 5, top - 20, juce::jmax (0, x1 - x0 - 6), 16, juce::Justification::centredLeft, true);
    }

    g.setColour (juce::Colours::white);
    g.setFont (juce::FontOptions (15.0f, juce::Font::bold));
    g.drawText (a.summary(), left, 6, plotW, 18, juce::Justification::centredLeft, true);
    return image;
}
} // namespace

//==============================================================================
const std::array<const char*, Analysis::numBands>& Analysis::bandNames()
{
    static const std::array<const char*, numBands> names { "20-60", "60-120", "120-250", "250-500", "500-1k", "1k-2k", "2k-4k", "4k-8k", "8k+" };
    return names;
}

juce::String Analysis::summary() const
{
    const juce::String dot = juce::String::fromUTF8 (" \xc2\xb7 ");
    const auto loud = lufs > silence ? juce::String (lufs, 1) + " LUFS" : seconds < 0.4 ? "too short for LUFS" : juce::String ("silent");
    return title + dot + (seconds < 10.0 ? juce::String (seconds, 2) + " s" : clock (seconds)) + dot + loud + dot + "peak " + juce::String (whole.peakDb, 1) + " dB";
}

juce::String Analysis::table() const
{
    auto cell = [] (const juce::String& s, int width) { return s.paddedLeft (' ', width); };
    juce::String out = summary() + "\n" + juce::String ("part").paddedRight (' ', 16) + cell ("from", 6) + cell ("rms", 7) + cell ("peak", 7) + cell ("L/R", 6) + cell ("bright", 8) + "  |";

    for (const auto* name : bandNames())
        out << cell (name, 8);

    auto row = [&] (const Part& p)
    {
        out << "\n" << p.section.name.substring (0, 15).paddedRight (' ', 16) << cell (clock (p.section.from), 6) << cell (juce::String (p.rmsDb, 1), 7) << cell (juce::String (p.peakDb, 1), 7)
            << cell (juce::String (p.correlation, 2), 6) << cell (juce::String (juce::roundToInt (p.centroidHz)) + "Hz", 8) << "  |";

        for (const auto b : p.bandsDb)
            out << cell (juce::String (b, 1), 8);
    };

    row (whole);

    for (const auto& p : parts)
        row (p);

    return out;
}

juce::var Analysis::json() const
{
    auto tidy = [] (double x) { return std::round (x * 100.0) / 100.0; };
    auto part = [&] (const Part& p)
    {
        auto* o = new juce::DynamicObject();
        o->setProperty ("name", p.section.name);
        o->setProperty ("from", tidy (p.section.from));
        o->setProperty ("to", tidy (p.section.to));

        if (p.section.beat.has_value())
            o->setProperty ("beat", tidy (*p.section.beat));

        o->setProperty ("rms_db", tidy (p.rmsDb));
        o->setProperty ("peak_db", tidy (p.peakDb));
        o->setProperty ("correlation", tidy (p.correlation));
        o->setProperty ("brightness_hz", juce::roundToInt (p.centroidHz));
        juce::Array<juce::var> bands;

        for (const auto b : p.bandsDb)
            bands.add (tidy (b));

        o->setProperty ("bands_db", bands);
        return juce::var (o);
    };

    auto* o = new juce::DynamicObject();
    o->setProperty ("title", title);
    o->setProperty ("seconds", tidy (seconds));
    o->setProperty ("lufs", lufs > silence ? juce::var (tidy (lufs)) : juce::var());
    juce::Array<juce::var> names, rows;

    for (const auto* name : bandNames())
        names.add (juce::String (name));

    for (const auto& p : parts)
        rows.add (part (p));

    o->setProperty ("bands_hz", names);
    o->setProperty ("whole", part (whole));
    o->setProperty ("parts", rows);
    return o;
}

//==============================================================================
AnalysisJob::AnalysisJob (juce::File file, juce::String title, std::vector<Analysis::Section> sections, juce::File png)
    : juce::Thread ("taw analysis"), audio (std::move (file)), picture (std::move (png))
{
    analysis.title = std::move (title);

    for (auto& s : sections)
        analysis.parts.push_back ({ std::move (s) });
}

void AnalysisJob::run()
{
    error = measure();
    done.store (true);
}

juce::String AnalysisJob::measure()
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (audio));

    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0)
        return "can't read " + audio.getFullPathName();

    const auto rate = reader->sampleRate;
    const auto length = reader->lengthInSamples;
    auto& a = analysis;
    a.sampleRate = rate;
    a.seconds = (double) length / rate;
    a.whole.section = { "all", 0.0, a.seconds, {} };

    // The sums, for the whole and each part.
    struct Sums
    {
        juce::int64 from, to;
        double ll = 0.0, rr = 0.0, lr = 0.0, peak = 0.0, weighted = 0.0, total = 0.0;
        std::array<double, Analysis::numBands> bands {};
        bool has (juce::int64 i) const { return i >= from && i < to; }
    };

    std::vector<Sums> sums { { 0, length } };

    for (auto& p : a.parts)
    {
        auto& s = p.section;
        s.to = juce::jlimit (0.0, a.seconds, s.to);
        s.from = juce::jlimit (0.0, s.to, s.from);
        sums.push_back ({ (juce::int64) std::llround (s.from * rate), (juce::int64) std::llround (s.to * rate) });
    }

    // Levels by band: windows overlapping by three quarters, whose squares add up to a constant, so
    // the bands add up to the RMS.
    Spectra levels (12, 1 << 10);
    const auto perPower = 2.0 / levels.length() / 1.5;

    auto addLevels = [&] (juce::int64 middle, const std::vector<double>& power)
    {
        // A hit's edge windows are centred just outside it: they're the first's or last sample's.
        const auto at = juce::jlimit<juce::int64> (0, length - 1, middle);
        std::array<double, Analysis::numBands> bands {};
        double weighted = 0.0, total = 0.0;

        for (size_t k = 1, b = 0; k < power.size(); ++k)
        {
            const auto hz = (double) k * rate / levels.length();

            while (b + 1 < bands.size() && hz >= bandEdges[b + 1])
                ++b;

            if (hz >= bandEdges[0])
                bands[b] += power[k] * perPower;

            weighted += hz * power[k];
            total += power[k];
        }

        for (auto& s : sums)
            if (s.has (at))
            {
                for (size_t b = 0; b < bands.size(); ++b)
                    s.bands[b] += bands[b];

                s.weighted += weighted;
                s.total += total;
            }
    };

    // The picture's: longer windows tell low notes apart, shorter ones place a hit; a one-shot
    // wants the second, a song the first. A column shows the loudest of the windows in it.
    const bool drawing = picture != juce::File();
    const int order = a.seconds < 3.0 ? 11 : a.seconds < 20.0 ? 12 : 13;
    Spectra shown (order, (int) juce::jlimit<juce::int64> (32, (juce::int64) 1 << (order - 1), length / (plotW * 2)));
    std::vector<float> cells (drawing ? (size_t) (plotW * plotH) : 0, -200.0f);
    std::vector<bool> drawn ((size_t) plotW, false);

    auto addColumn = [&] (juce::int64 middle, const std::vector<double>& power)
    {
        if (middle >= length)
            return;

        const auto x = (size_t) (middle * plotW / length);
        const auto fullScale = 4.0 / ((double) shown.length() * shown.length() * 0.25); // a full-scale sine is 0 dB
        drawn[x] = true;

        for (int y = 0; y < plotH; ++y)
        {
            const auto bin = [&] (double row) { return lowHz * std::pow (highHz / lowHz, row / plotH) * shown.length() / rate; };
            const auto from = bin (y), to = bin (y + 1.0);
            double p = 0.0;

            if (const auto last = (double) power.size() - 1.0; from < last)
            {
                // Wider than a bin: the loudest in it. Narrower: between the two either side.
                for (auto k = (size_t) std::ceil (from); (double) k < std::min (to, last); ++k)
                    p = std::max (p, power[k]);

                const auto k = (size_t) from;
                const auto part = from - (double) k;
                p = std::max (p, power[k] * (1.0 - part) + power[k + 1] * part);
            }

            auto& cell = cells[x * (size_t) plotH + (size_t) y];
            cell = std::max (cell, (float) (10.0 * std::log10 (p * fullScale + 1.0e-20)));
        }
    };

    Loudness loudness (rate);
    constexpr int chunk = 16384;
    juce::AudioBuffer<float> block (2, chunk);

    for (juce::int64 pos = 0; pos < length; pos += chunk)
    {
        if (threadShouldExit())
            return "cancelled";

        const auto n = (int) std::min<juce::int64> (chunk, length - pos);

        if (! reader->read (&block, 0, n, pos, true, true)) // mono: on both sides
            return "couldn't read all of " + audio.getFullPathName();

        const auto* l = block.getReadPointer (0);
        const auto* r = block.getReadPointer (1);

        for (int i = 0; i < n; ++i)
            loudness.push (l[i], r[i]);

        for (auto& s : sums)
            for (auto i = (int) juce::jlimit<juce::int64> (0, n, s.from - pos); i < (int) juce::jlimit<juce::int64> (0, n, s.to - pos); ++i)
            {
                const double x = l[i], y = r[i];
                s.ll += x * x, s.rr += y * y, s.lr += x * y;
                s.peak = std::max ({ s.peak, std::abs (x), std::abs (y) });
            }

        levels.push (l, r, n, addLevels);

        if (drawing)
            shown.push (l, r, n, addColumn);

        progressValue.store ((float) (pos + n) / (float) length);
    }

    levels.finish (addLevels);
    a.lufs = loudness.integrated();

    for (size_t i = 0; i < sums.size(); ++i)
    {
        const auto& s = sums[i];
        auto& p = i == 0 ? a.whole : a.parts[i - 1];
        const auto n = (double) std::max<juce::int64> (1, s.to - s.from);
        p.rmsDb = powerDb ((s.ll + s.rr) * 0.5 / n);
        p.peakDb = std::max (silence, 20.0 * std::log10 (s.peak + 1.0e-12));
        p.correlation = s.ll > 1.0e-9 && s.rr > 1.0e-9 ? s.lr / std::sqrt (s.ll * s.rr) : s.ll + s.rr > 1.0e-9 ? 0.0 : 1.0;
        p.centroidHz = s.total > 1.0e-9 ? s.weighted / s.total : 0.0;

        for (size_t b = 0; b < p.bandsDb.size(); ++b)
            p.bandsDb[b] = powerDb (s.bands[b] / n);
    }

    if (! drawing)
        return {};

    shown.finish (addColumn);

    // Shorter than the picture is wide: a column with nothing of its own goes on from the last.
    for (size_t x = 1; x < drawn.size(); ++x)
        if (! drawn[x])
            std::copy_n (cells.begin() + (std::ptrdiff_t) ((x - 1) * (size_t) plotH), plotH, cells.begin() + (std::ptrdiff_t) (x * (size_t) plotH));

    a.picture = draw (a, cells);
    picture.getParentDirectory().createDirectory();
    juce::TemporaryFile whole (picture); // only a complete one gets the name

    {
        juce::FileOutputStream out (whole.getFile());

        if (! out.openedOk() || ! juce::PNGImageFormat().writeImageToStream (a.picture, out))
            return "can't write " + picture.getFullPathName();
    }

    return whole.overwriteTargetFileWithTemporary() ? juce::String() : "can't write " + picture.getFullPathName();
}

//==============================================================================
int analyseFile (const juce::StringArray& args)
{
    const auto here = juce::File::getCurrentWorkingDirectory();

    if (args.size() < 2 || args.size() > 3)
    {
        std::puts ("taw --analyse <audio file> [picture.png]");
        return 1;
    }

    const auto audio = here.getChildFile (args[1]);
    const auto picture = args.size() == 3 ? here.getChildFile (args[2]) : juce::File();

    if (picture != juce::File() && ! picture.hasFileExtension ("png"))
    {
        std::puts ("the picture is a .png");
        return 1;
    }

    AnalysisJob job (audio, audio.getFileNameWithoutExtension(), {}, picture);
    job.run();

    if (job.errorMessage().isNotEmpty())
    {
        std::printf ("%s\n", job.errorMessage().toRawUTF8());
        return 1;
    }

    std::printf ("%s\n", job.result().table().toRawUTF8());

    if (picture != juce::File())
        std::printf ("%s\n", picture.getFullPathName().toRawUTF8());

    return 0;
}
} // namespace taw
