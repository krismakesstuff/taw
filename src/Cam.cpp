#include "Cam.h"
#include "CamTakes.h"

#include <juce_video/juce_video.h>

#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #include <windows.h>
#endif

#include "ViewClose.h"

namespace taw
{
//==============================================================================
struct CamSource::Impl final : juce::CameraDevice::Listener
{
    ~Impl() { close(); }

    void imageReceived (const juce::Image& image) override // the camera's thread
    {
        const auto ticks = juce::Time::getHighResolutionTicks();

        {
            const juce::ScopedLock sl (imageLock);
            last = image; // JUCE makes a new image for every frame: holding it is safe
            ++count;
        }

        const juce::ScopedLock sl (listenerLock);

        for (auto* l : listeners)
            l->camFrame (image, ticks);
    }

    void close()
    {
        if (camera != nullptr)
        {
#if ! JUCE_MAC
            camera->removeListener (this);
#endif
            camera.reset();
        }

        const juce::ScopedLock sl (imageLock);
        last = {};
        count = 0;
    }

    juce::CriticalSection imageLock, listenerLock;
    juce::Image last;
    int count = 0;
    juce::Array<CamSource::Listener*> listeners;
    std::unique_ptr<juce::CameraDevice> camera;
};

CamSource::CamSource() : impl (std::make_unique<Impl>()) {}
CamSource::~CamSource() = default;

juce::StringArray CamSource::devices() { return juce::CameraDevice::getAvailableDevices(); }

juce::String CamSource::open (const juce::String& device, int maxW, int maxH)
{
    const auto names = devices();

    if (names.isEmpty())
        return "no camera found";

    const auto index = juce::jmax (0, names.indexOf (device));

    if (impl->camera != nullptr && openName == names[index] && openW == maxW && openH == maxH)
        return {};

    close();

    // The biggest size the camera offers up to the one asked for (JUCE picks by area). A camera
    // with nothing that small (some start at 640x480) opens bigger, and the recorder scales down.
    for (const auto& size : { juce::Point<int> (maxW, maxH), juce::Point<int> (1280, 720), juce::Point<int> (1920, 1080), juce::Point<int> (4096, 2160) })
    {
        if (size.x < maxW || impl->camera != nullptr)
            continue;

        impl->camera.reset (juce::CameraDevice::openDevice (index, 160, 120, size.x, size.y));
    }

    if (impl->camera == nullptr)
        return "couldn't open " + names[index] + L" \x00b7 is another app using it?";

#if ! JUCE_MAC
    impl->camera->addListener (impl.get());
#endif
    openName = names[index];
    openW = maxW;
    openH = maxH;
    return {};
}

void CamSource::close()
{
    impl->close();
    openName = {};
    openW = openH = 0;
}

bool CamSource::isOpen() const { return impl->camera != nullptr; }

void CamSource::addListener (Listener* l)
{
    const juce::ScopedLock sl (impl->listenerLock);
    impl->listeners.addIfNotAlreadyThere (l);
}

void CamSource::removeListener (Listener* l)
{
    const juce::ScopedLock sl (impl->listenerLock);
    impl->listeners.removeAllInstancesOf (l);
}

juce::Image CamSource::latest() const
{
    const juce::ScopedLock sl (impl->imageLock);
    return impl->last;
}

int CamSource::frames() const
{
    const juce::ScopedLock sl (impl->imageLock);
    return impl->count;
}

juce::CameraDevice* CamSource::camera() { return impl->camera.get(); }

//==============================================================================
CamLabel camLabel (const juce::String& name, juce::Rectangle<int> place)
{
    CamLabel l;
    const int fontH = juce::jlimit (11, 22, place.getHeight() / 14);
    const int pad = fontH / 2;
    l.font = juce::Font (juce::FontOptions ((float) fontH, juce::Font::bold));

    // drawText lays a line out word-wrapped to its width, one line, an ellipsis for what's left:
    // a hair short and the last word goes, so the width is drawText's own measure, rounded up,
    // and a pixel spare.
    const int textW = (int) std::ceil (juce::GlyphArrangement::getStringWidth (l.font, name)) + 1;
    const int boxW = juce::jmax (0, juce::jmin (textW + 2 * pad, place.getWidth() - 8));
    l.box = { place.getX() + 4, place.getY() + 4, boxW, juce::roundToInt (fontH * 1.4f) };
    l.text = l.box.reduced (pad, 0);
    return l;
}

//==============================================================================
struct Cam::Impl
{
    // Everything the window shows, in one paint: the live picture, or the tiles.
    struct View final : juce::Component
    {
        explicit View (Cam& o) : owner (o)
        {
            setOpaque (true);
            setWantsKeyboardFocus (false);
            setMouseClickGrabsKeyboardFocus (false);
        }

