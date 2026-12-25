#pragma once

#include "Dsp.h"
#include "StockEditor.h"

#include <functional>

namespace taw::stock::compressor
{
// Left to right: the transfer curve with a dot for the level now, the last five seconds of level
// and reduction, and a reduction meter. Dragging in the curve or the history moves the threshold.
class Display final : public juce::Component, private juce::Timer
{
public:
    Display (StockPlugin& p, const History& h, std::function<Settings()> s, std::function<bool()> k)
        : plugin (p), history (h), settings (std::move (s)), keyConnected (std::move (k)), threshold (p.indexOf ("threshold")),
          written (h.written() - juce::jmin (h.written(), (juce::uint32) 8)) // so it opens showing the latest
    {
        setTitle ("Curve and reduction");
        startTimerHz (30);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (8).toFloat();
        area.removeFromTop (16.0f); // captions
        curveArea = area.removeFromLeft (area.getHeight());
        area.removeFromLeft (30.0f); // the history's numbers
        meterArea = area.removeFromRight (44.0f).withTrimmedLeft (4.0f).withTrimmedRight (26.0f);
        historyArea = area;
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (colours::panel);
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 5.0f);
        const auto s = settings();
        paintCurve (g, s);
        paintHistory (g, s);
        paintMeter (g);
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        setMouseCursor (inHistory (e) ? juce::MouseCursor::UpDownResizeCursor
                        : inCurve (e) ? juce::MouseCursor::LeftRightResizeCursor
                                      : juce::MouseCursor::NormalCursor);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        grabbed = inCurve (e) ? Grab::curve : inHistory (e) ? Grab::history : Grab::none;
        started = plugin.get (threshold);

        if (auto* editor = findParentComponentOfClass<StockEditor>())
        {
            if (grabbed != Grab::none)
                editor->focusParam (threshold); // so the arrows go on from here
            else
                editor->grabKeyboardFocus();
        }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (grabbed == Grab::none)
            return;

        if (! std::exchange (dragging, true))
            plugin.beginDrag (threshold);

        const auto moved = grabbed == Grab::curve ? (float) e.getDistanceFromDragStartX() / curveArea.getWidth()
                                                  : (float) -e.getDistanceFromDragStartY() / historyArea.getHeight();
        plugin.set (threshold, started + moved * (top - bottom) * (e.mods.isShiftDown() ? 0.2f : 1.0f));
        repaint();
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (std::exchange (dragging, false))
            plugin.endDrag (threshold);
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (inCurve (e) || inHistory (e))
            plugin.set (threshold, plugin.params()[(size_t) threshold].def);
    }

private:
    enum class Grab { none, curve, history };
    static constexpr float bottom = -60.0f, top = 6.0f;  // the level scale, dB
    static constexpr float mostReduction = 24.0f;        // the reduction scale
    static constexpr int columns = 500;                  // of 10 ms

    bool inCurve (const juce::MouseEvent& e) const { return curveArea.contains (e.getMouseDownPosition().toFloat()); }
    bool inHistory (const juce::MouseEvent& e) const { return historyArea.contains (e.getMouseDownPosition().toFloat()); }
    static float up (juce::Rectangle<float> r, float db) { return juce::jmap (juce::jlimit (bottom, top, db), bottom, top, r.getBottom(), r.getY()); }
    static float across (juce::Rectangle<float> r, float db) { return juce::jmap (juce::jlimit (bottom, top, db), bottom, top, r.getX(), r.getRight()); }
    static float down (juce::Rectangle<float> r, float reductionDb) { return r.getY() + r.getHeight() * juce::jlimit (0.0f, 1.0f, reductionDb / mostReduction); }

