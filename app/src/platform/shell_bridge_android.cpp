// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The natives of ShellBridgeNative.kt (WI-A.452b; issue #1255): MainActivity's writes and reads of the QML root's
// properties, moved to the Qt thread by shell_bridge.cpp. Registered from main() before QtQuickView loads the root.
// Values are the types QtQuickView.setProperty took: String, Integer, Double, Float and Boolean.

// Built into Android builds only (app/CMakeLists.txt); the guard keeps the host-side clang-tidy job from parsing it.
#if defined(__ANDROID__)

#include <jni.h>
#include <QByteArray>
#include <QJniEnvironment>
#include <QJniObject>
#include <QMetaType>
#include <QPointer>
#include <QString>
#include <QVariant>
#include <QWindow>
#include <QtGlobal>

#include <array>
#include <mutex>
#include <set>

#include "platform/shell_bridge.h"
#include "platform/shell_bridge_android.h"

namespace ovt::app {

namespace {

QVariant toVariant(jobject value) {
  if (value == nullptr) {
    return {};
  }
  const QJniObject object(value);
  const QByteArray type = object.className();
  if (type == "java/lang/String") {
    return object.toString();
  }
  if (type == "java/lang/Integer") {
    return object.callMethod<jint>("intValue");
  }
  if (type == "java/lang/Double" || type == "java/lang/Float") {
    return object.callMethod<jdouble>("doubleValue");
  }
  if (type == "java/lang/Boolean") {
    return static_cast<bool>(object.callMethod<jboolean>("booleanValue"));
  }
  qWarning("OVT: ShellBridge cannot pass a %s", type.constData());
  return {};
}

QJniObject toJava(const QVariant& value) {
  switch (value.typeId()) {
    case QMetaType::QString:
      return QJniObject::fromString(value.toString());
    case QMetaType::Bool:
      return QJniObject::callStaticObjectMethod("java/lang/Boolean", "valueOf", "(Z)Ljava/lang/Boolean;",
                                                static_cast<jboolean>(value.toBool()));
    case QMetaType::Int:
      return QJniObject::callStaticObjectMethod("java/lang/Integer", "valueOf", "(I)Ljava/lang/Integer;",
                                                static_cast<jint>(value.toInt()));
    default:
      break;
  }
  bool numeric = false;
  const double number = value.toDouble(&numeric);
  if (numeric) {
    return QJniObject::callStaticObjectMethod("java/lang/Double", "valueOf", "(D)Ljava/lang/Double;",
                                              static_cast<jdouble>(number));
  }
  return value.isValid() ? QJniObject::fromString(value.toString()) : QJniObject();
}

void nativeWrite(JNIEnv* /*env*/, jclass /*clazz*/, jstring name, jobject value) {
  shell_bridge::post(QJniObject(name).toString().toUtf8(), toVariant(value));
}

void nativeRead(JNIEnv* /*env*/, jclass /*clazz*/, jstring name, jobject reader) {
  // A global reference: the reader is called later, on the Qt thread.
  QJniObject callback(reader);
  shell_bridge::read(QJniObject(name).toString().toUtf8(), [callback](const QVariant& value) {
    const QJniObject java = toJava(value);
    callback.callMethod<void>("onValue", "(Ljava/lang/Object;)V", java.object());
    // A reader that threw must not leave a pending Java exception on the Qt thread (the next JNI call would abort).
    QJniEnvironment().checkAndClearExceptions();
  });
}

// Issue #1650: the windows of Activities that are going away, until Qt deletes them (platform.cpp lets a scene graph
// error on such a window pass instead of aborting).
std::mutex& goingAwayMutex() {
  static std::mutex mutex;
  return mutex;
}

std::set<const void*>& goingAway() {
  static std::set<const void*> windows;
  return windows;
}

void forget(const void* window) {
  const std::scoped_lock lock(goingAwayMutex());
  goingAway().erase(window);
}

// Issue #1650: hides the Qt Quick window of an Activity that is going away, on the Qt thread, without waiting, and
// marks it as going away at once. A window that Qt exposes again after its Activity is gone waits for a surface that
// its detached QtWindow never gets (OvtQtSurface hands it a stand-in then); a hidden window is not exposed again. The
// caller never waits: the Qt thread may itself be waiting for the UI thread (a first surface still to be delivered),
// and the hide then simply runs later. The mark is dropped when the window is deleted.
void nativeHideWindow(JNIEnv* /*env*/, jclass /*clazz*/, jlong window_ref) {
  auto* window = reinterpret_cast<QWindow*>(window_ref);  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  if (window == nullptr) {
    return;
  }
  {
    const std::scoped_lock lock(goingAwayMutex());
    goingAway().insert(window);
  }
  // Connected here, while the caller's view still holds the window, so the mark goes with the window whenever it is
  // deleted, even before the posted hide runs: an address reused by a later window must not stay marked.
  QObject::connect(window, &QObject::destroyed, [window] { forget(window); });
  const QPointer<QWindow> guarded(window);
  shell_bridge::runOnQtThread([guarded] {
    if (!guarded.isNull()) {
      guarded->hide();
    }
  });
}

}  // namespace

bool windowGoingAway(const void* window) {
  const std::scoped_lock lock(goingAwayMutex());
  return goingAway().count(window) != 0;
}

bool registerShellBridgeNatives() {
  const std::array<JNINativeMethod, 3> methods{{
      {"write", "(Ljava/lang/String;Ljava/lang/Object;)V",
       reinterpret_cast<void*>(&nativeWrite)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"read", "(Ljava/lang/String;Lorg/openvideotools/studio/ShellValueReader;)V",
       reinterpret_cast<void*>(&nativeRead)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"hideWindow", "(J)V",
       reinterpret_cast<void*>(&nativeHideWindow)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  }};
  QJniEnvironment env;
  const bool ok = env.registerNativeMethods("org/openvideotools/studio/ShellBridgeNative", methods.data(),
                                            static_cast<int>(methods.size()));
  if (!ok) {
    qWarning("OVT: ShellBridgeNative natives not registered");
  }
  return ok;
}

}  // namespace ovt::app

#endif  // defined(__ANDROID__)
