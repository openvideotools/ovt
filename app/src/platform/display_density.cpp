// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "platform/display_density.h"

#include <algorithm>
#include <ranges>

// Qt's private API (QHighDpi), tied to Qt's private ABI: on Android it is covered by the Qt pin below.
#include <private/qguiapplication_p.h>
#include <private/qhighdpiscaling_p.h>
#include <qpa/qplatformintegration.h>
#include <qpa/qplatformwindow.h>
#include <qpa/qwindowsysteminterface.h>
#include <QByteArray>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLoggingCategory>
#include <QObject>
#include <QPlatformSurfaceEvent>
#include <QPoint>
#include <QPointer>
#include <QQuickItem>
#include <QQuickView>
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

// #1782: the one focus loss the watcher repairs, Qt's own after a foreign window goes (watchDevicePixelRatio). Armed
// by the foreign window's DeferredDelete until the first change to a cleared focus or kFocusRepairMs, whichever comes
// first: a change to a window (a late focus of the new window, from Java) leaves it armed (Reviewer D, D2). The
// watcher's own focus changes (releaseKeyFocus, passKeyFocus) neither use nor end it.
constexpr int kFocusRepairMs = 1000;

struct FocusRepair {
  bool armed = false;
  QElapsedTimer since;
  int own_changes = 0;
};

FocusRepair& focusRepair() {
  static FocusRepair repair;
  return repair;
}

class OwnFocusChange {
 public:
  OwnFocusChange() { ++focusRepair().own_changes; }
  ~OwnFocusChange() { --focusRepair().own_changes; }
  OwnFocusChange(const OwnFocusChange&) = delete;
  OwnFocusChange& operator=(const OwnFocusChange&) = delete;
  OwnFocusChange(OwnFocusChange&&) = delete;
  OwnFocusChange& operator=(OwnFocusChange&&) = delete;
};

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
using GoingAwayCheck = bool (*)(const QWindow*);

GoingAwayCheck& goingAwayCheck() {
  static GoingAwayCheck check = nullptr;
  return check;
}

using ShellWindowCheck = bool (*)(const QWindow*);

ShellWindowCheck& shellWindowCheck() {
  static ShellWindowCheck check = nullptr;
  return check;
}

using OwnedCheck = bool (*)(const QWindow*);

OwnedCheck& ownedCheck() {
  static OwnedCheck check = nullptr;
  return check;
}

// The window, or one of its ancestors, is going away (setWindowGoingAwayCheck).
bool isGoingAway(const QWindow* window) {
  const GoingAwayCheck check = goingAwayCheck();
  for (const QWindow* w = window; check != nullptr && w != nullptr; w = w->parent()) {
    if (check(w)) {
      return true;
    }
  }
  return false;
}

bool isEmbeddedChild(const QWindow* window) {
  const QWindow* parent = window->parent();
  return parent != nullptr && parent->type() == Qt::ForeignWindow;
}

// One of the shell's own Activity windows: the QtQuickView window in an Android view's foreign window, the rule the
// watcher uses before takeKeyFocus (tests: setShellWindowCheck).
bool isShellWindow(const QWindow* window) {
  const ShellWindowCheck check = shellWindowCheck();
  return check != nullptr ? check(window) : isEmbeddedChild(window);
}

// #1869: a shell window that no live Activity owns (setWindowOwnedCheck), such as the window Qt made for an Activity
// that was already destroyed (#1742). Only a shell window itself is asked, never its foreign ancestor (Reviewer D, N1).
bool isOrphan(const QWindow* window) {
  const OwnedCheck check = ownedCheck();
  return check != nullptr && window != nullptr && isShellWindow(window) && !check(window);
}

