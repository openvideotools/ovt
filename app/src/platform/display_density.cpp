// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "platform/display_density.h"

#include <algorithm>

// Qt's private API (QHighDpi), tied to Qt's private ABI: on Android it is covered by the Qt pin below.
#include <private/qhighdpiscaling_p.h>
#include <qpa/qplatformwindow.h>
#include <qpa/qwindowsysteminterface.h>
#include <QByteArray>
#include <QCoreApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLoggingCategory>
#include <QObject>
#include <QPlatformSurfaceEvent>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QScreen>
#include <QString>
#include <QTimer>
#include <QVariant>
#include <QWindow>
#include <QtGlobal>

#include "platform/shell_bridge.h"

#include "platform/qt_android_pin.h"

#if defined(__ANDROID__) && !OVT_QT_ANDROID_VERIFIED
#error \
    "Qt is no longer 6.8.x: re-verify the private QHighDpi use (setGeometryFromPixels) and the late-density re-sync (#1272, WI-A.451) against the new Qt, then widen OVT_QT_ANDROID_VERIFIED in platform/qt_android_pin.h and the note in third_party/VERSIONS.md"
#endif

namespace ovt::app {

namespace {

// Each key event a window gets, with the focus (#1366): on in builds without NDEBUG (the debuggable APK).
#if defined(NDEBUG)
Q_LOGGING_CATEGORY(lcKeys, "ovt.keys", QtWarningMsg)
#else
Q_LOGGING_CATEGORY(lcKeys, "ovt.keys", QtInfoMsg)
#endif

// Re-reports a window's native geometry. QWindow::geometry() is derived from the native geometry and the current
// ratio on every call, so the window "has" its new size in dp at once, but QWindow only sends a QResizeEvent from a
// geometry report (QGuiApplicationPrivate::processGeometryChange compares it with the last reported size), and a
// QQuickWindow sizes its content item, and with it Overlay.overlay, only from that event. The report is converted to
// dp when it is sent, so it must be sent once the window has its new ratio.
void reportGeometry(QWindow* window) {
  if (window->handle() != nullptr) {
    QWindowSystemInterface::handleGeometryChange(window, window->handle()->geometry());
  }
}

// The window Qt 6.8's QtQuickView embeds (QAndroidQuickView) is a child of the Android view's foreign window and
// fills it: QtAndroidWindowEmbedding::resizeWindow sizes both alike. Its first size, though, comes from
// QtAndroidQuickViewEmbedding::createQuickView (qtdeclarative), which, like QtView, takes the view's size in pixels as
// dp (view->setWidth/setHeight). Its natives cannot be replaced without Qt's private QAndroidQuickView, so the
// watcher answers the child's resize instead: an embedded child at another size than its parent is put back to the
// parent's size. On a relaunch after Back (same process) the Fold's view was 2208 dp in a parent of 841 (#1272).
// That repair alone came after the QML root had been laid out at the pixel size (2560 dp on a 2560 px tablet at
// ratio 2), and on one emulator run not before the test ended: createQuickView sets the pixel size, then calls
// winId() and only then setSource(), which lays the root out at the window's size. So the watcher also fits the child
// synchronously when its platform window is created (QPlatformSurfaceEvent::SurfaceCreated, sent from inside
// winId()), between the wrong size and the first layout. This relies on Qt 6.8.3's createQuickView calling winId()
// after setWidth/setHeight and before setSource: re-check that order on the Qt 6.10 move (#1185/#1390).
bool isEmbeddedChild(const QWindow* window) {
  const QWindow* parent = window->parent();
  return parent != nullptr && parent->type() == Qt::ForeignWindow;
}

class RatioWatcher final : public QObject {
 public:
  using QObject::QObject;

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (!watched->isWindowType()) {
      return false;
    }
    auto* window = static_cast<QWindow*>(watched);  // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
    if (event->type() == QEvent::KeyPress && lcKeys().isInfoEnabled()) {
      const auto* key = static_cast<QKeyEvent*>(event);  // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
      const QObject* focus = window->focusObject();
      // Never the text, and the code only where it types nothing (keyCodeIsLoggable; Reviewer D).
      const QByteArray what = keyCodeIsLoggable(key->key(), key->text())
                                  ? QByteArray("key 0x") + QByteArray::number(key->key(), 16) + " modifiers 0x" +
                                        QByteArray::number(key->modifiers().toInt(), 16)
                                  : QByteArray("printable key");
      qCInfo(lcKeys, "OVT: Qt %s to %s, focus window %s, focus object %s", what.constData(),
             window->metaObject()->className(),
             QGuiApplication::focusWindow() != nullptr ? QGuiApplication::focusWindow()->metaObject()->className()
                                                       : "none",
             focus != nullptr ? focus->metaObject()->className() : "none");
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    // QWindowPrivate::updateDevicePixelRatio sends QEvent::DevicePixelRatioChange to each window whose ratio changed,
    // after the new high-DPI factors are in place. On the Pixel Fold that is the only sign: QScreen's
    // logicalDotsPerInchChanged is not emitted there, because the screen already reported the new DPI and only the
    // factors were stale.
    if (event->type() == QEvent::DevicePixelRatioChange) {
      reportGeometry(window);
    }
#endif
    if (event->type() == QEvent::DeferredDelete) {
      releaseKeyFocus(window);
    }
    if (event->type() == QEvent::PlatformSurface && isEmbeddedChild(window)) {
      const auto* surface =
          static_cast<QPlatformSurfaceEvent*>(event);  // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
      if (surface->surfaceEventType() == QPlatformSurfaceEvent::SurfaceCreated) {
        fitToParent(window);  // synchronous: before createQuickView's setSource lays the root out
      }
    }
    if ((event->type() == QEvent::Resize || event->type() == QEvent::Show) && isEmbeddedChild(window)) {
      // Queued: not from inside the window's own resize.
      const QPointer<QWindow> guarded(window);
      shell_bridge::runOnQtThread([guarded] {
        if (guarded != nullptr) {
          fitToParent(guarded.data());
          takeKeyFocus(guarded.data());
        }
      });
    }
    return false;
  }
};

// A child window the application became Active under, without it ever being exposed (reexposeChildWindow).
void reexposeChildWindows() {
  if (QGuiApplication::applicationState() != Qt::ApplicationActive) {
    return;  // paused again meanwhile: the next change to Active asks again
  }
  const QList<QWindow*> windows = QGuiApplication::allWindows();
  for (QWindow* window : windows) {
    reexposeChildWindow(window);
  }
}

}  // namespace

bool childNeedsReexposure(bool is_child, bool visible, bool exposed, int app_state, bool already_done) {
  return is_child && visible && !exposed && app_state == Qt::ApplicationActive && !already_done;
}

bool reexposeChildWindow(QWindow* window) {
  constexpr const char* kDone = "ovtReexposed";
  if (window == nullptr ||
      !childNeedsReexposure(window->parent() != nullptr, window->isVisible(), window->isExposed(),
                            static_cast<int>(QGuiApplication::applicationState()), window->property(kDone).toBool())) {
    return false;
  }
  window->setProperty(kDone, true);
  // Debug builds on Android set this from MainActivity's ovt_no_expose_fix intent extra, for the emulator check: it
  // logs that the bug's condition occurred, and repairs nothing.
  if (qEnvironmentVariableIsSet("OVT_NO_EXPOSE_FIX")) {
    qInfo("OVT: a child window was never exposed; repair off, so it stays that way (would have been hidden and shown)");
    return false;
  }
  qInfo("OVT: a child window was shown while Qt was suspended and was never exposed; hiding and showing it once");
  window->hide();
  window->show();
  return true;
}

bool keyCodeIsLoggable(int key, const QString& text) {
  // A dead key types the accent of the next character, as a printable key does (Android's getUnicodeChar says so too).
  if (key >= Qt::Key_Dead_Grave && key <= Qt::Key_Dead_Longsolidusoverlay) {
    return false;
  }
  if (key >= Qt::Key_Escape) {
    return true;
  }
  return std::ranges::none_of(text, [](QChar c) { return c.isPrint(); });
}

void setFocusWindow(QWindow* window, bool synchronous) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
  if (synchronous) {
    QWindowSystemInterface::handleFocusWindowChanged<QWindowSystemInterface::SynchronousDelivery>(
        window, Qt::ActiveWindowFocusReason);
  } else {
    QWindowSystemInterface::handleFocusWindowChanged(window, Qt::ActiveWindowFocusReason);
  }
#else
  if (synchronous) {
    QWindowSystemInterface::handleWindowActivated<QWindowSystemInterface::SynchronousDelivery>(
        window, Qt::ActiveWindowFocusReason);
  } else {
    QWindowSystemInterface::handleWindowActivated(window, Qt::ActiveWindowFocusReason);
  }
#endif
}

