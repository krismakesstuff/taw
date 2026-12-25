#pragma once

#include "EqParams.h"
#include "StockEditor.h"

namespace taw::stock::eq
{
// The response, with a node for each band and cut, over the spectrum of what comes out.
//
//   drag           frequency and gain (a cut or a notch: frequency); shift: finer
//   wheel          Q (a cut: its slope)
//   click          puts the arrow keys on its gain (a cut or a notch: its frequency)
//   double click   on, off
class Display final : public juce::Component, private juce::Timer
{
public:
    static constexpr int numNodes = numBands + 2; // the low cut, the bands, the high cut

    Display (StockPlugin& p, const Recent& r) : plugin (p), reader (p), recent (r)
    {
        setTitle ("Response");

        for (int i = 0; i < numNodes; ++i)
        {
            const juce::String id = i == 0 ? "lc" : i == numNodes - 1 ? "hc" : "b" + juce::String (i);
            auto& n = nodes[(size_t) i];
            n.cut = i == 0 || i == numNodes - 1;
            n.label = i == 0 ? "L" : i == numNodes - 1 ? "H" : juce::String (i);
            n.on = plugin.indexOf (id + "_on");
            n.freq = plugin.indexOf (id + "_freq");
            n.type = plugin.indexOf (id + "_type");
            n.gain = plugin.indexOf (id + "_gain");
            n.q = plugin.indexOf (id + (n.cut ? "_slope" : "_q"));
        }

        shown = reader.values();
        timerCallback();
        startTimerHz (30);
    }

    ~Display() override { endDrag(); }

    // The scales ------------------------------------------------------------------------------
    static constexpr float lowest = 18.0f, top = 22000.0f, range = 21.0f; // Hz, Hz, dB either way

    float xOf (float freq) const { return (float) getWidth() * std::log (freq / lowest) / std::log (top / lowest); }
    float freqAt (float x) const { return lowest * std::pow (top / lowest, x / (float) juce::jmax (1, getWidth())); }
    float yOf (float db) const { return (float) getHeight() * (0.5f - 0.5f * db / range); }
    float dbAt (float y) const { return range * (1.0f - 2.0f * y / (float) juce::jmax (1, getHeight())); }

    juce::Point<float> nodeAt (int i) const
    {
        const auto& n = nodes[(size_t) i];
        const float db = n.cut ? -3.0f : hasGain (i) ? plugin.get (n.gain) : 0.0f;
        return { xOf (plugin.get (n.freq)), yOf (db) };
    }

    // Drawing ---------------------------------------------------------------------------------
    void paint (juce::Graphics& g) override
    {
        const auto area = getLocalBounds().toFloat();
        g.setColour (colours::panel.darker (0.35f));
        g.fillRoundedRectangle (area, 5.0f);
        g.reduceClipRegion (getLocalBounds());
        drawSpectrum (g);
        drawGrid (g);

        const auto shapes = shapesOf (Reader::settings (shown), rate());
        const int focused = focusedNode();

        // Each band and cut by itself, faint; the one with the keyboard filled in.
        for (int i = 0; i < numNodes; ++i)
        {
            const int first = i == 0 ? 0 : i == numNodes - 1 ? firstHighCut : firstBand + i - 1;
            const int count = nodes[(size_t) i].cut ? cutSections : 1;

            if (std::all_of (shapes.begin() + first, shapes.begin() + first + count, [] (const auto& s) { return s.flat(); }))
                continue;

            auto path = curve (shapes, first, count);

            if (i == focused)
            {
                auto filled = path;
                filled.lineTo (filled.getCurrentPosition().x, yOf (0.0f));
                filled.lineTo (0.0f, yOf (0.0f));
                filled.closeSubPath();
                g.setColour (colours::accent.withAlpha (0.16f));
                g.fillPath (filled);
            }

            g.setColour (colours::dim.withAlpha (i == focused ? 0.8f : 0.45f));
            g.strokePath (path, juce::PathStrokeType (1.0f));
        }

        g.setColour (colours::accent);
        g.strokePath (curve (shapes, 0, numSections), juce::PathStrokeType (2.0f));

        for (int i = 0; i < numNodes; ++i)
            if (i != focused)
                drawNode (g, i, false);

        if (focused >= 0)
            drawNode (g, focused, true);

        if (const int i = dragged >= 0 ? dragged : hovered >= 0 ? hovered : focused; i >= 0)
        {
            g.setColour (colours::text);
            g.setFont (uiFont (12.0f));
            g.drawText (describe (i), getLocalBounds().reduced (10, 2).removeFromTop (15), juce::Justification::centredRight);
        }
    }

