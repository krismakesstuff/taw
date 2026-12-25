#pragma once

#include "StockEditor.h"

#include <array>
#include <atomic>

namespace taw::stock
{
// What the limiter did, a column every 20 ms. The audio thread writes and any window reads: only
// atomics, and a column read while it's written is wrong for one frame of the picture at most.
class LimiterHistory
{
public:
    static constexpr int size = 512, perSecond = 50;

    struct Column
    {
        float in = 0.0f, out = 0.0f, gain = 1.0f;
    };

    void add (const Column& c)
    {
        const auto n = count.load (std::memory_order_relaxed);
        auto& to = columns[n % (unsigned) size];
        to.in.store (c.in, std::memory_order_relaxed);
        to.out.store (c.out, std::memory_order_relaxed);
        to.gain.store (c.gain, std::memory_order_relaxed);
        count.store (n + 1, std::memory_order_release);
    }

    // back: 0 is the newest. Silence before there was anything.
    Column get (unsigned newest, int back) const
    {
        const auto& from = columns[(newest - 1u - (unsigned) back) % (unsigned) size];
        return { from.in.load (std::memory_order_relaxed), from.out.load (std::memory_order_relaxed), from.gain.load (std::memory_order_relaxed) };
    }

    unsigned written() const { return count.load (std::memory_order_acquire); }

    // The lowest gain since it was reset.
    void lower (float gain)
    {
        if (gain < lowest.load (std::memory_order_relaxed))
            lowest.store (gain, std::memory_order_relaxed);
    }

    float lowestGain() const { return lowest.load (std::memory_order_relaxed); }
    void resetLowest() { lowest.store (1.0f, std::memory_order_relaxed); }

private:
    struct Stored
    {
        std::atomic<float> in { 0.0f }, out { 0.0f }, gain { 1.0f };
    };

    std::array<Stored, (size_t) size> columns;
    std::atomic<unsigned> count { 0 };
    std::atomic<float> lowest { 1.0f };
};

// The last seconds, scrolling: the input's peaks (after the input gain) behind the output's, and
// the gain reduction hanging from the top. The ceiling's line can be dragged.
class LimiterDisplay final : public juce::Component, private juce::Timer
{
public:
    LimiterDisplay (StockPlugin& p, LimiterHistory& h) : plugin (p), history (h), ceiling (p.indexOf ("ceiling"))
    {
        setTitle ("Gain reduction");
        startTimerHz (30);
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (colours::panel);
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 5.0f);
        paintGraph (g);
        paintNumbers (g);
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        const bool line = overLine (e.position), numbers = maxArea().contains (e.getPosition());
        setMouseCursor (line ? juce::MouseCursor::UpDownResizeCursor : numbers ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (auto* editor = findParentComponentOfClass<StockEditor>())
            editor->focusParam (ceiling); // the keys go on from here

        if (maxArea().contains (e.getPosition()))
            history.resetLowest();
        else if (overLine (e.position) && e.mods.isPopupMenu())
            plugin.set (ceiling, plugin.params()[(size_t) ceiling].def);
        else if (overLine (e.position))
        {
            dragging = true;
            grabbed = e.position.y - yOf (plugin.get (ceiling));
            plugin.beginDrag (ceiling);
        }

        repaint();
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (dragging)
            plugin.set (ceiling, dbAt (e.position.y - grabbed));

        repaint();
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (std::exchange (dragging, false))
            plugin.endDrag (ceiling);
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (overLine (e.position))
            plugin.set (ceiling, plugin.params()[(size_t) ceiling].def);
    }

private:
    static constexpr float top = 12.0f, bottom = -36.0f; // dB
    static constexpr int numbersW = 128;

    static float toDb (float gain) { return juce::Decibels::gainToDecibels (gain, -100.0f); }
    static juce::String dbText (float db) { return db <= -99.0f ? juce::String ("-inf") : juce::String (std::abs (db) < 0.05f ? 0.0f : db, 1); }

    juce::Rectangle<int> graph() const { return getLocalBounds().withTrimmedRight (numbersW).withTrimmedLeft (30).reduced (4, 6); }
    juce::Rectangle<int> maxArea() const { return getLocalBounds().removeFromRight (numbersW).withHeight (76).reduced (6, 6); }

    float yOf (float db) const
    {
        const auto a = graph().toFloat();
        return juce::jmap (juce::jlimit (bottom, top, db), top, bottom, a.getY(), a.getBottom());
    }

    float dbAt (float y) const
    {
        const auto a = graph().toFloat();
        return juce::jmap (y, a.getY(), a.getBottom(), top, bottom);
    }

    bool overLine (juce::Point<float> p) const
    {
        return dragging || (graph().toFloat().expanded (4.0f).contains (p) && std::abs (p.y - yOf (plugin.get (ceiling))) < 7.0f);
    }