bool releaseKeyFocus(QWindow* window) {
  const QWindow* focus = QGuiApplication::focusWindow();
  if (window == nullptr || focus == nullptr || (focus != window && !window->isAncestorOf(focus))) {
    return false;
  }
  qInfo("OVT: a window that is being deleted gives up the key focus");
  setFocusWindow(nullptr, true);
  return true;
}

void watchDevicePixelRatio() {
  static bool installed = false;
  if (installed || QCoreApplication::instance() == nullptr) {
    return;
  }
  installed = true;
  // For the life of the application: an application-wide filter sees the event of every window, also of a window
  // that exists only later and of a ratio that changes again (a fold, a display-size setting).
  auto* watcher = new RatioWatcher(QCoreApplication::instance());  // NOLINT(cppcoreguidelines-owning-memory)
  QCoreApplication::instance()->installEventFilter(watcher);
  // Queued, so that Qt's own handling of the new state (the screen's re-exposure of its top-level windows, the event
  // dispatcher restart) has run first.
  QObject::connect(qGuiApp, &QGuiApplication::applicationStateChanged, watcher, [](Qt::ApplicationState state) {
    if (state == Qt::ApplicationActive) {
      QTimer::singleShot(0, qGuiApp, [] { reexposeChildWindows(); });
    }
  });
#if QT_VERSION < QT_VERSION_CHECK(6, 6, 0)
  // Qt before 6.6 has no DevicePixelRatioChange event: the screens' signal, emitted after the factors are updated and
  // before the windows' ratios, will do (the geometry is converted with the screen's new factor).
  for (QScreen* screen : QGuiApplication::screens()) {
    QObject::connect(screen, &QScreen::logicalDotsPerInchChanged, screen, [screen] {
      for (QWindow* window : QGuiApplication::allWindows()) {
        if (window->screen() == screen) {
          reportGeometry(window);
        }
      }
    });
  }
#endif
}

