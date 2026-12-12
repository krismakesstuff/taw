// The hit editor window (see HitEditor.h). One component draws the ruler, the rows (one per
// sample track) with their hits, and the velocity lane underneath, and handles the mouse. Time
// is in beats, on the timeline: a hit is kept in its clip's content, so every edit goes through
// the clip it's in (which grows to take a hit dragged past its edge).

#include "HitEditor.h"
#include "App.h"
#include "EditorWindow.h"

#include <optional>

namespace taw
{
namespace
{
constexpr int toolbarH = 32, rulerH = 30, labelW = 160, laneH = 96, gap = 4, scrollH = 14;
constexpr int minRowH = 20, maxRowH = 64;
constexpr float minVel = 0.02f; // a hit at nothing would be there and never heard
constexpr double hair = 1.0 / 1024.0; // a clip's end is open: it reaches just past its last hit

struct SnapChoice
{
    const char* name;
    double beats; // 0: off; -1: a bar
};

const SnapChoice snapChoices[] = { { "snap: off", 0.0 },   { "snap: bar", -1.0 },  { "snap: beat", 1.0 },         { "snap: 1/8", 0.5 },
                                   { "snap: 1/16", 0.25 }, { "snap: 1/32", 0.125 }, { "snap: 1/8 triplet", 1.0 / 3.0 }, { "snap: 1/16 triplet", 1.0 / 6.0 } };
} // namespace

//==============================================================================
struct HitEditor::Grid final : juce::Component, private juce::Timer, private juce::ValueTree::Listener
{
    explicit Grid (App& a) : app (a)
    {
        setWantsKeyboardFocus (true);

        for (int i = 0; i < (int) std::size (snapChoices); ++i)
            snapBox.addItem (snapChoices[i].name, i + 1);

        // The session's grid step to start with (grid 8: eighths), sixteenths if it's none of these.
        int choice = 5;

        if (app.session != nullptr)
            for (int i = 2; i < 6; ++i)
                if (std::abs (snapChoices[i].beats - app.session->fineStepBeats()) < 1.0e-9)
                    choice = i + 1;

        snapBox.setSelectedId (choice, juce::dontSendNotification);
        snapBox.onChange = [this]
        {
            repaint();
            grabKeyboardFocus();
        };

        const auto& c = editorColours();
        snapBox.setWantsKeyboardFocus (false);
        snapBox.setColour (juce::ComboBox::backgroundColourId, c.panel);
        snapBox.setColour (juce::ComboBox::textColourId, c.text);
        snapBox.setColour (juce::ComboBox::outlineColourId, c.faint);
        snapBox.setColour (juce::ComboBox::arrowColourId, c.dim);
        addAndMakeVisible (snapBox);
        startTimerHz (30);
    }

    ~Grid() override { watched.removeListener (this); }

    void show (const juce::ValueTree& ownerIn)
    {
        watched.removeListener (this);
        owner = ownerIn;
        // The whole session is watched: a kit's hits are on other tracks than the kit.
        watched = app.session != nullptr ? app.session->tree() : juce::ValueTree();
        watched.addListener (this);
        selected.clear();
        activeRow = 0;
        rowScroll = 0;
        needsFrame = true;
        frame (false);
        repaint();
    }

    juce::String title() const
    {
        if (! owner.isValid() || app.session == nullptr)
            return "hit editor";

        const auto t = indexOf (owner);
        return (t >= 0 ? app.trackLabel (t) + " " : juce::String()) + owner[ids::name].toString()
               + (Session::isKit (owner) ? juce::String (L" \x00b7 kit: every pad's hits") : juce::String (L" \x00b7 hits"));
    }

    juce::ValueTree owner;

private:
    App& app;
    juce::ComboBox snapBox;
    juce::ValueTree watched;

    double viewStart = 0.0, bpp = 0.02; // beats, beats per pixel
    int rowScroll = 0, activeRow = 0;   // rows scrolled off the top; the row last clicked (its velocities show)
    bool dirty = true, needsFrame = true;
    juce::int64 lastCursor = -1, lastAnchor = -2, lastHead = -2;
    juce::String hover;
    float lastVel = 0.8f; // what a new hit gets: the last one touched

    std::vector<juce::ValueTree> selected; // HIT nodes

    struct Row
    {
        int index; // the track's, in the session
        juce::ValueTree track;
    };

    // A hit where it plays: its node, the clip it's in, its beat on the timeline, its row here.
    struct Placed
    {
        juce::ValueTree node, clip;
        double beat;
        float vel;
        int row;
    };

    struct Orig
    {
        juce::ValueTree node, clip;
        double beat, zero; // on the timeline; where its clip's content starts
        float vel;
    };

    struct ClipOrig
    {
        juce::ValueTree clip;
        double beat, offset, len;
    };

    enum class Drag { none, ruler, move, band, paint, velocity, velocityAll, scroll };
    Drag drag = Drag::none;

    struct Stretch
    {
        double from = 0.0, beats = 1.0;
    };
    Stretch scrolling {};   // the bar's stretch while its thumb is dragged (it mustn't change under the mouse)
    float thumbGrab = 0.0f; // where on the thumb it was grabbed, from its left
    std::vector<Orig> origs;
    std::vector<ClipOrig> clipOrigs;
    double grabbedBeat = 0.0, minDelta = 0.0;
    int paintRow = -1;
    juce::Point<float> downAt, bandTo;
    bool moved = false, bandAdds = false, copyOnDrag = false;

