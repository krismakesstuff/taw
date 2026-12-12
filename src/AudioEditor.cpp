// The audio editor window (see AudioEditor.h). One component draws the ruler and the track's
// clips (a name bar to drag them by, the waveform under it, per channel) and handles the mouse.
// Positions are timeline samples; the view is a start and a number of samples per pixel.

#include "AudioEditor.h"
#include "App.h"
#include "EditorWindow.h"

namespace taw
{
namespace
{
constexpr int toolbarH = 32, rulerH = 30, nameH = 18, edgeGrab = 5, cornerGrab = 14, scrollH = 14;

struct SnapChoice
{
    const char* name;
    double beats; // 0: off (to the sample); -1: a bar
};

const SnapChoice snapChoices[] = { { "snap: off (to the sample)", 0.0 }, { "snap: bar", -1.0 }, { "snap: beat", 1.0 },
                                   { "snap: 1/8", 0.5 },              { "snap: 1/16", 0.25 }, { "snap: 1/32", 0.125 } };
} // namespace

//==============================================================================
struct AudioEditor::Wave final : juce::Component, private juce::Timer, private juce::ValueTree::Listener
{
    explicit Wave (App& a) : app (a)
    {
        setWantsKeyboardFocus (true);

        for (int i = 0; i < (int) std::size (snapChoices); ++i)
            snapBox.addItem (snapChoices[i].name, i + 1);

        snapBox.setSelectedId (app.session != nullptr && app.session->gridOn() ? 5 : 1, juce::dontSendNotification);
        zeroButton.setTooltip ("selection edges and trims land on the nearest zero crossing");
        followButton.setTooltip ("the view scrolls with the playhead while taw plays (follow)");
        followButton.setToggleState (app.editorFollow, juce::dontSendNotification);
        followButton.onClick = [this] { app.say (app.execute (followButton.getToggleState() ? "follow on" : "follow off")); };

        for (auto* c : { (juce::Component*) &snapBox, (juce::Component*) &zeroButton, (juce::Component*) &followButton })
        {
            c->setWantsKeyboardFocus (false);
            addAndMakeVisible (c);
        }

        const auto& c = editorColours();
        snapBox.setColour (juce::ComboBox::backgroundColourId, c.panel);
        snapBox.setColour (juce::ComboBox::textColourId, c.text);
        snapBox.setColour (juce::ComboBox::outlineColourId, c.faint);
        snapBox.setColour (juce::ComboBox::arrowColourId, c.dim);
        zeroButton.setColour (juce::ToggleButton::textColourId, c.text);
        zeroButton.setColour (juce::ToggleButton::tickColourId, c.accent);
        zeroButton.setColour (juce::ToggleButton::tickDisabledColourId, c.dim);
        followButton.setColour (juce::ToggleButton::textColourId, c.text);
        followButton.setColour (juce::ToggleButton::tickColourId, c.accent);
        followButton.setColour (juce::ToggleButton::tickDisabledColourId, c.dim);
        startTimerHz (30);
    }

    ~Wave() override { track.removeListener (this); }

    void show (const juce::ValueTree& clip)
    {
        track.removeListener (this);
        track = clip.getParent();
        track.addListener (this);
        focusClip = clip;

        if (const auto t = trackIndex(); t >= 0 && track.hasType (ids::TRACK))
            app.focusTrack (t); // taw's selection and keys act on this track (on a playlist lane, already on it)

        // Height to the track's loudest peak, so a quiet take isn't a flat line (alt+wheel changes it).
        float peak = 0.0f;

        for (const auto& c : clips())
            if (c.data != nullptr)
                for (const auto& p : c.data->overview)
                    peak = std::max ({ peak, -p.lo, p.hi });

        ampZoom = peak > 0.0f ? juce::jlimit (1.0, 64.0, 0.9 / peak) : 1.0;
        needsFrame = true;
        frame();
        repaint();
    }

    juce::String title() const
    {
        if (! track.isValid())
            return "audio editor";

        auto name = juce::String (trackIndex() + 1) + " " + track[ids::name].toString() + L" \x00b7 audio";

        if (focusClip.getParent() == track)
            name << L" \x00b7 " << focusClip[ids::file].toString().replaceCharacter ('\\', '/').fromLastOccurrenceOf ("/", false, false);

        return name;
    }

    juce::ValueTree track;

private:
    App& app;
    juce::ComboBox snapBox;
    juce::ToggleButton zeroButton { "zero crossings" };
    juce::ToggleButton followButton { "follow" }; // app.editorFollow, shared by every editor
    juce::ValueTree focusClip;

    double viewStart = 0.0, spp = 256.0; // samples per pixel
    double ampZoom = 1.0;
    bool dirty = true, needsFrame = true;
    juce::int64 lastCursor = -1, lastAnchor = -2, lastHead = -2;
    juce::String hover;

    enum class Drag { none, ruler, select, move, trimStart, trimEnd, fadeIn, fadeOut, cross, gain, scroll };
    Drag drag = Drag::none;
    juce::ValueTree dragged, crossRight; // cross: dragged is the left clip
    juce::int64 origStart = 0, origOffset = 0, origLength = 0, crossMeet = 0;
    double downPos = 0.0, origDb = 0.0;
    float downY = 0.0f;
    bool moved = false, copying = false;

    // What the mouse does where it is, as Pro Tools' Smart Tool: over a clip's upper half it
    // selects, over its lower half (and its name bar) it grabs the clip; its edges trim; its top
    // corners (or the end of a fade it has) drag a fade; where two clips meet, the bottom corner
    // drags a crossfade; the level in its name bar drags the clip's gain.
    enum class Zone { none, select, grab, trimStart, trimEnd, fadeIn, fadeOut, cross, gain };

    //==============================================================================
    int laneTop() const { return toolbarH + rulerH; }
    int laneBottom() const { return getHeight() - scrollH; }
    juce::Rectangle<int> laneArea() const { return { 0, laneTop(), getWidth(), laneBottom() - laneTop() }; }
    juce::Rectangle<int> scrollArea() const { return { 0, laneBottom(), getWidth(), scrollH }; }

    // What the scroll bar stands for: from the session's start to a little past the track's
    // last clip, and as far as the view reaches either way.
    struct Stretch
    {
        double from = 0.0, length = 1.0;
    };

    Stretch scrollStretch() const
    {
        double last = 0.0;

        for (const auto& c : clips())
            last = std::max (last, (double) c.end());

        const auto from = std::min (0.0, viewStart), to = std::max (last + getWidth() * spp * 0.1, viewStart + getWidth() * spp);
        return { from, std::max (1.0, to - from) };
    }