        // An image into a place, filling it (cropped) or fitted, mirrored or not.
        void drawPicture (juce::Graphics& g, const juce::Image& image, juce::Rectangle<int> place, bool mirrored)
        {
            if (! image.isValid() || place.isEmpty())
                return;

            juce::Graphics::ScopedSaveState s (g);
            g.reduceClipRegion (place);
            const auto area = place.toFloat();
            const auto sx = area.getWidth() / (float) image.getWidth();
            const auto sy = area.getHeight() / (float) image.getHeight();
            const auto scale = owner.fill ? juce::jmax (sx, sy) : juce::jmin (sx, sy);
            const auto w = (float) image.getWidth() * scale, h = (float) image.getHeight() * scale;
            auto to = juce::AffineTransform::scale (scale).translated (area.getCentreX() - w / 2.0f, area.getCentreY() - h / 2.0f);

            if (mirrored)
                to = to.followedBy (juce::AffineTransform::scale (-1.0f, 1.0f).translated (area.getX() * 2.0f + area.getWidth(), 0.0f));

            g.setImageResamplingQuality (juce::Graphics::mediumResamplingQuality);
            g.drawImageTransformed (image, to);
        }

        void paint (juce::Graphics& g) override
        {
            g.fillAll (juce::Colours::black);

            if (owner.currentMode == Mode::live)
            {
                if (native == nullptr)
                    drawPicture (g, owner.source.latest(), getLocalBounds(), owner.mirror);

                return;
            }

            for (const auto& t : owner.tileList)
            {
                if (! g.clipRegionIntersects (t.area))
                    continue;

                const auto place = owner.fill ? t.area : t.picture;

                if (t.live)
                    drawPicture (g, owner.source.latest(), place, owner.mirror);
                else if (owner.pool != nullptr)
                    drawPicture (g, owner.pool->picture (t.key), place, owner.mirror);

                if (t.recording)
                {
                    g.setColour (juce::Colour (0xffe03030));
                    g.drawRect (place, juce::jmax (2, place.getHeight() / 90));
                }

                // The track's name, small, in the picture's top-left corner.
                const auto label = camLabel (t.name, place);
                g.setColour (juce::Colours::black.withAlpha (0.55f));
                g.fillRoundedRectangle (label.box.toFloat(), 3.0f);
                g.setColour (juce::Colours::white);
                g.setFont (label.font);
                g.drawText (t.name, label.text, juce::Justification::centredLeft, true);
            }
        }

        void resized() override
        {
            if (native != nullptr)
                native->setBounds (getLocalBounds());
        }

        Cam& owner;
        std::unique_ptr<juce::Component> native; // macOS live: JUCE's viewer
    };

    struct Window final : juce::DocumentWindow
    {
        explicit Window (View& content)
            : DocumentWindow ("taw cam", juce::Colours::black, DocumentWindow::closeButton | DocumentWindow::minimiseButton, false)
        {
            setUsingNativeTitleBar (true);
            setResizable (true, false);
            setResizeLimits (80, 60, 16000, 9000);
            setAlwaysOnTop (true);
            setWantsKeyboardFocus (false);
            setMouseClickGrabsKeyboardFocus (false); // clicks don't take the keyboard from the terminal
            setContentNonOwned (&content, false);
            centreWithSize (480, 270);
            addToDesktop();
            noActivate();
        }

        int getDesktopWindowStyleFlags() const override
        {
            return DocumentWindow::getDesktopWindowStyleFlags() | juce::ComponentPeer::windowIgnoresKeyPresses;
        }

        void closeButtonPressed() override { closeRequested = true; }

        // Windows: never activated, so clicking or dragging it leaves the keyboard in the terminal.
        // Its close button hides it; a close from outside (taskkill) quits taw (ViewClose.h).
        void noActivate()
        {
#if JUCE_WINDOWS
            if (auto* hwnd = (HWND) getWindowHandle())
            {
                SetWindowLongPtrW (hwnd, GWL_EXSTYLE, GetWindowLongPtrW (hwnd, GWL_EXSTYLE) | WS_EX_NOACTIVATE | WS_EX_APPWINDOW);
                watchViewClose (hwnd);
            }
#endif
        }

