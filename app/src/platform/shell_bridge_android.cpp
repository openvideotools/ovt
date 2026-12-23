// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// MainActivity's access to the QML root's properties, on the Qt thread (Android only).
//
// Qt 6.8's QtQuickView.getProperty() and setProperty() read and write the root object directly on the calling
// thread, which is the Android UI thread (qandroidquickviewembedding.cpp: metaProperty.read(rootObject) with no
// hop to the Qt thread; Qt 6.10 moved them behind a BlockingQueuedConnection). The Qt thread is evaluating the same
// QML at the same time, so the UI thread raced it. The emulator smoke test caught one such race: a SIGSEGV (fault
// address 0x28) in libQt6Quick under QtQuickView.getProperty("productName") from MainActivity.exposeShellTitle, while
// the picture self-check (WI-A.403) was working on the Qt thread at the moment the root turned READY.
//
// ShellBridge.kt declares these natives. Every write is queued to the Qt thread, in call order. A read is also done
// there. readString() hands its answer to a Java callback, which then posts to the UI thread itself. readNumber()
// blocks and is meant for test hooks only. Each call finds the root afresh (the QQuickView whose source is
// AndroidShell.qml). A call made after the view has gone, for example after onDestroy, finds nothing and does nothing.

// Built into Android builds only (app/CMakeLists.txt). The guard keeps the host-side clang-tidy job, which sees every
// changed file under app/ but has no Android Qt headers, from parsing it.
#if defined(__ANDROID__)

#include "platform/shell_bridge_android.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QJniEnvironment>
#include <QJniObject>
#include <QMetaObject>
#include <QObject>
#include <QQuickItem>
#include <QQuickView>
#include <QString>
#include <QThread>
#include <QVariant>
#include <QWindow>
#include <QtGlobal>

#include <jni.h>

#include <array>
#include <chrono>
#include <future>
#include <limits>
#include <memory>
#include <utility>

namespace ovt::app {
namespace {

constexpr const char* kBridgeClass = "org/openvideotools/studio/ShellBridge";
const QString kShellQml = QStringLiteral("AndroidShell.qml");
constexpr double kNone = std::numeric_limits<double>::quiet_NaN();  // readNumber(): no answer

// The loaded root of MainActivity's QtQuickView, or nullptr. Qt thread only.
QQuickItem* shell_root() {
  // allWindows(): QtQuickView parents its QQuickView to the Activity's Qt window, so it is no top-level window.
  const auto windows = QGuiApplication::allWindows();
  for (QWindow* window : windows) {
    auto* view = qobject_cast<QQuickView*>(window);
    if (view != nullptr && view->source().path().endsWith(kShellQml)) {
      return view->rootObject();
    }
  }
  return nullptr;
}

QString to_qstring(JNIEnv* env, jstring value) {
  if (value == nullptr) {
    return {};
  }
  const char* utf = env->GetStringUTFChars(value, nullptr);
  QString text = QString::fromUtf8(utf);
  env->ReleaseStringUTFChars(value, utf);
  return text;
}

// Queues a write of `value` to the root property `name` on the Qt thread.
void queue_write(QString name, QVariant value) {
  QMetaObject::invokeMethod(
      qApp,
      [name = std::move(name), value = std::move(value)] {
        QQuickItem* root = shell_root();
        if (root == nullptr) {
          qWarning("OVT: shell property %s not set: no QML root", qPrintable(name));
          return;
        }
        if (!root->setProperty(name.toUtf8().constData(), value)) {
          qWarning("OVT: the QML root has no writable property %s", qPrintable(name));
        }
      },
      Qt::QueuedConnection);
}

void set_double(JNIEnv* env, jclass /*clazz*/, jstring name, jdouble value) {
  queue_write(to_qstring(env, name), QVariant(static_cast<double>(value)));
}

void set_int(JNIEnv* env, jclass /*clazz*/, jstring name, jint value) {
  queue_write(to_qstring(env, name), QVariant(static_cast<int>(value)));
}

void set_string(JNIEnv* env, jclass /*clazz*/, jstring name, jstring value) {
  queue_write(to_qstring(env, name), QVariant(to_qstring(env, value)));
}

// Reads the root property `name` on the Qt thread and calls callback.onString(String?) there (null when the root or
// the property is missing).
void read_string(JNIEnv* env, jclass /*clazz*/, jstring name, jobject callback) {
  QJniObject target(callback);  // a global reference, valid on the Qt thread
  QMetaObject::invokeMethod(
      qApp,
      [name = to_qstring(env, name), target = std::move(target)] {
        QQuickItem* root = shell_root();
        const QVariant value = root != nullptr ? root->property(name.toUtf8().constData()) : QVariant();
        if (value.isValid()) {
          target.callMethod<void>("onString", QJniObject::fromString(value.toString()).object<jstring>());
        } else {
          target.callMethod<void>("onString", static_cast<jstring>(nullptr));
        }
      },
      Qt::QueuedConnection);
}

// Test hooks only: reads the numeric root property `name` on the Qt thread and waits up to timeout_ms for it. NaN
// when the root or the property is missing, or the Qt thread did not answer in time.
jdouble read_number(JNIEnv* env, jclass /*clazz*/, jstring name, jint timeout_ms) {
  auto answer = std::make_shared<std::promise<double>>();
  std::future<double> result = answer->get_future();
  auto read = [name = to_qstring(env, name), answer] {
    QQuickItem* root = shell_root();
    bool ok = false;
    const double value = root != nullptr ? root->property(name.toUtf8().constData()).toDouble(&ok) : 0.0;
    answer->set_value(ok ? value : kNone);
  };
  if (QThread::currentThread() == qApp->thread()) {
    read();
  } else {
    QMetaObject::invokeMethod(qApp, std::move(read), Qt::QueuedConnection);
  }
  if (result.wait_for(std::chrono::milliseconds(timeout_ms)) != std::future_status::ready) {
    return kNone;
  }
  return result.get();
}

}  // namespace

bool register_shell_bridge() {
  // Kotlin name, JNI signature, function (ShellBridge.kt).
  const std::array<JNINativeMethod, 5> methods{{
      {"setDouble", "(Ljava/lang/String;D)V", reinterpret_cast<void*>(&set_double)},
      {"setInt", "(Ljava/lang/String;I)V", reinterpret_cast<void*>(&set_int)},
      {"setString", "(Ljava/lang/String;Ljava/lang/String;)V", reinterpret_cast<void*>(&set_string)},
      {"readString", "(Ljava/lang/String;Lorg/openvideotools/studio/ShellBridge$StringCallback;)V",
       reinterpret_cast<void*>(&read_string)},
      {"readNumber", "(Ljava/lang/String;I)D", reinterpret_cast<void*>(&read_number)},
  }};
  QJniEnvironment env;
  if (!env.registerNativeMethods(kBridgeClass, methods.data(), static_cast<int>(methods.size()))) {
    qWarning("OVT-FATAL: could not register the natives of %s", kBridgeClass);
    return false;
  }
  return true;
}

}  // namespace ovt::app

#endif  // defined(__ANDROID__)
