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
//
// Issue #1687: Qt 6.8.3's QtView hands the window to its natives as a raw pointer, and its setWindowVisible and
// resizeWindow act on it later, on the Qt thread. QtView.addQtWindow (Qt thread, from createQuickView) stores the
// pointers and posts a UI runnable that calls setWindowVisible(true). An Activity destroyed in between detaches its
// QtView first: destroyWindow() deleteLater()s the parent window, which deletes the embedded window with it, and the
// runnable's show then reaches a deleted window (SIGSEGV on the Qt thread, seen in SessionTest). So deleteWindow,
// setWindowVisible and resizeWindow are replaced too. The embedded windows are registered with their parent when
// their platform window is created (before addQtWindow); deleteWindow marks the parent doomed, on the UI thread,
// before it queues the delete, and a call for a window of a doomed parent, or for one deleted since, is passed over.
// The decision is made on the UI thread in the order of the calls, so a new window at a reused address cannot be
// taken for the old one while the old one is still queued for deletion.

// Built into Android builds only (app/CMakeLists.txt); the guard keeps the host-side clang-tidy job from parsing it.
#if defined(__ANDROID__)

#include "platform/qt_view_android.h"

#include <jni.h>
#include <QCoreApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QJniEnvironment>
#include <QJniObject>
#include <QPlatformSurfaceEvent>
#include <QRect>
#include <QWindow>
#include <QtGlobal>

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>

#include "platform/display_density.h"
#include "platform/pointer_log.h"
#include "platform/qt_android_pin.h"
#include "platform/shell_bridge.h"

#if !OVT_QT_ANDROID_VERIFIED
#error \
    "Qt is no longer 6.8.x: re-verify #1272 before moving Qt. Compare createRootWindow, deleteWindow, setWindowVisible and resizeWindow in qtbase src/plugins/platforms/android/androidwindowembedding.cpp with the replacements here (does Qt convert pixels to dp itself now, which would convert twice, or do more work that these drop?), then widen OVT_QT_ANDROID_VERIFIED in platform/qt_android_pin.h and the note in third_party/VERSIONS.md"
#endif