    // The mouse -------------------------------------------------------------------------------
    void mouseMove (const juce::MouseEvent& e) override { hover (nearest (e.position)); }

    void mouseExit (const juce::MouseEvent&) override { hover (-1); }

    void mouseDown (const juce::MouseEvent& e) override
    {
        endDrag();
        pressed = e.mods.isPopupMenu() ? -1 : nearest (e.position);

        if (pressed < 0)
            return;

        const auto& n = nodes[(size_t) pressed];
        at = nodeAt (pressed);
        lastMouse = e.position;

        if (auto* editor = findParentComponentOfClass<StockEditor>())
            editor->focusParam (hasGain (pressed) ? n.gain : n.freq);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (pressed < 0)
            return;

        // Only now, so that a click alone isn't something to undo.
        if (dragged < 0)
        {
            if (e.getDistanceFromDragStart() < 3)
                return;

            dragged = pressed;
            dragsGain = hasGain (dragged);
            plugin.beginDrag (nodes[(size_t) dragged].freq);

            if (dragsGain)
                plugin.beginDrag (nodes[(size_t) dragged].gain);
        }

        const auto& n = nodes[(size_t) dragged];
        at += (e.position - lastMouse) * (e.mods.isShiftDown() ? 0.15f : 1.0f);
        lastMouse = e.position;
        plugin.set (n.freq, freqAt (at.x)); // held to its range by the plugin

        if (dragsGain)
            plugin.set (n.gain, dbAt (at.y));

        repaint();
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        endDrag();
        pressed = -1;
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (const int i = nearest (e.position); i >= 0)
            plugin.set (nodes[(size_t) i].on, plugin.get (nodes[(size_t) i].on) >= 0.5f ? 0.0f : 1.0f);
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (const int i = nearest (e.position); i >= 0 && ! juce::approximatelyEqual (w.deltaY, 0.0f))
            plugin.nudge (nodes[(size_t) i].q, w.deltaY > 0.0f ? 1.0 : -1.0);
    }

private:
    struct Node
    {
        juce::String label;
        bool cut = false;
        int on = -1, freq = -1, type = -1, gain = -1, q = -1; // parameters; a cut's q is its slope
    };

    double rate() const { return plugin.getSampleRate() > 0.0 ? plugin.getSampleRate() : 48000.0; }

    bool hasGain (int i) const
    {
        const auto& n = nodes[(size_t) i];
        return ! n.cut && juce::roundToInt (plugin.get (n.type)) != (int) Type::notch;
    }

    void endDrag()
    {
        if (dragged < 0)
            return;

        if (dragsGain)
            plugin.endDrag (nodes[(size_t) dragged].gain);

        plugin.endDrag (nodes[(size_t) dragged].freq);
        dragged = -1;
    }

    int nearest (juce::Point<float> p) const
    {
        int best = -1;
        float closest = 14.0f;

        for (int i = 0; i < numNodes; ++i)
            if (const auto d = nodeAt (i).getDistanceFrom (p) - (i == focusedNode() ? 2.0f : 0.0f); d < closest) // it's drawn on top
                closest = d, best = i;

        return best;
    }

