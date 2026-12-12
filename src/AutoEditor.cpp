// The automation editor window (see AutoEditor.h). One component draws the ruler, the value
// scale and the lane's curve with its points, and handles the mouse. Time is in beats (as the
// points are kept); values are in the parameter's own unit (dB, pan, 0 to 1).

#include "AutoEditor.h"
#include "App.h"
#include "EditorWindow.h"

namespace taw
{
namespace
{
constexpr int toolbarH = 32, rulerH = 30, axisW = 76, padY = 12, scrollH = 14;
constexpr float grab = 7.0f, dot = 7.0f;

struct SnapChoice
{
    const char* name;
    double beats; // 0: off; -1: a bar
};

const SnapChoice snapChoices[] = { { "snap: off", 0.0 },  { "snap: bar", -1.0 },  { "snap: beat", 1.0 },
                                   { "snap: 1/8", 0.5 }, { "snap: 1/16", 0.25 }, { "snap: 1/32", 0.125 } };

using Kind = AutomationTarget::Kind;
} // namespace

//==============================================================================
struct AutoEditor::Graph final : juce::Component, private juce::Timer, private juce::ValueTree::Listener
{
    explicit Graph (App& a) : app (a)
    {
        setWantsKeyboardFocus (true);

        for (int i = 0; i < (int) std::size (snapChoices); ++i)
            snapBox.addItem (snapChoices[i].name, i + 1);

        snapBox.setSelectedId (app.session != nullptr && app.session->gridOn() ? 5 : 1, juce::dontSendNotification);
        snapBox.onChange = [this] { repaint(); };
        laneBox.onChange = [this]
        {
            const auto i = laneBox.getSelectedId() - 1;

            if (i >= 0 && i < (int) laneParams.size() && laneParams[(size_t) i] != param)
            {
                param = laneParams[(size_t) i];
                selected.clear();
                frame();
                syncValueBox();
                repaint();
            }

            grabKeyboardFocus();
        };

        const auto& c = editorColours();

        for (auto* box : { &laneBox, &snapBox })
        {
            box->setWantsKeyboardFocus (false);
            box->setColour (juce::ComboBox::backgroundColourId, c.panel);
            box->setColour (juce::ComboBox::textColourId, c.text);
            box->setColour (juce::ComboBox::outlineColourId, c.faint);
            box->setColour (juce::ComboBox::arrowColourId, c.dim);
            addAndMakeVisible (box);
        }

        // Whether playback scrolls the view: taw's setting, shared by every editor.
        followButton.setTooltip ("the view scrolls with the playhead while taw plays (follow)");
        followButton.setToggleState (app.editorFollow, juce::dontSendNotification);
        followButton.onClick = [this] { app.say (app.execute (followButton.getToggleState() ? "follow on" : "follow off")); };
        followButton.setWantsKeyboardFocus (false);
        followButton.setColour (juce::ToggleButton::textColourId, c.text);
        followButton.setColour (juce::ToggleButton::tickColourId, c.accent);
        followButton.setColour (juce::ToggleButton::tickDisabledColourId, c.dim);
        addAndMakeVisible (followButton);

        // The selected points' value, typed: enter sets it, esc leaves it.
        valueBox.setTextToShowWhenEmpty ("value", c.dim);
        valueBox.setColour (juce::TextEditor::backgroundColourId, c.bg);
        valueBox.setColour (juce::TextEditor::textColourId, c.text);
        valueBox.setColour (juce::TextEditor::outlineColourId, c.faint);
        valueBox.setColour (juce::TextEditor::focusedOutlineColourId, c.accent);
        valueBox.setColour (juce::TextEditor::highlightColourId, c.selection);
        valueBox.setSelectAllWhenFocused (true);
        valueBox.onReturnKey = [this]
        {
            typeValue (valueBox.getText());
            grabKeyboardFocus();
        };
        valueBox.onEscapeKey = [this]
        {
            grabKeyboardFocus();
            syncValueBox();
        };
        addAndMakeVisible (valueBox);
        startTimerHz (30);
    }

    ~Graph() override { owner.removeListener (this); }

    void show (const juce::ValueTree& ownerIn, const juce::String& paramIn)
    {
        owner.removeListener (this);
        owner = ownerIn;
        owner.addListener (this);
        param = paramIn;
        selected.clear();
        fillLaneBox();
        needsFrame = true;
        frame();
        syncValueBox();
        repaint();
    }

    juce::String title() const
    {
        if (! owner.isValid() || app.session == nullptr)
            return "automation editor";

        const auto t = trackIndex();
        return (t >= 0 ? app.trackLabel (t) + " " + owner[ids::name].toString() : juce::String ("mix")) + L" \x00b7 automation \x00b7 "
               + app.automationName (owner, param, false);
    }

    juce::ValueTree owner;

private:
    App& app;
    juce::ComboBox laneBox, snapBox;
    juce::TextEditor valueBox;
    juce::ToggleButton followButton { "follow" }; // app.editorFollow
    juce::String param;
    std::vector<juce::String> laneParams;

    double viewStart = 0.0, bpp = 0.05; // beats, beats per pixel
    double vLo = 0.0, vHi = 1.0;        // the values in view
    bool dirty = true, needsFrame = true;
    juce::int64 lastCursor = -1, lastAnchor = -2, lastHead = -2;
    juce::String hover;

    std::vector<juce::ValueTree> selected;

