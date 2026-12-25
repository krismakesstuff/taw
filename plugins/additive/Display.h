#pragma once

#include "Plugin.h"
#include "StockEditor.h"

namespace taw::stock::additive
{
// The partials as bars (across: frequency, as a multiple of the note's; up: level, 60 dB of it),
// and the wave they add up to. While a note sounds they're the newest one's, as it is now;
// otherwise what the controls would give middle C.
class Display final : public juce::Component, private juce::Timer
{
public:
    explicit Display (const AdditivePlugin& p) : plugin (p)
    {
        setInterceptsMouseClicks (false, false);
        startTimerHz (30);
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (colours::panel);
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 5.0f);
        auto area = getLocalBounds().reduced (10, 8);
        auto wave = area.removeFromRight (190);
        area.removeFromRight (14);
        drawBars (g, area);
        drawWave (g, wave);
    }

private:
    static constexpr float range = 60.0f; // dB, from the loudest a partial gets down
    static constexpr size_t count = (size_t) (maxPartials * oscillators);

    static juce::Colour colour (int o) { return o == 0 ? colours::accent : juce::Colour (0xff5fafd7); }

    void timerCallback() override
    {
        std::array<float, count> newLevel {}, newRatio {};
        const auto s = plugin.settings();
        const auto& picture = plugin.engine().picture;
        const bool nowLive = picture.voices.load (std::memory_order_relaxed) > 0;

        for (int o = 0; o < oscillators; ++o)
        {
            Shape shape;
            shape.set (s.osc[o]);
            const auto tune = std::exp2 (s.osc[o].coarse / 12.0f + s.osc[o].fine / 1200.0f);
            Partials l {}, f {};
            levelsAt (shape, 261.626f * tune, s.brightness * 0.01f, topFrequency (48000.0), l, f);

            for (size_t k = 0; k < (size_t) maxPartials; ++k)
            {
                const auto i = (size_t) o * (size_t) maxPartials + k;
                newLevel[i] = nowLive ? picture.level[i].load (std::memory_order_relaxed) : (int) k < shape.top ? l[k] * s.osc[o].level : 0.0f;
                newRatio[i] = nowLive ? picture.ratio[i].load (std::memory_order_relaxed) : shape.ratio[k] * tune;
                phase[i] = shape.phase[k];
            }
        }

        if (nowLive == live && newLevel == level && newRatio == ratio)
            return;

        live = nowLive;
        level = newLevel;
        ratio = newRatio;
        repaint();
    }

    void drawBars (juce::Graphics& g, juce::Rectangle<int> area)
    {
        auto labels = area.removeFromBottom (14);
        labels.removeFromLeft (28);
        const auto scale = area.removeFromLeft (28);
        const auto box = area.toFloat();

        // As wide as the highest partial needs: a multiple of 8.
        float highest = 1.0f;

        for (size_t i = 0; i < count; ++i)
            if (level[i] > silent)
                highest = juce::jmax (highest, ratio[i]);

        const auto across = juce::jmax (8.0f, std::ceil ((highest + 0.5f) / 8.0f) * 8.0f);
        const auto x = [&] (float r) { return box.getX() + box.getWidth() * r / across; };

        g.setFont (uiFont (10.0f));

        for (int dB = 0; dB >= -(int) range; dB -= 20)
        {
            const auto y = box.getY() + box.getHeight() * (float) -dB / range;
            g.setColour (colours::line);
            g.drawHorizontalLine (juce::roundToInt (y), box.getX(), box.getRight());
            g.setColour (colours::dim);
            g.drawText (juce::String (dB), scale.withY (juce::roundToInt (y) - 6).withHeight (12).withTrimmedRight (5), juce::Justification::centredRight);
        }

        const auto every = juce::jmax (1, juce::roundToInt (across / 8.0f));

        for (int r = every; r <= (int) across; r += every)
        {
            const auto text = juce::Rectangle<float> (40.0f, 14.0f).withCentre ({ x ((float) r), (float) labels.getCentreY() });
            g.setColour (colours::dim);

            if (r < (int) across)
                g.drawText (juce::String (r) + "x", text, juce::Justification::centred);
        }

        // A to the left of each frequency and B to the right, so that both show.
        const auto wide = juce::jlimit (1.5f, 5.0f, box.getWidth() / across * 0.38f);

        for (size_t i = 0; i < count; ++i)
        {
            const auto dB = juce::Decibels::gainToDecibels (level[i], -200.0f) + 6.0f; // a sine alone at full level is -6
            const auto up = juce::jlimit (0.0f, 1.0f, 1.0f + dB / range);
            const int o = i < (size_t) maxPartials ? 0 : 1;

            if (up <= 0.0f)
                continue;

            const auto left = x (ratio[i]) - (o == 0 ? wide : 0.0f);
            g.setColour (colour (o).withAlpha (live ? 1.0f : 0.65f));
            g.fillRect (juce::Rectangle<float> (left, box.getBottom() - up * box.getHeight(), wide, up * box.getHeight()));
        }

        g.setFont (uiFont (12.0f, true));

        for (int o = 0; o < oscillators; ++o)
        {
            g.setColour (colour (o));
            g.drawText (o == 0 ? "A" : "B", juce::Rectangle<float> (box.getRight() - 32.0f + 16.0f * (float) o, box.getY() + 3.0f, 14.0f, 14.0f), juce::Justification::centred);
        }
    }

    // Two cycles of the note, from its start.
    void drawWave (juce::Graphics& g, juce::Rectangle<int> area)
    {
        g.setFont (uiFont (10.0f));
        g.setColour (colours::dim);
        g.drawText ("2 cycles", area.removeFromBottom (14), juce::Justification::centred);
        const auto box = area.toFloat();
        g.setColour (colours::background);
        g.fillRoundedRectangle (box, 4.0f);
        g.setColour (colours::line);
        g.drawHorizontalLine (juce::roundToInt (box.getCentreY()), box.getX(), box.getRight());

        std::array<float, 361> wave {};
        float peak = 0.0f;

        for (size_t i = 0; i < count; ++i)
            if (level[i] > silent)
                for (size_t n = 0; n < wave.size(); ++n)
                    wave[n] += level[i] * std::sin (juce::MathConstants<float>::twoPi * (phase[i] + 2.0f * ratio[i] * (float) n / (float) (wave.size() - 1)));

        for (const auto v : wave)
            peak = juce::jmax (peak, std::abs (v));

        if (peak < 1.0e-5f)
            return;

        juce::Path line;

        for (size_t n = 0; n < wave.size(); ++n)
        {
            const juce::Point<float> at (box.getX() + box.getWidth() * (float) n / (float) (wave.size() - 1), box.getCentreY() - wave[n] / peak * box.getHeight() * 0.45f);

            if (n == 0)
                line.startNewSubPath (at);
            else
                line.lineTo (at);
        }

        g.setColour (colours::text.withAlpha (live ? 1.0f : 0.65f));
        g.strokePath (line, juce::PathStrokeType (1.2f));
    }

    const AdditivePlugin& plugin;
    std::array<float, count> level {}, ratio {}, phase {};
    bool live = false;
};
} // namespace taw::stock::additive