namespace ovt::app {

namespace {

void logGeometry(const char* what, const QWindow* window, const QRect& pixels) {
  qInfo("OVT: QtView %s %dx%d px at ratio %.3f -> %dx%d dp", what, pixels.width(), pixels.height(),
        window->devicePixelRatio(), window->width(), window->height());
}

enum class HoldAt : int { kBeforeAddQtWindow = 1, kBeforeChild = 2 };
void holdIfArmed(const QWindow* window, HoldAt at);  // the #1687 test seam, below

void nativeCreateRootWindow(JNIEnv* /*env*/, jclass /*clazz*/, jobject root_view, jint x, jint y, jint width,
                            jint height) {
  const QJniObject view(root_view);
  const QRect pixels(x, y, width, height);
  shell_bridge::runOnQtThread([view, pixels] {
    QWindow* parent = QWindow::fromWinId(reinterpret_cast<WId>(  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        view.object()));
    if (parent == nullptr) {
      return;
    }
    setGeometryFromPixels(parent, pixels);
    logGeometry("root window", parent, pixels);
    holdIfArmed(parent, HoldAt::kBeforeChild);
    view.callMethod<void>("createWindow", "(J)V",
                          reinterpret_cast<jlong>(parent));  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  });
}

// The embedded windows QtView knows, by address, with their parent; the parents deleteWindow has doomed. Any thread.
struct EmbeddedWindows {
  std::mutex mutex;
  std::map<const void*, const void*> parentOf;  // embedded window -> its parent (QtView's root window)
  std::set<const void*> doomed;                  // parents queued for deletion by deleteWindow
};

EmbeddedWindows& embedded() {
  static EmbeddedWindows windows;
  return windows;
}

enum class Known : std::uint8_t { kLive, kDoomed, kUnknown };

Known known(const void* window) {
  EmbeddedWindows& windows = embedded();
  const std::scoped_lock lock(windows.mutex);
  const auto it = windows.parentOf.find(window);
  if (it == windows.parentOf.end()) {
    return Known::kUnknown;
  }
  return windows.doomed.count(it->second) != 0 ? Known::kDoomed : Known::kLive;
}

// Issue #1687 test seam (QtViewWindowRaceTest): holds the Qt thread at one point of the next QtView's window creation
// until it is let go (or a 5 s cap). kBeforeAddQtWindow: when the embedded window's platform window is created, just
// before createQuickView calls QtView.addQtWindow; MainActivity's onDestroy lets it go, and so replays the destroy that
// overtakes addQtWindow's runnable. kBeforeChild: in createRootWindow, before the embedded window exists; the test
// lets it go once the Activity is destroyed.
enum class SeamState : int { kIdle = 0, kArmed = 1, kHeld = 2, kReleased = 3, kCapReleased = 4, kHeldBeforeChild = 5 };
constexpr auto kSeamCap = std::chrono::seconds(5);

struct Seam {
  std::mutex mutex;
  std::condition_variable changed;
  SeamState state = SeamState::kIdle;
  HoldAt at = HoldAt::kBeforeAddQtWindow;
};

Seam& seam() {
  static Seam instance;
  return instance;
}

void holdIfArmed(const QWindow* window, HoldAt at) {
  Seam& s = seam();
  std::unique_lock lock(s.mutex);
  if (s.state != SeamState::kArmed || s.at != at) {
    return;
  }
  const bool before_child = at == HoldAt::kBeforeChild;
  s.state = before_child ? SeamState::kHeldBeforeChild : SeamState::kHeld;
  s.changed.notify_all();
  qWarning("OVT: test seam: Qt thread held at %p, %s (#1687)", static_cast<const void*>(window),
           before_child ? "the root window, before the embedded window exists"
                        : "the embedded window's platform window, before addQtWindow");
  const bool released = s.changed.wait_for(lock, kSeamCap, [&s] { return s.state == SeamState::kReleased; });
  if (!released) {
    s.state = SeamState::kCapReleased;
  }
  qWarning("OVT: test seam: Qt thread released %s (#1687)", released ? "by the test" : "by the 5 s cap");
}

// Registers each embedded window when its platform window is created (inside createQuickView's winId(), before
// addQtWindow), and forgets it when it is deleted.
class EmbeddedTracker final : public QObject {
 public:
  using QObject::QObject;

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() != QEvent::PlatformSurface || !watched->isWindowType()) {
      return false;
    }
    auto* window = static_cast<QWindow*>(watched);  // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
    const auto* surface =
        static_cast<QPlatformSurfaceEvent*>(event);  // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
    QWindow* parent = window->parent();
    if (surface->surfaceEventType() != QPlatformSurfaceEvent::SurfaceCreated || parent == nullptr ||
        parent->type() != Qt::ForeignWindow) {
      return false;
    }
    bool added = false;
    {
      EmbeddedWindows& windows = embedded();
      const std::scoped_lock lock(windows.mutex);
      added = windows.parentOf.emplace(window, parent).second;
    }
    if (added) {
      const void* key = window;
      QObject::connect(window, &QObject::destroyed, [key] {
        EmbeddedWindows& windows = embedded();
        const std::scoped_lock lock(windows.mutex);
        windows.parentOf.erase(key);
      });
    }
    holdIfArmed(window, HoldAt::kBeforeAddQtWindow);
    return false;
  }
};

// UI thread (QtView.destroyWindow): what Qt's does, after marking the parent doomed.
void nativeDeleteWindow(JNIEnv* /*env*/, jclass /*clazz*/, jlong window_ref) {
  auto* window = reinterpret_cast<QWindow*>(window_ref);  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  if (window == nullptr) {
    return;
  }
  {
    EmbeddedWindows& windows = embedded();
    const std::scoped_lock lock(windows.mutex);
    windows.doomed.insert(window);
  }
  // Each doomed mark goes with its window, whether or not an embedded window ever registered under it: an address
  // left doomed would pass over the next root window Qt creates there (connect is thread-safe; the window is not
  // deleted before the deleteLater below).
  const void* key = window;
  QObject::connect(window, &QObject::destroyed, [key] {
    EmbeddedWindows& windows = embedded();
    const std::scoped_lock lock(windows.mutex);
    windows.doomed.erase(key);
  });
  window->deleteLater();
}

// UI thread: whether a call for `window_ref` may go to the Qt thread. A window Qt embedded but this registry missed
// is still served, checked against the window list on the Qt thread.
bool mayUse(jlong window_ref, const char* what) {
  const auto* window = reinterpret_cast<const void*>(window_ref);  // NOLINT(performance-no-int-to-ptr)
  switch (known(window)) {
    case Known::kLive:
    case Known::kUnknown:
      return window != nullptr;
    case Known::kDoomed:
      qWarning("OVT: QtView %s for the window %p of a destroyed QtView; passed over (#1687)", what, window);
      return false;
  }
  return false;
}

