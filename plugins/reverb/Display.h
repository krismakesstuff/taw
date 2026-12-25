#pragma once

#include "Dsp.h"
#include "StockEditor.h"

namespace taw::stock::reverb
{
// The parameters, looked up once.
struct Values
{
    explicit Values (const StockPlugin& p)
        : preDelay (p.raw ("predelay")), size (p.raw ("size")), decay (p.raw ("decay")), early (p.raw ("early")), mod (p.raw ("mod")),
          lowCut (p.raw ("low_cut")), highCut (p.raw ("high_cut")), lowDamp (p.raw ("low_damp")), highDamp (p.raw ("high_damp")),
          width (p.raw ("width")), mix (p.raw ("mix"))
    {
    }

    Settings now() const { return { preDelay, size, decay, early, mod, lowCut, highCut, lowDamp, highDamp, width, mix }; }

    const std::atomic<float>&preDelay, &size, &decay, &early, &mod, &lowCut, &highCut, &lowDamp, &highDamp, &width, &mix;
};

// The reverb over time, worked out from the parameters: the early reflections, then how the lows, mids and highs die away.
// Drag the handle at the foot of the mids for the decay, the one at the start for the pre-delay
// (typed: "decay 3", "predelay 20").
class Display final : public juce::Component, private juce::Timer
{
public:
    explicit Display (StockPlugin& p) : plugin (p), values (p), decayIndex (p.indexOf ("decay")), preDelayIndex (p.indexOf ("predelay"))
    {
        startTimerHz (30);
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (juce::Colours::black.withAlpha (0.35f));
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 5.0f);
        const auto area = plot();
        const double start = shown.preDelayMs * 0.001;
        g.setFont (uiFont (11.0f));

        for (const int level : { 0, -20, -40, -60 })
        {
            const float y = yOf (level);
            g.setColour (colours::line);
            g.drawHorizontalLine (juce::roundToInt (y), area.getX(), area.getRight());
            g.setColour (colours::dim);
            g.drawText (level == 0 ? juce::String ("0 dB") : juce::String (level), juce::Rectangle<float> (0.0f, y - 7.0f, area.getX() - 6.0f, 14.0f), juce::Justification::centredRight);
        }

        for (const auto& [seconds, name] : { std::pair<double, const char*> { 0.0, "0" }, { 0.01, "10 ms" }, { 0.1, "100 ms" }, { 0.5, "0.5" }, { 1.0, "1 s" }, { 2.0, "2" }, { 5.0, "5" }, { 10.0, "10" }, { 20.0, "20" }, { 30.0, "30 s" } })
        {
            const float x = xOf (seconds);
            g.setColour (colours::line);
            g.drawVerticalLine (juce::roundToInt (x), area.getY(), area.getBottom());
            g.setColour (colours::dim);
            g.drawText (name, juce::Rectangle<float> (x - 24.0f, area.getBottom() + 3.0f, 48.0f, 13.0f), juce::Justification::centred);
        }

        // The tail: each band is a straight fade in dB, 60 of them in its own decay time.
        const std::array<Band, 3> bands { Band { "mids", shown.decay, colours::accent }, Band { "lows", shown.decay / shown.lowDamp, colours::good },
                                          Band { "highs", shown.decay / shown.highDamp, colours::text } };

        for (const auto& b : bands)
        {
            juce::Path line;

            for (int i = 0; i <= 80; ++i)
            {
                const double part = std::pow (i / 80.0, 2.0);
                const juce::Point<float> p { xOf (start + b.seconds * part), yOf (-60.0 * part) };
                i == 0 ? line.startNewSubPath (p) : line.lineTo (p);
            }

            juce::Path under (line);
            under.lineTo (xOf (start), area.getBottom());
            under.closeSubPath();
            g.setColour (b.colour.withAlpha (0.10f));
            g.fillPath (under);
            g.setColour (b.colour);
            g.strokePath (line, juce::PathStrokeType (1.6f));
        }

        // The early reflections, where the engine has them.
        if (shown.early > 0.0f)
        {
            const auto& first = delayTable()[spread1];
            const auto& second = delayTable()[earlyTaps];
            g.setColour (colours::text.withAlpha (0.55f));

            for (const auto a : first)
                for (const auto b : second)
                {
                    const double after = (a + b) * shown.sizeMs * 0.001;
                    const double level = 20.0 * std::log10 (shown.early * 0.01) - 60.0 * after / shown.decay - 6.0;

                    if (level > -60.0)
                        g.drawVerticalLine (juce::roundToInt (xOf (start + after)), yOf (level), area.getBottom());
                }
        }

        g.setFont (uiFont (12.0f));
        int row = 0;

        for (const auto& b : { bands[1], bands[0], bands[2] })
        {
            const float x = xOf (20.0) + 7.0f; // between two lines of the grid
            const juce::Rectangle<float> box (x, area.getY() + 4.0f + 16.0f * (float) row++, xOf (30.0) - 7.0f - x, 15.0f);
            g.setColour (b.colour);
            g.drawText (b.name, box, juce::Justification::centredLeft);
            g.drawText (seconds (b.seconds), box, juce::Justification::centredRight);
        }

