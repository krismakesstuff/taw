#pragma once

#include "Dsp.h"
#include "StockEditor.h"

// Above the controls: a pad a drum, with its key, lit as it's hit. Clicking one plays it.
namespace taw::drum
{
class Display final : public juce::Component, private juce::Timer
{
public:
    explicit Display (Pads& p) : pads (p)
    {
        for (size_t i = 0; i < seen.size(); ++i)
            seen[i] = pads.hits[i].load (std::memory_order_relaxed);

        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        startTimerHz (30);
    }

    void paint (juce::Graphics& g) override
    {
        using namespace stock;

        for (int i = 0; i < drums; ++i)
        {
            const auto box = pad (i).toFloat();
            const float glow = lit[(size_t) i];
            g.setColour (colours::panel.interpolatedWith (colours::accent, glow));
            g.fillRoundedRectangle (box, 5.0f);
            auto area = box.toNearestInt().reduced (2, 6);
            g.setColour (glow > 0.5f ? colours::background : colours::dim);
            g.setFont (uiFont (11.0f));
            g.drawText (juce::MidiMessage::getMidiNoteName (names[(size_t) i].note, true, true, 4), area.removeFromBottom (14), juce::Justification::centred);
            g.setColour (glow > 0.5f ? colours::background : colours::text);
            g.setFont (uiFont (11.0f, true));
            g.drawFittedText (names[(size_t) i].name, area, juce::Justification::centred, 2, 0.8f);
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        for (int i = 0; i < drums; ++i)
            if (pad (i).contains (e.getPosition()))
                pads.asked.fetch_or (1u << i, std::memory_order_relaxed);
    }

private:
    juce::Rectangle<int> pad (int i) const
    {
        const int from = getWidth() * i / drums, to = getWidth() * (i + 1) / drums;
        return { from, 0, to - from - (i + 1 < drums ? 4 : 0), getHeight() };
    }

    void timerCallback() override
    {
        for (int i = 0; i < drums; ++i)
        {
            auto& glow = lit[(size_t) i];
            const auto now = pads.hits[(size_t) i].load (std::memory_order_relaxed);
            const float was = glow;
            glow = std::exchange (seen[(size_t) i], now) != now ? 1.0f : glow > 0.03f ? glow * 0.8f : 0.0f;

            if (! juce::exactlyEqual (glow, was))
                repaint (pad (i));
        }
    }

    Pads& pads;
    std::array<std::uint32_t, (size_t) drums> seen {};
    std::array<float, (size_t) drums> lit {};
};
} // namespace taw::drum