// Qt thread: the window, if it is still one Qt has and not one of a doomed parent.
QWindow* stillLive(jlong window_ref) {
  auto* window = reinterpret_cast<QWindow*>(window_ref);  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  switch (known(window)) {
    case Known::kLive:
      return window;
    case Known::kUnknown:
      return QGuiApplication::allWindows().contains(window) ? window : nullptr;
    case Known::kDoomed:
      return nullptr;
  }
  return nullptr;
}

void nativeSetWindowVisible(JNIEnv* /*env*/, jclass /*clazz*/, jlong window_ref, jboolean visible) {
  if (!mayUse(window_ref, "setWindowVisible")) {
    return;
  }
  shell_bridge::runOnQtThread([window_ref, visible] {
    QWindow* window = stillLive(window_ref);
    if (window == nullptr) {
      qWarning("OVT: QtView setWindowVisible for a window deleted since; passed over (#1687)");
      return;
    }
    if (visible == JNI_TRUE) {
      window->showNormal();
      if (window->parent() != nullptr && !window->parent()->isVisible()) {
        window->parent()->showNormal();
      }
    } else {
      window->hide();
    }
  });
}

void nativeHoldNextWindowForTest(JNIEnv* /*env*/, jclass /*clazz*/, jint at) {
  const std::scoped_lock lock(seam().mutex);
  seam().at = at == static_cast<jint>(HoldAt::kBeforeChild) ? HoldAt::kBeforeChild : HoldAt::kBeforeAddQtWindow;
  seam().state = SeamState::kArmed;
}

jint nativeWindowSeamStateForTest(JNIEnv* /*env*/, jclass /*clazz*/) {
  const std::scoped_lock lock(seam().mutex);
  return static_cast<jint>(seam().state);
}

void nativeReleaseWindowForTest(JNIEnv* /*env*/, jclass /*clazz*/) {
  Seam& s = seam();
  const std::scoped_lock lock(s.mutex);
  if (s.state == SeamState::kHeld || s.state == SeamState::kHeldBeforeChild) {
    s.state = SeamState::kReleased;
    s.changed.notify_all();
  }
}

void nativeResizeWindow(JNIEnv* /*env*/, jclass /*clazz*/, jlong window_ref, jint x, jint y, jint width, jint height) {
  const QRect pixels(x, y, width, height);
  if (!mayUse(window_ref, "resizeWindow")) {
    return;
  }
  shell_bridge::runOnQtThread([window_ref, pixels] {
    QWindow* window = stillLive(window_ref);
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
  watchPointerInput();      // logs right-clicks and wheel events in debuggable builds (WI-0.054 AT2)
  // Before the first QtView window exists; the tracker lives as long as the application.
  QCoreApplication::instance()->installEventFilter(new EmbeddedTracker(QCoreApplication::instance()));
  const std::array<JNINativeMethod, 4> methods{{
      {"createRootWindow", "(Landroid/view/View;IIII)V",
       reinterpret_cast<void*>(&nativeCreateRootWindow)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"resizeWindow", "(JIIII)V",
       reinterpret_cast<void*>(&nativeResizeWindow)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"deleteWindow", "(J)V",
       reinterpret_cast<void*>(&nativeDeleteWindow)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"setWindowVisible", "(JZ)V",
       reinterpret_cast<void*>(&nativeSetWindowVisible)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  }};
  const std::array<JNINativeMethod, 3> seam_methods{{
      {"holdNextWindowForTest", "(I)V",
       reinterpret_cast<void*>(&nativeHoldNextWindowForTest)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"windowSeamStateForTest", "()I",
       reinterpret_cast<void*>(&nativeWindowSeamStateForTest)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"releaseWindowForTest", "()V",
       reinterpret_cast<void*>(&nativeReleaseWindowForTest)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  }};
  QJniEnvironment env;
  if (!env.registerNativeMethods("org/openvideotools/studio/QtViewNative", seam_methods.data(),
                                 static_cast<int>(seam_methods.size()))) {
    qWarning("OVT: QtViewNative natives not registered");
  }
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
