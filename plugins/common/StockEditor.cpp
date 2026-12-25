#include "StockEditor.h"

namespace taw::stock
{
namespace
{
constexpr int cellW = 78, cellH = 84, titleH = 20, gap = 8, barH = 34, commandH = 44, editorW = 860;
}

juce::Font uiFont (float height, bool bold)
{
    return juce::Font (juce::FontOptions (height, bold ? juce::Font::bold : juce::Font::plain));
}

struct StockEditor::Look final : juce::LookAndFeel_V4
{
    Look()
    {
        setColour (juce::TextButton::buttonColourId, colours::panel);
        setColour (juce::TextButton::textColourOffId, colours::text);
        setColour (juce::ComboBox::outlineColourId, colours::line);
        setColour (juce::PopupMenu::backgroundColourId, colours::panel);
        setColour (juce::PopupMenu::textColourId, colours::text);
        setColour (juce::PopupMenu::highlightedBackgroundColourId, colours::accent);
        setColour (juce::PopupMenu::highlightedTextColourId, colours::background);
    }
};

// One parameter: a knob, a switch, or a choice (click: the list). Drawn here; the numbers and
// text come from the plugin, so what's shown is what can be typed.
struct StockEditor::Control final : juce::Component
{
    Control (StockEditor& e, int i) : editor (e), index (i)
    {
        setTitle (param().name);
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        setRepaintsOnMouseActivity (true);
    }

    const Param& param() const { return editor.plugin.params()[(size_t) index]; }

    void paint (juce::Graphics& g) override
    {
        const auto& d = param();
        const bool focused = editor.focus == index;
        auto area = getLocalBounds().reduced (2);

        if (focused || isMouseOver())
        {
            g.setColour (focused ? colours::accent : colours::line);
            g.drawRoundedRectangle (area.toFloat(), 4.0f, 1.0f);
        }

        area.reduce (2, 3);
        const auto value = editor.plugin.get (index);

        g.setFont (uiFont (11.0f));
        g.setColour (focused ? colours::text : colours::dim);
        g.drawFittedText (shortName(), area.removeFromTop (14), juce::Justification::centred, 1, 0.7f);

        g.setColour (colours::text);
        const auto text = area.removeFromBottom (15);

        if (d.kind == Param::Kind::number)
        {
            g.drawFittedText (shown, text, juce::Justification::centred, 1, 0.7f);
            drawKnob (g, area.toFloat().reduced (2.0f));
            return;
        }

        const bool on = d.kind == Param::Kind::toggle && value >= 0.5f;
        auto box = area.withSizeKeepingCentre (area.getWidth() - 4, 24).toFloat();
        g.setColour (on ? colours::accent : colours::background);
        g.fillRoundedRectangle (box, 4.0f);
        g.setColour (colours::line);
        g.drawRoundedRectangle (box, 4.0f, 1.0f);
        g.setColour (on ? colours::background : colours::text);
        g.setFont (uiFont (12.0f, on));
        g.drawFittedText (shown, box.toNearestInt().reduced (3, 0), juce::Justification::centred, 1, 0.7f);
    }

    void drawKnob (juce::Graphics& g, juce::Rectangle<float> area) const
    {
        const auto& d = param();
        const float r = juce::jmin (area.getWidth(), area.getHeight()) * 0.5f - 2.0f;
        const auto c = area.getCentre();
        constexpr float from = -2.4f, to = 2.4f;
        const float at = from + (to - from) * normalised;
        // Lit from zero when the range goes both ways, else from the bottom.
        const float zero = d.min < 0.0f && d.max > 0.0f && d.unit != Param::Unit::hz && juce::approximatelyEqual (d.min, -d.max) ? 0.0f : from;

        juce::Path track, lit;
        track.addCentredArc (c.x, c.y, r, r, 0.0f, from, to, true);
        lit.addCentredArc (c.x, c.y, r, r, 0.0f, juce::jmin (zero, at), juce::jmax (zero, at), true);
        g.setColour (colours::line);
        g.strokePath (track, juce::PathStrokeType (3.0f));
        g.setColour (colours::accent);
        g.strokePath (lit, juce::PathStrokeType (3.0f));
        g.setColour (colours::text);
        g.drawLine ({ c.getPointOnCircumference (r * 0.25f, at), c.getPointOnCircumference (r * 0.75f, at) }, 2.0f);
    }