    void paintGraph (juce::Graphics& g) const
    {
        const auto a = graph().toFloat();
        g.setColour (colours::background);
        g.fillRect (a);
        g.setFont (uiFont (10.0f));

        for (int db = 12; db >= -36; db -= 12)
        {
            const float y = yOf ((float) db);
            g.setColour (colours::line);
            g.drawHorizontalLine (juce::roundToInt (y), a.getX(), a.getRight());
            g.setColour (colours::dim);
            g.drawText (juce::String (db), juce::Rectangle<float> (0.0f, y - 6.0f, a.getX() - 5.0f, 12.0f), juce::Justification::centredRight);
        }

        // One column every 2 pixels.
        constexpr float step = 2.0f;
        const int n = juce::jmin (LimiterHistory::size - 1, (int) (a.getWidth() / step));
        const auto newest = history.written();
        juce::Path in, out, down;
        in.startNewSubPath (a.getRight(), a.getBottom());
        out.startNewSubPath (a.getRight(), a.getBottom());
        down.startNewSubPath (a.getRight(), a.getY());

        for (int i = 0; i < n; ++i)
        {
            const auto c = history.get (newest, i);
            const float x = a.getRight() - (float) i * step;
            in.lineTo (x, yOf (toDb (c.in)));
            out.lineTo (x, yOf (toDb (c.out)));
            down.lineTo (x, yOf (top + toDb (c.gain))); // the same dB to a pixel, from the top
        }

        const float left = a.getRight() - (float) (n - 1) * step;
        const juce::Graphics::ScopedSaveState state (g);
        g.reduceClipRegion (graph());

        const auto fill = [&] (juce::Path& p, float y, juce::Colour c)
        {
            p.lineTo (left, y);
            p.closeSubPath();
            g.setColour (c);
            g.fillPath (p);
        };

        fill (in, a.getBottom(), colours::dim.withAlpha (0.45f));
        fill (out, a.getBottom(), colours::good.withAlpha (0.55f));
        fill (down, a.getY(), colours::accent.withAlpha (0.75f));

        const float y = yOf (plugin.get (ceiling));
        g.setColour (colours::text);
        g.fillRect (a.getX(), y - (dragging ? 1.0f : 0.5f), a.getWidth(), dragging ? 2.0f : 1.0f);
        g.setFont (uiFont (11.0f, true));
        // Under the line, on a patch of its own so the sound behind doesn't hide it.
        const auto label = juce::Rectangle<float> (a.getX() + 6.0f, y + 3.0f, 92.0f, 15.0f);
        g.setColour (colours::background.withAlpha (0.8f));
        g.fillRoundedRectangle (label, 3.0f);
        g.setColour (colours::text);
        g.drawText ("Ceiling " + plugin.textOf (ceiling), label, juce::Justification::centred);
    }

    void paintNumbers (juce::Graphics& g) const
    {
        const auto big = maxArea();
        g.setColour (colours::background);
        g.fillRoundedRectangle (big.toFloat(), 4.0f);
        auto area = big.reduced (4, 5);
        g.setFont (uiFont (11.0f));
        g.setColour (colours::dim);
        g.drawText ("Max reduction", area.removeFromTop (13), juce::Justification::centred);
        g.drawText ("click to reset", area.removeFromBottom (13), juce::Justification::centred);
        g.setFont (uiFont (21.0f, true));
        g.setColour (colours::accent);
        const auto most = -toDb (history.lowestGain());
        g.drawText (juce::String (most < 0.05f ? 0.0f : most, 1) + " dB", area, juce::Justification::centred);

        // The peaks of the last second.
        float in = 0.0f, out = 0.0f, gain = 1.0f;
        const auto newest = history.written();

        for (int i = 0; i < LimiterHistory::perSecond; ++i)
        {
            const auto c = history.get (newest, i);
            in = juce::jmax (in, c.in), out = juce::jmax (out, c.out), gain = juce::jmin (gain, c.gain);
        }

        auto rows = getLocalBounds().removeFromRight (numbersW).withTrimmedTop (82).reduced (12, 0);
        const auto now = -toDb (gain);
        const std::pair<const char*, std::pair<juce::String, juce::Colour>> lines[] {
            { "Input", { dbText (toDb (in)), colours::text } },
            { "Output", { dbText (toDb (out)), colours::good } },
            { "Reduction", { juce::String (now < 0.05f ? 0.0f : now, 1), colours::accent } }
        };

        for (const auto& [name, value] : lines)
        {
            auto row = rows.removeFromTop (22);
            g.setFont (uiFont (12.0f));
            g.setColour (colours::dim);
            g.drawText (name, row, juce::Justification::centredLeft);
            g.setFont (uiFont (13.0f, true));
            g.setColour (value.second);
            g.drawText (value.first, row, juce::Justification::centredRight);
        }
    }

    void timerCallback() override
    {
        // Still, unless something moved.
        const auto n = history.written();
        const auto c = plugin.get (ceiling), l = history.lowestGain();

        if (n != seen || ! juce::exactlyEqual (c, seenCeiling) || ! juce::exactlyEqual (l, seenLowest))
        {
            seen = n, seenCeiling = c, seenLowest = l;
            repaint();
        }
    }

    StockPlugin& plugin;
    LimiterHistory& history;
    const int ceiling;
    bool dragging = false;
    float grabbed = 0.0f;
    unsigned seen = 0;
    float seenCeiling = 0.0f, seenLowest = 0.0f;
};
} // namespace taw::stock
