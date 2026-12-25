#pragma once

#include "Dsp.h"
#include "StockEditor.h"

namespace taw::stock
{
// The repeats along a line of time: left above it, right below, as high as they are loud (48 dB
// from top to bottom) and darker as the filters take more off each time round. The words along the
// top say what sets the times. Dragging a side's first repeat sets its time, or its division.
class DelayDisplay final : public juce::Component, public juce::SettableTooltipClient, private juce::Timer
{
public:
    // hostTempo: 0 when there is none.
    DelayDisplay (StockPlugin& p, const std::atomic<float>& hostTempo) : plugin (p), tempo (hostTempo)
    {
        setTitle ("Repeats");
        timerCallback();
        startTimerHz (30);
    }

    void paint (juce::Graphics& g) override
    {
        const auto area = getLocalBounds().toFloat();
        g.setColour (colours::panel);
        g.fillRoundedRectangle (area, 5.0f);
        drawWords (g);
        drawTime (g);

        for (int side = 0; side < 2; ++side)
            drawSide (g, side);
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        const auto over = sideAt (e.position);
        setMouseCursor (over >= 0 ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::NormalCursor);

        if (std::exchange (hover, over) != over)
            repaint();
    }

    void mouseExit (const juce::MouseEvent&) override
    {
        if (std::exchange (hover, -1) >= 0)
            repaint();
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        dragSide = sideAt (e.position);

        if (dragSide < 0)
        {
            if (auto* parent = getParentComponent())
                parent->mouseDown (e.getEventRelativeTo (parent)); // the keyboard, as anywhere in the window

            return;
        }

        dragIndex = parameterFor (dragSide);
        dragOffset = xAt (view.first[(size_t) dragSide]) - e.position.x;

        if (auto* editor = findParentComponentOfClass<StockEditor>())
            editor->focusParam (dragIndex);

        plugin.beginDrag (dragIndex);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (dragSide < 0)
            return;

        // The span stays as it was when the drag began, so the repeat stays under the mouse.
        auto seconds = (double) (e.position.x + dragOffset - originX()) / (double) plotWidth() * view.span;

        if (dragSide == 1 && view.pingPong) // the right's first comes after the left's
            seconds = view.linked ? seconds * 0.5 : seconds - view.time[0];

        seconds = juce::jlimit (delay::shortest, delay::longest, seconds);

        if (! view.synced)
            plugin.set (dragIndex, (float) (seconds * 1000.0));
        else
            plugin.set (dragIndex, (float) nearest (seconds));

        timerCallback();
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (std::exchange (dragSide, -1) >= 0)
            plugin.endDrag (dragIndex);

        timerCallback();
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (const auto side = sideAt (e.position); side >= 0)
            plugin.set (parameterFor (side), plugin.params()[(size_t) parameterFor (side)].def);
    }

private:
    // All that's drawn, worked out from the parameters and the tempo.
    struct View
    {
        bool synced = true, linked = true, pingPong = false, hosted = false;
        double bpm = delay::tempoWithoutHost, span = 2.0;
        std::array<double, 2> time {}, first {}; // each side's time; when its first repeat is
        std::array<bool, 2> held {};             // the division is longer than fits
        double feedback = 0.0, lowCut = 0.0, highCut = 0.0;

        bool operator== (const View& o) const
        {
            return synced == o.synced && linked == o.linked && pingPong == o.pingPong && hosted == o.hosted && held == o.held
                && same (bpm, o.bpm) && same (span, o.span) && same (time[0], o.time[0]) && same (time[1], o.time[1])
                && same (feedback, o.feedback) && same (lowCut, o.lowCut) && same (highCut, o.highCut);
        }

        static bool same (double a, double b) { return juce::exactlyEqual (a, b); }
    };

    static constexpr float wordsH = 22.0f, labelH = 13.0f, axisH = 15.0f, edge = 34.0f;
    static constexpr double range = 48.0; // dB, the height of a side

    float value (const char* id) const { return plugin.get (plugin.indexOf (id)); }

    void timerCallback() override
    {
        View v;
        const auto bpm = (double) tempo.load();
        v.hosted = bpm > 0.0;
        v.bpm = v.hosted ? bpm : delay::tempoWithoutHost;
        v.synced = value ("sync") >= 0.5f;
        v.linked = value ("link") >= 0.5f;
        v.pingPong = value ("mode") >= 0.5f;
        v.feedback = (double) value ("feedback") * 0.01;
        v.lowCut = (double) value ("low_cut");
        v.highCut = (double) value ("high_cut");

        for (size_t side = 0; side < 2; ++side)
        {
            const bool right = side == 1 && ! v.linked;
            const auto division = juce::roundToInt (value (right ? "div_r" : "div_l"));
            v.time[side] = v.synced ? delay::secondsFor (division, v.bpm) : (double) value (right ? "time_r" : "time_l") * 0.001;
            v.held[side] = v.synced && delay::divisions[(size_t) division].beats * 60.0 / v.bpm > delay::longest;
        }

        v.first = { v.time[0], v.pingPong ? v.time[0] + v.time[1] : v.time[1] };

        // A round number of seconds with room for a few repeats: it changes in steps, so a repeat
        // moves when its time does.
        const auto most = std::max (v.time[0], v.time[1]) * 4.5;
        v.span = 0.01;

        for (int i = 0; v.span < most; ++i)
            v.span *= i % 3 == 1 ? 2.5 : 2.0;

        if (dragSide >= 0)
            v.span = view.span;

        if (! (v == view))
        {
            view = v;
            repaint();
        }
    }

