// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef OVT_APP_PLATFORM_QT_VIEW_ANDROID_H
#define OVT_APP_PLATFORM_QT_VIEW_ANDROID_H

namespace ovt::app {

// Replaces Qt 6.8's QtView.createRootWindow and QtView.resizeWindow natives with ones that convert the view's size
// from pixels (qt_view_android.cpp, #1272). Android only; call from main() after the QGuiApplication exists, so that
// the Qt platform plugin's own registration has already run.
bool registerQtViewNatives();

}  // namespace ovt::app

#endif  // OVT_APP_PLATFORM_QT_VIEW_ANDROID_H
