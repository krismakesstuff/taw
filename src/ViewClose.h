#pragma once

// taw's view-only windows (taw cams, the video, the keycast) hide when their own close button
// is pressed. A close from outside is different: taskkill without /F sends WM_CLOSE to the
// process's top window only, and these windows sit on top, so hiding there left taw running
// until a second taskkill reached the console. Windows: the close button (or the taskbar's
// Close window) comes as WM_SYSCOMMAND SC_CLOSE first, which JUCE turns into a WM_CLOSE; a
// WM_CLOSE without one came from outside and quits taw, as closing the console does.

#if JUCE_WINDOWS
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>

 #include "Safety.h"

namespace taw
{
namespace viewclose
{
inline constexpr const wchar_t* procProp = L"taw.viewClose.proc";
inline constexpr const wchar_t* userProp = L"taw.viewClose.user";

inline LRESULT CALLBACK proc (HWND h, UINT msg, WPARAM w, LPARAM l)
{
    const auto previous = (WNDPROC) GetPropW (h, procProp);

    if (msg == WM_SYSCOMMAND && (w & 0xfff0) == SC_CLOSE)
        SetPropW (h, userProp, (HANDLE) 1); // the user's close: hides, as before
    else if (msg == WM_CLOSE && RemovePropW (h, userProp) == nullptr)
    {
        safety::requestClose(); // from outside: taw quits (takes kept, as for the console)
        return 0;
    }
    else if (msg == WM_NCDESTROY)
    {
        RemovePropW (h, userProp);
        RemovePropW (h, procProp);
        SetWindowLongPtrW (h, GWLP_WNDPROC, (LONG_PTR) previous);
    }

    return previous != nullptr ? CallWindowProcW (previous, h, msg, w, l) : DefWindowProcW (h, msg, w, l);
}
} // namespace viewclose

// Once the window has its HWND; again is harmless (a new HWND gets it too).
inline void watchViewClose (void* window)
{
    const auto h = (HWND) window;

    if (h == nullptr || GetPropW (h, viewclose::procProp) != nullptr)
        return;

    SetPropW (h, viewclose::procProp, (HANDLE) GetWindowLongPtrW (h, GWLP_WNDPROC));
    SetWindowLongPtrW (h, GWLP_WNDPROC, (LONG_PTR) &viewclose::proc);
}
} // namespace taw
#else
namespace taw
{
inline void watchViewClose (void*) {} // macOS: no taskkill; quitting is SIGTERM to the process
} // namespace taw
#endif
