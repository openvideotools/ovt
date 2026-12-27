// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A late display-density change for a screen whose windows already exist (chapter 11 §11.5.4; WI-A.451). Android
// calls it from platform_android.cpp; it is portable so the offscreen tests run it.

#pragma once

#include <QtGlobal>

class QRect;
class QString;
class QScreen;
class QWindow;

namespace ovt::app {

// Makes every window follow a change of its device pixel ratio with a real resize. Qt applies a new ratio to a
// window (QWindow::geometry() is derived from the native geometry and the ratio on each call, so the window reports
// its new size in dp at once) but sends it no QResizeEvent, and a QQuickWindow sizes its content item, and with it
// Overlay.overlay, only from that event. On a Pixel Fold the QtQuickView window became 841 x 701 dp while its content
// item stayed 2208 x 1840 (its old size in pixels), so menus, combo-box popups and dialogs were clamped to an
// area 2.625 times too large and ran off the screen. On each ratio change this re-reports the window's native geometry,
// which Qt converts with the new ratio and answers with the resize. Idempotent; applyLogicalDpi() installs it.
void watchDevicePixelRatio();

// Reports the screen's new logical DPI to Qt (queued, as a platform plugin would), which re-runs the high-DPI
// evaluation and gives every window on the screen the new ratio; watchDevicePixelRatio() resizes them.
void applyLogicalDpi(QScreen* screen, qreal dpi_x, qreal dpi_y);

// Gives a child window its parent's size (at 0, 0) when the two differ; true if it changed anything. The watcher
// calls it for the window QtQuickView embeds in the Android view's foreign window (#1272).
bool fitToParent(QWindow* window);

// Makes an embedded window Qt's focus window unless another live window has it; true if it did. Qt 6.8.3 sets the
// focus window of a QtQuickView only from a touch (QtWindow.onTouchEvent), so a key typed before the first tap, or
// after a relaunch whose old window took the focus with it, found no window and was dropped (#1366). The watcher calls
// it with fitToParent().
bool takeKeyFocus(QWindow* window);

// Clears Qt's focus window, at once, when it is `window` or one of its children; true if it did. The watcher calls it
// when a window's deleteLater() comes due, as QtView's deleteWindow does with the Android view's foreign window, which
// takes the QtQuickView window with it. A focus window that is being destroyed reports each focus change of its items
// (a closing popup's, for one) to Qt's Android input context, which then queries the half-destroyed item: a SIGSEGV on
// the Qt thread in SafFlowsTest (#1366).
bool releaseKeyFocus(QWindow* window);

// Hides and shows a child window once, when it is visible but Qt has never exposed it and the application is Active;
// true if it did. Qt 6.8.3's Android plugin exposes a window when it is shown only while the application is above
// Hidden (QAndroidPlatformWindow::isExposed), and re-exposes it when the application becomes Active again only for
// the windows in its screen's stack (QAndroidPlatformScreen::applicationStateChanged), which holds the top-level
// windows. QtQuickView's window is a child of the Android view's foreign window. When the screen goes off in the first
// moments after a cold start, that child is shown while the application is Suspended, stays unexposed for good, never
// renders, and so never asks for its surface (QAndroidPlatformOpenGLWindow::eglSurface calls createSurface from the
// first render): the HDR test pattern and the native buttons, no Qt UI, on a Pixel Fold (#1583). Hiding and showing
// the window once exposes it. The watcher calls this when the application becomes Active; once per window.
bool reexposeChildWindow(QWindow* window);

// The decision of reexposeChildWindow, from the window's facts (a test cannot make the offscreen platform leave a
// visible window unexposed, as Android's plugin does).
bool childNeedsReexposure(bool is_child, bool visible, bool exposed, int app_state, bool already_done);

// Whether the debug key log (ovt.keys) may name a key's code: a key that types nothing, that is a code from
// Qt::Key_Escape up (Escape, arrows, F-keys, modifiers; not the dead keys, which type an accent) or an event whose text
// is empty or not printable (Ctrl+O's is U+000F). A key that types a character is logged as "printable key" so that the
// log never spells out typed text; the test is the text, not the modifiers, as AltGr+Q types "@" on a German keyboard.
// Reviewer D on #1472.
bool keyCodeIsLoggable(int key, const QString& text);

// Reports a new focus window to Qt as a platform plugin would, queued or at once; nullptr clears it.
void setFocusWindow(QWindow* window, bool synchronous = false);

// Sets a window's geometry from a rectangle in device pixels, converted with the window's ratio. Qt 6.8's QtView
// (QtAndroidWindowEmbedding createRootWindow / resizeWindow) passes the Android view's size in pixels straight to
// QWindow::setGeometry, which takes device-independent pixels: right only while the ratio is 1. On the Pixel Fold that
// held at a cold start (the density arrives later, and the watcher above converts), but a relaunch after Back in the
// same process, or a rotation, found the ratio already 2.625 and made the window 2208 "dp" wide (#1272).
// qt_view_android.cpp re-registers those two natives to call this. It uses Qt's private QHighDpi API (private ABI);
// on Android the Qt pin in platform/qt_android_pin.h covers it, and a Qt move off 6.8 stops the build there.
void setGeometryFromPixels(QWindow* window, const QRect& pixels);

}  // namespace ovt::app