// Logs a key press with the focus state (ovt.keys). Split out of eventFilter to keep its cognitive complexity under
// the clang-tidy limit.
void logKeyPress(const QWindow* window, const QEvent* event) {
  const auto* key = static_cast<const QKeyEvent*>(event);  // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
  const QObject* focus = window->focusObject();
  // Never the text, and the code only where it types nothing (keyCodeIsLoggable; Reviewer D).
  const QByteArray what = keyCodeIsLoggable(key->key(), key->text())
                              ? QByteArray("key 0x") + QByteArray::number(key->key(), 16) + " modifiers 0x" +
                                    QByteArray::number(key->modifiers().toInt(), 16)
                              : QByteArray("printable key");
  const QWindow* focus_window = QGuiApplication::focusWindow();
  // #1869: the window's own root and its hdrCapable (the Ctrl+H Shortcut is off while it is false). The addresses tell
  // one Activity's shell from another's, whose classes are all the same; "OVT: shell root %p" names the live one.
  const auto* view = qobject_cast<const QQuickView*>(window);
  const QQuickItem* root = view != nullptr ? view->rootObject() : nullptr;
  const QVariant capable = root != nullptr ? root->property("hdrCapable") : QVariant();
  // HdrView.hdrOutput as the Android shell reports it: with hdrCapable=false and hdrOutput=true a Ctrl+H is a press
  // after a NATIVE fallback, which is disabled by design (#1880), not a lost key.
  const QVariant output = root != nullptr ? root->property("hdrOutputForTest") : QVariant();
  const auto shown = [](const QVariant& value) {
    return value.isValid() ? (value.toBool() ? "true" : "false") : "n/a";
  };
  qCInfo(lcKeys, "OVT: Qt %s to %s %p, focus window %s %p, focus object %s, root %p hdrCapable=%s hdrOutput=%s",
         what.constData(), window->metaObject()->className(), static_cast<const void*>(window),
         focus_window != nullptr ? focus_window->metaObject()->className() : "none",
         static_cast<const void*>(focus_window), focus != nullptr ? focus->metaObject()->className() : "none",
         static_cast<const void*>(root), shown(capable), shown(output));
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
      logKeyPress(window, event);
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
      if (window->type() == Qt::ForeignWindow) {
        // QtView's deleteWindow: an Android view's foreign window goes, and Qt 6.8.3 then clears the focus (#1782).
        focusRepair().armed = true;
        focusRepair().since.start();
      }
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

bool refocusAfterForeignWindowGone(bool focus_cleared, bool in_time, int app_state) {
  return focus_cleared && in_time && app_state == Qt::ApplicationActive;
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
  const OwnFocusChange own;
  setFocusWindow(nullptr, true);
  passKeyFocus(window);  // now, not from the watcher's queued pass: `window` is still visible until it is deleted
  return true;
}

void setWindowGoingAwayCheck(bool (*going_away)(const QWindow* window)) {
  goingAwayCheck() = going_away;
}

void setShellWindowCheck(bool (*is_shell_window)(const QWindow* window)) {
  shellWindowCheck() = is_shell_window;
}

namespace {

// #1869, Reviewer D's S1: how often, and how far apart, passKeyFocus tries again while the only visible shell window
// has no live owner, which a new Activity's window may be for a moment. An orphan never gets one: the tries end.
constexpr int kOwnerRetries = 20;
constexpr int kOwnerRetryMs = 100;

int& ownerRetriesLeft() {
  static int left = 0;
  return left;
}

// Whether a visible shell window that is not going away has no live owner (the new window before its store, or an
// orphan).
bool unownedShellWindowShown() {
  const QList<QWindow*> windows = QGuiApplication::allWindows();
  return std::ranges::any_of(
      windows, [](const QWindow* w) { return isShellWindow(w) && w->isVisible() && !isGoingAway(w) && isOrphan(w); });
}

// Bumped by setWindowOwnedCheck: a chain started under another check ends at its next try (Reviewer D, A2).
int& ownerRetryGeneration() {
  static int generation = 0;
  return generation;
}

void retryPassUntilOwned() {
  if (ownerRetriesLeft() > 0 || QCoreApplication::instance() == nullptr) {
    return;  // a chain runs already; a failed try inside it must not extend it
  }
  ownerRetriesLeft() = kOwnerRetries;
  // A chain of single shots on the Qt thread, 2 s at most after a pass that found only unowned windows. A try runs
  // only while nobody has the focus and the application is in the foreground (Active, or Inactive: a desktop platform
  // makes an application with no focus window Inactive); in the background (Hidden, Suspended) the focus stays cleared.
  struct Retry {
    static void next(int generation) {
      QTimer::singleShot(kOwnerRetryMs, QCoreApplication::instance(), [generation] {
        if (generation != ownerRetryGeneration() || ownedCheck() == nullptr) {
          return;  // the check changed or went (tests): this chain is over
        }
        if (--ownerRetriesLeft() <= 0) {
          ownerRetriesLeft() = 0;
          if (QGuiApplication::focusWindow() == nullptr && unownedShellWindowShown()) {
            qInfo("OVT: no owned shell window within %d ms; the key focus stays with nobody (#1869)",
                  kOwnerRetries * kOwnerRetryMs);
          }
          return;
        }
        const Qt::ApplicationState state = QGuiApplication::applicationState();
        const bool foreground = state == Qt::ApplicationActive || state == Qt::ApplicationInactive;
        if (foreground && QGuiApplication::focusWindow() == nullptr && passKeyFocus(nullptr)) {
          ownerRetriesLeft() = 0;
          return;
        }
        next(generation);
      });
    }
  };
  Retry::next(ownerRetryGeneration());
}

}  // namespace

void setWindowOwnedCheck(bool (*is_owned)(const QWindow* window)) {
  ownedCheck() = is_owned;
  ++ownerRetryGeneration();  // a running chain ends at its next try
  ownerRetriesLeft() = 0;
}

bool passKeyFocus(const QWindow* leaving) {
  const QWindow* focus = QGuiApplication::focusWindow();
  const bool focus_leaves = focus == nullptr || !focus->isVisible() || isGoingAway(focus) || isOrphan(focus) ||
                            (leaving != nullptr && (focus == leaving || leaving->isAncestorOf(focus)));
  if (!focus_leaves) {
    return false;
  }
  // The newest shell window: MainActivity is singleTask, so besides a going-away one there is only one Activity
  // window at a time, and it is the one Android focuses.
  const QList<QWindow*> windows = QGuiApplication::allWindows();  // in the order they were created
  const auto is_heir = [&](const QWindow* w) {
    return w != focus && isShellWindow(w) && w->isVisible() && !isGoingAway(w) && !isOrphan(w) &&
           (leaving == nullptr || (w != leaving && !leaving->isAncestorOf(w)));
  };
  const auto heirs = std::views::reverse(windows);
  const auto it = std::ranges::find_if(heirs, is_heir);
  if (it == heirs.end()) {
    // A visible shell window that no live Activity owns yet may be the new one, whose QtView has not stored it yet
    // (Reviewer D, S1): try again shortly, so that it gets the focus once it is owned, without a Show of its own.
    const bool unowned_candidate = std::ranges::any_of(windows, [&](const QWindow* w) {
      return w != focus && isShellWindow(w) && w->isVisible() && !isGoingAway(w) && isOrphan(w) &&
             (leaving == nullptr || (w != leaving && !leaving->isAncestorOf(w)));
    });
    if (unowned_candidate) {
      retryPassUntilOwned();
    }
    return false;
  }
  QWindow* heir = *it;
  qInfo("OVT: the key focus passes to the newest live shell window %p (#1782)", static_cast<const void*>(heir));
  // At once: a pass queued from the watcher's focus hook must find the focus window already given, not run a second
  // time on a stale nobody's focus and pick the window that is being deleted.
  const OwnFocusChange own;
  setFocusWindow(heir, true);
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
  // #1782: Qt 6.8.3's Android plugin clears the focus window when the foreign window of a destroyed Activity's
  // QtQuickView goes: ~QAndroidPlatformWindow calls QAndroidPlatformScreen::removeWindow for every top-level window,
  // without the isEmbeddingContainer() guard that initialize() has, and its topVisibleWindowChanged() then finds no
  // visible Qt::Window in the screen's stack (an embedding container is never added; embedded windows are children)
  // and sets the focus window to nullptr. In a CLEAR_TASK relaunch or a recreation whose old Activity is destroyed
  // after the new one's window showed, nothing gave the focus back until a tap (QtWindow.onTouchEvent), and every
  // hardware key was dropped (processKeyEvent: no focus window). Only that loss is repaired, once: a focus Java clears
  // (the app in the background, the notification shade, a file chooser on top) stays cleared. Queued, so that it runs
  // after Qt's own focus change.
  QObject::connect(qGuiApp, &QGuiApplication::focusWindowChanged, watcher, [watcher](QWindow* focus) {
    FocusRepair& repair = focusRepair();
    if (repair.own_changes > 0 || !repair.armed) {
      return;
    }
    const qint64 ms = repair.since.elapsed();
    const bool in_time = ms <= kFocusRepairMs;
    if (focus != nullptr && in_time) {
      return;  // a window took the focus: the loss that Qt's removeWindow posts may still follow
    }
    repair.armed = false;
    // A platform without application states (offscreen, in the tests) derives the state from the focus window, so it
    // reads Inactive right after any focus loss; there the state says nothing.
    const bool has_states =
        QGuiApplicationPrivate::platformIntegration()->hasCapability(QPlatformIntegration::ApplicationState);
    const int state = has_states ? static_cast<int>(QGuiApplication::applicationState()) : Qt::ApplicationActive;
    const bool refocus = refocusAfterForeignWindowGone(focus == nullptr, in_time, state);
    // The margin and the state, for the device runs (Reviewer D, D1 and D3).
    qCInfo(lcKeys, "OVT: focus %s %lld ms after a foreign window went, app state %d: %s (#1782)",
           focus == nullptr ? "cleared" : "given", static_cast<long long>(ms), state,
           refocus ? "giving it back" : "left as it is");
    if (refocus) {
      QTimer::singleShot(0, watcher, [] { passKeyFocus(nullptr); });
    }
  });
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
  if (window == nullptr || !window->isVisible() || isGoingAway(window)) {
    return false;
  }
  const QWindow* focus = QGuiApplication::focusWindow();
  // The window itself is not asked whether it is owned: a new Activity's window can show before its QtView has
  // stored it, and its next Show or Resize asks again anyway.
  const bool orphan = isOrphan(focus);
  if (focus == window || (focus != nullptr && focus->isVisible() && focus->type() != Qt::ForeignWindow &&
                          !isGoingAway(focus) && !orphan)) {
    return false;
  }
  const char* const was = focus == nullptr      ? "nobody's"
                          : !focus->isVisible() ? "a hidden window's"
                          : orphan              ? "a window no live Activity owns (#1869)"
                                                : "a going-away window's";
  qInfo("OVT: embedded window %p takes the key focus (it was %s)", static_cast<const void*>(window), was);
  setFocusWindow(window);
  return true;
}

void setGeometryFromPixels(QWindow* window, const QRect& pixels) {
  if (window != nullptr) {
    window->setGeometry(QHighDpi::fromNativePixels(pixels, window));
  }
}

}  // namespace ovt::app
