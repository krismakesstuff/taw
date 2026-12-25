#pragma once

#include "Dsp.h"
#include "StockEditor.h"

// The picture above the controls. Left: the whole wavetable, a line a frame from the first to the
// last, with the grains sounding now over it, each where it's reading (across) and panned (left at
// the top, right at the bottom); dragging across sets Position. Right: the wave at Position.
namespace taw::grain
{
class Display final : public juce::Component, private juce::Timer
{
public:
    Display (stock::StockPlugin& p, const Bank& b, const Snapshot& s)
        : plugin (p), bank (b), snapshot (s), table (p.indexOf ("table")), position (p.indexOf ("position")), spread (p.indexOf ("pos_spread"))
    {
        setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
        startTimerHz (30);
    }

    void resized() override
    {
        auto area = getLocalBounds();
        wave = area.removeFromRight (240);
        area.removeFromRight (8);
        field = area;
        backdrop = {};
    }

    void paint (juce::Graphics& g) override
    {
        using namespace stock;
        const auto& t = bank[tableShown];
        g.setColour (colours::panel);
        g.fillRoundedRectangle (field.toFloat(), 5.0f);
        g.fillRoundedRectangle (wave.toFloat(), 5.0f);

        const float scale = g.getInternalContext().getPhysicalPixelScaleFactor();

        if (backdrop.isNull() || ! juce::approximatelyEqual (scale, backdropScale))
            drawBackdrop (t, scale);

        g.drawImage (backdrop, field.toFloat());

        // The spread grains start in, the knob, and where the modulations have it.
        const auto in = across();
        const float x = in.getX() + shown * in.getWidth();
        {
            const juce::Graphics::ScopedSaveState state (g);
            g.reduceClipRegion (in.toNearestInt());
            const float wide = spreadShown * in.getWidth();
            g.setColour (colours::accent.withAlpha (0.10f));
            g.fillRect (juce::Rectangle<float> (x - wide, in.getY(), wide * 2.0f, in.getHeight()));
        }

        g.setColour (colours::accent);
        g.fillRect (x - 0.75f, in.getY(), 1.5f, in.getHeight());

        if (live >= 0.0f && std::abs (live - shown) > 0.002f)
        {
            g.setColour (colours::text.withAlpha (0.6f));
            g.fillRect (in.getX() + live * in.getWidth() - 0.5f, in.getY(), 1.0f, in.getHeight());
        }

        for (int i = 0, n = juce::jmin (Snapshot::most, snapshot.count.load (std::memory_order_acquire)); i < n; ++i)
        {
            const auto grain = Snapshot::unpack (snapshot.grains[(size_t) i].load (std::memory_order_relaxed));
            const float r = 2.0f + 3.5f * grain.level;
            const juce::Point<float> at (in.getX() + grain.position * in.getWidth(), in.getCentreY() + grain.pan * (in.getHeight() * 0.5f - 8.0f));
            const auto dot = juce::Rectangle<float> (r * 2.0f, r * 2.0f).withCentre (at);
            g.setColour ((grain.reversed ? colours::good : colours::accent).brighter (0.4f).withAlpha (juce::jlimit (0.0f, 1.0f, grain.level * 1.1f)));
            g.fillEllipse (dot);
        }

        g.setFont (uiFont (11.0f));
        g.setColour (colours::dim);
        g.drawText ("L", field.getX() + 5, field.getY() + 5, 12, 12, juce::Justification::centred);
        g.drawText ("R", field.getX() + 5, field.getBottom() - 17, 12, 12, juce::Justification::centred);

        drawWave (g, t);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        dragging = field.contains (e.getPosition());

        if (dragging)
        {
            plugin.beginDrag (position);
            mouseDrag (e);
        }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (dragging)
            plugin.set (position, 100.0f * juce::jlimit (0.0f, 1.0f, ((float) e.x - across().getX()) / across().getWidth()));
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (std::exchange (dragging, false))
            plugin.endDrag (position);
    }

private:
    juce::Rectangle<float> across() const { return field.toFloat().withTrimmedLeft (34.0f).withTrimmedRight (20.0f).reduced (0.0f, 6.0f); }