    struct Orig
    {
        juce::ValueTree node;
        double beat, val;
    };

    enum class Drag { none, ruler, move, band, scroll };
    Drag drag = Drag::none;

    struct Stretch
    {
        double from = 0.0, beats = 1.0;
    };
    Stretch scrolling {};   // the bar's stretch while its thumb is dragged (it mustn't change under the mouse)
    float thumbGrab = 0.0f; // where on the thumb it was grabbed, from its left
    std::vector<Orig> origs;
    Orig grabbed;
    double minDelta = 0.0, maxDelta = 0.0;
    juce::Point<float> downAt, bandTo;
    bool moved = false, bandAdds = false;

    //==============================================================================
    AutomationTarget target() const { return AutomationTarget::parse (param); }
    bool steps() const { return target().kind == Kind::mute; }
    juce::ValueTree lane() const { return Session::automation (owner, param); }
    std::vector<juce::ValueTree> points() const { return Session::points (lane()); }
    double spb() const { return app.session->samplesPerBeat(); }

    int trackIndex() const
    {
        for (int i = 0; app.session != nullptr && i < app.session->numTracks(); ++i)
            if (app.session->track (i) == owner)
                return i;

        return -1;
    }

    juce::Rectangle<int> plot() const { return { axisW, toolbarH + rulerH + padY, getWidth() - axisW, getHeight() - scrollH - toolbarH - rulerH - 2 * padY }; }
    double viewBeats() const { return (double) (getWidth() - axisW) * bpp; }
    juce::Rectangle<int> scrollArea() const { return { axisW, getHeight() - scrollH, getWidth() - axisW, scrollH }; }

    // The scroll bar along the bottom: the stretch of time it stands for (from the session's
    // start, or the view's if that's before it, to a few bars past the last point, the track's
    // last clip, the cursor and the view), and where the view's thumb is in it.
    Stretch scrollStretch() const
    {
        double end = std::max (viewStart + viewBeats(), (double) app.cursor / spb());

        if (const auto pts = points(); ! pts.empty())
            end = std::max (end, (double) pts.back()[ids::beat]);

        if (owner.hasType (ids::TRACK))
        {
            for (const auto& clip : Session::clips (owner))
                end = std::max (end, (double) ((juce::int64) clip[ids::start] + (juce::int64) clip[ids::length]) / spb());

            for (const auto& clip : Session::beatClips (owner))
                end = std::max (end, Session::clipEnd (clip));
        }

        const auto from = std::min (0.0, viewStart);
        return { from, std::max (1.0, end + 4.0 * (double) juce::jmax (1, app.session->beatsPerBar()) - from) };
    }

    juce::Rectangle<float> scrollThumb (const Stretch& s) const
    {
        const auto area = scrollArea().toFloat().reduced (0.0f, 3.0f);
        const auto w = std::max (24.0f, (float) (viewBeats() / s.beats) * area.getWidth());
        const auto x = area.getX() + (float) ((viewStart - s.from) / s.beats) * area.getWidth();
        return { std::min (x, area.getRight() - w), area.getY(), w, area.getHeight() };
    }
    float xOf (double beat) const { return (float) axisW + (float) ((beat - viewStart) / bpp); }
    double beatAt (float x) const { return viewStart + (double) (x - (float) axisW) * bpp; }
    float yOf (double v) const
    {
        const auto p = plot();
        return (float) p.getBottom() - (float) ((v - vLo) / (vHi - vLo)) * (float) p.getHeight();
    }
    double valAt (float y) const
    {
        const auto p = plot();
        return vLo + (double) ((float) p.getBottom() - y) / (double) juce::jmax (1, p.getHeight()) * (vHi - vLo);
    }

    bool isSelected (const juce::ValueTree& p) const { return std::find (selected.begin(), selected.end(), p) != selected.end(); }

    // What the curve is at a beat: lines between the points (held, for a switch), level outside
    // them; with no points, the parameter's setting.
    double curveAt (const std::vector<juce::ValueTree>& pts, double beat)
    {
        if (pts.empty())
            return app.staticValue (owner, param, false);

        if (beat <= (double) pts.front()[ids::beat])
            return pts.front()[ids::val];

        for (size_t i = 1; i < pts.size(); ++i)
        {
            const auto a = (double) pts[i - 1][ids::beat], b = (double) pts[i][ids::beat];

            if (beat < b)
            {
                const auto va = (double) pts[i - 1][ids::val], vb = (double) pts[i][ids::val];
                return steps() || b <= a ? va : va + (vb - va) * (beat - a) / (b - a);
            }
        }

        return pts.back()[ids::val];
    }

    // As taw says it ("-6.0 dB", the plugin's own text), and as the value box takes it back.
    juce::String textOf (double v) { return app.automationText (owner, param, v, false); }

    juce::String typedText (double v) const
    {
        const auto t = target();
        return t.isDecibels()        ? juce::String (v, 2)
               : t.kind == Kind::pan ? (std::abs (v) < 0.005 ? juce::String ("c") : juce::String (v < 0.0 ? "l" : "r") + juce::String (std::abs (v) * 100.0, 1))
               : t.kind == Kind::mute ? juce::String (v >= 0.5 ? "muted" : "unmuted")
                                      : juce::String (v * 100.0, 2) + "%";
    }