    juce::Rectangle<float> scrollThumb (const Stretch& s) const
    {
        const auto area = scrollArea().toFloat().reduced (0.0f, 3.0f);
        const auto w = std::max (24.0f, (float) (getWidth() * spp / s.length) * area.getWidth());
        const auto x = area.getX() + (float) ((viewStart - s.from) / s.length) * area.getWidth();
        return { std::min (x, area.getRight() - w), area.getY(), w, area.getHeight() };
    }

    Stretch scrolling {};   // the bar's stretch while its thumb is dragged (it mustn't change under the mouse)
    float thumbGrab = 0.0f; // where on the thumb it was grabbed, from its left
    float xOf (double pos) const { return (float) ((pos - viewStart) / spp); }
    double posAt (float x) const { return viewStart + x * spp; }
    double spb() const { return app.session->samplesPerBeat(); }

    int trackIndex() const
    {
        for (int i = 0; app.session != nullptr && i < app.session->numTracks(); ++i)
            if (app.session->track (i) == Session::trackOf (track))
                return i;

        return -1;
    }

    struct Shown
    {
        juce::ValueTree node;
        juce::int64 start, length, offset;
        const ClipData* data;
        juce::int64 end() const { return start + length; }
    };

    std::vector<Shown> clips() const
    {
        std::vector<Shown> out;

        for (const auto& c : Session::clips (track))
        {
            const auto it = app.clips.find (c[ids::file].toString());
            out.push_back ({ c, (juce::int64) c[ids::start], (juce::int64) c[ids::length], (juce::int64) c[ids::offset],
                             it != app.clips.end() ? &it->second : nullptr });
        }

        return out;
    }

    // The clip on top at a position (later clips play over earlier ones).
    std::optional<Shown> clipAt (double pos) const
    {
        const auto all = clips();

        for (auto it = all.rbegin(); it != all.rend(); ++it)
            if (pos >= (double) it->start && pos < (double) it->end())
                return *it;

        return std::nullopt;
    }

    struct Hit
    {
        Zone zone = Zone::none;
        juce::ValueTree clip, right; // cross: the left clip and the right one
        juce::int64 meet = 0;        // cross: where they meet (the middle of their overlap)
    };

    // The level in a clip's name bar (its gain, dragged), when the clip is wide enough to show it.
    juce::Rectangle<float> gainBadge (const Shown& c) const
    {
        // Wide: beside the fade's corner, with its unit. Narrower: just the number, in the middle
        // of the bar (the corners are the fades'). Under 60 pixels there's no room: shift+drag
        // on the clip and ctrl+shift+up / down change the gain at any width.
        const auto x0 = std::max (0.0f, xOf ((double) c.start)), x1 = std::min ((float) getWidth(), xOf ((double) c.end()));
        const auto w = x1 - x0, y = (float) laneTop() + 2.0f, h = (float) nameH - 4.0f;

        if (w >= 150.0f)
            return { x0 + (float) cornerGrab + 4.0f, y, 50.0f, h };

        if (w >= 60.0f)
        {
            const auto bw = std::min (38.0f, w - 2.0f * (float) cornerGrab - 4.0f);
            return { x0 + (w - bw) * 0.5f, y, bw, h };
        }

        return {};
    }

    // What shows of the track: each stretch of time and the clip on top there (later clips lie
    // over earlier ones). A clip under others shows only where nothing covers it, and one that's
    // covered all along doesn't show at all: the mouse never reaches it, as in Pro Tools.
    struct Seg
    {
        juce::int64 from, to;
        size_t clip; // into all
    };

    std::vector<Seg> shownSegments (const std::vector<Shown>& all) const
    {
        std::vector<juce::int64> edges;

        for (const auto& c : all)
        {
            edges.push_back (c.start);
            edges.push_back (c.end());
        }

        std::sort (edges.begin(), edges.end());
        edges.erase (std::unique (edges.begin(), edges.end()), edges.end());
        std::vector<Seg> out;

        for (size_t i = 0; i + 1 < edges.size(); ++i)
            for (auto k = all.size(); k-- > 0;) // the last one covering it is on top
                if (all[k].start <= edges[i] && all[k].end() >= edges[i + 1])
                {
                    if (! out.empty() && out.back().clip == k && out.back().to == edges[i])
                        out.back().to = edges[i + 1];
                    else
                        out.push_back ({ edges[i], edges[i + 1], k });

                    break;
                }

        return out;
    }

    // The joins that show: where one clip's showing part ends and another's begins. Two clips
    // overlapping end over start (or butting) cross-fade there (cross). A clip lying on a longer
    // one starts and ends over it: there the join is that clip's own fade in or out.
    std::vector<Hit> meetings() const
    {
        std::vector<Hit> out;
        const auto all = clips();
        const auto segs = shownSegments (all);

        for (size_t i = 0; i + 1 < segs.size(); ++i)
        {
            const auto& l = all[segs[i].clip];
            const auto& r = all[segs[i + 1].clip];
            const auto at = segs[i].to;

            if (at != segs[i + 1].from || segs[i].clip == segs[i + 1].clip || (bool) l.node[ids::clipMute] || (bool) r.node[ids::clipMute])
                continue;

            if (l.start < r.start && r.start <= l.end() && l.end() < r.end())
                out.push_back ({ Zone::cross, l.node, r.node, (r.start + l.end()) / 2 });
            else if (segs[i + 1].clip > segs[i].clip && r.start == at)
                out.push_back ({ Zone::fadeIn, r.node, {}, at }); // r lies on l: it fades in over it
            else if (segs[i].clip > segs[i + 1].clip && l.end() == at)
                out.push_back ({ Zone::fadeOut, l.node, {}, at }); // l lies on r: it fades out over it
        }

        return out;
    }

