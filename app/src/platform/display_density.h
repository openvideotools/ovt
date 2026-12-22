// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A late display-density change for a screen whose windows already exist (chapter 11 §11.5.4; WI-A.451). Android
// calls it from platform_android.cpp; it is portable so the offscreen tests run it.

#pragma once

#include <QtGlobal>

class QScreen;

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

}  // namespace ovt::app