    //==============================================================================
    double spb() const { return app.session->samplesPerBeat(); }

    int indexOf (const juce::ValueTree& track) const
    {
        for (int i = 0; app.session != nullptr && i < app.session->numTracks(); ++i)
            if (app.session->track (i) == track)
                return i;

        return -1;
    }

    // A sample track: itself. A kit: its pads, in pad order.
    std::vector<Row> rows() const
    {
        std::vector<Row> out;

        if (app.session == nullptr || ! owner.isValid())
            return out;

        const auto t = indexOf (owner);

        if (t < 0)
            return out;

        if (Session::isKit (owner))
        {
            for (auto m : app.kitMembers (t))
                out.push_back ({ m, app.session->track (m) });
        }
        else if (Session::isSampleTrack (owner))
            out.push_back ({ t, owner });

        return out;
    }

    std::vector<Placed> placed (const std::vector<Row>& rs) const
    {
        std::vector<Placed> out;

        for (int r = 0; r < (int) rs.size(); ++r)
            for (const auto& h : Session::placedHits (rs[(size_t) r].track))
                out.push_back ({ h.node, h.clip, h.beat, h.vel, r });

        return out;
    }

    bool isSelected (const juce::ValueTree& h) const { return std::find (selected.begin(), selected.end(), h) != selected.end(); }

    // What's selected may be gone (an undo, an agent, taw's own keys): only hits still in a clip
    // on one of the rows stay.
    void prune()
    {
        const auto rs = rows();
        selected.erase (std::remove_if (selected.begin(), selected.end(),
                                        [&] (const juce::ValueTree& h)
                                        {
                                            const auto track = h.getParent().getParent();
                                            return ! track.isValid() || std::none_of (rs.begin(), rs.end(), [&] (const Row& r) { return r.track == track; });
                                        }),
                        selected.end());
    }

    //==============================================================================
    int gridTop() const { return toolbarH + rulerH; }
    int laneBottom() const { return getHeight() - scrollH; } // where the velocity lane ends: under it, the scroll bar
    int gridBottom() const { return laneBottom() - laneH - gap; }
    double viewBeats() const { return (double) (getWidth() - labelW) * bpp; }
    juce::Rectangle<int> scrollArea() const { return { labelW, laneBottom(), getWidth() - labelW, scrollH }; }