    // Without its section's name in front ("Band 1 Freq" in Band 1 is "Freq").
    juce::String shortName() const
    {
        const auto& d = param();
        return d.name.startsWithIgnoreCase (d.section + " ") ? d.name.substring (d.section.length() + 1) : d.name;
    }

    bool refresh()
    {
        const auto& d = param();
        juce::NormalisableRange<float> range (d.min, d.max);

        if (d.centre > d.min && d.centre < d.max)
            range.setSkewForCentre (d.centre);

        const auto n = range.convertTo0to1 (juce::jlimit (d.min, d.max, editor.plugin.get (index)));
        const auto text = editor.plugin.textOf (index);

        if (juce::exactlyEqual (n, normalised) && text == shown)
            return false;

        normalised = n;
        shown = text;
        repaint();
        return true;
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        editor.focusParam (index);
        const auto& d = param();

        if (e.mods.isPopupMenu() || (e.mods.isAltDown() && d.kind == Param::Kind::number))
            return editor.plugin.set (index, d.def);

        if (d.kind == Param::Kind::toggle)
            return editor.plugin.set (index, editor.plugin.get (index) >= 0.5f ? 0.0f : 1.0f);

        if (d.kind == Param::Kind::choice)
        {
            juce::PopupMenu menu;
            menu.setLookAndFeel (editor.look.get());

            for (int i = 0; i < d.choices.size(); ++i)
                menu.addItem (i + 1, d.choices[i], true, i == juce::roundToInt (editor.plugin.get (index)));

            menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this).withParentComponent (&editor),
                                [safe = juce::Component::SafePointer<Control> (this)] (int picked)
                                {
                                    if (safe != nullptr && picked > 0)
                                        safe->editor.plugin.set (safe->index, (float) (picked - 1));
                                });
            return;
        }

        dragging = true;
        dragAt = normalised;
        lastY = e.y;
        editor.plugin.beginDrag (index);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (! dragging)
            return;

        dragAt = juce::jlimit (0.0f, 1.0f, dragAt + (float) (lastY - e.y) / (e.mods.isShiftDown() ? 1500.0f : 200.0f));
        lastY = e.y;
        set (dragAt);
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (std::exchange (dragging, false))
            editor.plugin.endDrag (index);
    }

    void mouseDoubleClick (const juce::MouseEvent&) override
    {
        if (param().kind == Param::Kind::number)
            editor.plugin.set (index, param().def);
    }

    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w) override
    {
        if (! juce::approximatelyEqual (w.deltaY, 0.0f))
            editor.plugin.nudge (index, w.deltaY > 0 ? 1.0 : -1.0);
    }

    void set (float n)
    {
        const auto& d = param();
        juce::NormalisableRange<float> range (d.min, d.max);

        if (d.centre > d.min && d.centre < d.max)
            range.setSkewForCentre (d.centre);

        editor.plugin.set (index, range.convertFrom0to1 (n));
    }

    StockEditor& editor;
    const int index;
    float normalised = -1.0f, dragAt = 0.0f;
    juce::String shown;
    bool dragging = false;
    int lastY = 0;
};

//==============================================================================
StockEditor::StockEditor (StockPlugin& p) : AudioProcessorEditor (p), plugin (p), look (std::make_unique<Look>())
{
    setLookAndFeel (look.get());
    setWantsKeyboardFocus (true);

    for (auto* b : { &previous, &next, &presetName })
    {
        addAndMakeVisible (b);
        b->setWantsKeyboardFocus (false);
        b->setMouseClickGrabsKeyboardFocus (false);
    }

    previous.onClick = [this] { say (plugin.run ("preset prev")); };
    next.onClick = [this] { say (plugin.run ("preset next")); };
    presetName.onClick = [this] { showPresetMenu(); };

    if (display = plugin.createDisplay(); display != nullptr)
        addAndMakeVisible (*display);

    for (size_t i = 0; i < plugin.params().size(); ++i)
    {
        const auto& d = plugin.params()[i];
        auto s = std::find_if (sections.begin(), sections.end(), [&] (const auto& x) { return x.name == d.section; });

        if (s == sections.end())
            s = sections.insert (sections.end(), Section { d.section, {}, {} });

        s->params.push_back ((int) i);
        controls.push_back (std::make_unique<Control> (*this, (int) i));
        addAndMakeVisible (*controls.back());
    }

    focus = sections.empty() ? 0 : sections.front().params.front();
    setSize (editorW, layOut (editorW));
    timerCallback();
    startTimerHz (30);
}