    void timerCallback() override
    {
        const auto now = history.written();
        const auto fresh = now - written;
        still = fresh == 0 ? juce::jmin (still + 1, 1000) : 0;

        // The host stopped calling: nothing is being turned down now.
        if (still > 20)
            level = Compressor::silenceDb, reduction = 0.0f;
        else if (fresh > 0)
        {
            level = Compressor::silenceDb, reduction = 0.0f;

            for (auto i = now - juce::jmin (fresh, (juce::uint32) 8); i != now; ++i)
                level = juce::jmax (level, history.level (i)), reduction = juce::jmax (reduction, history.reduction (i));
        }

        written = now;
        repaint();
    }

    void caption (juce::Graphics& g, juce::Rectangle<float> over, const juce::String& text, juce::Justification where, juce::Colour colour) const
    {
        g.setColour (colour);
        g.setFont (uiFont (11.0f));
        g.drawText (text, over.withHeight (15.0f).translated (0.0f, -17.0f), where);
    }

    void paintCurve (juce::Graphics& g, const Settings& s) const
    {
        const auto r = curveArea;
        g.setColour (colours::background);
        g.fillRect (r);

        // The knee, shaded.
        if (s.curve.knee > 0.0f)
        {
            g.setColour (colours::line.withAlpha (0.45f));
            g.fillRect (juce::Rectangle<float>::leftTopRightBottom (across (r, s.curve.threshold - 0.5f * s.curve.knee), r.getY(),
                                                                    across (r, s.curve.threshold + 0.5f * s.curve.knee), r.getBottom()));
        }

        g.setColour (colours::line);

        for (float db = -48.0f; db <= 0.0f; db += 12.0f)
        {
            g.drawHorizontalLine (juce::roundToInt (up (r, db)), r.getX(), r.getRight());
            g.drawVerticalLine (juce::roundToInt (across (r, db)), r.getY(), r.getBottom());
        }

        g.setColour (colours::dim.withAlpha (0.6f));
        g.drawLine ({ r.getBottomLeft(), r.getTopRight() }, 1.0f);
        g.setColour (colours::accent.withAlpha (0.7f));
        g.drawLine (across (r, s.curve.threshold), r.getY(), across (r, s.curve.threshold), r.getBottom(), 1.0f);

        juce::Path line;

        for (float x = 0.0f; x <= r.getWidth(); x += 1.0f)
        {
            const float in = juce::jmap (x, 0.0f, r.getWidth(), bottom, top), y = up (r, in - s.curve.reduction (in));
            x > 0.0f ? line.lineTo (r.getX() + x, y) : line.startNewSubPath (r.getX() + x, y);
        }

        g.setColour (colours::text);
        g.strokePath (line, juce::PathStrokeType (2.0f));

        // Where the sound is now: off the curve while the attack or release is catching up.
        if (level > bottom)
        {
            const juce::Point<float> dot (across (r, level), up (r, level - reduction));
            g.setColour (colours::background);
            g.fillEllipse (juce::Rectangle<float> (13.0f, 13.0f).withCentre (dot));
            g.setColour (colours::accent);
            g.fillEllipse (juce::Rectangle<float> (9.0f, 9.0f).withCentre (dot));
        }

        g.setColour (colours::line);
        g.drawRect (r, 1.0f);
        caption (g, r, "threshold " + plugin.textOf (threshold), juce::Justification::centredLeft, colours::dim);

        if (s.autoMakeup)
            caption (g, r, s.external ? juce::String ("auto: internal only") : "auto +" + juce::String (s.curve.autoMakeup(), 1) + " dB",
                     juce::Justification::centredRight, colours::dim);
    }