    // The scroll bar along the bottom: the stretch of time it stands for (from the session's
    // start, or the view's if that's before it, to a few bars past the last clip on any row, the
    // cursor and the view), and where the view's thumb is in it.
    Stretch scrollStretch() const
    {
        double end = std::max (viewStart + viewBeats(), (double) app.cursor / spb());

        for (const auto& r : rows())
            for (const auto& clip : Session::beatClips (r.track))
                end = std::max (end, Session::clipEnd (clip));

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
    int rowH (int count) const { return juce::jlimit (minRowH, maxRowH, (gridBottom() - gridTop()) / juce::jmax (1, count)); }
    int rowY (int row, int h) const { return gridTop() + (row - rowScroll) * h; }
    int rowsThatFit (int h) const { return juce::jmax (1, (gridBottom() - gridTop()) / juce::jmax (1, h)); }

    // The row at y, or -1 (above or below the rows, or past the last one).
    int rowAt (int y, int count) const
    {
        if (y < gridTop() || y >= gridBottom() || count <= 0)
            return -1;

        const auto row = (y - gridTop()) / rowH (count) + rowScroll;
        return row < count ? row : -1;
    }

    void clampRowScroll (int count)
    {
        rowScroll = juce::jlimit (0, juce::jmax (0, count - rowsThatFit (rowH (count))), rowScroll);
        activeRow = juce::jlimit (0, juce::jmax (0, count - 1), activeRow);
    }

    float xOf (double beat) const { return (float) labelW + (float) ((beat - viewStart) / bpp); }
    double beatAt (float x) const { return viewStart + (double) (x - (float) labelW) * bpp; }

    juce::Rectangle<int> laneArea() const { return { labelW, laneBottom() - laneH + 8, getWidth() - labelW, laneH - 16 }; }
    float velY (float v) const
    {
        const auto a = laneArea();
        return (float) a.getBottom() - v * (float) a.getHeight();
    }
    float velAt (float y) const
    {
        const auto a = laneArea();
        return juce::jlimit (minVel, 1.0f, ((float) a.getBottom() - y) / (float) juce::jmax (1, a.getHeight()));
    }

    double gridBeats() const
    {
        const auto beats = snapChoices[juce::jlimit (0, (int) std::size (snapChoices) - 1, snapBox.getSelectedId() - 1)].beats;
        return beats < 0.0 ? (double) juce::jmax (1, app.session->beatsPerBar()) : beats;
    }

    // A hit being moved goes to the nearest grid line; a new one to the start of the cell the
    // mouse is in (a hit is drawn from its beat rightwards, as a step in a step sequencer).
    double snapNear (double beat, bool free) const
    {
        const auto g = gridBeats();
        return std::max (0.0, g > 0.0 && ! free ? std::round (beat / g) * g : beat);
    }

    double snapCell (double beat, bool free) const
    {
        const auto g = gridBeats();
        return std::max (0.0, g > 0.0 && ! free ? std::floor (beat / g + 1.0e-9) * g : beat);
    }

    // How wide a hit is drawn: a grid cell when cells are a sensible size, else a small block.
    float cellW() const
    {
        const auto g = gridBeats();
        return g > 0.0 ? juce::jlimit (5.0f, 18.0f, (float) (g / bpp) - 1.0f) : 6.0f;
    }

    // Taller the harder it hits, standing on the row's floor.
    juce::Rectangle<float> rectOf (const Placed& p, int h) const
    {
        const auto full = (float) (h - 5);
        const auto tall = std::max (3.0f, full * (0.25f + 0.75f * p.vel));
        return { xOf (p.beat), (float) (rowY (p.row, h) + h - 2) - tall, cellW(), tall };
    }

    std::optional<Placed> hitAt (juce::Point<float> at, const std::vector<Row>& rs, const std::vector<Placed>& all) const
    {
        const auto row = rowAt ((int) at.y, (int) rs.size());
        std::optional<Placed> best;
        float bestD = 0.0f;

        if (row < 0)
            return best;

        const auto w = cellW();

        for (const auto& p : all)
        {
            if (p.row != row)
                continue;

            const auto x = xOf (p.beat);

            if (at.x < x - 2.0f || at.x > x + w + 1.0f)
                continue;

            if (const auto d = std::abs (at.x - (x + w * 0.5f)); ! best || d < bestD)
                best = p, bestD = d;
        }

        return best;
    }

    // The hits whose velocity shows in the lane: the active row's, and whatever is selected.
    bool inLane (const Placed& p) const { return p.row == activeRow || isSelected (p.node); }

    std::optional<Placed> stalkAt (float x, const std::vector<Placed>& all) const
    {
        std::optional<Placed> best;
        float bestD = 6.0f;

        for (const auto& p : all)
            if (inLane (p))
                if (const auto d = std::abs (xOf (p.beat) + 1.0f - x); d < bestD || (d <= bestD && best && isSelected (p.node) && ! isSelected (best->node)))
                    best = p, bestD = d;

        return best;
    }

    juce::String rowName (const Row& r) const { return app.trackLabel (r.index) + " " + r.track[ids::name].toString(); }
    juce::String barsAt (double beat) const { return app.formatBars ((juce::int64) std::llround (beat * spb())); }
    static juce::String velText (float v) { return "vel " + juce::String ((int) std::round (v * 100.0f)); }

    //==============================================================================
    // In view: everything the rows have (f), or, when first opened, a few bars from the bar the
    // cursor is in, where the hits are big enough to work on.
    void frame (bool everything)
    {
        if (getWidth() <= labelW || app.session == nullptr || ! owner.isValid())
            return;

        needsFrame = false;
        const auto bar = (double) juce::jmax (1, app.session->beatsPerBar());
        double from = 1.0e12, to = -1.0e12;

        for (const auto& r : rows())
            for (const auto& c : Session::hitClips (r.track))
                from = std::min (from, (double) c[ids::beat]), to = std::max (to, Session::clipEnd (c));

        const auto cursorBar = std::floor ((double) app.cursor / spb() / bar + 1.0e-9) * bar;

        if (to <= from)
            from = cursorBar, to = cursorBar + 4.0 * bar;
        else if (! everything && to - from > 8.0 * bar)
        {
            // A long part: four bars from the cursor's (from the part's start, if the cursor is outside it).
            from = cursorBar >= from && cursorBar < to ? cursorBar : std::floor (from / bar + 1.0e-9) * bar;
            to = from + 4.0 * bar;
        }

        if (to - from < 2.0 * bar)
            to = from + 2.0 * bar;

        bpp = juce::jlimit (1.0e-4, 16.0, (to - from) * 1.06 / (double) (getWidth() - labelW));
        viewStart = from - (to - from) * 0.03;
    }

    void resized() override
    {
        auto bar = getLocalBounds().removeFromTop (toolbarH).reduced (6, 4);
        snapBox.setBounds (bar.removeFromLeft (150));

        if (needsFrame)
            frame (false);
    }

    void paint (juce::Graphics& g) override
    {
        if (app.session == nullptr || ! owner.isValid())
            return;

        const auto& c = editorColours();
        g.setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 12.0f, juce::Font::plain)));
        g.fillAll (c.bg);

        const auto rs = rows();
        const auto all = placed (rs);
        const int count = (int) rs.size();
        const int h = rowH (count);
        const int top = gridTop(), bottom = gridBottom();
        const int lastRow = juce::jmin (count, rowScroll + rowsThatFit (h) + 1);

        // Toolbar: what's under the mouse, then what the mouse does.
        g.setColour (c.panel);
        g.fillRect (0, 0, getWidth(), toolbarH);
        g.setColour (c.dim);
        g.drawText (hover.isNotEmpty() ? hover
                                       : juce::String (L"double-click: a hit (on one: takes it away) \x00b7 ctrl+click, drag: draws them \x00b7 drag a hit: move (ctrl: off the grid \x00b7 alt: copy) \x00b7 drag space: select \x00b7 arrows nudge, up/down: velocity \x00b7 f: fit \x00b7 ctrl+wheel: zoom"),
                    snapBox.getRight() + 12, 0, getWidth() - snapBox.getRight() - 18, toolbarH, juce::Justification::centredLeft, true);

