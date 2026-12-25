// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// #1272 (WI-A.451): Qt 6.8.3's QtView (the base of QtQuickView) reports the Android view's position and size in
// device pixels, and QtAndroidWindowEmbedding (qtbase src/plugins/platforms/android/androidwindowembedding.cpp) passes
// them to QWindow::setGeometry, which takes device-independent pixels. While the ratio is 1 the two agree: at a cold
// start the density arrives later and display_density.cpp converts the window. Once the process has the density
// (a relaunch after Back, which keeps the process; every rotation) the window became 2208 x 1840 "dp" on the Pixel
// Fold, 2.625 times too large, with the shell's menus and Welcome page off screen. These replacements do what Qt's do,
// converting the pixels with the window's ratio first (setGeometryFromPixels). Same JNI signatures; JNI keeps the last
// registration, and main() registers after the platform plugin. Drop them once Qt converts there itself.

// Built into Android builds only (app/CMakeLists.txt); the guard keeps the host-side clang-tidy job from parsing it.
#if defined(__ANDROID__)

#include "platform/qt_view_android.h"

#include <jni.h>
#include <QEvent>
#include <QExposeEvent>
#include <QGuiApplication>
#include <QJniEnvironment>
#include <QJniObject>
#include <QObject>
#include <QQuickWindow>
#include <QRect>
#include <QWindow>
#include <QtGlobal>

#include <array>

#include "platform/display_density.h"
#include "platform/qt_android_pin.h"
#include "platform/shell_bridge.h"

#if !OVT_QT_ANDROID_VERIFIED
#error \
    "Qt is no longer 6.8.x: re-verify #1272 before moving Qt. Compare createRootWindow and resizeWindow in qtbase src/plugins/platforms/android/androidwindowembedding.cpp with the replacements here (does Qt convert pixels to dp itself now, which would convert twice, or do more work that these drop?), then widen OVT_QT_ANDROID_VERIFIED in platform/qt_android_pin.h and the note in third_party/VERSIONS.md"
#endif

namespace ovt::app {

namespace {

void logGeometry(const char* what, const QWindow* window, const QRect& pixels) {
  qInfo("OVT: QtView %s %dx%d px at ratio %.3f -> %dx%d dp", what, pixels.width(), pixels.height(),
        window->devicePixelRatio(), window->width(), window->height());
}

// Issue #1561 diagnostics: log the first Show, Hide and Expose events of Qt's windows and every application state
// change, to see whether the embedded window is exposed after a screen off and on.
class WindowEventLogger final : public QObject {
 public:
  bool eventFilter(QObject* watched, QEvent* event) override {
    const auto* window = qobject_cast<QWindow*>(watched);
    if (window == nullptr || count_ >= 60) {
      return false;
    }
    switch (event->type()) {
      case QEvent::Show:
      case QEvent::Hide:
      case QEvent::Expose:
        ++count_;
        qInfo("OVT: QtWindow event %d window %p visible=%d exposed=%d size=%dx%d", static_cast<int>(event->type()),
              static_cast<const void*>(window), window->isVisible() ? 1 : 0, window->isExposed() ? 1 : 0,
              window->width(), window->height());
        break;
      default:
        break;
    }
    return false;
  }

 private:
  int count_ = 0;
};

void installWindowEventLogger() {
  static WindowEventLogger* logger = nullptr;
  if (logger != nullptr || qGuiApp == nullptr) {
    return;
  }
  logger = new WindowEventLogger();
  qGuiApp->installEventFilter(logger);
  QObject::connect(qGuiApp, &QGuiApplication::applicationStateChanged, qGuiApp, [](Qt::ApplicationState state) {
    qInfo("OVT: QtApp applicationState=%d", static_cast<int>(state));
  });
}

void nativeCreateRootWindow(JNIEnv* /*env*/, jclass /*clazz*/, jobject root_view, jint x, jint y, jint width,
                            jint height) {
  const QJniObject view(root_view);
  const QRect pixels(x, y, width, height);
  // Issue #1561: one line when the call arrives and one when the Qt thread runs it, to see a root window that is
  // asked for but never made (a relaunch with two MainActivities in one process).
  qInfo("OVT: QtView createRootWindow called for view %p, %dx%d px", static_cast<const void*>(root_view), width,
        height);
  shell_bridge::runOnQtThread([view, pixels] {
    installWindowEventLogger();
    qInfo("OVT: QtView createRootWindow runs on the Qt thread");
    QWindow* parent = QWindow::fromWinId(reinterpret_cast<WId>(  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        view.object()));
    if (parent == nullptr) {
      qWarning("OVT: QtView createRootWindow: no QWindow for the view, no root window");
      return;
    }
    setGeometryFromPixels(parent, pixels);
    logGeometry("root window", parent, pixels);
    view.callMethod<void>("createWindow", "(J)V",
                          reinterpret_cast<jlong>(parent));  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  });
}

// Issue #1583 diagnostics, not for merge: step 1 asks every QQuickWindow to render again, step 2 hides and shows them.
void nativeRetry(JNIEnv* /*env*/, jclass /*clazz*/, jint step) {
  shell_bridge::runOnQtThread([step] {
    const QList<QWindow*> windows = QGuiApplication::allWindows();
    for (QWindow* window : windows) {
      auto* quick = qobject_cast<QQuickWindow*>(window);
      if (quick == nullptr) {
        continue;
      }
      qInfo("OVT: QtRetry step %d on QQuickWindow %p visible=%d exposed=%d", static_cast<int>(step),
            static_cast<const void*>(quick), quick->isVisible() ? 1 : 0, quick->isExposed() ? 1 : 0);
      if (step == 1) {
        quick->update();
        quick->requestUpdate();
      } else {
        quick->hide();
        quick->show();
      }
    }
  });
}

void nativeResizeWindow(JNIEnv* /*env*/, jclass /*clazz*/, jlong window_ref, jint x, jint y, jint width, jint height) {
  const QRect pixels(x, y, width, height);
  shell_bridge::runOnQtThread([window_ref, pixels] {
    auto* window = reinterpret_cast<QWindow*>(window_ref);  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    if (window == nullptr) {
      return;
    }
    if (QWindow* parent = window->parent(); parent != nullptr) {
      setGeometryFromPixels(parent, pixels);
    }
    setGeometryFromPixels(window, QRect(0, 0, pixels.width(), pixels.height()));
    logGeometry("resize", window, pixels);
  });
}

}  // namespace

bool registerQtViewNatives() {
  watchDevicePixelRatio();  // also fits the window QtQuickView embeds to the view (#1272), from the first one on
  const std::array<JNINativeMethod, 2> methods{{
      {"createRootWindow", "(Landroid/view/View;IIII)V",
       reinterpret_cast<void*>(&nativeCreateRootWindow)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"resizeWindow", "(JIIII)V",
       reinterpret_cast<void*>(&nativeResizeWindow)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  }};
  QJniEnvironment env;
  const std::array<JNINativeMethod, 1> retry_methods{{
      {"retry", "(I)V", reinterpret_cast<void*>(&nativeRetry)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  }};
  env.registerNativeMethods("org/qtproject/qt/android/OvtQtRetry", retry_methods.data(),
                            static_cast<int>(retry_methods.size()));
  const bool ok =
      env.registerNativeMethods("org/qtproject/qt/android/QtView", methods.data(), static_cast<int>(methods.size()));
  if (!ok) {
    workaroundNotInstalled(
        "OVT: QtView natives not replaced; the window geometry stays in pixels after a relaunch "
        "(#1272)");
  }
  return ok;
}

}  // namespace ovt::app

#endif  // defined(__ANDROID__)