    void paintHistory (juce::Graphics& g, const Settings& s) const
    {
        const auto r = historyArea;
        g.setColour (colours::background);
        g.fillRect (r);
        g.setFont (uiFont (10.0f));

        for (float db = -48.0f; db <= 0.0f; db += 12.0f)
        {
            const auto y = up (r, db);
            g.setColour (colours::line);
            g.drawHorizontalLine (juce::roundToInt (y), r.getX(), r.getRight());
            g.setColour (colours::dim);
            g.drawText (juce::String (juce::roundToInt (db)), juce::Rectangle<float> (r.getX() - 28.0f, y - 6.0f, 24.0f, 12.0f), juce::Justification::centredRight);
        }

        const auto now = history.written();
        const int have = (int) juce::jmin (now, (juce::uint32) columns);

        if (have > 1)
        {
            juce::Path heard, turned;

            for (int i = 0; i < have; ++i)
            {
                const auto at = now - (juce::uint32) have + (juce::uint32) i;
                const float x = r.getRight() - r.getWidth() * (float) (have - 1 - i) / (float) (columns - 1);

                if (i == 0)
                {
                    heard.startNewSubPath (x, r.getBottom());
                    turned.startNewSubPath (x, down (r, history.reduction (at)));
                }

                heard.lineTo (x, up (r, history.level (at)));
                turned.lineTo (x, down (r, history.reduction (at)));
            }

            heard.lineTo (r.getBottomRight());
            heard.closeSubPath();
            g.setColour (colours::dim.withAlpha (0.45f));
            g.fillPath (heard);
            g.setColour (colours::accent);
            g.strokePath (turned, juce::PathStrokeType (1.5f));
        }

        const auto y = up (r, s.curve.threshold);
        const float dashes[] { 5.0f, 4.0f };
        g.setColour (colours::accent.withAlpha (0.7f));
        g.drawDashedLine ({ r.getX(), y, r.getRight(), y }, dashes, 2, 1.0f);
        g.setColour (colours::line);
        g.drawRect (r, 1.0f);

        caption (g, r, s.external ? "sidechain level" : "input level", juce::Justification::centredLeft, colours::dim);
        caption (g, r.withTrimmedRight (6.0f), "gain reduction", juce::Justification::centredRight, colours::accent);

        if (s.external && ! keyConnected())
        {
            const auto box = r.withSizeKeepingCentre (juce::jmin (r.getWidth() - 8.0f, 330.0f), 40.0f);
            g.setColour (colours::panel);
            g.fillRoundedRectangle (box, 4.0f);
            g.setColour (colours::text);
            g.setFont (uiFont (13.0f, true));
            g.drawText ("no sidechain connected", box.withTrimmedBottom (18.0f), juce::Justification::centred);
            g.setColour (colours::dim);
            g.setFont (uiFont (11.0f));
            g.drawText ("nothing is turned down until the host sends one", box.withTrimmedTop (20.0f), juce::Justification::centredTop);
        }
    }

    void paintMeter (juce::Graphics& g) const
    {
        const auto r = meterArea;
        g.setColour (colours::background);
        g.fillRect (r);
        g.setColour (colours::accent);
        g.fillRect (r.withBottom (down (r, reduction)));
        g.setColour (colours::line);
        g.drawRect (r, 1.0f);
        g.setFont (uiFont (10.0f));
        g.setColour (colours::dim);

        for (float db = 0.0f; db <= mostReduction; db += 6.0f)
        {
            const auto y = juce::jlimit (r.getY() + 5.0f, r.getBottom() - 5.0f, down (r, db));
            g.drawText (juce::String (juce::roundToInt (db)), juce::Rectangle<float> (r.getRight() + 4.0f, y - 6.0f, 20.0f, 12.0f), juce::Justification::centredLeft);
        }

        g.setColour (colours::text);
        g.setFont (uiFont (11.0f));
        g.drawText (juce::String (reduction > 0.05f ? -reduction : 0.0f, 1), juce::Rectangle<float> (r.getX() - 4.0f, r.getY() - 17.0f, 46.0f, 15.0f), juce::Justification::centredLeft);
    }

    StockPlugin& plugin;
    const History& history;
    const std::function<Settings()> settings;
    const std::function<bool()> keyConnected;
    const int threshold;
    juce::Rectangle<float> curveArea, historyArea, meterArea;
    juce::uint32 written = 0;
    int still = 0; // timer calls since the audio last moved
    float level = Compressor::silenceDb, reduction = 0.0f;
    Grab grabbed = Grab::none;
    bool dragging = false;
    float started = 0.0f;
};
} // namespace taw::stock::compressor