        for (const auto part : { Part::preDelay, Part::decay })
        {
            const auto p = handle (part);
            const bool lit = part == held || (held == Part::none && part == over);
            g.setColour (part == Part::decay ? colours::accent : colours::text);
            g.fillEllipse (juce::Rectangle<float> (lit ? 13.0f : 9.0f, lit ? 13.0f : 9.0f).withCentre (p));

            if (lit)
            {
                const auto index = part == Part::decay ? decayIndex : preDelayIndex;
                const auto text = plugin.params()[(size_t) index].name + " " + plugin.textOf (index);
                const auto box = juce::Rectangle<float> (130.0f, 16.0f).withCentre ({ p.x + 78.0f, p.y + (part == Part::decay ? -10.0f : 14.0f) }).constrainedWithin (area);
                g.setColour (juce::Colours::black.withAlpha (0.7f));
                g.fillRoundedRectangle (box, 3.0f);
                g.setColour (colours::text);
                g.drawText (text, box, juce::Justification::centred);
            }
        }
    }

    void mouseMove (const juce::MouseEvent& e) override { hover (at (e.position)); }
    void mouseExit (const juce::MouseEvent&) override { hover (Part::none); }

    void mouseDown (const juce::MouseEvent& e) override
    {
        held = at (e.position);

        if (held == Part::none)
            return;

        grabbedAt = handle (held).x - e.position.x;
        plugin.beginDrag (index());
        repaint();
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (held == Part::none)
            return;

        const auto& p = plugin.params()[(size_t) index()];
        const double when = secondsAt (e.position.x + grabbedAt);
        const double value = held == Part::decay ? when - shown.preDelayMs * 0.001 : when * 1000.0;
        plugin.set (index(), juce::jlimit (p.min, p.max, (float) value));
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (held == Part::none)
            return;

        plugin.endDrag (index());
        held = Part::none;
        repaint();
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (const auto part = at (e.position); part != Part::none)
        {
            const int i = part == Part::decay ? decayIndex : preDelayIndex;
            plugin.set (i, plugin.params()[(size_t) i].def);
        }
    }

private:
    enum class Part { none, preDelay, decay };

    struct Band
    {
        const char* name;
        float seconds;
        juce::Colour colour;
    };

    static juce::String seconds (float s) { return s < 1.0f ? juce::String (juce::roundToInt (s * 1000.0f)) + " ms" : juce::String (s, s < 10.0f ? 2 : 1) + " s"; }

    juce::Rectangle<float> plot() const { return getLocalBounds().toFloat().withTrimmedLeft (40.0f).withTrimmedRight (22.0f).withTrimmedTop (14.0f).withTrimmedBottom (20.0f); }
    float yOf (double level) const { return plot().getY() + (float) (level / -60.0) * plot().getHeight(); }

    // Time runs as a cube root, always from 0 to longest: there's room for the first milliseconds and
    // for 30 seconds, and the scale stays put while the decay is dragged.
    static constexpr double longest = 31.0;
    float xOf (double when) const { return plot().getX() + (float) std::cbrt (juce::jlimit (0.0, 1.0, when / longest)) * plot().getWidth(); }
    double secondsAt (float x) const { return longest * std::pow (juce::jlimit (0.0, 1.0, (double) ((x - plot().getX()) / plot().getWidth())), 3.0); }

    juce::Point<float> handle (Part p) const
    {
        const double start = shown.preDelayMs * 0.001;
        return p == Part::decay ? juce::Point<float> { xOf (start + shown.decay), yOf (-60.0) } : juce::Point<float> { xOf (start), yOf (0.0) };
    }

    Part at (juce::Point<float> where) const
    {
        for (const auto p : { Part::decay, Part::preDelay })
            if (handle (p).getDistanceFrom (where) < 14.0f)
                return p;

        return Part::none;
    }

    int index() const { return held == Part::decay ? decayIndex : preDelayIndex; }

    void hover (Part p)
    {
        if (std::exchange (over, p) != p)
        {
            setMouseCursor (p == Part::none ? juce::MouseCursor::NormalCursor : juce::MouseCursor::LeftRightResizeCursor);
            repaint();
        }
    }

    void timerCallback() override
    {
        const auto s = values.now();

        if (std::tie (s.preDelayMs, s.sizeMs, s.decay, s.early, s.lowDamp, s.highDamp)
            != std::tie (shown.preDelayMs, shown.sizeMs, shown.decay, shown.early, shown.lowDamp, shown.highDamp))
        {
            shown = s;
            repaint();
        }
    }

    StockPlugin& plugin;
    const Values values;
    const int decayIndex, preDelayIndex;
    Settings shown = values.now();
    Part held = Part::none, over = Part::none;
    float grabbedAt = 0.0f;
};
} // namespace taw::stock::reverb