    // Each frame's cycle runs down the picture; the nearer frames, to the left, cover those behind.
    void drawBackdrop (const Bank::Table& t, float scale)
    {
        using namespace stock;
        backdropScale = scale;
        backdrop = juce::Image (juce::Image::ARGB, juce::jmax (1, juce::roundToInt ((float) field.getWidth() * scale)),
                                juce::jmax (1, juce::roundToInt ((float) field.getHeight() * scale)), true);
        juce::Graphics g (backdrop);
        g.addTransform (juce::AffineTransform::scale (scale));
        const auto in = across().translated ((float) -field.getX(), (float) -field.getY());
        const int lines = juce::jmin (32, t.frames);
        const float deep = juce::jmin (26.0f, 2.2f * in.getWidth() / (float) lines);

        for (int i = lines; --i >= 0;)
        {
            const float along = (float) i / (float) (lines - 1);
            const auto* points = t.picture.data() + juce::roundToInt (along * (float) (t.frames - 1)) * Bank::pictureSize;
            const float x = in.getX() + along * in.getWidth() - deep * 0.5f;
            juce::Path line;

            for (int k = 0; k < Bank::pictureSize; ++k)
            {
                const juce::Point<float> p (x + (points[k] * 0.5f + 0.5f) * deep, in.getY() + in.getHeight() * (float) k / (float) (Bank::pictureSize - 1));

                if (k == 0)
                    line.startNewSubPath (p);
                else
                    line.lineTo (p);
            }

            auto filled = line;
            filled.lineTo (x, in.getBottom());
            filled.lineTo (x, in.getY());
            filled.closeSubPath();
            g.setColour (colours::panel.withAlpha (0.8f));
            g.fillPath (filled);
            g.setColour (colours::dim.withAlpha (0.55f));
            g.strokePath (line, juce::PathStrokeType (1.0f));
        }
    }

    void drawWave (juce::Graphics& g, const Bank::Table& t) const
    {
        using namespace stock;
        const float at = (live >= 0.0f ? live : shown) * (float) (t.frames - 1);
        const int frame = juce::jlimit (0, t.frames - 2, (int) at);
        const float blend = at - (float) frame;
        const auto* a = t.picture.data() + frame * Bank::pictureSize;
        auto area = wave.reduced (10, 6);
        const auto title = area.removeFromTop (16);
        g.setFont (uiFont (12.0f, true));
        g.setColour (colours::accent);
        g.drawText (Bank::names()[tableShown], title, juce::Justification::centredLeft);
        g.setFont (uiFont (11.0f));
        g.setColour (colours::dim);
        g.drawText ("frame " + juce::String (juce::roundToInt (at) + 1) + " of " + juce::String (t.frames), title, juce::Justification::centredRight);

        const auto box = area.toFloat().reduced (0.0f, 6.0f);
        g.setColour (colours::line);
        g.drawHorizontalLine (juce::roundToInt (box.getCentreY()), box.getX(), box.getRight());
        juce::Path line;

        for (int k = 0; k <= Bank::pictureSize; ++k)
        {
            const int i = k % Bank::pictureSize;
            const float y = a[i] + (a[i + Bank::pictureSize] - a[i]) * blend;
            const juce::Point<float> p (box.getX() + box.getWidth() * (float) k / (float) Bank::pictureSize, box.getCentreY() - y * box.getHeight() * 0.48f);

            if (k == 0)
                line.startNewSubPath (p);
            else
                line.lineTo (p);
        }

        g.setColour (colours::text);
        g.strokePath (line, juce::PathStrokeType (1.6f));
    }

    void timerCallback() override
    {
        const int nowTable = juce::roundToInt (plugin.get (table));
        const float nowAt = plugin.get (position) * 0.01f, nowSpread = plugin.get (spread) * 0.01f, nowLive = snapshot.position.load (std::memory_order_relaxed);
        const int grains = snapshot.count.load (std::memory_order_relaxed);

        if (nowTable != tableShown)
            backdrop = {};

        // Still while nothing sounds and nothing has moved.
        if (grains > 0 || grainsShown > 0 || nowTable != tableShown || ! juce::exactlyEqual (nowAt, shown)
            || ! juce::exactlyEqual (nowSpread, spreadShown) || ! juce::exactlyEqual (nowLive, live))
            repaint();

        tableShown = nowTable, shown = nowAt, spreadShown = nowSpread, live = nowLive, grainsShown = grains;
    }

    stock::StockPlugin& plugin;
    const Bank& bank;
    const Snapshot& snapshot;
    const int table, position, spread;
    juce::Rectangle<int> field, wave;
    juce::Image backdrop;
    float backdropScale = 1.0f, shown = 0.0f, spreadShown = 0.0f, live = -1.0f;
    int tableShown = 0, grainsShown = 0;
    bool dragging = false;
};
} // namespace taw::grain