    float originX() const { return edge; }
    float plotWidth() const { return (float) getWidth() - edge - 14.0f; }
    float xAt (double seconds) const { return originX() + (float) (seconds / view.span) * plotWidth(); }
    float middle() const { return wordsH + ((float) getHeight() - wordsH) * 0.5f; }
    float laneH() const { return ((float) getHeight() - wordsH - axisH) * 0.5f - labelH - 9.0f; }

    int parameterFor (int side) const
    {
        const bool right = side == 1 && ! view.linked;
        return plugin.indexOf (view.synced ? (right ? "div_r" : "div_l") : (right ? "time_r" : "time_l"));
    }

    int sideAt (juce::Point<float> p) const
    {
        if (p.y < wordsH)
            return -1;

        const int side = p.y < middle() ? 0 : 1;
        return std::abs (p.x - xAt (view.first[(size_t) side])) <= 8.0f ? side : -1;
    }

    int nearest (double seconds) const
    {
        int best = 0;
        double least = 1.0e9;

        for (int i = 0; i < (int) delay::divisions.size(); ++i)
            if (const auto off = std::abs (std::log (delay::secondsFor (i, view.bpm) / seconds)); off < least)
                least = off, best = i;

        return best;
    }

    static juce::String asTime (double seconds)
    {
        const auto ms = seconds * 1000.0;
        return ms >= 1000.0 ? juce::String (seconds, 2) + " s" : juce::String (ms, ms < 100.0 ? 1 : 0) + " ms";
    }

    static juce::String dot() { return juce::String::fromUTF8 (" \xc2\xb7 "); }

    // "1/8d, 375 ms"; with sync off the time comes first, and the note only if it's one within 1%.
    juce::String says (size_t side) const
    {
        const auto n = (size_t) nearest (view.time[side]);
        const juce::String note (delay::divisions[n].name);
        const auto time = asTime (view.time[side]);

        if (view.synced)
            return plugin.textOf (plugin.indexOf (side == 1 && ! view.linked ? "div_r" : "div_l")) + ", " + time + (view.held[side] ? " (the longest)" : "");

        const auto off = std::abs (delay::secondsFor ((int) n, view.bpm) / view.time[side] - 1.0);
        return time + (off < 0.01 ? ", " + note : juce::String());
    }

    void drawWords (juce::Graphics& g) const
    {
        auto line = getLocalBounds().toFloat().withHeight (wordsH).reduced (10.0f, 0.0f);
        const auto bpm = juce::String (view.bpm, 1) + " bpm" + (view.hosted ? "" : " (no tempo from the host)");
        g.setFont (uiFont (12.0f, true));
        g.setColour (colours::accent);
        g.drawText (view.synced ? "Divisions set the times" : "Milliseconds set the times", line.removeFromLeft (166.0f), juce::Justification::centredLeft);
        g.setFont (uiFont (12.0f));
        g.setColour (colours::dim);
        g.drawText ((view.synced ? "Sync on" : "Sync off") + dot() + bpm, line, juce::Justification::centredLeft);

        const auto each = view.feedback <= 0.0 ? juce::String ("one repeat")
                        : view.feedback >= 1.0 ? juce::String (view.feedback > 1.0 ? "repeats build up to a limit" : "repeats never fade")
                                               : juce::String (20.0 * std::log10 (view.feedback), 1) + " dB a repeat";
        const auto width = juce::GlyphArrangement::getStringWidth (uiFont (12.0f), each) + 2.0f;
        g.setColour (view.feedback >= 1.0 ? colours::bad : colours::dim);
        g.drawText (each, line.removeFromRight (width), juce::Justification::centredRight);

        if (view.linked)
        {
            g.setColour (colours::dim);
            g.drawText ("Right follows left" + dot(), line, juce::Justification::centredRight);
        }
    }

