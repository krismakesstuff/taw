#include "Cam.h"

#include <juce_video/juce_video.h>

#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #include <windows.h>
#endif

namespace taw
{
#if ! (JUCE_WINDOWS || JUCE_MAC)
// JUCE opens cameras on Windows and macOS only: elsewhere there's no window, and it says so.
struct Cam::Impl
{
};

Cam::Cam() = default;
Cam::~Cam() = default;

juce::StringArray Cam::devices() { return {}; }
juce::String Cam::show (const juce::String&) { return "the camera window is for Windows and macOS only"; }
void Cam::hide() {}
bool Cam::isVisible() const { return false; }
bool Cam::hasKeyboard() const { return false; }
bool Cam::takeCloseRequest() { return false; }
void Cam::tick() {}
void Cam::setMirror (bool on) { mirror = on; }
void Cam::setFill (bool on) { fill = on; }
int Cam::pictures() const { return 0; }
bool Cam::hasPicture() const { return false; }
juce::Rectangle<int> Cam::pictureSize() const { return {}; }
juce::String Cam::windowState() const { return savedState; }
void Cam::restoreWindowState (const juce::String& s) { savedState = s; }
#else
struct Cam::Impl
{
    // The picture. Windows: every frame comes from the camera's thread and is drawn here, so it
    // can be mirrored and cropped (JUCE's own viewer draws 15 a second at most). macOS: JUCE's
    // viewer, the system's preview layer (frames one at a time are slow there), as it comes.
    struct View final : juce::Component,
                        juce::CameraDevice::Listener
    {
        View()
        {
            setOpaque (true);
            setWantsKeyboardFocus (false);
            setMouseClickGrabsKeyboardFocus (false);
        }

        void imageReceived (const juce::Image& image) override // the camera's thread
        {
            const juce::ScopedLock sl (lock);
            latest = image;
            fresh = true;
            ++count;
        }

        juce::Image picture() const
        {
            const juce::ScopedLock sl (lock);
            return latest;
        }

        void clear()
        {
            const juce::ScopedLock sl (lock);
            latest = {};
            fresh = false;
        }

        void paint (juce::Graphics& g) override
        {
            g.fillAll (juce::Colours::black);

            const auto image = picture();

            if (! image.isValid())
                return;

            const auto area = getLocalBounds().toFloat();
            const auto sx = area.getWidth() / (float) image.getWidth();
            const auto sy = area.getHeight() / (float) image.getHeight();
            const auto scale = fill ? juce::jmax (sx, sy) : juce::jmin (sx, sy);
            const auto w = (float) image.getWidth() * scale, h = (float) image.getHeight() * scale;

            auto to = juce::AffineTransform::scale (scale).translated (area.getCentreX() - w / 2.0f, area.getCentreY() - h / 2.0f);

            if (mirror)
                to = to.followedBy (juce::AffineTransform::scale (-1.0f, 1.0f).translated (area.getWidth(), 0.0f));

            g.setImageResamplingQuality (juce::Graphics::mediumResamplingQuality);
            g.drawImageTransformed (image, to);
        }

        void resized() override
        {
            if (native != nullptr)
                native->setBounds (getLocalBounds());
        }

        juce::CriticalSection lock;
        juce::Image latest;
        std::atomic<bool> fresh { false };
        std::atomic<int> count { 0 }; // pictures so far
        bool mirror = true, fill = true;
        std::unique_ptr<juce::Component> native; // macOS: JUCE's viewer
    };

    // Like the keycast window: a normal window (move it, size it) that never takes the keyboard.
    // On top, so it stays in the recording over the terminal.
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
        void noActivate()
        {
#if JUCE_WINDOWS
            if (auto* hwnd = (HWND) getWindowHandle())
                SetWindowLongPtrW (hwnd, GWL_EXSTYLE, GetWindowLongPtrW (hwnd, GWL_EXSTYLE) | WS_EX_NOACTIVATE | WS_EX_APPWINDOW);
#endif
        }

        bool closeRequested = false;
    };

    ~Impl() { close(); }

    void close()
    {
        if (camera != nullptr)
        {
#if JUCE_MAC
            view.native.reset();
#else
            camera->removeListener (&view);
#endif
            camera.reset();
        }

        view.clear();
    }

    bool open (int index)
    {
        close();

        // Up to 1080p: the window is small, and a bigger picture only costs.
        camera.reset (juce::CameraDevice::openDevice (index, 320, 240, 1920, 1080));

        if (camera == nullptr)
            return false;

#if JUCE_MAC
        view.native.reset (camera->createViewerComponent());
        view.addAndMakeVisible (*view.native);
        view.resized();
#else
        camera->addListener (&view);
#endif
        return true;
    }

    View view;
    Window window { view };
    std::unique_ptr<juce::CameraDevice> camera;
};

Cam::Cam() = default;
Cam::~Cam() = default;

juce::StringArray Cam::devices() { return juce::CameraDevice::getAvailableDevices(); }

juce::String Cam::show (const juce::String& device)
{
    const auto names = devices();

    if (names.isEmpty())
        return "no camera found";

    const auto index = juce::jmax (0, names.indexOf (device));

    if (impl == nullptr)
    {
        impl = std::make_unique<Impl>();
        impl->view.mirror = mirror;
        impl->view.fill = fill;

        if (savedState.isNotEmpty())
            impl->window.restoreWindowStateFromString (savedState);
    }

    if (openName != names[index] || impl->camera == nullptr)
    {
        openName = {};

        if (! impl->open (index))
        {
            impl->window.setVisible (false);
            return "couldn't open " + names[index] + L" \x00b7 is another app using it?";
        }

        openName = names[index];
    }

    impl->window.noActivate();
    impl->window.setVisible (true);
    return {};
}

void Cam::hide()
{
    if (impl == nullptr)
        return;

    impl->window.setVisible (false);
    impl->close();
    openName = {};
}

bool Cam::isVisible() const { return impl != nullptr && impl->window.isVisible(); }
bool Cam::hasKeyboard() const { return isVisible() && impl->window.isActiveWindow(); }
bool Cam::takeCloseRequest() { return impl != nullptr && std::exchange (impl->window.closeRequested, false); }

void Cam::tick()
{
    if (isVisible() && impl->view.fresh.exchange (false))
        impl->view.repaint();
}

void Cam::setMirror (bool on)
{
    mirror = on;

    if (impl != nullptr)
    {
        impl->view.mirror = on;
        impl->view.repaint();
    }
}

void Cam::setFill (bool on)
{
    fill = on;

    if (impl != nullptr)
    {
        impl->view.fill = on;
        impl->view.repaint();
    }
}

int Cam::pictures() const { return impl != nullptr ? impl->view.count.load() : 0; }
bool Cam::hasPicture() const { return impl != nullptr && impl->view.picture().isValid(); }
juce::Rectangle<int> Cam::pictureSize() const { return impl != nullptr ? impl->view.picture().getBounds() : juce::Rectangle<int>(); }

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
#endif
} // namespace taw