        bool closeRequested = false;
    };

    explicit Impl (Cam& o) : view (o) {}

    View view;
    Window window { view };
    int lastFrames = -1;
    std::vector<int> lastSerials;
};

Cam::Cam (CamSource& s) : source (s) {}
Cam::~Cam() = default;

void Cam::make()
{
    if (impl != nullptr)
        return;

    impl = std::make_unique<Impl> (*this);

    if (savedState.isNotEmpty())
        impl->window.restoreWindowStateFromString (savedState);

    setMode (currentMode);
}

void Cam::show()
{
    make();
    impl->window.noActivate();
    impl->window.setVisible (true);
}

void Cam::hide()
{
    if (impl != nullptr)
        impl->window.setVisible (false);
}

bool Cam::isVisible() const { return impl != nullptr && impl->window.isVisible(); }
bool Cam::hasKeyboard() const { return isVisible() && impl->window.isActiveWindow(); }
bool Cam::takeCloseRequest() { return impl != nullptr && std::exchange (impl->window.closeRequested, false); }

void Cam::setMode (Mode m)
{
    currentMode = m;

    if (impl == nullptr)
        return;

    impl->window.setName (m == Mode::live ? "taw cam" : "taw cams");

#if JUCE_MAC
    // macOS live: the system's preview layer (frames one at a time are slow there).
    if (m == Mode::live && source.camera() != nullptr)
    {
        if (impl->view.native == nullptr)
        {
            impl->view.native.reset (source.camera()->createViewerComponent());
            impl->view.addAndMakeVisible (*impl->view.native);
            impl->view.resized();
        }
    }
    else
    {
        impl->view.native.reset();
    }
#endif

    impl->view.repaint();
}

void Cam::setTiles (std::vector<Tile> t, const CamPool* p)
{
    const bool same = p == pool && t.size() == tileList.size()
                      && std::equal (t.begin(), t.end(), tileList.begin(), [] (const Tile& a, const Tile& b)
                                     { return a.key == b.key && a.name == b.name && a.area == b.area && a.picture == b.picture
                                              && a.live == b.live && a.recording == b.recording; });
    tileList = std::move (t);
    pool = p;

    if (! same && impl != nullptr)
    {
        impl->lastSerials.assign (tileList.size(), -2);
        impl->view.repaint(); // a new layout: every tile at its new place, in one paint
    }
}

void Cam::tick()
{
    if (! isVisible())
        return;

    const auto frames = source.frames();
    const bool newFrame = frames != impl->lastFrames;
    impl->lastFrames = frames;

    if (currentMode == Mode::live)
    {
        if (newFrame)
            impl->view.repaint();

        return;
    }

    // Only the tiles whose picture changed.
    impl->lastSerials.resize (tileList.size(), -2);

    for (size_t i = 0; i < tileList.size(); ++i)
    {
        const auto& t = tileList[i];

        if (t.live)
        {
            if (newFrame)
                impl->view.repaint (t.area);

            continue;
        }

        const auto s = pool != nullptr ? pool->serial (t.key) : -1;

        if (s != impl->lastSerials[i])
        {
            impl->lastSerials[i] = s;
            impl->view.repaint (t.area);
        }
    }
}

juce::Rectangle<int> Cam::contentArea() const
{
    return impl != nullptr ? impl->view.getLocalBounds() : juce::Rectangle<int>();
}

double Cam::scale() const
{
    return impl != nullptr ? (double) juce::Component::getApproximateScaleFactorForComponent (&impl->view) : 1.0;
}

void Cam::setMirror (bool on)
{
    mirror = on;

    if (impl != nullptr)
        impl->view.repaint();
}

void Cam::setFill (bool on)
{
    fill = on;

    if (impl != nullptr)
        impl->view.repaint();
}

juce::Image Cam::snapshot()
{
    if (impl == nullptr || impl->view.getWidth() <= 0 || impl->view.getHeight() <= 0)
        return {};

    return impl->view.createComponentSnapshot (impl->view.getLocalBounds(), true, 1.0f);
}

juce::String Cam::windowState() const
{
    return impl != nullptr ? impl->window.getWindowStateAsString() : savedState;
}

void Cam::restoreWindowState (const juce::String& s)
{
    savedState = s;

    if (impl != nullptr && s.isNotEmpty())
        impl->window.restoreWindowStateFromString (s);
}
} // namespace taw