    void fillLaneBox()
    {
        laneParams = app.laneList (owner);

        for (const auto& l : Session::automations (owner))
            if (const auto p = l[ids::param].toString(); std::find (laneParams.begin(), laneParams.end(), p) == laneParams.end())
                laneParams.push_back (p);

        if (std::find (laneParams.begin(), laneParams.end(), param) == laneParams.end())
            laneParams.push_back (param);

        laneBox.clear (juce::dontSendNotification);

        for (size_t i = 0; i < laneParams.size(); ++i)
        {
            laneBox.addItem (app.automationName (owner, laneParams[i], false), (int) i + 1);

            if (laneParams[i] == param)
                laneBox.setSelectedId ((int) i + 1, juce::dontSendNotification);
        }
    }

    // The whole lane in view: its points' span in time (a few bars at least), and the
    // parameter's range (a fader's from -48 dB up, unless it goes lower).
    void frame()
    {
        if (getWidth() <= axisW || app.session == nullptr || ! owner.isValid())
            return;

        needsFrame = false;
        const auto pts = points();
        const auto bar = (double) juce::jmax (1, app.session->beatsPerBar());
        auto from = pts.empty() ? std::floor ((double) app.cursor / spb() / bar) * bar : (double) pts.front()[ids::beat];
        auto to = pts.empty() ? from + 8.0 * bar : (double) pts.back()[ids::beat];

        if (to - from < 4.0 * bar)
            to = from + 4.0 * bar;

        bpp = juce::jlimit (1.0e-4, 16.0, (to - from) * 1.08 / (double) (getWidth() - axisW));
        viewStart = from - (to - from) * 0.04;
        frameValues (false);
    }

    void frameValues (bool toPoints)
    {
        const auto t = target();
        const double lowest = t.minimum(), highest = t.maximum();
        const auto pts = points();
        auto lo = lowest, hi = highest;
        auto least = pts.empty() ? app.staticValue (owner, param, false) : (double) pts.front()[ids::val], most = least;

        for (const auto& p : pts)
            least = std::min (least, (double) p[ids::val]), most = std::max (most, (double) p[ids::val]);

        if (toPoints)
        {
            const auto margin = std::max ((most - least) * 0.15, (highest - lowest) * 0.02);
            lo = least - margin, hi = most + margin;
        }
        else if (t.isDecibels())
            lo = std::min (-48.0, least - 6.0);

        vLo = std::max (lowest, lo);
        vHi = std::min (highest, hi);

        if (vHi - vLo < 1.0e-6)
            vLo = lowest, vHi = highest;
    }

    double gridBeats() const
    {
        const auto beats = snapChoices[juce::jlimit (0, (int) std::size (snapChoices) - 1, snapBox.getSelectedId() - 1)].beats;
        return beats < 0.0 ? (double) juce::jmax (1, app.session->beatsPerBar()) : beats;
    }

    double snap (double beat, bool free) const
    {
        const auto g = gridBeats();
        return std::max (0.0, g > 0.0 && ! free ? std::round (beat / g) * g : beat);
    }

    double fitValue (double v) const
    {
        const auto t = target();
        return t.kind == Kind::mute ? (v >= 0.5 ? 1.0 : 0.0) : (double) t.clamp ((float) v);
    }

    // The value lines' spacing: the smallest round step that keeps them apart.
    double valueStep() const
    {
        const auto least = (vHi - vLo) * 30.0 / (double) juce::jmax (1, plot().getHeight());

        if (target().isDecibels())
        {
            for (const auto s : { 0.1, 0.25, 0.5, 1.0, 2.0, 3.0, 6.0, 12.0, 24.0 })
                if (s >= least)
                    return s;

            return 48.0;
        }

        for (const auto s : { 0.001, 0.0025, 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5 })
            if (s >= least)
                return s;

        return 1.0;
    }

    //==============================================================================
    void resized() override
    {
        auto bar = getLocalBounds().removeFromTop (toolbarH).reduced (6, 4);
        laneBox.setBounds (bar.removeFromLeft (230));
        bar.removeFromLeft (8);
        snapBox.setBounds (bar.removeFromLeft (120));
        bar.removeFromLeft (8);
        valueBox.setBounds (bar.removeFromLeft (96));
        bar.removeFromLeft (8);
        followButton.setBounds (bar.removeFromLeft (80));

        if (needsFrame)
            frame();
    }

