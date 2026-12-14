#pragma once

#include "gigchain/core/Error.h"

#include <QAbstractNativeEventFilter>
#include <QWindow>

#include <memory>

namespace gigchain::platform {

// The kind of native window a plugin's editor is embedded in on this system.
enum class NativeWindowKind
{
    Win32, // a Windows window handle
    X11,   // an X11 window id (Linux, also on Wayland through its X11 layer)
    Cocoa, // an NSView (macOS)
    None,  // the app runs where plugins have no window (Linux on Wayland, off-screen)
};

// The kind the app's own windows really are: on Linux X11 only when Qt runs
// its X11 platform (xcb); a player who chose Wayland gets None, and plugin
// editors are refused with the way out, never handed a window they cannot use.
[[nodiscard]] NativeWindowKind nativeWindowKind();

// The ratio between a plugin view's size and the window's own units: the
// screen's device pixel ratio where plugins size themselves in pixels
// (Windows, Linux), 1.0 on the Mac, whose views are sized in points (as
// Audacity 4's VstView).
[[nodiscard]] double pluginPixelRatio(const QWindow& window);

// Whether plugins are told the screen's scale (IPlugViewContentScaleSupport):
// not on the Mac, where the system scales views itself.
[[nodiscard]] bool pluginsTakeContentScale();

// Before the GUI starts: the window system plugin windows need. Linux
// plugins draw into X11 windows, so the app runs Qt's X11 platform (xcb, also
// on Wayland desktops through their X11 layer, as Reaper and Bitwig do) unless
// QT_QPA_PLATFORM says otherwise. Nothing to do on Windows.
void prepareGuiPlatform();

// Puts `window` in front of every other window and makes it the active one
// (a second start handed its setlist over). Windows refuses a plain
// "activate" from an app that is not in front, so it is done its way there;
// elsewhere the window manager may decline, which is its rule, not an error.
void bringToFront(QWindow& window);

// The keyboard back in `window` from a window inside it: a plugin's, which
// took it when it opened (Spitfire's, Surge XT, Vital do), called when the
// player presses on the app outside the plugin, so what they type goes to the
// app (a channel's name, #126). Nothing when the keyboard is already the
// app's or in another program: it is never taken from another app. Windows
// only: not seen elsewhere, and not measured there. An error: the system
// kept the keyboard in the plugin's window (why, in it).
[[nodiscard]] core::Result<void> takeKeyboardFromInside(QWindow& window);

// Keeps a plugin's window (and its own windows inside it) from flickering
// while moved or sized, where the system needs it (Windows: they are told
// they are already erased); nullptr where nothing is needed. Install it with
// QCoreApplication::installNativeEventFilter while the plugin is shown.
[[nodiscard]] std::unique_ptr<QAbstractNativeEventFilter> makeNoFlickerFilter(WId pluginWindow);

} // namespace gigchain::platform
