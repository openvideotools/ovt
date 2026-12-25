// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Qt versions OVT's Android workarounds were verified against (chapter 13 §13.3.7; third_party/VERSIONS.md, Qt
// row). Several Android files replace or call Qt internals that a later Qt may change or fix itself: the QtView JNI
// natives (#1272, qt_view_android.cpp), Qt's private high-DPI header (display_density.cpp), QtInputDelegate's
// package-private key natives (#1366, OvtQtKeys.java, key_input.cpp) and the window-surface hand-over (#1386,
// OvtQtSurface.java, checked in platform_android.cpp). Each of them checks OVT_QT_ANDROID_VERIFIED and stops the build
// with what to re-verify, so a Qt bump (WI-0.059) cannot carry them over unchecked.

#pragma once

#include <QtGlobal>

// 1 for the Qt versions the Android workarounds were verified against: 6.8.3 up to, not including, 6.9.
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 3) && QT_VERSION < QT_VERSION_CHECK(6, 9, 0)
#define OVT_QT_ANDROID_VERIFIED 1
#else
#define OVT_QT_ANDROID_VERIFIED 0
#endif

#if defined(__ANDROID__)

#include <jni.h>
#include <QCoreApplication>
#include <QJniObject>

namespace ovt::app {

// Whether this is a debuggable APK (ApplicationInfo.FLAG_DEBUGGABLE). The debug APK's native code is a
// RelWithDebInfo build with NDEBUG set, so NDEBUG does not tell the two apart.
inline bool apkIsDebuggable() {
  const QJniObject context = QNativeInterface::QAndroidApplication::context();
  if (!context.isValid()) {
    return false;
  }
  const QJniObject info = context.callObjectMethod("getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;");
  constexpr jint kFlagDebuggable = 0x2;  // ApplicationInfo.FLAG_DEBUGGABLE
  return info.isValid() && (info.getField<jint>("flags") & kFlagDebuggable) != 0;
}

// A workaround that failed to install on a verified Qt version: fatal in a debuggable APK, so a test run cannot
// miss it; a warning in a release APK, which keeps running without the workaround.
inline void workaroundNotInstalled(const char* message) {
  if (apkIsDebuggable()) {
    qFatal("%s", message);
  }
  qWarning("%s", message);
}

}  // namespace ovt::app

#endif  // defined(__ANDROID__)