    Hit zoneAt (juce::Point<float> at) const
    {
        if (at.y < (float) laneTop() || at.y >= (float) laneBottom())
            return {};

        const auto pos = posAt (at.x);
        const auto bodyTop = (float) (laneTop() + nameH);
        const bool topBand = at.y < bodyTop + 14.0f, bottomBand = at.y >= (float) laneBottom() - 30.0f;

        if (bottomBand)
            for (const auto& m : meetings())
                if (std::abs (at.x - xOf ((double) m.meet)) <= 10.0f)
                    return m;

        const auto c = clipAt (pos);

        if (c)
        {
            const auto x0 = xOf ((double) c->start), x1 = xOf ((double) c->end());

            if (topBand && x1 - x0 >= 40.0f)
            {
                // The corner, or where the fade it has ends.
                const auto inX = xOf ((double) (c->start + (juce::int64) c->node[ids::fadeIn]));
                const auto outX = xOf ((double) (c->end() - (juce::int64) c->node[ids::fadeOut]));

                if (at.x >= inX - 8.0f && at.x <= inX + (float) cornerGrab)
                    return { Zone::fadeIn, c->node, {}, 0 };

                if (at.x >= outX - (float) cornerGrab && at.x <= outX + 8.0f)
                    return { Zone::fadeOut, c->node, {}, 0 };
            }

            if (gainBadge (*c).contains (at))
                return { Zone::gain, c->node, {}, 0 };
        }

        if (const auto edge = edgeAt (at.x))
            return { edge->second ? Zone::trimEnd : Zone::trimStart, edge->first.node, {}, 0 };

        if (c)
            return { at.y < bodyTop || at.y >= (bodyTop + (float) laneBottom()) * 0.5f ? Zone::grab : Zone::select, c->node, {}, 0 };

        return { Zone::select, {}, {}, 0 };
    }

    void frame()
    {
        if (getWidth() <= 0 || ! focusClip.isValid())
            return;

        needsFrame = false;
        const auto len = (double) juce::jmax<juce::int64> (1, (juce::int64) focusClip[ids::length]);
        spp = juce::jlimit (0.02, 1.0e6, len * 1.1 / getWidth());
        viewStart = (double) (juce::int64) focusClip[ids::start] - len * 0.05;
    }

    //==============================================================================
    // Snapping: to the grid, or (zero crossings on) the nearest zero crossing.

    double gridSamples() const
    {
        const auto beats = snapChoices[juce::jlimit (0, (int) std::size (snapChoices) - 1, snapBox.getSelectedId() - 1)].beats;
        return beats < 0.0 ? spb() * juce::jmax (1, app.session->beatsPerBar()) : beats * spb();
    }

    juce::int64 snap (double pos, bool free, bool toZero) const
    {
        const auto g = gridSamples();
        auto p = (juce::int64) std::llround (g > 0.0 && ! free ? std::round (pos / g) * g : pos);

        if (toZero && zeroButton.getToggleState())
            p = zeroCrossingNear (p);

        return std::max<juce::int64> (0, p);
    }

    // The nearest sample where the clip there crosses zero (channels summed), within a few pixels.
    juce::int64 zeroCrossingNear (juce::int64 pos) const
    {
        const auto c = clipAt ((double) pos);

        if (! c || c->data == nullptr)
            return pos;

        const auto& audio = *c->data->audio;
        auto value = [&] (juce::int64 i)
        {
            float v = 0.0f;

            for (int ch = 0; ch < audio.getNumChannels(); ++ch)
                v += audio.getSample (ch, (int) i);

            return v;
        };

        const auto range = (juce::int64) juce::jlimit (8.0, 4096.0, spp * 8.0);
        const auto at = c->offset + (pos - c->start);
        const auto lo = std::max<juce::int64> (c->offset, at - range), hi = std::min<juce::int64> (c->offset + c->length - 1, at + range);

        for (juce::int64 d = 0; d <= range; ++d)
            for (const auto i : { at - d, at + d })
                if (i > lo && i <= hi && ((value (i - 1) <= 0.0f) != (value (i) <= 0.0f)))
                    return c->start + (i - c->offset);

        return pos;
    }

    //==============================================================================
    void resized() override
    {
        auto bar = getLocalBounds().removeFromTop (toolbarH).reduced (6, 4);
        snapBox.setBounds (bar.removeFromLeft (220));
        bar.removeFromLeft (10);
        zeroButton.setBounds (bar.removeFromLeft (140));
        bar.removeFromLeft (4);
        followButton.setBounds (bar.removeFromLeft (80));

        if (needsFrame)
            frame();
    }