    void paint (juce::Graphics& g) override
    {
        if (app.session == nullptr || ! owner.isValid())
            return;

        const auto& c = editorColours();
        g.setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 12.0f, juce::Font::plain)));
        g.fillAll (c.bg);

        const auto pts = points();
        const auto theLane = lane();
        const bool off = theLane.isValid() && App::laneOff (theLane);

        // Toolbar: what's under the mouse, then what the mouse does.
        g.setColour (c.panel);
        g.fillRect (0, 0, getWidth(), toolbarH);
        g.setColour (c.dim);
        g.drawText ((off ? juce::String (L"the lane is off (shift+O on it) \x00b7 ") : juce::String())
                        + (hover.isNotEmpty() ? hover
                                              : juce::String (L"double-click: a point (on one: takes it away) \x00b7 drag: move (shift: fine \x00b7 ctrl: value only \x00b7 alt: off the grid) \x00b7 drag space: select \x00b7 arrows nudge \x00b7 f: fit \x00b7 ctrl+wheel / alt+wheel: zoom")),
                    followButton.getRight() + 12, 0, getWidth() - followButton.getRight() - 18, toolbarH, juce::Justification::centredLeft, true);

        // Ruler: bar numbers, beat ticks when there's room; the track's clips along its foot.
        g.setColour (c.panel);
        g.fillRect (0, toolbarH, getWidth(), rulerH);
        const auto bpb = (double) juce::jmax (1, app.session->beatsPerBar());
        const auto pxPerBeat = 1.0 / bpp;
        const auto everyBars = pxPerBeat * bpb < 50.0 ? std::ceil (50.0 / (pxPerBeat * bpb)) : 1.0;
        const auto first = std::max (0.0, std::floor (beatAt ((float) axisW))), last = beatAt ((float) getWidth());

        {
            juce::Graphics::ScopedSaveState state (g);
            g.reduceClipRegion (axisW, toolbarH, getWidth() - axisW, getHeight() - toolbarH);

            for (auto b = first; b <= last; b += 1.0)
            {
                const auto x = xOf (b);
                const bool barLine = std::fmod (b, bpb) == 0.0;
                const auto bar = std::floor (b / bpb);

                if (barLine && std::fmod (bar, everyBars) == 0.0)
                {
                    g.setColour (c.text);
                    g.fillRect (x, (float) toolbarH, 1.0f, 12.0f);
                    g.drawText (juce::String ((int) bar + 1), (int) x + 3, toolbarH, 50, 14, juce::Justification::centredLeft, false);
                    g.setColour (c.bar);
                    g.fillRect (x, (float) (toolbarH + rulerH), 1.0f, (float) (getHeight() - toolbarH - rulerH));
                }
                else if (! barLine && pxPerBeat >= 10.0)
                {
                    g.setColour (c.dim);
                    g.fillRect (x, (float) toolbarH + 8.0f, 1.0f, 5.0f);
                    g.setColour (c.faint);
                    g.fillRect (x, (float) (toolbarH + rulerH), 1.0f, (float) (getHeight() - toolbarH - rulerH));
                }
            }

            // The snap grid, faintly, when its lines are finer than beats and far enough apart.
            if (const auto step = gridBeats(); step > 0.0 && step < 1.0 && step / bpp >= 8.0)
            {
                g.setColour (c.faint.withAlpha (0.45f));

                for (auto b = std::ceil (first / step) * step; b <= last; b += step)
                    if (std::abs (b - std::round (b)) > 1.0e-6)
                        g.fillRect (xOf (b), (float) (toolbarH + rulerH), 1.0f, (float) (getHeight() - toolbarH - rulerH));
            }

            if (owner.hasType (ids::TRACK))
            {
                g.setColour (c.clip.brighter (0.25f));
                auto strip = [&] (double from, double to)
                {
                    g.fillRect (juce::Rectangle<float> (xOf (from), (float) (toolbarH + rulerH - 7), std::max (1.0f, xOf (to) - xOf (from) - 1.0f), 5.0f));
                };

                for (const auto& clip : Session::clips (owner))
                    strip ((double) (juce::int64) clip[ids::start] / spb(), (double) ((juce::int64) clip[ids::start] + (juce::int64) clip[ids::length]) / spb());

                for (const auto& clip : Session::beatClips (owner))
                    strip ((double) clip[ids::beat], Session::clipEnd (clip));
            }
        }

        // The value scale: lines across, named down the side.
        g.setColour (c.panel);
        g.fillRect (0, toolbarH + rulerH, axisW, getHeight() - toolbarH - rulerH);
        const auto step = valueStep();

        for (auto v = std::ceil (vLo / step - 1.0e-9) * step; v <= vHi + 1.0e-9; v += step)
        {
            const auto y = yOf (v);
            const bool zero = std::abs (v) < step * 0.01;
            g.setColour (zero ? c.bar : c.faint);
            g.fillRect ((float) axisW, y, (float) (getWidth() - axisW), 1.0f);
            g.setColour (c.dim);
            g.drawText (textOf (std::abs (v) < 1.0e-9 ? 0.0 : v), 2, (int) y - 8, axisW - 8, 16, juce::Justification::centredRight, false);
        }

        juce::Graphics::ScopedSaveState state (g);
        g.reduceClipRegion (axisW, toolbarH + rulerH, getWidth() - axisW, getHeight() - toolbarH - rulerH);

        // taw's time selection, under the curve.
        if (app.hasTimeSelection())
        {
            const auto sel = app.timeSelection();
            const auto x0 = xOf ((double) sel.getStart() / spb()), x1 = xOf ((double) sel.getEnd() / spb());
            g.setColour (c.selection.withAlpha (0.35f));
            g.fillRect (juce::Rectangle<float> (x0, (float) (toolbarH + rulerH), std::max (1.0f, x1 - x0), (float) (getHeight() - toolbarH - rulerH)));
        }

        // The curve: level up to the first point, through them, level after the last.
        const auto curve = off ? c.dim : c.accent;
        const auto left = (float) axisW, right = (float) getWidth();
        juce::Path path;

        if (pts.empty())
        {
            const auto y = yOf (app.staticValue (owner, param, false));
            path.startNewSubPath (left, y);
            path.lineTo (right, y);
            const float dashes[] = { 6.0f, 5.0f };
            juce::Path dashed;
            juce::PathStrokeType (1.2f).createDashedStroke (dashed, path, dashes, 2);
            g.setColour (c.dim);
            g.fillPath (dashed);
        }
        else
        {
            path.startNewSubPath (std::min (left, xOf ((double) pts.front()[ids::beat])), yOf ((double) pts.front()[ids::val]));

            for (size_t i = 0; i < pts.size(); ++i)
            {
                const auto x = xOf ((double) pts[i][ids::beat]), y = yOf ((double) pts[i][ids::val]);

                if (steps() && i > 0)
                    path.lineTo (x, yOf ((double) pts[i - 1][ids::val]));

                path.lineTo (x, y);
            }

            path.lineTo (std::max (right, xOf ((double) pts.back()[ids::beat])), yOf ((double) pts.back()[ids::val]));

            auto fill = path;
            fill.lineTo (path.getCurrentPosition().x, (float) getHeight());
            fill.lineTo (path.getBounds().getX(), (float) getHeight());
            fill.closeSubPath();
            g.setColour (curve.withAlpha (0.10f));
            g.fillPath (fill);
            g.setColour (curve);
            g.strokePath (path, juce::PathStrokeType (1.6f));

            for (const auto& p : pts)
            {
                const auto x = xOf ((double) p[ids::beat]), y = yOf ((double) p[ids::val]);

                if (x < left - dot || x > right + dot)
                    continue;

                const bool sel = isSelected (p);
                const juce::Rectangle<float> r (x - dot * 0.5f, y - dot * 0.5f, dot, dot);
                g.setColour (sel ? c.noteSelected : c.bg);
                g.fillRect (r);
                g.setColour (sel ? c.text : curve);
                g.drawRect (r, 1.4f);
            }
        }

        if (drag == Drag::band && moved)
        {
            const juce::Rectangle<float> band (downAt, bandTo);
            g.setColour (c.selection.withAlpha (0.3f));
            g.fillRect (band);
            g.setColour (c.text.withAlpha (0.7f));
            g.drawRect (band, 1.0f);
        }

        auto line = [&] (juce::int64 pos, juce::Colour colour, float w)
        {
            g.setColour (colour);
            g.fillRect (xOf ((double) pos / spb()), (float) toolbarH, w, (float) (getHeight() - toolbarH));
        };

        if (! app.engine.isRolling() || app.cursor != app.heardPlayhead())
            line (app.cursor, c.accent.withAlpha (0.7f), 1.0f);

        if (app.engine.isRolling())
            line (app.heardPlayhead(), app.recording ? c.rec : c.play, 2.0f);

        // The scroll bar, over the foot of everything: the view's thumb, brighter while it's dragged.
        g.setColour (c.panel);
        g.fillRect (scrollArea());
        g.setColour (drag == Drag::scroll ? c.text : c.dim);
        g.fillRoundedRectangle (scrollThumb (drag == Drag::scroll ? scrolling : scrollStretch()), 3.0f);
    }

    //==============================================================================
    // The point under the mouse (the nearest within reach), or invalid.
    juce::ValueTree pointAt (juce::Point<float> at) const
    {
        juce::ValueTree best;
        float bestD = grab * grab + 0.5f;

        for (const auto& p : points())
        {
            const auto dx = xOf ((double) p[ids::beat]) - at.x, dy = yOf ((double) p[ids::val]) - at.y;

            if (const auto d = dx * dx + dy * dy; d < bestD)
                bestD = d, best = p;
        }

        return best;
    }

    juce::String describe (double beat, double v)
    {
        return app.formatBars ((juce::int64) std::llround (beat * spb())) + L" \x00b7 " + textOf (v);
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        if (app.session == nullptr || ! owner.isValid())
            return;

        if (e.y < toolbarH + rulerH || e.x < axisW || e.y >= getHeight() - scrollH)
        {
            hover.clear();
            setMouseCursor (juce::MouseCursor::NormalCursor);
        }
        else if (const auto p = pointAt (e.position); p.isValid())
        {
            hover = "point: " + describe ((double) p[ids::beat], (double) p[ids::val]) + L" \x00b7 drag it, or type its value in the box";
            setMouseCursor (juce::MouseCursor::DraggingHandCursor);
        }
        else
        {
            const auto beat = std::max (0.0, beatAt (e.position.x));
            hover = describe (beat, fitValue (valAt (e.position.y))) + L" \x00b7 the curve here: " + textOf (curveAt (points(), beat));
            setMouseCursor (juce::MouseCursor::CrosshairCursor);
        }

        repaint (0, 0, getWidth(), toolbarH);
    }

    void mouseExit (const juce::MouseEvent&) override
    {
        hover.clear();
        repaint (0, 0, getWidth(), toolbarH);
    }

    // How far the selected points can go in time, either way, before one meets a point that
    // isn't selected (or the session's start): points keep their order.
    void findLimits()
    {
        const auto all = points();
        minDelta = -1.0e12, maxDelta = 1.0e12;

        for (size_t i = 0; i < all.size(); ++i)
        {
            if (! isSelected (all[i]))
                continue;

            const auto beat = (double) all[i][ids::beat];
            auto lo = -beat, hi = 1.0e12;

            for (auto j = i; j-- > 0;)
                if (! isSelected (all[j]))
                {
                    lo = (double) all[j][ids::beat] - beat;
                    break;
                }

            for (auto j = i + 1; j < all.size(); ++j)
                if (! isSelected (all[j]))
                {
                    hi = (double) all[j][ids::beat] - beat;
                    break;
                }

            minDelta = std::max (minDelta, lo);
            maxDelta = std::min (maxDelta, hi);
        }

        minDelta = std::min (0.0, minDelta);
        maxDelta = std::max (0.0, maxDelta);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        grabKeyboardFocus();
        drag = Drag::none;
        moved = false;

        if (app.session == nullptr || ! owner.isValid() || e.y < toolbarH)
            return;

        downAt = bandTo = e.position;

        if (e.y < toolbarH + rulerH)
        {
            drag = Drag::ruler;
            app.moveTo ((juce::int64) std::llround (snap (beatAt (e.position.x), e.mods.isAltDown()) * spb()));
            repaint();
            return;
        }

        if (e.x < axisW)
            return;

        // The scroll bar: the thumb drags; a press beside it brings the view there first.
        if (scrollArea().contains (e.getPosition()))
        {
            scrolling = scrollStretch();
            const auto thumb = scrollThumb (scrolling);
            thumbGrab = thumb.contains (e.position.x, thumb.getCentreY()) ? e.position.x - thumb.getX() : thumb.getWidth() * 0.5f;
            drag = Drag::scroll;
            mouseDrag (e);
            return;
        }

        if (const auto p = pointAt (e.position); p.isValid())
        {
            if (e.mods.isShiftDown() && isSelected (p) && selected.size() > 1)
                selected.erase (std::remove (selected.begin(), selected.end(), p), selected.end());
            else if (e.mods.isShiftDown() && ! isSelected (p))
                selected.push_back (p);
            else if (! isSelected (p))
                selected = { p };

            if (isSelected (p))
            {
                drag = Drag::move;
                grabbed = { p, (double) p[ids::beat], (double) p[ids::val] };
                origs.clear();

                for (const auto& s : selected)
                    origs.push_back ({ s, (double) s[ids::beat], (double) s[ids::val] });

                findLimits();
            }
        }
        else
        {
            drag = Drag::band;
            bandAdds = e.mods.isShiftDown();

            if (! bandAdds)
                selected.clear();
        }

        syncValueBox();
        repaint();
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (app.session == nullptr || ! owner.isValid())
            return;

        switch (drag)
        {
            case Drag::ruler:
                app.moveTo ((juce::int64) std::llround (snap (beatAt (e.position.x), e.mods.isAltDown()) * spb()), true);
                break;

            case Drag::band:
                moved = moved || e.getDistanceFromDragStart() > 2;
                bandTo = e.position;
                break;

            case Drag::move:
            {
                if (! moved && e.getDistanceFromDragStart() <= 2)
                    return;

                if (! std::exchange (moved, true))
                    app.beginEdit (origs.size() > 1 ? "move points" : "move point");

                // In time, the point held goes to the grid and the others keep their distance
                // from it; in value they all go as far as the mouse has (shift: a tenth of it).
                const auto goal = snap (grabbed.beat + (beatAt (e.position.x) - beatAt (downAt.x)), e.mods.isAltDown());
                const auto dBeat = ctrlOrCmd (e.mods) ? 0.0 : juce::jlimit (minDelta, maxDelta, goal - grabbed.beat);
                const auto dVal = (valAt (e.position.y) - valAt (downAt.y)) * (e.mods.isShiftDown() ? 0.1 : 1.0);

                for (const auto& o : origs)
                {
                    auto node = o.node;
                    node.setProperty (ids::beat, std::max (0.0, o.beat + dBeat), app.um());
                    node.setProperty (ids::val, fitValue (o.val + dVal), app.um());
                }

                hover = "point: " + describe ((double) grabbed.node[ids::beat], (double) grabbed.node[ids::val]);
                syncValueBox();
                break;
            }

            case Drag::scroll:
            {
                const auto area = scrollArea().toFloat();
                viewStart = scrolling.from + (double) ((e.position.x - thumbGrab - area.getX()) / area.getWidth()) * scrolling.beats;
                viewStart = std::max (-viewBeats() * 0.5, viewStart);
                break;
            }

            case Drag::none:
                break;
        }

        repaint();
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (drag == Drag::band && moved)
        {
            const juce::Rectangle<float> band (downAt, bandTo);

            for (const auto& p : points())
                if (band.expanded (1.0f).contains (xOf ((double) p[ids::beat]), yOf ((double) p[ids::val])) && ! isSelected (p))
                    selected.push_back (p);
        }

        drag = Drag::none;
        moved = false;
        origs.clear();
        syncValueBox();
        repaint();
    }

    // Double-click: a point there (on the grid), or the point under the mouse taken away.
    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (app.session == nullptr || ! owner.isValid() || e.y < toolbarH + rulerH || e.x < axisW || e.y >= getHeight() - scrollH)
            return;

        drag = Drag::none; // the second press started a drag: there's nothing to drag now
        origs.clear();

        if (auto p = pointAt (e.position); p.isValid())
        {
            app.beginEdit ("delete point");
            selected.erase (std::remove (selected.begin(), selected.end(), p), selected.end());
            p.getParent().removeChild (p, app.um());
        }
        else
        {
            const auto beat = snap (beatAt (e.position.x), e.mods.isAltDown());
            const auto value = fitValue (valAt (e.position.y));
            app.beginEdit ("add point");
            auto theLane = lane();

            if (! theLane.isValid())
            {
                theLane = juce::ValueTree (ids::AUTO, { { ids::param, param } });
                owner.appendChild (theLane, app.um());
            }

            // A lane's first point: the curve starts where the parameter was set, at the session's
            // start, and goes to the point from there.
            if (theLane.getNumChildren() == 0 && beat > 1.0e-6)
                theLane.appendChild (Session::makePoint (0.0, app.staticValue (owner, param, false)), app.um());

            auto point = Session::makePoint (beat, value);
            theLane.appendChild (point, app.um());
            selected = { point };
        }

        syncValueBox();
        repaint();
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        const auto dy = w.deltaY != 0.0f ? w.deltaY : w.deltaX;

        if (ctrlOrCmd (e.mods))
            zoomAround (e.position.x, std::pow (1.25, -dy * 4.0));
        else if (e.mods.isAltDown())
        {
            // The value scale, around the value under the mouse.
            const auto t = target();
            const auto at = valAt (e.position.y), factor = std::pow (1.25, -(double) dy * 4.0);
            const auto full = (double) t.maximum() - (double) t.minimum();
            const auto span = juce::jlimit (full * 0.002, full, (vHi - vLo) * factor);
            const auto share = (at - vLo) / (vHi - vLo);
            setValueView (at - share * span, span);
        }
        else if (e.mods.isShiftDown())
            setValueView (vLo + (double) dy * (vHi - vLo) * 0.25, vHi - vLo);
        else
            viewStart -= (double) dy * (double) (getWidth() - axisW) * bpp * 0.25;

        viewStart = std::max (-(double) (getWidth() - axisW) * bpp * 0.5, viewStart);
        repaint();
    }

    void setValueView (double lo, double span)
    {
        const auto t = target();
        lo = juce::jlimit ((double) t.minimum(), std::max ((double) t.minimum(), (double) t.maximum() - span), lo);
        vLo = lo;
        vHi = std::min ((double) t.maximum(), lo + span);
    }

    void zoomAround (float x, double factor)
    {
        const auto at = beatAt (x);
        bpp = juce::jlimit (1.0e-4, 16.0, bpp * factor);
        viewStart = at - (double) (x - (float) axisW) * bpp;
    }

    // The keys' zoom: taw's cursor ends up in the middle of the view, so what you zoomed in on
    // is there without scrolling to it. While taw plays with follow on it's the playhead.
    void zoomToCursor (double factor)
    {
        const auto middle = (double) (app.engine.isRolling() && app.editorFollow ? app.heardPlayhead() : app.cursor) / spb();
        bpp = juce::jlimit (1.0e-4, 16.0, bpp * factor);
        viewStart = std::max (-viewBeats() * 0.5, middle - viewBeats() * 0.5);
    }

    //==============================================================================
    void prune()
    {
        const auto theLane = lane();
        selected.erase (std::remove_if (selected.begin(), selected.end(), [&] (const juce::ValueTree& p) { return ! theLane.isValid() || p.getParent() != theLane; }),
                        selected.end());
    }

    // The box shows the selected points' value when they agree (as it would be typed).
    void syncValueBox()
    {
        if (valueBox.hasKeyboardFocus (true))
            return;

        prune();
        juce::String text;

        if (! selected.empty())
        {
            const auto v = (double) selected.front()[ids::val];

            if (std::all_of (selected.begin(), selected.end(), [v] (const juce::ValueTree& p) { return std::abs ((double) p[ids::val] - v) < 1.0e-9; }))
                text = typedText (v);
        }

        if (valueBox.getText() != text)
            valueBox.setText (text, juce::dontSendNotification);
    }

    void typeValue (const juce::String& text)
    {
        prune();
        double v = 0.0;

        if (selected.empty() || app.session == nullptr || ! app.parseAutomationValue (param, text, v))
            return;

        app.beginEdit (selected.size() > 1 ? "set points" : "set point");

        for (auto& p : selected)
            p.setProperty (ids::val, fitValue (v), app.um());

        repaint();
    }

    void nudge (double dBeat, double dVal)
    {
        prune();

        if (selected.empty())
            return;

        findLimits();
        dBeat = juce::jlimit (minDelta, maxDelta, dBeat);
        app.beginEdit (selected.size() > 1 ? "nudge points" : "nudge point", "auto editor nudge");

        for (auto& p : selected)
        {
            p.setProperty (ids::beat, std::max (0.0, (double) p[ids::beat] + dBeat), app.um());
            p.setProperty (ids::val, fitValue ((double) p[ids::val] + dVal), app.um());
        }

        hover = "point: " + describe ((double) selected.front()[ids::beat], (double) selected.front()[ids::val]);
        syncValueBox();
    }

    bool keyPressed (const juce::KeyPress& kp) override
    {
        if (app.session == nullptr || ! owner.isValid())
            return false;

        prune();
        const auto ch = kp.getTextCharacter();
        const auto mods = kp.getModifiers();
        const auto code = kp.getKeyCode();
        const bool plain = ! ctrlOrCmd (mods) && ! mods.isAltDown();
        const bool some = ! selected.empty();

        // The arrows nudge the selected points: up and down a small step in value (shift: ten
        // of them), left and right a grid step in time.
        const auto t = target();
        const auto fine = t.isDecibels() ? 0.1 : t.kind == Kind::pan ? 0.01 : t.kind == Kind::mute ? 1.0 : 0.002;
        const auto valueStepNow = fine * (mods.isShiftDown() && t.kind != Kind::mute ? 10.0 : 1.0);
        const auto timeStep = gridBeats() > 0.0 ? gridBeats() : 1.0 / 64.0;

        if (some && plain && code == juce::KeyPress::upKey)
            nudge (0.0, valueStepNow);
        else if (some && plain && code == juce::KeyPress::downKey)
            nudge (0.0, -valueStepNow);
        else if (some && plain && code == juce::KeyPress::leftKey)
            nudge (-timeStep, 0.0);
        else if (some && plain && code == juce::KeyPress::rightKey)
            nudge (timeStep, 0.0);
        else if (some && (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey))
        {
            app.beginEdit (selected.size() > 1 ? "delete points" : "delete point");

            for (auto& p : selected)
                p.getParent().removeChild (p, app.um());

            selected.clear();
            syncValueBox();
        }
        else if (ctrlOrCmd (mods) && (code == 'A' || code == 'a'))
        {
            selected = points();
            syncValueBox();
        }
        else if (code == juce::KeyPress::returnKey && some)
            valueBox.grabKeyboardFocus(); // type the value
        else if (ch == 'f' && plain)
        {
            frame();
            frameValues (true);
        }
        else if (((ch == '+' || ch == '=') && ! ctrlOrCmd (mods)) || (ch == 't' && plain))
            zoomToCursor (1.0 / 1.5);
        else if ((ch == '-' && ! ctrlOrCmd (mods)) || (ch == 'r' && plain))
            zoomToCursor (1.5);
        else if (code == juce::KeyPress::escapeKey)
        {
            if (some)
            {
                selected.clear(); // first the selection, then the keyboard back to taw
                syncValueBox();
            }
            else
                app.console.focusTerminal();
        }
        else
        {
            // Everything else is taw's: space plays, ctrl+z undoes, shift+E closes this.
            const auto k = keyForTaw (kp);

            if (k.code == Key::None)
                return false;

            app.deferredKeys.push_back (k);
        }

        repaint();
        return true;
    }

    //==============================================================================
    void timerCallback() override
    {
        if (app.session == nullptr || ! owner.isValid())
            return;

        // The setting is shared (the follow command, project, another editor's box).
        if (followButton.getToggleState() != app.editorFollow)
            followButton.setToggleState (app.editorFollow, juce::dontSendNotification);

        // Playback takes the view along only with follow on, and never under a drag.
        if (app.editorFollow && app.engine.isRolling() && drag == Drag::none)
        {
            const auto at = (double) app.heardPlayhead() / spb(), width = (double) (getWidth() - axisW) * bpp;

            if (at < viewStart || at > viewStart + width)
                viewStart = at - width * 0.1;
        }

        // The cursor moved from the keys to somewhere out of view: the view goes with it.
        if (! app.engine.isRolling() && drag == Drag::none && app.cursor != lastCursor && lastCursor >= 0)
        {
            const auto at = (double) app.cursor / spb(), width = (double) (getWidth() - axisW) * bpp;

            if (at < viewStart)
                viewStart = std::max (-width * 0.5, at - width * 0.1);
            else if (at > viewStart + width)
                viewStart = at - width * 0.9;
        }

        if (dirty || app.engine.isRolling() || app.cursor != lastCursor || app.timeAnchor != lastAnchor || app.timeHead != lastHead)
        {
            if (std::exchange (dirty, false))
            {
                // An undo, an agent or taw's own keys changed the lanes: what's selected may be gone.
                if (drag == Drag::none)
                {
                    fillLaneBox();
                    syncValueBox();
                }
            }

            lastCursor = app.cursor;
            lastAnchor = app.timeAnchor;
            lastHead = app.timeHead;
            repaint();
        }
    }

    void valueTreePropertyChanged (juce::ValueTree&, const juce::Identifier&) override { dirty = true; }
    void valueTreeChildAdded (juce::ValueTree&, juce::ValueTree&) override { dirty = true; }
    void valueTreeChildRemoved (juce::ValueTree&, juce::ValueTree&, int) override { dirty = true; }
    void valueTreeChildOrderChanged (juce::ValueTree&, int, int) override { dirty = true; }
};

//==============================================================================
struct AutoEditor::Window final : EditorWindow<Graph>
{
    explicit Window (App& owner) : EditorWindow<Graph> ("automation editor", new Graph (owner), 1100, 480) {}
};

AutoEditor::AutoEditor (App& a) : app (a) {}
AutoEditor::~AutoEditor() { close(); }

void AutoEditor::open (const juce::ValueTree& owner, const juce::String& param)
{
    if (window == nullptr)
        window = std::make_unique<Window> (app);

    window->content->show (owner, param);
    window->showWithKeys();
}

void AutoEditor::close()
{
    if (window != nullptr && window->isActiveWindow())
        app.console.focusTerminal();

    window.reset();
}

bool AutoEditor::isOpen() const { return window != nullptr && window->isVisible(); }
void* AutoEditor::nativeHandle() const { return isOpen() ? window->getWindowHandle() : nullptr; }

void AutoEditor::poll()
{
    if (window == nullptr)
        return;

    // Closed with its button, or its track gone (undone, removed). The mix's is the session's.
    const auto o = window->content->owner;

    if (window->closeRequested || ! o.isValid() || (o.hasType (ids::TRACK) && ! o.getParent().isValid()))
        close();
}
} // namespace taw
