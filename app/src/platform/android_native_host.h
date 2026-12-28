// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// NativeSurfaceHost's Android backend (WI-A.454, android_native_host.cpp): registration of the JNI methods of the
// Kotlin SiblingWindow object, through which HdrSurfaceView hands the HDR sibling's window to PictureHost.

#ifndef OVT_APP_PLATFORM_ANDROID_NATIVE_HOST_H
#define OVT_APP_PLATFORM_ANDROID_NATIVE_HOST_H

namespace ovt::app {

// Registers SiblingWindow's natives and tells Kotlin they exist (it then pushes the display state). Call once, from
// main(), before the QML root is created; false when the class or a method is missing (logged).
bool registerSiblingWindowNatives();

}  // namespace ovt::app

#endif  // OVT_APP_PLATFORM_ANDROID_NATIVE_HOST_H