StockEditor::~StockEditor()
{
    setLookAndFeel (nullptr);
}

int StockEditor::layOut (int width)
{
    int y = gap;
    previous.setBounds (gap, y, 28, barH - gap);
    presetName.setBounds (gap + 32, y, 260, barH - gap);
    next.setBounds (gap + 296, y, 28, barH - gap);
    y += barH;

    if (display != nullptr)
    {
        display->setBounds (gap, y, width - 2 * gap, plugin.displayHeight());
        y += plugin.displayHeight() + gap;
    }

    // Sections flow left to right; one too wide for a row wraps its controls.
    int x = gap, rowH = 0;
    const int most = (width - 2 * gap - 8) / cellW;

    for (auto& s : sections)
    {
        const int columns = juce::jmin (most, (int) s.params.size());
        const int rows = ((int) s.params.size() + columns - 1) / columns;
        const int w = columns * cellW + 8, h = titleH + rows * cellH + 4;

        if (x > gap && x + w > width - gap)
            x = gap, y += rowH + gap, rowH = 0;

        s.area = { x, y, w, h };

        for (int i = 0; i < (int) s.params.size(); ++i)
            controls[(size_t) s.params[(size_t) i]]->setBounds (x + 4 + (i % columns) * cellW, y + titleH + (i / columns) * cellH, cellW, cellH);

        x += w + gap;
        rowH = juce::jmax (rowH, h);
    }

    y += rowH + gap;
    commandArea = { 0, y, width, commandH };
    return y + commandH;
}

void StockEditor::resized() { layOut (getWidth()); }

void StockEditor::paint (juce::Graphics& g)
{
    g.fillAll (colours::background);
    g.setColour (colours::dim);
    g.setFont (uiFont (14.0f, true));
    g.drawText (plugin.getName(), getWidth() - 220 - gap, gap, 220, barH - gap, juce::Justification::centredRight);

    for (const auto& s : sections)
    {
        g.setColour (colours::panel);
        g.fillRoundedRectangle (s.area.toFloat(), 5.0f);
        g.setColour (colours::accent);
        g.setFont (uiFont (12.0f, true));
        g.drawText (s.name, s.area.withHeight (titleH).reduced (8, 0), juce::Justification::centredLeft);
    }

    const juce::Font mono (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 14.0f, juce::Font::plain));
    auto area = commandArea;
    g.setColour (juce::Colours::black);
    g.fillRect (area);
    area.reduce (gap, 3);
    g.setFont (mono);
    auto line = area.removeFromTop (19);
    g.setColour (colours::accent);
    g.drawText (">", line.removeFromLeft (16), juce::Justification::centredLeft);
    g.setColour (typed.isEmpty() ? colours::dim : colours::text);
    g.drawText (typed.isEmpty() ? juce::String ("type a command (help)") : typed + (hasKeyboardFocus (false) ? "_" : ""), line, juce::Justification::centredLeft);
    g.setFont (mono.withHeight (12.0f));
    g.setColour (message.ok ? colours::dim : colours::bad);
    g.drawText (message.text, area, juce::Justification::centredLeft, true);
}

void StockEditor::timerCallback()
{
    for (auto& c : controls)
        c->refresh();

    const auto at = plugin.currentPreset();
    const auto name = at < 0 ? juce::String ("presets") : plugin.presets()[(size_t) at].name + (plugin.presetChanged() ? " *" : "");

    if (presetName.getButtonText() != name)
        presetName.setButtonText (name);
}

void StockEditor::showPresetMenu()
{
    juce::PopupMenu menu;
    menu.setLookAndFeel (look.get());
    juce::StringArray categories;

    for (const auto& p : plugin.presets())
        categories.addIfNotAlreadyThere (p.category);

    for (const auto& c : categories)
    {
        menu.addSectionHeader (c);

        for (size_t i = 0; i < plugin.presets().size(); ++i)
            if (plugin.presets()[i].category == c)
                menu.addItem ((int) i + 1, plugin.presets()[i].name, true, (int) i == plugin.currentPreset());
    }

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (presetName).withParentComponent (this),
                        [safe = juce::Component::SafePointer<StockEditor> (this)] (int picked)
                        {
                            if (safe != nullptr && picked > 0)
                                safe->say (safe->plugin.run ("preset " + safe->plugin.presets()[(size_t) picked - 1].id));
                        });
}