void applyLogicalDpi(QScreen* screen, qreal dpi_x, qreal dpi_y) {
  if (screen == nullptr) {
    return;
  }
  watchDevicePixelRatio();
  QWindowSystemInterface::handleScreenLogicalDotsPerInchChange(screen, dpi_x, dpi_y);
}

bool fitToParent(QWindow* window) {
  const QWindow* parent = window != nullptr ? window->parent() : nullptr;
  if (parent == nullptr || window->size() == parent->size()) {
    return false;
  }
  qInfo("OVT: embedded window %dx%d dp in a parent of %dx%d dp at ratio %.3f; fitting it", window->width(),
        window->height(), parent->width(), parent->height(), window->devicePixelRatio());
  window->setGeometry(QRect(QPoint(0, 0), parent->size()));
  return true;
}

bool takeKeyFocus(QWindow* window) {
  if (window == nullptr || !window->isVisible()) {
    return false;
  }
  const QWindow* focus = QGuiApplication::focusWindow();
  if (focus == window || (focus != nullptr && focus->isVisible() && focus->type() != Qt::ForeignWindow)) {
    return false;
  }
  qInfo("OVT: embedded window takes the key focus (it was %s)", focus == nullptr ? "nobody's" : "a hidden window's");
  setFocusWindow(window);
  return true;
}

void setGeometryFromPixels(QWindow* window, const QRect& pixels) {
  if (window != nullptr) {
    window->setGeometry(QHighDpi::fromNativePixels(pixels, window));
  }
}

}  // namespace ovt::app