        // The rows' floors, and where each track has a clip (a hit outside one makes or grows one).
        {
            juce::Graphics::ScopedSaveState state (g);
            g.reduceClipRegion (labelW, top, getWidth() - labelW, bottom - top);

            for (int r = rowScroll; r < lastRow; ++r)
            {
                const auto y = rowY (r, h);
                g.setColour (r % 2 == 0 ? c.bg : c.blackRow);
                g.fillRect (labelW, y, getWidth() - labelW, h);
                g.setColour (c.clip.withAlpha (0.16f));

                for (const auto& clip : Session::hitClips (rs[(size_t) r].track))
                {
                    const auto x0 = xOf ((double) clip[ids::beat]), x1 = xOf (Session::clipEnd (clip));
                    g.fillRect (juce::Rectangle<float> (x0, (float) y + 1.0f, std::max (1.0f, x1 - x0 - 1.0f), (float) h - 2.0f));
                }

                g.setColour (c.faint);
                g.fillRect (labelW, y + h - 1, getWidth() - labelW, 1);
            }
        }

        // Ruler: bar numbers, beat ticks when there's room; the rows' clips along its foot.
        g.setColour (c.panel);
        g.fillRect (0, toolbarH, getWidth(), rulerH);
        const auto bpb = (double) juce::jmax (1, app.session->beatsPerBar());
        const auto pxPerBeat = 1.0 / bpp;
        const auto everyBars = pxPerBeat * bpb < 50.0 ? std::ceil (50.0 / (pxPerBeat * bpb)) : 1.0;
        const auto first = std::max (0.0, std::floor (beatAt ((float) labelW))), last = beatAt ((float) getWidth());
        const auto linesTop = (float) top, linesH = (float) (laneBottom() - top);