void StockEditor::focusParam (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) controls.size()))
        return;

    std::swap (focus, index);
    controls[(size_t) index]->repaint();
    controls[(size_t) focus]->repaint();
    grabKeyboardFocus();
}

void StockEditor::mouseDown (const juce::MouseEvent&) { grabKeyboardFocus(); }

void StockEditor::say (const Reply& r)
{
    message = r;
    repaint (commandArea);
}

void StockEditor::enter()
{
    if (typed.isEmpty())
        return;

    const auto line = std::exchange (typed, juce::String());
    history.add (line);
    historyAt = history.size();
    say (plugin.run (line));
}

bool StockEditor::keyPressed (const juce::KeyPress& k)
{
    const auto code = k.getKeyCode();
    const auto mods = k.getModifiers();
    const auto ch = k.getTextCharacter();
    const double steps = mods.isShiftDown() ? 10.0 : 1.0;
    const auto redraw = [this] { repaint (commandArea); return true; };

    if (mods.isCommandDown() || mods.isCtrlDown())
    {
        const auto letter = juce::CharacterFunctions::toLowerCase ((juce::juce_wchar) code);

        if (letter == 'z' || letter == 'y')
            return say (plugin.run (letter == 'y' || mods.isShiftDown() ? "redo" : "undo")), true;

        return false; // the host's
    }

    if (code == juce::KeyPress::returnKey)
        return typed.isNotEmpty() ? (enter(), true) : false;

    if (code == juce::KeyPress::escapeKey)
    {
        if (typed.isEmpty())
            return false;

        typed.clear();
        return redraw();
    }

    if (code == juce::KeyPress::backspaceKey && typed.isNotEmpty())
    {
        typed = typed.dropLastCharacters (1);
        return redraw();
    }

    if (code == juce::KeyPress::deleteKey)
        return say (plugin.run ("reset " + plugin.params()[(size_t) focus].id)), true;

    if (code == juce::KeyPress::pageUpKey || code == juce::KeyPress::pageDownKey)
        return say (plugin.run (code == juce::KeyPress::pageUpKey ? "preset prev" : "preset next")), true;

    const bool up = code == juce::KeyPress::upKey, down = code == juce::KeyPress::downKey;

    if ((up || down) && typed.isNotEmpty())
    {
        historyAt = juce::jlimit (0, history.size(), historyAt + (up ? -1 : 1));
        typed = history[historyAt];
        return redraw();
    }

    if (up || down || (typed.isEmpty() && (ch == '[' || ch == ']' || ch == '{' || ch == '}')))
    {
        plugin.nudge (focus, up || ch == ']' || ch == '}' ? steps : -steps);
        say ({ true, plugin.params()[(size_t) focus].name + " " + plugin.textOf (focus) });
        return true;
    }

    // Left and right go in the order drawn, tab by section.
    std::vector<int> order;
    std::vector<size_t> starts;

    for (const auto& s : sections)
    {
        starts.push_back (order.size());
        order.insert (order.end(), s.params.begin(), s.params.end());
    }

    const auto at = (int) (std::find (order.begin(), order.end(), focus) - order.begin());

    if (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey)
    {
        const int n = (int) order.size();
        focusParam (order[(size_t) ((at + (code == juce::KeyPress::rightKey ? 1 : n - 1)) % n)]);
        return true;
    }

    if (code == juce::KeyPress::tabKey)
    {
        int section = 0;

        for (int i = 0; i < (int) starts.size(); ++i)
            if ((int) starts[(size_t) i] <= at)
                section = i;

        const int n = (int) starts.size();
        focusParam (order[starts[(size_t) ((section + (mods.isShiftDown() ? n - 1 : 1)) % n)]]);
        return true;
    }

    if (ch >= ' ' && ch != 127 && ! (ch == ' ' && typed.isEmpty()))
    {
        typed += juce::String::charToString (ch);
        historyAt = history.size();
        return redraw();
    }

    return false;
}
} // namespace taw::stock
