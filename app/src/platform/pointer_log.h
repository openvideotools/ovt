// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Logs the pointer input a Qt window receives (chapter 13 §13.4.7 "Input"; WI-0.054): a right-button press, which
// opens a context menu in the panels, a context-menu event, and wheel or touchpad scrolling. On Android and ChromeOS
// a mouse or touchpad reaches Qt through QtQuickView's MotionEvent forwarding (QtInputDelegate.sendMouseEvent), and
// these lines show that it got there. Portable, so the offscreen tests run it; Android installs it from
// qt_view_android.cpp.

#pragma once

#include <QByteArray>

class QEvent;
class QObject;

namespace ovt::app {

// Installs an application-wide filter that logs pointerLogLine() of each event a window receives, in the category
// "ovt.pointer" (info in builds without NDEBUG, the debuggable APK; warnings only otherwise, so release builds log
// nothing). Idempotent; does nothing before the QCoreApplication exists.
void watchPointerInput();

// The line logged for an event a receiver gets, or an empty array when it logs none. Only windows log: a Qt Quick
// window hands the same event on to its items, which would log it again. The line names the window's class and the
// button or scroll delta, never a position. Qt sends a QContextMenuEvent only after a press the window did not
// accept, and the Qt Quick items that open the panels' menus take the press, so the press itself is logged as the
// "context menu request"; a context-menu event, when one follows, gets its own line.
// SPEC-ASSUMPTION(#1625): that press line is what WI-0.054 AT2 calls "a Qt context menu event is logged".
QByteArray pointerLogLine(const QObject* receiver, const QEvent* event);

}  // namespace ovt::app
