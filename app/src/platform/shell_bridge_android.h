// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef OVT_APP_PLATFORM_SHELL_BRIDGE_ANDROID_H
#define OVT_APP_PLATFORM_SHELL_BRIDGE_ANDROID_H

class QWindow;

namespace ovt::app {

// Registers ShellBridgeNative's natives (shell_bridge_android.cpp). Android only; call from main() before
// the QtQuickView loads its root.
bool registerShellBridgeNatives();

// Issue #1650: whether `window` belongs to an Activity that is going away (ShellBridgeNative.hideWindow was called
// for it and it is not deleted yet). Any thread.
bool windowGoingAway(const void* window);

// Issue #1652: whether `window` has drawn a frame (windowDrew). Any thread.
bool windowDrawn(const void* window);

// Issue #1652: `window` has drawn a frame (its first frameSwapped). Any thread.
void windowDrew(QWindow* window);

// Issue #1652 test seam: whether the seam replayed `window`'s first expose with Qt stopped on purpose. Any thread.
bool windowForcedByTestSeam(const void* window);

// Issue #1742 test seam: marks `window` as one whose scene graph error the seam forced (windowForcedByTestSeam).
void markForcedByTestSeam(QWindow* window);

// Issue #1720: a scene graph error was reported (platform.cpp's handler, before it decides). Any thread.
void noteSceneGraphError();

// Issue #1652 test seam: holds back `window`'s exposes until the Activity's onStop, when MainActivity asked for it
// (debuggable builds, once). Qt thread.
void holdExposesIfAsked(QWindow* window);

}  // namespace ovt::app

#endif  // OVT_APP_PLATFORM_SHELL_BRIDGE_ANDROID_H