    void hover (int i)
    {
        if (std::exchange (hovered, i) == i)
            return;

        setMouseCursor (i >= 0 ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
        repaint();
    }

    int focusedNode() const
    {
        const auto* editor = findParentComponentOfClass<StockEditor>();
        const int f = editor != nullptr ? editor->focusedParam() : -1;

        for (int i = 0; i < numNodes && f >= 0; ++i)
            if (const auto& n = nodes[(size_t) i]; f == n.on || f == n.freq || f == n.type || f == n.gain || f == n.q)
                return i;

        return -1;
    }

    juce::String describe (int i) const
    {
        const auto& n = nodes[(size_t) i];
        juce::StringArray words { plugin.params()[(size_t) n.on].name };

        if (plugin.get (n.on) < 0.5f)
            words.add ("off");

        if (! n.cut)
            words.add (plugin.textOf (n.type));

        words.add (plugin.textOf (n.freq));

        if (hasGain (i))
            words.add (plugin.textOf (n.gain));

        words.add ((n.cut ? "" : "Q ") + plugin.textOf (n.q));
        return words.joinIntoString ("   ");
    }

    // The gain of some of the sections together, from the left edge to the right (or to half the
    // sample rate, where sound ends).
    juce::Path curve (const Shapes& shapes, int first, int count) const
    {
        juce::Path path;
        const auto sampleRate = rate();

        for (int x = 0; x <= getWidth(); ++x)
        {
            const double f = freqAt ((float) x);

            if (f >= sampleRate * 0.499)
                break;

            const double t = std::tan (juce::MathConstants<double>::pi * f / sampleRate);
            double db = 0.0;

            for (int i = first; i < first + count; ++i)
                db += shapes[(size_t) i].db (t);

            const auto y = yOf (juce::jlimit (-2.0f * range, 2.0f * range, (float) db));

            if (x == 0)
                path.startNewSubPath (0.0f, y);
            else
                path.lineTo ((float) x, y);
        }

        return path;
    }

    void drawGrid (juce::Graphics& g) const
    {
        g.setFont (uiFont (10.0f));

        for (const int f : { 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000 })
        {
            const auto label = f < 1000 ? juce::String (f) : juce::String (f / 1000) + "k";
            const auto x = xOf ((float) f);
            g.setColour (colours::line.withAlpha (0.6f));
            g.drawVerticalLine (juce::roundToInt (x), 0.0f, (float) getHeight());
            g.setColour (colours::dim);
            // To the left of its line; 20 has no room there.
            g.drawText (label, juce::Rectangle<float> (f == 20 ? x + 4.0f : x - 31.0f, (float) getHeight() - 14.0f, 27.0f, 12.0f),
                        f == 20 ? juce::Justification::centredLeft : juce::Justification::centredRight);
        }

        for (int db = -18; db <= 18; db += 6)
        {
            const auto y = yOf ((float) db);
            g.setColour (db == 0 ? colours::dim.withAlpha (0.7f) : colours::line.withAlpha (0.6f));
            g.drawHorizontalLine (juce::roundToInt (y), 0.0f, (float) getWidth());
            g.setColour (colours::dim);
            g.drawText ((db > 0 ? "+" : "") + juce::String (db), juce::Rectangle<float> (17.0f, y - 13.0f, 26.0f, 12.0f), juce::Justification::centredLeft);
        }
    }

    void drawNode (juce::Graphics& g, int i, bool focused) const
    {
        const bool on = plugin.get (nodes[(size_t) i].on) >= 0.5f;
        const float r = i == hovered || i == dragged ? 10.0f : 9.0f;
        const auto circle = juce::Rectangle<float> (2.0f * r, 2.0f * r).withCentre (nodeAt (i));
        g.setColour (on ? colours::accent : colours::background);
        g.fillEllipse (circle);
        g.setColour (focused ? juce::Colours::white : on ? colours::background : colours::dim);
        g.drawEllipse (circle, focused ? 2.0f : 1.0f);
        g.setColour (on ? colours::background : colours::dim);
        g.setFont (uiFont (12.0f, true));
        g.drawText (nodes[(size_t) i].label, circle, juce::Justification::centred);
    }

    // The spectrum ----------------------------------------------------------------------------
    // 0 dBFS at the top, -90 at the bottom.
    void drawSpectrum (juce::Graphics& g) const
    {
        if (! audible)
            return;

        juce::Path path;
        path.startNewSubPath (0.0f, (float) getHeight());
        const auto perBin = rate() / fftSize();
        const int bins = fftSize() / 2;
        const auto level = [this] (int bin) { return levels[(size_t) bin]; };

        for (int x = 0; x <= getWidth(); x += 2)
        {
            const auto from = (double) freqAt ((float) x - 1.0f) / perBin, upTo = (double) freqAt ((float) x + 1.0f) / perBin;

            if (upTo >= bins - 1)
                break;

            float db;

            if (upTo - from > 1.0) // several bins to a point: the loudest
            {
                db = -200.0f;

                for (int b = (int) std::ceil (from); b <= (int) upTo; ++b)
                    db = juce::jmax (db, level (b));
            }
            else // several points to a bin: between two
            {
                const auto middle = (from + upTo) * 0.5;
                const int b = (int) middle;
                db = juce::jmap ((float) (middle - b), level (b), level (b + 1));
            }

            path.lineTo ((float) x, juce::jmap (juce::jlimit (-90.0f, 0.0f, db), -90.0f, 0.0f, (float) getHeight(), 0.0f));
        }

        path.lineTo (path.getCurrentPosition().x, (float) getHeight());
        path.closeSubPath();
        g.setColour (colours::good.withAlpha (0.18f));
        g.fillPath (path);
    }

    int fftSize() const { return 1 << order; }

    bool updateSpectrum() // false: nothing to redraw
    {
        // About a twelfth of a second at any rate.
        const int wanted = rate() > 100000.0 ? 14 : rate() > 50000.0 ? 13 : 12;

        if (order != wanted || fft == nullptr)
        {
            order = wanted;
            fft = std::make_unique<juce::dsp::FFT> (order);
            window = std::make_unique<juce::dsp::WindowingFunction<float>> ((size_t) fftSize(), juce::dsp::WindowingFunction<float>::hann);
            levels.assign ((size_t) fftSize() / 2 + 1, -200.0f);
            data.assign ((size_t) fftSize() * 2, 0.0f);
        }

        const auto written = recent.written();
        const bool playing = std::exchange (seen, written) != written;

        if (! playing && ! audible)
            return false;

        std::fill (data.begin(), data.end(), 0.0f);

        if (playing)
        {
            recent.read (data.data(), fftSize());

            for (auto& x : data)
                if (! std::isfinite (x))
                    x = 0.0f;

            window->multiplyWithWindowingTable (data.data(), (size_t) fftSize());
            fft->performFrequencyOnlyForwardTransform (data.data(), true);
        }

        const bool was = std::exchange (audible, false);

        for (size_t i = 0; i < levels.size(); ++i)
        {
            const auto db = juce::Decibels::gainToDecibels (data[i] * 2.0f / (float) fftSize(), -200.0f); // the window is normalised
            levels[i] = juce::jmax (db, levels[i] - 1.5f); // up at once, down 45 dB a second
            audible = audible || levels[i] > -90.0f;
        }

        return audible || was;
    }

    void timerCallback() override
    {
        const auto values = reader.values();
        const int focus = focusedNode();
        const auto sampleRate = rate();
        const bool moved = ! Reader::same (values, shown) || focus != shownFocus || ! juce::exactlyEqual (sampleRate, shownRate);
        shown = values;
        shownFocus = focus;
        shownRate = sampleRate;

        if (updateSpectrum() || moved)
            repaint();
    }

    StockPlugin& plugin;
    const Reader reader;
    const Recent& recent;
    std::array<Node, (size_t) numNodes> nodes;

    Reader::Values shown {};
    int shownFocus = -1;
    double shownRate = 0.0;

    int hovered = -1, pressed = -1, dragged = -1;
    bool dragsGain = false;
    juce::Point<float> at, lastMouse; // where the node would be if nothing held it; the mouse

    int order = 0;
    juce::uint32 seen = 0;
    bool audible = false;
    std::unique_ptr<juce::dsp::FFT> fft;
    std::unique_ptr<juce::dsp::WindowingFunction<float>> window;
    std::vector<float> levels, data;
};
} // namespace taw::stock::eq