    void drawTime (juce::Graphics& g) const
    {
        const auto y = middle();

        // Beats, when they mean something and there's room.
        if (const auto beat = 60.0 / view.bpm; view.synced && (float) (beat / view.span) * plotWidth() > 12.0f)
        {
            g.setColour (colours::line.withAlpha (0.55f));

            for (int i = 1; i * beat < view.span; ++i)
                g.fillRect (xAt (i * beat), wordsH + 2.0f, 1.0f, (float) getHeight() - wordsH - 6.0f);
        }

        g.setColour (colours::background);
        g.fillRect (4.0f, y - axisH * 0.5f, (float) getWidth() - 8.0f, axisH);
        g.setFont (uiFont (10.0f));
        g.setColour (colours::dim);

        for (int i = 0; i <= 5; ++i)
        {
            const auto t = view.span * i / 5.0;
            const auto x = xAt (t);
            const auto width = 60.0f;
            const auto left = juce::jmin (x - width * 0.5f, (float) getWidth() - 6.0f - width);
            g.drawText (i == 0 ? "0" : asTime (t), juce::Rectangle<float> (left, y - axisH * 0.5f, width, axisH),
                        i == 5 ? juce::Justification::centredRight : juce::Justification::centred);
        }

        g.setFont (uiFont (12.0f, true));
        g.drawText ("L", juce::Rectangle<float> (8.0f, y - axisH * 0.5f - 18.0f, 14.0f, 16.0f), juce::Justification::centredLeft);
        g.drawText ("R", juce::Rectangle<float> (8.0f, y + axisH * 0.5f + 2.0f, 14.0f, 16.0f), juce::Justification::centredLeft);
    }

    // How bright what's left is after the filters n times over: 1 all of it, 0 none. The octaves
    // between the points where n passes have taken off 3 dB, out of the ten there are.
    float brightness (int n) const
    {
        const auto shift = std::pow (std::pow (2.0, 1.0 / n) - 1.0, 0.25);
        const auto high = view.highCut >= 19990.0 ? 20000.0 : view.highCut * shift, low = view.lowCut <= 20.01 ? 20.0 : view.lowCut / shift;
        return (float) juce::jlimit (0.0, 1.0, std::log2 (high / low) / std::log2 (1000.0));
    }

    void drawSide (juce::Graphics& g, int side) const
    {
        const bool up = side == 0;
        const auto base = middle() + (up ? -1.0f : 1.0f) * (axisH * 0.5f + 1.0f);
        const auto s = (size_t) side;
        const auto every = view.pingPong ? view.time[0] + view.time[1] : view.time[s];
        const auto passes = view.pingPong ? 2 : 1;                // round the loop, between this side's repeats
        const auto lossDb = view.feedback > 0.0 ? 20.0 * std::log10 (view.feedback) : -1000.0;
        float labelled = 0.0f; // where the last label ends

        for (int i = 0; i < 400; ++i)
        {
            const auto t = view.first[s] + i * every;
            const auto pass = i * passes + (view.pingPong && side == 1 ? 1 : 0); // times fed back
            const auto db = juce::jmin (0.0, pass == 0 ? 0.0 : pass * lossDb);

            // The first stays, so there's always something to take hold of.
            if (t > view.span * 1.002 || (i > 0 && db <= -range))
                break;

            const auto x = xAt (t);
            const auto h = juce::jmax (4.0f, laneH() * (float) (1.0 + db / range));
            const juce::Rectangle<float> bar (x - 2.0f, up ? base - h : base, 4.0f, h);
            const auto bright = brightness (pass + 1);
            const bool held = i == 0 && (hover == side || dragSide == side);

            g.setColour (held ? colours::text : colours::background.interpolatedWith (colours::accent, 0.2f + 0.8f * juce::jlimit (0.0f, 1.0f, (bright - 0.05f) / 0.6f)));
            g.fillRoundedRectangle (bar, 1.5f);

            if (i == 0) // a handle
                g.fillEllipse (juce::Rectangle<float> (9.0f, 9.0f).withCentre ({ x, up ? bar.getY() : bar.getBottom() }));

            const auto text = i == 0 ? says (s) : asTime (t);
            const auto font = uiFont (i == 0 ? 12.0f : 10.0f, i == 0);
            const auto width = juce::GlyphArrangement::getStringWidth (font, text) + 6.0f;
            const auto left = juce::jmax (i == 0 ? 24.0f : 0.0f, x - width * 0.5f);

            if (left < labelled + 4.0f || left + width > (float) getWidth() - 4.0f)
                continue;

            labelled = left + width;
            g.setFont (font);
            g.setColour (i == 0 ? colours::text : colours::dim);
            const auto gapToBar = i == 0 ? 6.0f : 2.0f;
            g.drawText (text, juce::Rectangle<float> (left, up ? bar.getY() - labelH - gapToBar + 1.0f : bar.getBottom() + gapToBar - 1.0f, width, labelH), juce::Justification::centred);
        }
    }

    StockPlugin& plugin;
    const std::atomic<float>& tempo;
    View view;
    int hover = -1, dragSide = -1, dragIndex = 0;
    float dragOffset = 0.0f;
};
} // namespace taw::stock