    void paint (juce::Graphics& g) override
    {
        if (app.session == nullptr || ! track.isValid())
            return;

        const auto& c = editorColours();
        g.setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 12.0f, juce::Font::plain)));
        g.fillAll (c.bg);

        // Toolbar: what's under the mouse, then what the mouse does.
        g.setColour (c.panel);
        g.fillRect (0, 0, getWidth(), toolbarH);
        g.setColour (c.dim);
        const auto height = ampZoom > 1.01 ? L"height \x00d7" + juce::String (ampZoom, ampZoom < 10.0 ? 1 : 0) + L" \x00b7 " : juce::String();
        g.drawText (height + (hover.isNotEmpty() ? hover
                                                 : juce::String (L"top half: select \x00b7 bottom half: move (alt: copy) \x00b7 edges: trim \x00b7 top corners: fades \x00b7 foot of a join: crossfade \x00b7 ctrl: off the grid \x00b7 m: mute \x00b7 ctrl+wheel: zoom \x00b7 alt+wheel: height")),
                    followButton.getRight() + 12, 0, getWidth() - followButton.getRight() - 18, toolbarH, juce::Justification::centredLeft, true);

        const auto lane = laneArea();
        const auto bpb = (double) juce::jmax (1, app.session->beatsPerBar());
        const auto first = posAt (0.0f), last = posAt ((float) getWidth());

        // Ruler: bar numbers, and beat ticks when there's room.
        g.setColour (c.panel);
        g.fillRect (0, toolbarH, getWidth(), rulerH);
        const auto pxPerBeat = spb() / spp;
        const auto everyBars = pxPerBeat * bpb < 50.0 ? std::ceil (50.0 / (pxPerBeat * bpb)) : 1.0;

        for (auto b = std::floor (first / spb()); b * spb() <= last; b += 1.0)
        {
            const auto x = xOf (b * spb());
            const bool barLine = std::fmod (b, bpb) == 0.0;
            const auto bar = std::floor (b / bpb);

            if (barLine && std::fmod (bar, everyBars) == 0.0)
            {
                g.setColour (c.text);
                g.fillRect (x, (float) toolbarH, 1.0f, 12.0f);
                g.drawText (juce::String ((int) bar + 1), (int) x + 3, toolbarH, 50, 14, juce::Justification::centredLeft, false);
            }
            else if (! barLine && pxPerBeat >= 10.0)
            {
                g.setColour (c.dim);
                g.fillRect (x, (float) toolbarH + 8.0f, 1.0f, 5.0f);
            }
        }

        // The grid, down a strip of the lane: the snap grid faintly (when its lines are far enough
        // apart), beats, then bars. Drawn in the gaps and again over each clip's background, under
        // its waveform, so it shows through the audio.
        const auto snapStep = gridSamples();

        auto drawGrid = [&] (juce::Rectangle<float> strip)
        {
            if (snapStep > 0.0 && snapStep / spp >= 8.0 && snapStep < spb())
                for (auto s = std::ceil (posAt (strip.getX()) / snapStep) * snapStep; s <= posAt (strip.getRight()); s += snapStep)
                {
                    g.setColour (c.faint.withAlpha (0.5f));
                    g.fillRect (xOf (s), strip.getY(), 1.0f, strip.getHeight());
                }

            for (auto b = std::floor (posAt (strip.getX()) / spb()); b * spb() <= posAt (strip.getRight()); b += 1.0)
            {
                const bool barLine = std::fmod (b, bpb) == 0.0;

                if (barLine && std::fmod (std::floor (b / bpb), everyBars) == 0.0)
                    g.setColour (c.bar);
                else if (! barLine && pxPerBeat >= 10.0)
                    g.setColour (c.faint);
                else
                    continue;

                g.fillRect (xOf (b * spb()), strip.getY(), 1.0f, strip.getHeight());
            }
        };

        drawGrid (lane.toFloat());

        // Zoomed right in: every sample gets a tick on the ruler.
        if (spp < 0.25)
        {
            g.setColour (c.faint);

            for (auto s = std::floor (first); s <= last; s += 1.0)
                g.fillRect (xOf (s), (float) toolbarH + rulerH - 5.0f, 1.0f, 4.0f);
        }

        // The clips, in order (later ones on top), each a name bar over its waveform.
        // The scroll bar: the view's thumb, brighter while it's dragged.
        g.setColour (c.panel);
        g.fillRect (scrollArea());
        g.setColour (drag == Drag::scroll ? c.text : c.dim);
        g.fillRoundedRectangle (scrollThumb (drag == Drag::scroll ? scrolling : scrollStretch()), 3.0f);

        juce::Graphics::ScopedSaveState clipLane (g);
        g.reduceClipRegion (lane);

        for (const auto& clip : clips())
        {
            const auto x0 = std::max (-1.0f, xOf ((double) clip.start)), x1 = std::min ((float) getWidth() + 1.0f, xOf ((double) clip.end()));

            if (x1 <= 0.0f || x0 >= (float) getWidth())
                continue;

            const bool focus = clip.node == focusClip;
            const bool muted = clip.node[ids::clipMute]; // it doesn't play: drawn dim
            const juce::Rectangle<float> body (x0, (float) lane.getY(), x1 - x0, (float) lane.getHeight());
            g.setColour (muted ? c.bg.interpolatedWith (c.clip, 0.4f) : c.clip);
            g.fillRect (body);
            drawGrid (body.withTrimmedTop ((float) nameH));
            g.setColour (focus ? c.accent.withAlpha (0.55f) : c.faint);
            g.fillRect (body.withHeight ((float) nameH));
            // Its gain, in the name bar (dragged up and down), then its name.
            const auto badge = gainBadge (clip);
            const auto db = (double) clip.node.getProperty (ids::clipDb, 0.0);

            if (! badge.isEmpty())
            {
                g.setColour (c.bg.withAlpha (0.75f));
                g.fillRect (badge);
                g.setColour (db != 0.0 ? c.accent : c.dim);
                g.drawRect (badge, 1.0f);
                g.setColour (db != 0.0 ? c.text : c.dim);
                g.drawText (formatDb (db) + (badge.getWidth() >= 50.0f ? " dB" : ""), badge, juce::Justification::centred, false);
            }
            else if (db != 0.0)
            {
                // No room for the number: a line under the name bar says the clip has gain (the
                // toolbar says how much, over it).
                g.setColour (c.accent);
                g.fillRect (body.getX(), body.getY() + (float) nameH - 2.0f, body.getWidth(), 2.0f);
            }

            g.setColour (focus ? c.bg : c.text);
            g.drawText ((muted ? "muted: " : "") + clip.node[ids::file].toString().replaceCharacter ('\\', '/').fromLastOccurrenceOf ("/", false, false),
                        body.withHeight ((float) nameH).withLeft (badge.isEmpty() ? body.getX() + 5.0f : badge.getRight() + 6.0f).withTrimmedRight (5.0f),
                        juce::Justification::centredLeft, true);
            g.setColour (focus ? c.accent : c.dim);
            g.drawRect (body, 1.0f);

            const auto waves = body.withTrimmedTop ((float) nameH + 2.0f).withTrimmedBottom (4.0f);

            if (clip.data != nullptr)
                drawWave (g, clip, waves);

            // Its fades: the curve the level follows, what it takes away shaded, a handle where
            // each ends (at the corner when there's none: drag it in). Over another clip the fade
            // is a crossfade, and that clip's way out is drawn too.
            const auto wholeX0 = xOf ((double) clip.start), wholeX1 = xOf ((double) clip.end());

            auto drawFade = [&] (bool in)
            {
                const auto len = (juce::int64) clip.node[in ? ids::fadeIn : ids::fadeOut];
                const auto shape = fadeShapeFromName (clip.node[in ? ids::fadeInShape : ids::fadeOutShape]);
                const auto fa = xOf ((double) (in ? clip.start : clip.end() - len)), fb = xOf ((double) (in ? clip.start + len : clip.end()));
                const auto handleX = in ? fb : fa;

                if (len > 0 && fb > 0.0f && fa < (float) getWidth())
                {
                    const int steps = juce::jlimit (2, 96, (int) ((fb - fa) / 3.0f));
                    juce::Path curve, other, wedge;
                    wedge.startNewSubPath (fa, waves.getY());

                    for (int i = 0; i <= steps; ++i)
                    {
                        const auto t = (float) i / (float) steps;
                        const auto x = fa + t * (fb - fa);
                        const auto gain = fadeCurve (shape, in ? t : 1.0f - t), gone = fadeCurve (shape, in ? 1.0f - t : t);
                        const auto y = waves.getBottom() - gain * waves.getHeight();
                        wedge.lineTo (x, y);

                        if (i == 0)
                        {
                            curve.startNewSubPath (x, y);
                            other.startNewSubPath (x, waves.getBottom() - gone * waves.getHeight());
                        }
                        else
                        {
                            curve.lineTo (x, y);
                            other.lineTo (x, waves.getBottom() - gone * waves.getHeight());
                        }
                    }

                    wedge.lineTo (fb, waves.getY());
                    wedge.closeSubPath();
                    g.setColour (c.bg.withAlpha (0.6f));
                    g.fillPath (wedge);

                    const auto from = in ? clip.start : clip.end() - len, to = from + len;
                    const auto all = clips();

                    if (std::any_of (all.begin(), all.end(), [&] (const Shown& o) { return o.node != clip.node && o.start < to && o.end() > from; }))
                    {
                        g.setColour (c.dim);
                        g.strokePath (other, juce::PathStrokeType (1.2f));
                    }

                    g.setColour (c.text.withAlpha (0.9f));
                    g.strokePath (curve, juce::PathStrokeType (1.4f));
                }

                if (wholeX1 - wholeX0 >= 40.0f)
                {
                    const juce::Rectangle<float> handle (in ? handleX : handleX - 7.0f, waves.getY(), 7.0f, 7.0f);
                    g.setColour (len > 0 ? c.accent : c.dim.withAlpha (0.7f));
                    g.fillRect (handle);
                }
            };

            if (! muted)
            {
                drawFade (true);
                drawFade (false);
            }
        }

        // Where two clips meet: the crossfade's handle, at the foot.
        for (const auto& m : meetings())
        {
            const auto x = xOf ((double) m.meet), y = (float) laneBottom() - 16.0f;
            juce::Path mark;
            mark.addTriangle (x - 7.0f, y + 10.0f, x, y, x + 7.0f, y + 10.0f);
            // Lit when there's a fade across the join (clips merely lying over one another aren't crossfaded).
            const bool crossed = m.zone == Zone::cross ? (juce::int64) m.clip[ids::start] + (juce::int64) m.clip[ids::length] > (juce::int64) m.right[ids::start]
                                                             && ((juce::int64) m.right[ids::fadeIn] > 0 || (juce::int64) m.clip[ids::fadeOut] > 0)
                                                       :(juce::int64) m.clip[m.zone == Zone::fadeIn ? ids::fadeIn : ids::fadeOut] > 0;
            g.setColour (crossed ? c.accent : c.dim);
            g.fillPath (mark);
        }

        // taw's time selection, over the clips.
        if (app.hasTimeSelection())
        {
            const auto sel = app.timeSelection();
            const auto x0 = xOf ((double) sel.getStart()), x1 = xOf ((double) sel.getEnd());
            g.setColour (c.selection.withAlpha (0.45f));
            g.fillRect (juce::Rectangle<float> (x0, (float) lane.getY(), std::max (1.0f, x1 - x0), (float) lane.getHeight()));
        }

        auto line = [&] (juce::int64 pos, juce::Colour colour, float w)
        {
            g.setColour (colour);
            g.fillRect (xOf ((double) pos), (float) toolbarH, w, (float) (laneBottom() - toolbarH));
        };

        if (! app.engine.isRolling() || app.cursor != app.heardPlayhead())
            line (app.cursor, c.accent, 1.0f);

        if (app.engine.isRolling())
            line (app.heardPlayhead(), app.recording ? c.rec : c.play, 2.0f);
    }

    // One clip's waveform, per channel: lines through the samples when they're far enough apart
    // to see, else a column per pixel from the lowest sample to the highest (the overview when a
    // pixel covers more than an overview block).
    void drawWave (juce::Graphics& g, const Shown& clip, juce::Rectangle<float> r) const
    {
        const auto& c = editorColours();
        const auto& audio = *clip.data->audio;
        const int channels = audio.getNumChannels();
        const auto bandH = r.getHeight() / (float) channels;
        const auto fileLen = (juce::int64) audio.getNumSamples();

        for (int ch = 0; ch < channels; ++ch)
        {
            const auto band = r.withY (r.getY() + (float) ch * bandH).withHeight (bandH);
            // As it plays: with the clip's gain.
            const auto clipGain = juce::Decibels::decibelsToGain ((float) (double) clip.node.getProperty (ids::clipDb, 0.0), -96.0f);
            const auto mid = band.getCentreY(), half = band.getHeight() * 0.48f * (float) ampZoom * clipGain;
            auto yOf = [&] (float v) { return juce::jlimit (band.getY(), band.getBottom(), mid - v * half); };

            g.setColour (c.faint);
            g.fillRect (band.getX(), mid, band.getWidth(), 1.0f); // the zero line

            const auto xa = std::max (0.0f, band.getX()), xb = std::min ((float) getWidth(), band.getRight());
            g.setColour ((bool) clip.node[ids::clipMute] ? c.faint.brighter (0.2f) : c.wave);

            if (spp <= 1.0)
            {
                // Each sample: a line through them, dots once they're well apart.
                const auto from = std::max (clip.offset, clip.offset + (juce::int64) std::floor (posAt (xa) - (double) clip.start) - 1);
                const auto to = std::min ({ fileLen - 1, clip.offset + clip.length - 1, clip.offset + (juce::int64) std::ceil (posAt (xb) - (double) clip.start) + 1 });
                juce::Path path;

                for (auto i = from; i <= to; ++i)
                {
                    const auto x = xOf ((double) (clip.start + (i - clip.offset)) + 0.5);
                    const auto y = yOf (audio.getSample (ch, (int) i));

                    if (i == from)
                        path.startNewSubPath (x, y);
                    else
                        path.lineTo (x, y);

                    if (spp < 0.12)
                        g.fillEllipse (x - 2.5f, y - 2.5f, 5.0f, 5.0f);
                }

                g.strokePath (path, juce::PathStrokeType (1.2f));
                continue;
            }

            const bool useOverview = spp >= (double) Recorder::overviewBlock && ! clip.data->overview.empty();

            for (auto x = std::floor (xa); x < xb; x += 1.0f)
            {
                const auto t0 = posAt (x) - (double) clip.start, t1 = t0 + spp;
                const auto a = std::max<juce::int64> (0, (juce::int64) std::floor (t0)) + clip.offset;
                const auto b = std::min<juce::int64> (clip.length, (juce::int64) std::ceil (t1)) + clip.offset;

                if (b <= a || a >= fileLen)
                    continue;

                float lo = 0.0f, hi = 0.0f;

                if (useOverview)
                {
                    const auto& ov = clip.data->overview;
                    const auto ia = (size_t) (a / Recorder::overviewBlock), ib = std::min (ov.size(), (size_t) ((b + Recorder::overviewBlock - 1) / Recorder::overviewBlock));

                    for (auto i = ia; i < ib; ++i)
                        lo = std::min (lo, ov[i].lo), hi = std::max (hi, ov[i].hi);
                }
                else
                {
                    const auto range = audio.findMinMax (ch, (int) a, (int) (std::min (b, fileLen) - a));
                    lo = range.getStart(), hi = range.getEnd();
                }

                const auto y0 = yOf (hi), y1 = yOf (lo);
                g.fillRect (x, y0, 1.0f, std::max (1.0f, y1 - y0));
            }
        }
    }

    //==============================================================================
    void mouseMove (const juce::MouseEvent& e) override
    {
        if (app.session == nullptr)
            return;

        const auto pos = std::max (0.0, posAt (e.position.x));
        hover = app.formatBars ((juce::int64) pos) + L" \x00b7 " + app.formatTime ((juce::int64) pos) + L" \x00b7 sample " + juce::String ((juce::int64) pos);
        auto shape = juce::MouseCursor::NormalCursor;
        const auto hit = zoneAt (e.position);

        switch (hit.zone)
        {
            case Zone::select:
                shape = hit.clip.isValid() ? juce::MouseCursor::IBeamCursor : juce::MouseCursor::NormalCursor;
                break;
            case Zone::grab:
                shape = juce::MouseCursor::DraggingHandCursor;
                hover << L" \x00b7 drag: move the clip (alt: a copy \x00b7 ctrl: off the grid) \x00b7 click: select it \x00b7 shift+drag up / down: its gain ("
                      << formatDb ((double) hit.clip.getProperty (ids::clipDb, 0.0)) << " dB)";
                break;
            case Zone::trimStart:
            case Zone::trimEnd:
                shape = juce::MouseCursor::LeftRightResizeCursor;
                hover << L" \x00b7 drag: trim";
                break;
            case Zone::fadeIn:
                shape = juce::MouseCursor::TopLeftCornerResizeCursor;
                hover << L" \x00b7 drag: fade in" << fadeText (hit.clip, true) << L" \x00b7 double-click: its next curve";
                break;
            case Zone::fadeOut:
                shape = juce::MouseCursor::TopRightCornerResizeCursor;
                hover << L" \x00b7 drag: fade out" << fadeText (hit.clip, false) << L" \x00b7 double-click: its next curve";
                break;
            case Zone::cross:
                shape = juce::MouseCursor::UpDownLeftRightResizeCursor;
                hover << L" \x00b7 drag away from the join: a crossfade (back to it: none)";
                break;
            case Zone::gain:
                shape = juce::MouseCursor::UpDownResizeCursor;
                hover << L" \x00b7 clip gain " << formatDb ((double) hit.clip.getProperty (ids::clipDb, 0.0)) << L" dB \x00b7 drag up / down (shift: fine) \x00b7 double-click: 0";
                break;
            case Zone::none:
                break;
        }

        setMouseCursor (shape);
        repaint (0, 0, getWidth(), toolbarH);
    }

    void mouseExit (const juce::MouseEvent&) override
    {
        hover.clear();
        repaint (0, 0, getWidth(), toolbarH);
    }

    // The clip whose edge is under x (the nearer edge of the nearest one), and which edge.
    std::optional<std::pair<Shown, bool>> edgeAt (float x) const
    {
        std::optional<std::pair<Shown, bool>> best;
        float bestD = (float) edgeGrab + 0.5f;

        // Only edges that show: a clip's start or end with nothing lying over it there.
        const auto all = clips();

        for (const auto& s : shownSegments (all))
        {
            const auto& c = all[s.clip];

            for (const bool end : { false, true })
                if ((end ? s.to == c.end() : s.from == c.start))
                    if (const auto d = std::abs (x - xOf ((double) (end ? c.end() : c.start))); d < bestD)
                    {
                        bestD = d;
                        best = std::make_pair (c, end);
                    }
        }

        return best;
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        grabKeyboardFocus();

        if (app.session == nullptr || ! track.isValid())
            return;

        if (const auto t = trackIndex(); t >= 0 && app.focused != t)
            app.focusTrack (t);

        const bool free = ctrlOrCmd (e.mods); // off the grid (alt is for copies, as in the MIDI editor)
        downPos = posAt (e.position.x);
        downY = e.position.y;
        drag = Drag::none;
        dragged = {};
        moved = copying = false;

        if (e.y >= toolbarH && e.y < laneTop())
        {
            drag = Drag::ruler;
            app.moveTo (snap (downPos, free, false));
            repaint();
            return;
        }

        if (e.y < laneTop())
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

        // By where it's pressed (zoneAt). An edit begins when the mouse first moves (a press alone
        // on the grabber's half selects the clip).
        const auto hit = zoneAt (e.position);
        dragged = hit.clip;

        switch (hit.zone)
        {
            case Zone::trimStart: drag = Drag::trimStart; break;
            case Zone::trimEnd:   drag = Drag::trimEnd; break;
            case Zone::fadeIn:    drag = Drag::fadeIn; break;
            case Zone::fadeOut:   drag = Drag::fadeOut; break;
            case Zone::gain:      drag = Drag::gain; break;
            case Zone::grab:
                // Shift: the clip's gain, up and down (the way to it on a clip too narrow for its level's box).
                drag = e.mods.isShiftDown() ? Drag::gain : Drag::move;
                copying = drag == Drag::move && e.mods.isAltDown();
                break;
            case Zone::cross:
                drag = Drag::cross;
                crossRight = hit.right;
                crossMeet = hit.meet;
                break;
            case Zone::select:
            case Zone::none:
                drag = Drag::select;
                dragged = {};
                app.moveTo (snap (downPos, free, true));
                break;
        }

        if (dragged.isValid())
        {
            origStart = dragged[ids::start];
            origOffset = dragged[ids::offset];
            origLength = dragged[ids::length];
            origDb = dragged.getProperty (ids::clipDb, 0.0);
            focusClip = dragged;
        }

        repaint();
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (app.session == nullptr || ! track.isValid())
            return;

        const bool free = ctrlOrCmd (e.mods);
        const auto pos = posAt (e.position.x);
        const auto fileLen = [&]
        {
            const auto it = app.clips.find (dragged[ids::file].toString());
            return it != app.clips.end() ? (juce::int64) it->second.audio->getNumSamples() : origOffset + origLength;
        };

        if (drag == Drag::scroll)
        {
            const auto area = scrollArea().toFloat();
            viewStart = scrolling.from + (double) ((e.position.x - thumbGrab - area.getX()) / area.getWidth()) * scrolling.length;
            viewStart = std::max (-getWidth() * spp * 0.5, viewStart);
            repaint();
            return;
        }

        // The edit starts with the first real movement: one undo step for the whole drag.
        if (drag != Drag::ruler && drag != Drag::select && drag != Drag::none)
        {
            if (! moved && e.getDistanceFromDragStart() <= 2)
                return;

            if (! std::exchange (moved, true))
            {
                if (! dragged.getParent().isValid())
                {
                    drag = Drag::none; // gone since it was pressed on (an undo, an agent)
                    return;
                }

                app.beginEdit (drag == Drag::move ? (copying ? "copy clip" : "move clip")
                               : drag == Drag::gain ? "clip gain"
                               : drag == Drag::cross ? "crossfade"
                               : drag == Drag::fadeIn || drag == Drag::fadeOut ? "fade"
                                                                                : "trim clip");

                // Alt on the grabber: the clip stays and a copy of it goes with the mouse.
                if (drag == Drag::move && copying)
                {
                    auto copy = dragged.createCopy();
                    dragged.getParent().appendChild (copy, app.um());
                    dragged = focusClip = copy;
                }
            }
        }

        switch (drag)
        {
            case Drag::fadeIn:
            case Drag::fadeOut:
            {
                // From its edge to the mouse, as far as the clip's other fade. Nothing: no fade
                // (the edge keeps the declick).
                const bool in = drag == Drag::fadeIn;
                const auto start = (juce::int64) dragged[ids::start], length = (juce::int64) dragged[ids::length];
                const auto other = (juce::int64) dragged[in ? ids::fadeOut : ids::fadeIn];
                const auto wanted = in ? (juce::int64) std::llround (pos) - start : start + length - (juce::int64) std::llround (pos);
                const auto fade = juce::jlimit<juce::int64> (0, std::max<juce::int64> (0, length - other), wanted);

                if (fade > 0)
                    dragged.setProperty (in ? ids::fadeIn : ids::fadeOut, fade, app.um());
                else
                    dragged.removeProperty (in ? ids::fadeIn : ids::fadeOut, app.um());

                hover = (in ? "fade in" : "fade out") + fadeText (dragged, in);
                break;
            }

            case Drag::cross:
                // As far either side of the join as the mouse is from it.
                if (crossRight.getParent().isValid())
                {
                    const auto length = 2 * (juce::int64) std::llround (std::abs (pos - (double) crossMeet));
                    app.setCrossfade (dragged, crossRight, crossMeet, length < (juce::int64) (4.0 * spp) ? 0 : length);
                    const auto over = (juce::int64) dragged[ids::start] + (juce::int64) dragged[ids::length] - (juce::int64) crossRight[ids::start];
                    hover = over > 0 ? "crossfade " + juce::String ((double) over / app.sampleRate() * 1000.0, 1) + " ms" : juce::String ("no crossfade: the clips butt");
                }
                break;

            case Drag::gain:
            {
                // A tenth of a dB a pixel (shift: a fiftieth), in tenths.
                const auto db = juce::jlimit (-96.0, 24.0, std::round ((origDb + (double) (downY - e.position.y) * (e.mods.isShiftDown() ? 0.02 : 0.1)) * 10.0) / 10.0);

                if (std::abs (db) < 0.05)
                    dragged.removeProperty (ids::clipDb, app.um());
                else
                    dragged.setProperty (ids::clipDb, db, app.um());

                hover = "clip gain " + formatDb (db) + " dB";
                break;
            }

            case Drag::ruler:
                app.moveTo (snap (pos, free, false));
                break;

            case Drag::select:
                // taw's own selection, so its keys act on exactly this.
                app.moveTo (snap (pos, free, true), true);
                break;

            case Drag::move:
            {
                const auto start = std::max<juce::int64> (0, snap ((double) origStart + (pos - downPos), free, false));
                dragged.setProperty (ids::start, start, app.um());
                break;
            }

            case Drag::trimStart:
            {
                // Not before the file's start (or zero), not past the clip's end.
                const auto end = origStart + origLength;
                const auto lowest = std::max<juce::int64> (0, origStart - origOffset);
                const auto start = juce::jlimit (lowest, end - 1, snap (pos, free, true));
                dragged.setProperty (ids::start, start, app.um())
                    .setProperty (ids::offset, origOffset + (start - origStart), app.um())
                    .setProperty (ids::length, end - start, app.um());
                break;
            }

            case Drag::trimEnd:
            {
                const auto end = juce::jlimit (origStart + 1, origStart + (fileLen() - origOffset), snap (pos, free, true));
                dragged.setProperty (ids::length, end - origStart, app.um());
                break;
            }

            case Drag::scroll:
            case Drag::none:
                break;
        }

        repaint();
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        // The grabber pressed and let go without moving: the clip is selected.
        if (drag == Drag::move && ! moved && dragged.getParent().isValid() && app.session != nullptr)
        {
            app.timeAnchor = (juce::int64) dragged[ids::start];
            app.timeHead = app.timeAnchor + (juce::int64) dragged[ids::length];

            if (! app.engine.isRolling())
                app.setCursor (app.timeAnchor);
        }

        // Put down over other clips (moved, copied, trimmed out), it cuts what it covers out of
        // them; a fade made shorter leaves less of them under it. (The same undo step.)
        if (moved && dragged.getParent().isValid() && app.session != nullptr)
        {
            if (drag == Drag::move || drag == Drag::trimStart || drag == Drag::trimEnd)
                app.layOver (dragged);
            else if (drag == Drag::fadeIn || drag == Drag::fadeOut)
                app.carveUnder (dragged);
        }

        // A moved clip takes its automation with it (in the same undo step); a copy leaves it.
        if (drag == Drag::move && moved && ! copying && dragged.isValid() && (juce::int64) dragged[ids::start] != origStart && app.session != nullptr)
        {
            const auto spb = app.session->samplesPerBeat();
            if (track.hasType (ids::TRACK)) // a playlist's clip: the automation is the track's, and stays
                app.moveAutomation (track, (double) origStart / spb, (double) origLength / spb, (double) (juce::int64) dragged[ids::start] / spb);
        }

        drag = Drag::none;
        dragged = crossRight = {};
        moved = copying = false;
        repaint();
    }

    // " 12.5 ms, equal power" for a clip's fade (nothing when it has none).
    juce::String fadeText (const juce::ValueTree& clip, bool in) const
    {
        const auto n = (juce::int64) clip[in ? ids::fadeIn : ids::fadeOut];

        if (n <= 0)
            return {};

        static const char* const words[] = { "equal power", "linear", "S-curve", "exponential" };
        return " " + juce::String ((double) n / app.sampleRate() * 1000.0, 1) + " ms, " + words[(int) fadeShapeFromName (clip[in ? ids::fadeInShape : ids::fadeOutShape])];
    }

    // Double-click a clip: select all of it. On a fade's handle: its next curve; on the gain: 0 dB.
    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (app.session == nullptr || e.y < laneTop() || e.y >= laneBottom())
            return;

        drag = Drag::none; // the second press began one

        if (auto hit = zoneAt (e.position); hit.zone == Zone::gain)
        {
            app.beginEdit ("clip gain");
            hit.clip.removeProperty (ids::clipDb, app.um());
            repaint();
            return;
        }
        else if ((hit.zone == Zone::fadeIn || hit.zone == Zone::fadeOut) && (juce::int64) hit.clip[hit.zone == Zone::fadeIn ? ids::fadeIn : ids::fadeOut] > 0)
        {
            const auto& id = hit.zone == Zone::fadeIn ? ids::fadeInShape : ids::fadeOutShape;
            app.beginEdit ("fade curve");
            hit.clip.setProperty (id, juce::String (fadeShapeName ((FadeShape) (((int) fadeShapeFromName (hit.clip[id]) + 1) % 4))), app.um());
            hover = (hit.zone == Zone::fadeIn ? "fade in" : "fade out") + fadeText (hit.clip, hit.zone == Zone::fadeIn);
            repaint();
            return;
        }

        if (const auto c = clipAt (posAt (e.position.x)))
        {
            app.timeAnchor = c->start;
            app.timeHead = c->end();
            focusClip = c->node;

            if (! app.engine.isRolling())
                app.setCursor (c->start);

            repaint();
        }
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        const auto dy = w.deltaY != 0.0f ? w.deltaY : w.deltaX;

        if (ctrlOrCmd (e.mods))
            zoomAround (e.position.x, std::pow (1.25, -dy * 4.0));
        else if (e.mods.isAltDown())
            ampZoom = juce::jlimit (0.25, 64.0, ampZoom * std::pow (1.25, dy * 4.0));
        else
            viewStart -= (double) dy * getWidth() * spp * 0.25;

        viewStart = std::max (-getWidth() * spp * 0.5, viewStart);
        repaint();
    }

    void zoomAround (float x, double factor)
    {
        const auto at = posAt (x);
        spp = juce::jlimit (0.02, 1.0e6, spp * factor);
        viewStart = at - x * spp;
    }

    // The keys' zoom: taw's cursor ends up in the middle of the view, so what you zoomed in on
    // is there without scrolling to it. While taw plays with follow on it's the playhead.
    void zoomToCursor (double factor)
    {
        const auto middle = (double) (app.engine.isRolling() && app.editorFollow ? app.heardPlayhead() : app.cursor);
        spp = juce::jlimit (0.02, 1.0e6, spp * factor);
        viewStart = std::max (-getWidth() * spp * 0.5, middle - getWidth() * spp * 0.5);
    }

    bool keyPressed (const juce::KeyPress& kp) override
    {
        if (app.session == nullptr)
            return false;

        const auto ch = kp.getTextCharacter();
        const auto mods = kp.getModifiers();

        // + and - (and r t, as on taw's timeline) zoom this window, taw's cursor to its middle.
        // The session's zoom stays as it is.
        const bool plain = ! ctrlOrCmd (mods) && ! mods.isAltDown();

        if (((ch == '+' || ch == '=') && ! ctrlOrCmd (mods)) || (ch == 't' && plain))
            zoomToCursor (1.0 / 1.5);
        else if ((ch == '-' && ! ctrlOrCmd (mods)) || (ch == 'r' && plain))
            zoomToCursor (1.5);
        else if (ctrlOrCmd (mods) && mods.isShiftDown() && (kp.getKeyCode() == juce::KeyPress::upKey || kp.getKeyCode() == juce::KeyPress::downKey))
            // As in Pro Tools: the gain of the clips in the selection (or the one at the cursor) half a dB up or down.
            app.say (app.execute (kp.getKeyCode() == juce::KeyPress::upKey ? "clip gain by 0.5" : "clip gain by -0.5"));
        else if (ch == 'm' && plain)
            app.say (app.execute ("clip mute")); // the clips in the selection, else the one at the cursor: muted, or back
        else if (kp.getKeyCode() == juce::KeyPress::escapeKey)
            app.console.focusTerminal(); // the keyboard back to taw
        else
        {
            // Everything else is taw's: delete, ctrl+x / c / v / d, space, l, ctrl+z, shift+E.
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
        if (app.session == nullptr || ! track.isValid())
            return;

        // The setting is shared (the follow command, project, another editor's box).
        if (followButton.getToggleState() != app.editorFollow)
            followButton.setToggleState (app.editorFollow, juce::dontSendNotification);

        // Playback takes the view along only with follow on, and never under a drag.
        if (app.editorFollow && app.engine.isRolling() && drag == Drag::none)
        {
            const auto at = (double) app.heardPlayhead();

            if (at < viewStart || at > viewStart + getWidth() * spp)
                viewStart = at - getWidth() * spp * 0.1;
        }

        // The cursor moved from the keys (arrows, tab, a marker) to somewhere out of view: the
        // view goes with it, the cursor a little in from the side it left by.
        if (! app.engine.isRolling() && drag == Drag::none && app.cursor != lastCursor && lastCursor >= 0)
        {
            const auto at = (double) app.cursor, width = getWidth() * spp;

            if (at < viewStart)
                viewStart = std::max (-width * 0.5, at - width * 0.1);
            else if (at > viewStart + width)
                viewStart = at - width * 0.9;
        }

        if (dirty || app.engine.isRolling() || app.cursor != lastCursor || app.timeAnchor != lastAnchor || app.timeHead != lastHead)
        {
            dirty = false;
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
struct AudioEditor::Window final : EditorWindow<Wave>
{
    explicit Window (App& owner) : EditorWindow<Wave> ("audio editor", new Wave (owner), 1100, 520) {}
};

AudioEditor::AudioEditor (App& a) : app (a) {}
AudioEditor::~AudioEditor() { close(); }

void AudioEditor::open (const juce::ValueTree& clip)
{
    if (window == nullptr)
        window = std::make_unique<Window> (app);

    window->content->show (clip);
    window->showWithKeys();
}

void AudioEditor::close()
{
    if (window != nullptr && window->isActiveWindow())
        app.console.focusTerminal();

    window.reset();
}

bool AudioEditor::isOpen() const { return window != nullptr && window->isVisible(); }
juce::ValueTree AudioEditor::track() const { return window != nullptr ? window->content->track : juce::ValueTree(); }
void* AudioEditor::nativeHandle() const { return isOpen() ? window->getWindowHandle() : nullptr; }

void AudioEditor::poll()
{
    if (window == nullptr)
        return;

    // Closed with its button, or its track gone (undone, removed) or no longer audio.
    const auto t = window->content->track;

    if (window->closeRequested || ! t.getParent().isValid() || ! Session::trackOf (t).getParent().isValid() || ! Session::isAudioTrack (Session::trackOf (t)))
        close();
}
} // namespace taw