        {
            juce::Graphics::ScopedSaveState state (g);
            g.reduceClipRegion (labelW, toolbarH, getWidth() - labelW, laneBottom() - toolbarH);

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
                    g.fillRect (x, linesTop, 1.0f, linesH);
                }
                else if (! barLine && pxPerBeat >= 10.0)
                {
                    g.setColour (c.dim);
                    g.fillRect (x, (float) toolbarH + 8.0f, 1.0f, 5.0f);
                    g.setColour (c.faint);
                    g.fillRect (x, linesTop, 1.0f, linesH);
                }
            }

            // The snap grid, faintly, when its lines are finer than beats and far enough apart.
            if (const auto step = gridBeats(); step > 0.0 && step < 1.0 && step / bpp >= 8.0)
            {
                g.setColour (c.faint.withAlpha (0.45f));

                for (auto b = std::ceil (first / step) * step; b <= last; b += step)
                    if (std::abs (b - std::round (b)) > 1.0e-6)
                        g.fillRect (xOf (b), linesTop, 1.0f, linesH);
            }

            g.setColour (c.clip.brighter (0.25f));

            for (const auto& r : rs)
                for (const auto& clip : Session::hitClips (r.track))
                    g.fillRect (juce::Rectangle<float> (xOf ((double) clip[ids::beat]), (float) (toolbarH + rulerH - 7),
                                                        std::max (1.0f, xOf (Session::clipEnd (clip)) - xOf ((double) clip[ids::beat]) - 1.0f), 5.0f));
        }

        // The names down the side: the pad's number and name, the active row's lit.
        g.setColour (c.panel);
        g.fillRect (0, top, labelW, getHeight() - top);

        for (int r = rowScroll; r < lastRow; ++r)
        {
            const auto y = rowY (r, h);

            if (y + h > bottom)
                break;

            g.setColour (r == activeRow && count > 1 ? c.text : c.dim);
            g.drawText (rowName (rs[(size_t) r]), 8, y, labelW - 14, h, juce::Justification::centredLeft, true);
            g.setColour (c.faint);
            g.fillRect (0, y + h - 1, labelW, 1);
        }

        if (count == 0)
        {
            g.setColour (c.dim);
            g.drawText ("this kit has no pads yet: give it one from the browser, or add a sample track into it", labelW + 12, top, getWidth() - labelW - 24, 40,
                        juce::Justification::centredLeft, true);
        }

        g.setColour (c.dim);
        g.drawText (count > 1 && activeRow < count ? "velocity: " + rs[(size_t) activeRow].track[ids::name].toString() : juce::String ("velocity"), 8, laneBottom() - laneH,
                    labelW - 14, 22, juce::Justification::centredLeft, true);

        {
            juce::Graphics::ScopedSaveState state (g);
            g.reduceClipRegion (labelW, top, getWidth() - labelW, laneBottom() - top);

            // taw's time selection, under the hits.
            if (app.hasTimeSelection())
            {
                const auto sel = app.timeSelection();
                const auto x0 = xOf ((double) sel.getStart() / spb()), x1 = xOf ((double) sel.getEnd() / spb());
                g.setColour (c.selection.withAlpha (0.35f));
                g.fillRect (juce::Rectangle<float> (x0, linesTop, std::max (1.0f, x1 - x0), linesH));
            }

            // The velocity lane: full and half marked, a stalk per hit.
            const auto lane = laneArea();
            g.setColour (c.bg);
            g.fillRect (labelW, bottom, getWidth() - labelW, gap);
            g.setColour (c.faint);
            g.fillRect ((float) labelW, velY (1.0f), (float) (getWidth() - labelW), 1.0f);
            g.fillRect ((float) labelW, velY (0.5f), (float) (getWidth() - labelW), 1.0f);
            g.fillRect ((float) labelW, (float) lane.getBottom(), (float) (getWidth() - labelW), 1.0f);

            for (int pass = 0; pass < 2; ++pass) // the selected ones last, on top
                for (const auto& p : all)
                {
                    const bool sel = isSelected (p.node);

                    if (! inLane (p) || sel != (pass == 1))
                        continue;

                    const auto x = xOf (p.beat), y = velY (p.vel);

                    if (x < (float) labelW - 6.0f || x > (float) getWidth() + 6.0f)
                        continue;

                    g.setColour (sel ? c.noteSelected : c.note);
                    g.fillRect (x, y, 2.0f, (float) lane.getBottom() - y);
                    g.fillRect (x - 2.0f, y - 3.0f, 6.0f, 6.0f);
                }
        }

        {
            juce::Graphics::ScopedSaveState state (g);
            g.reduceClipRegion (labelW, top, getWidth() - labelW, bottom - top);

            for (int pass = 0; pass < 2; ++pass)
                for (const auto& p : all)
                {
                    const bool sel = isSelected (p.node);

                    if (sel != (pass == 1) || p.row < rowScroll || p.row >= lastRow)
                        continue;

                    const auto r = rectOf (p, h);

                    if (r.getRight() < (float) labelW || r.getX() > (float) getWidth())
                        continue;

                    g.setColour (sel ? c.noteSelected : c.note);
                    g.fillRect (r);

                    if (sel)
                    {
                        g.setColour (c.text);
                        g.drawRect (r, 1.0f);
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
        }

        // The scroll bar: the view's thumb, brighter while it's dragged.
        g.setColour (c.panel);
        g.fillRect (scrollArea());
        g.setColour (drag == Drag::scroll ? c.text : c.dim);
        g.fillRoundedRectangle (scrollThumb (drag == Drag::scroll ? scrolling : scrollStretch()), 3.0f);

        juce::Graphics::ScopedSaveState state (g);
        g.reduceClipRegion (labelW, toolbarH, getWidth() - labelW, laneBottom() - toolbarH);

        auto line = [&] (juce::int64 pos, juce::Colour colour, float w)
        {
            g.setColour (colour);
            g.fillRect (xOf ((double) pos / spb()), (float) toolbarH, w, (float) (laneBottom() - toolbarH));
        };

        if (! app.engine.isRolling() || app.cursor != app.heardPlayhead())
            line (app.cursor, c.accent.withAlpha (0.7f), 1.0f);

        if (app.engine.isRolling())
            line (app.heardPlayhead(), app.recording ? c.rec : c.play, 2.0f);
    }

    //==============================================================================
    void mouseMove (const juce::MouseEvent& e) override
    {
        if (app.session == nullptr || ! owner.isValid())
            return;

        const auto rs = rows();
        const auto all = placed (rs);
        auto shape = juce::MouseCursor::NormalCursor;
        hover.clear();

        if (e.x >= labelW && e.y >= gridTop() && e.y < gridBottom())
        {
            if (const auto p = hitAt (e.position, rs, all))
            {
                hover = "hit: " + barsAt (p->beat) + L" \x00b7 " + velText (p->vel) + L" \x00b7 drag it (alt: a copy) \x00b7 right-click or double-click takes it away";
                shape = juce::MouseCursor::DraggingHandCursor;
            }
            else if (const auto row = rowAt (e.y, (int) rs.size()); row >= 0)
            {
                hover = barsAt (snapCell (beatAt (e.position.x), false)) + L" \x00b7 " + rowName (rs[(size_t) row])
                        + L" \x00b7 double-click: a hit here \x00b7 ctrl+click and drag: draws them";
                shape = juce::MouseCursor::CrosshairCursor;
            }
        }
        else if (e.x >= labelW && e.y >= laneBottom() - laneH && e.y < laneBottom())
        {
            if (const auto p = stalkAt (e.position.x, all))
                hover = velText (p->vel) + L" \x00b7 drag: how hard it hits (a selected one takes the others with it)";
            else
                hover = L"velocity \x00b7 drag across the stalks to set them";

            shape = juce::MouseCursor::UpDownResizeCursor;
        }
        else if (e.x < labelW && e.y >= gridTop())
        {
            if (const auto row = rowAt (e.y, (int) rs.size()); row >= 0)
                hover = rowName (rs[(size_t) row]) + L" \x00b7 click: hear it";
        }

        setMouseCursor (shape);
        repaint (0, 0, getWidth(), toolbarH);
    }

    void mouseExit (const juce::MouseEvent&) override
    {
        hover.clear();
        repaint (0, 0, getWidth(), toolbarH);
    }

    // Drawn hits go on the track as the pad key's do. Not while recording: a pass's hits go
    // into the pass's clip.
    bool canDraw()
    {
        if (! app.recording)
            return true;

        hover = "stop recording to draw hits";
        return false;
    }

    // A hit on that row at that beat (the one already there, if there is one), heard as it lands.
    juce::ValueTree addAt (const Row& r, double beat)
    {
        auto there = [&]
        {
            for (const auto& hit : Session::placedHits (r.track))
                if (std::abs (hit.beat - beat) < 1.0e-6)
                    return hit.node;

            return juce::ValueTree();
        };

        if (const auto was = there(); was.isValid())
            return was;

        app.addHit (r.index, beat, lastVel);

        if (! app.engine.isRolling())
            app.engine.triggerPad (r.index, lastVel);

        return there();
    }

    void removeHit (juce::ValueTree node)
    {
        app.beginEdit ("delete hit");
        selected.erase (std::remove (selected.begin(), selected.end(), node), selected.end());
        node.getParent().removeChild (node, app.um());
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        grabKeyboardFocus();
        drag = Drag::none;
        moved = false;

        if (app.session == nullptr || ! owner.isValid() || e.y < toolbarH)
            return;

        downAt = bandTo = e.position;
        prune();
        const auto rs = rows();
        const auto all = placed (rs);
        const int count = (int) rs.size();

        if (e.y < gridTop())
        {
            if (e.x >= labelW)
            {
                drag = Drag::ruler;
                app.moveTo ((juce::int64) std::llround (snapNear (beatAt (e.position.x), e.mods.isAltDown()) * spb()));
                repaint();
            }

            return;
        }

        // A name: that row's velocities in the lane, and its sample heard.
        if (e.x < labelW)
        {
            if (const auto row = rowAt (e.y, count); row >= 0)
            {
                activeRow = row;
                app.engine.triggerPad (rs[(size_t) row].index, 0.8f);
                repaint();
            }

            return;
        }

        // The velocity lane: a selected hit's stalk takes every selected hit's velocity with it;
        // any other is set where you drag, and so is each one you drag across.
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

        if (e.y >= laneBottom() - laneH)
        {
            if (e.mods.isPopupMenu())
                return;

            const auto stalk = stalkAt (e.position.x, all);

            if (stalk && isSelected (stalk->node) && selected.size() > 1)
            {
                drag = Drag::velocityAll;
                origs.clear();

                for (const auto& p : all)
                    if (isSelected (p.node))
                        origs.push_back ({ p.node, p.clip, p.beat, Session::contentZero (p.clip), p.vel });
            }
            else
                drag = Drag::velocity;

            app.beginEdit ("set velocity");
            mouseDrag (e);
            return;
        }

        const auto row = rowAt (e.y, count);

        if (row < 0)
            return;

        activeRow = row;

        if (const auto hit = hitAt (e.position, rs, all))
        {
            if (e.mods.isPopupMenu())
            {
                removeHit (hit->node);
                repaint();
                return;
            }

            if (e.mods.isShiftDown() && isSelected (hit->node) && selected.size() > 1)
                selected.erase (std::remove (selected.begin(), selected.end(), hit->node), selected.end());
            else if (e.mods.isShiftDown() && ! isSelected (hit->node))
                selected.push_back (hit->node);
            else if (! isSelected (hit->node))
                selected = { hit->node };

            if (isSelected (hit->node))
            {
                drag = Drag::move;
                copyOnDrag = e.mods.isAltDown();
                grabbedBeat = hit->beat;
                lastVel = hit->vel;
                origs.clear();
                clipOrigs.clear();
                minDelta = -1.0e12;

                for (const auto& p : all)
                {
                    if (! isSelected (p.node))
                        continue;

                    origs.push_back ({ p.node, p.clip, p.beat, Session::contentZero (p.clip), p.vel });
                    minDelta = std::max (minDelta, -p.beat); // none before the session's start

                    if (std::none_of (clipOrigs.begin(), clipOrigs.end(), [&] (const ClipOrig& o) { return o.clip == p.clip; }))
                        clipOrigs.push_back ({ p.clip, (double) p.clip[ids::beat], (double) p.clip[ids::offset], (double) p.clip[ids::len] });
                }
            }
        }
        else if (e.mods.isPopupMenu())
            return;
        else if (ctrlOrCmd (e.mods))
        {
            // Drawing: a hit in this cell now, and in every cell of this row the drag crosses.
            if (! canDraw())
                return;

            drag = Drag::paint;
            paintRow = row;
            app.beginEdit ("draw hits");
            selected.clear();

            if (const auto node = addAt (rs[(size_t) row], snapCell (beatAt (e.position.x), false)); node.isValid())
                selected.push_back (node);
        }
        else
        {
            drag = Drag::band;
            bandAdds = e.mods.isShiftDown();

            if (! bandAdds)
                selected.clear();
        }

        repaint();
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (app.session == nullptr || ! owner.isValid())
            return;

        switch (drag)
        {
            case Drag::ruler:
                app.moveTo ((juce::int64) std::llround (snapNear (beatAt (e.position.x), e.mods.isAltDown()) * spb()), true);
                break;

            case Drag::band:
                moved = moved || e.getDistanceFromDragStart() > 2;
                bandTo = e.position;
                break;

            case Drag::paint:
            {
                const auto rs = rows();

                // Off the grid there are no cells to cross: only the press drew one.
                if (paintRow < 0 || paintRow >= (int) rs.size() || gridBeats() <= 0.0 || e.position.x < (float) labelW)
                    break;

                if (const auto node = addAt (rs[(size_t) paintRow], snapCell (beatAt (e.position.x), false)); node.isValid() && ! isSelected (node))
                    selected.push_back (node);

                break;
            }

            case Drag::move:
            {
                if (! moved && e.getDistanceFromDragStart() <= 2)
                    return;

                if (! std::exchange (moved, true))
                {
                    app.beginEdit (copyOnDrag ? (origs.size() > 1 ? "copy hits" : "copy hit") : (origs.size() > 1 ? "move hits" : "move hit"));

                    // Alt: the hits stay, and copies of them go with the mouse.
                    if (copyOnDrag)
                    {
                        selected.clear();

                        for (auto& o : origs)
                        {
                            auto twin = o.node.createCopy();
                            o.clip.appendChild (twin, app.um());
                            o.node = twin;
                            selected.push_back (twin);
                        }
                    }
                }

                // The hit held goes to the grid and the others keep their distance from it.
                const auto goal = snapNear (grabbedBeat + (beatAt (e.position.x) - beatAt (downAt.x)), ctrlOrCmd (e.mods));
                const auto d = std::max (minDelta, goal - grabbedBeat);

                // The clips as they were, then out to wherever their hits have gone: a clip only
                // ends up bigger by what the drop needs, not by everywhere the drag went.
                for (const auto& o : clipOrigs)
                {
                    auto clip = o.clip;
                    clip.setProperty (ids::beat, o.beat, app.um()).setProperty (ids::offset, o.offset, app.um()).setProperty (ids::len, o.len, app.um());
                }

                for (const auto& o : origs)
                {
                    const auto to = o.beat + d;
                    Session::growMidiClip (o.clip, to, to + hair, app.um());
                    auto node = o.node;
                    node.setProperty (ids::beat, to - o.zero, app.um());
                }

                hover = "hit: " + barsAt (grabbedBeat + d);
                break;
            }

            case Drag::velocity:
            {
                const auto all = placed (rows());

                if (auto p = stalkAt (e.position.x, all))
                {
                    lastVel = velAt (e.position.y);
                    p->node.setProperty (ids::vel, (double) lastVel, app.um());
                    hover = velText (lastVel);
                }

                break;
            }

            case Drag::velocityAll:
            {
                const auto dv = velAt (e.position.y) - velAt (downAt.y);

                for (const auto& o : origs)
                {
                    auto node = o.node;
                    node.setProperty (ids::vel, (double) juce::jlimit (minVel, 1.0f, o.vel + dv), app.um());
                }

                hover = "velocity " + juce::String (dv >= 0.0f ? "+" : "") + juce::String ((int) std::round (dv * 100.0f));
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
        if (drag == Drag::band && moved && app.session != nullptr && owner.isValid())
        {
            const auto rs = rows();
            const int h = rowH ((int) rs.size());
            const juce::Rectangle<float> band (downAt, bandTo);

            for (const auto& p : placed (rs))
                if (band.expanded (1.0f).intersects (rectOf (p, h)) && ! isSelected (p.node))
                    selected.push_back (p.node);
        }

        drag = Drag::none;
        moved = false;
        origs.clear();
        clipOrigs.clear();
        repaint();
    }

    // Double-click: a hit in that cell, or the hit under the mouse taken away.
    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (app.session == nullptr || ! owner.isValid() || e.x < labelW || e.y < gridTop() || e.y >= gridBottom() || e.mods.isPopupMenu())
            return;

        drag = Drag::none; // the second press started a drag: there's nothing to drag now
        origs.clear();
        clipOrigs.clear();

        // Ctrl+click draws a hit with each click already: two of them aren't a third thing.
        if (ctrlOrCmd (e.mods))
            return;

        const auto rs = rows();
        const auto row = rowAt (e.y, (int) rs.size());

        if (row < 0)
            return;

        if (const auto hit = hitAt (e.position, rs, placed (rs)))
            removeHit (hit->node);
        else if (canDraw())
        {
            app.beginEdit ("add hit");
            selected.clear();

            if (const auto node = addAt (rs[(size_t) row], snapCell (beatAt (e.position.x), e.mods.isAltDown())); node.isValid())
                selected.push_back (node);
        }

        repaint();
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        const auto dy = w.deltaY != 0.0f ? w.deltaY : w.deltaX;

        if (ctrlOrCmd (e.mods))
            zoomAround (e.position.x, std::pow (1.25, -dy * 4.0));
        else if (e.mods.isShiftDown())
        {
            // A kit with more pads than fit: the rows scroll.
            rowScroll += dy > 0.0f ? -1 : dy < 0.0f ? 1 : 0;
            clampRowScroll ((int) rows().size());
        }
        else
            viewStart -= (double) dy * (double) (getWidth() - labelW) * bpp * 0.25;

        viewStart = std::max (-(double) (getWidth() - labelW) * bpp * 0.5, viewStart);
        repaint();
    }

    void zoomAround (float x, double factor)
    {
        const auto at = beatAt (x);
        bpp = juce::jlimit (1.0e-4, 16.0, bpp * factor);
        viewStart = at - (double) (x - (float) labelW) * bpp;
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
    // The selected hits along in time, or harder or softer.
    void nudge (double dBeat, float dVel)
    {
        prune();

        if (selected.empty())
            return;

        const auto all = placed (rows());

        for (const auto& p : all)
            if (isSelected (p.node))
                dBeat = std::max (dBeat, -p.beat); // none before the session's start

        app.beginEdit (selected.size() > 1 ? "nudge hits" : "nudge hit", "hit editor nudge");

        for (const auto& p : all)
        {
            if (! isSelected (p.node))
                continue;

            auto node = p.node;

            if (dBeat != 0.0)
            {
                // The clip takes the hit in where it lands; its content stays put.
                const auto to = p.beat + dBeat, zero = Session::contentZero (p.clip);
                Session::growMidiClip (p.clip, to, to + hair, app.um());
                node.setProperty (ids::beat, to - zero, app.um());
                hover = "hit: " + barsAt (to);
            }

            if (dVel != 0.0f)
            {
                lastVel = juce::jlimit (minVel, 1.0f, p.vel + dVel);
                node.setProperty (ids::vel, (double) lastVel, app.um());
                hover = velText (lastVel);
            }
        }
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
        const auto timeStep = gridBeats() > 0.0 ? gridBeats() : 1.0 / 64.0;

        // The arrows nudge the selected hits: left and right a grid step, up and down harder
        // and softer (shift: finely). With nothing selected they're taw's.
        if (some && plain && code == juce::KeyPress::leftKey)
            nudge (-timeStep, 0.0f);
        else if (some && plain && code == juce::KeyPress::rightKey)
            nudge (timeStep, 0.0f);
        else if (some && plain && code == juce::KeyPress::upKey)
            nudge (0.0, mods.isShiftDown() ? 0.01f : 0.05f);
        else if (some && plain && code == juce::KeyPress::downKey)
            nudge (0.0, mods.isShiftDown() ? -0.01f : -0.05f);
        else if (some && (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey))
        {
            app.beginEdit (selected.size() > 1 ? "delete hits" : "delete hit");

            for (auto& hit : selected)
                hit.getParent().removeChild (hit, app.um());

            selected.clear();
        }
        else if (ctrlOrCmd (mods) && (code == 'A' || code == 'a'))
        {
            selected.clear();

            for (const auto& p : placed (rows()))
                selected.push_back (p.node);
        }
        else if (ch == 'f' && plain)
            frame (true);
        else if (((ch == '+' || ch == '=') && ! ctrlOrCmd (mods)) || (ch == 't' && plain))
            zoomToCursor (1.0 / 1.5);
        else if ((ch == '-' && ! ctrlOrCmd (mods)) || (ch == 'r' && plain))
            zoomToCursor (1.5);
        else if (code == juce::KeyPress::escapeKey)
        {
            if (some)
                selected.clear(); // first the selection, then the keyboard back to taw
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

        // Playback takes the view along only with follow on ("follow"), and never under a drag.
        if (app.engine.isRolling() && app.editorFollow && drag == Drag::none)
        {
            const auto at = (double) app.heardPlayhead() / spb(), width = (double) (getWidth() - labelW) * bpp;

            if (at < viewStart || at > viewStart + width)
                viewStart = at - width * 0.1;
        }

        // The cursor moved from the keys to somewhere out of view: the view goes with it.
        if (! app.engine.isRolling() && drag == Drag::none && app.cursor != lastCursor && lastCursor >= 0)
        {
            const auto at = (double) app.cursor / spb(), width = (double) (getWidth() - labelW) * bpp;

            if (at < viewStart)
                viewStart = std::max (-width * 0.5, at - width * 0.1);
            else if (at > viewStart + width)
                viewStart = at - width * 0.9;
        }

        if (dirty || app.engine.isRolling() || app.cursor != lastCursor || app.timeAnchor != lastAnchor || app.timeHead != lastHead)
        {
            // An undo, an agent or taw's own keys changed the tracks: rows and hits may be gone.
            if (std::exchange (dirty, false) && drag == Drag::none)
            {
                prune();
                clampRowScroll ((int) rows().size());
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
struct HitEditor::Window final : EditorWindow<Grid>
{
    explicit Window (App& owner) : EditorWindow<Grid> ("hit editor", new Grid (owner), 1100, 520) {}
};

HitEditor::HitEditor (App& a) : app (a) {}
HitEditor::~HitEditor() { close(); }

void HitEditor::open (const juce::ValueTree& track)
{
    if (window == nullptr)
        window = std::make_unique<Window> (app);

    window->content->show (track);
    window->showWithKeys();
}

void HitEditor::close()
{
    if (window != nullptr && window->isActiveWindow())
        app.console.focusTerminal();

    window.reset();
}

bool HitEditor::isOpen() const { return window != nullptr && window->isVisible(); }
void* HitEditor::nativeHandle() const { return isOpen() ? window->getWindowHandle() : nullptr; }

void HitEditor::poll()
{
    if (window == nullptr)
        return;

    // Closed with its button, or its track gone (undone, removed) or no longer a kit or a
    // sample track.
    const auto o = window->content->owner;

    if (window->closeRequested || ! o.isValid() || ! o.getParent().isValid() || ! (Session::isSampleTrack (o) || Session::isKit (o)))
        close();
}
} // namespace taw
