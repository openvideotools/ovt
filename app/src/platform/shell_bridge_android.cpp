// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The natives of ShellBridgeNative.kt (WI-A.452b; issue #1255): MainActivity's writes and reads of the QML root's
// properties, moved to the Qt thread by shell_bridge.cpp. Registered from main() before QtQuickView loads the root.
// Values are the types QtQuickView.setProperty took: String, Integer, Double, Float and Boolean.

// Built into Android builds only (app/CMakeLists.txt); the guard keeps the host-side clang-tidy job from parsing it.
#if defined(__ANDROID__)

#include <jni.h>
// #1720 test seam: QtAndroidPrivate::acquireAndroidDeadlockProtector / releaseAndroidDeadlockProtector are Qt
// private API (6.8.3). A Qt version bump must re-check that they still exist and still guard eglSurface().
#include <private/qjnihelpers_p.h>
#include <qpa/qplatformwindow.h>
#include <qpa/qwindowsysteminterface.h>
#include <QByteArray>
#include <QEvent>
#include <QEventLoop>
#include <QGuiApplication>
#include <QJniEnvironment>
#include <QJniObject>
#include <QMetaType>
#include <QPointer>
#include <QRect>
#include <QRegion>
#include <QString>
#include <QVariant>
#include <QWindow>
#include <QtGlobal>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include "platform/display_density.h"
#include "platform/qt_android_pin.h"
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

// Marks on live Qt windows, kept until Qt deletes the window (platform.cpp reads them in its scene graph error
// handler). An address reused by a later window must never inherit a mark, so each mark is dropped at the window's
// destroyed signal, connected when the first mark is set.
enum WindowMark : unsigned {
  kGoingAway = 1U,  // #1650: its Activity is being finished or recreated (hideWindow)
  kDrawn = 2U,      // #1652: the window has drawn a frame
  kForced = 4U,     // #1652/#1720 test seams: the window's first expose was replayed to lose its surface on purpose
};

std::mutex& marksMutex() {
  static std::mutex mutex;
  return mutex;
}

std::map<const void*, unsigned>& marks() {
  static std::map<const void*, unsigned> windows;
  return windows;
}

void forget(const void* window) {
  const std::scoped_lock lock(marksMutex());
  marks().erase(window);
}

// Sets `mark` on `window`; connects the window's destroyed signal on its first mark. Call while the window is alive.
void setMark(QWindow* window, unsigned mark) {
  bool first = false;
  {
    const std::scoped_lock lock(marksMutex());
    auto [entry, inserted] = marks().try_emplace(window, 0U);
    first = inserted;
    entry->second |= mark;
  }
  if (first) {
    QObject::connect(window, &QObject::destroyed, [window] { forget(window); });
  }
}

bool hasMark(const void* window, unsigned mark) {
  const std::scoped_lock lock(marksMutex());
  const auto found = marks().find(window);
  return found != marks().end() && (found->second & mark) != 0U;
}

QWindow* windowOf(jlong window_ref) {
  return reinterpret_cast<QWindow*>(
      window_ref);  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr)
}

// Issue #1650: hides the Qt Quick window of an Activity that is going away, on the Qt thread, without waiting, and
// marks it as going away at once. A window that Qt exposes again after its Activity is gone waits for a surface that
// its detached QtWindow never gets (OvtQtSurface hands it a stand-in then); a hidden window is not exposed again. The
// caller never waits: the Qt thread may itself be waiting for the UI thread (a first surface still to be delivered),
// and the hide then simply runs later.
void nativeHideWindow(JNIEnv* /*env*/, jclass /*clazz*/, jlong window_ref) {
  QWindow* window = windowOf(window_ref);
  if (window == nullptr) {
    return;
  }
  setMark(window, kGoingAway);
  const QPointer<QWindow> guarded(window);
  shell_bridge::runOnQtThread([guarded] {
    if (!guarded.isNull()) {
      guarded->hide();
    }
  });
}

// Issue #1652 test seam (debuggable builds; armed by a test through MainActivity.holdNextQtExposesForTest): the shell
// window's exposes are held back until the next MainActivity onStop (the window's own Activity at Home, or the older
// Activity of a relaunch). There the seam replays the launch race on purpose: once the window is shown, and before
// super.onStop (Qt still Inactive), the Qt thread queues one expose, which Qt flags exposed when it is queued, and
// then waits; Java lets it go right after super.onStop, once Qt's stopAll() has run, and the Qt thread processes the
// expose with Qt stopped. Its render thread then asks for its first surface with Qt stopped, as it does by chance in
// the real race. Nothing in super.onStop waits for the Qt thread (updateApplicationState queues the state change and
// stopAll only flags the dispatchers), so the wait cannot hold up the stop; it is capped all the same, and every way
// the seam can miss the race is recorded as an outcome other than kHeldExposeAfterStop, so the test fails instead of
// testing nothing.
class ExposeHolder : public QObject {
 public:
  using QObject::QObject;
  bool eventFilter(QObject* /*watched*/, QEvent* event) override {
    if (event->type() != QEvent::Expose) {
      return false;
    }
    if (!logged_) {
      logged_ = true;
      qWarning("OVT: test seam: the shell window's exposes held back until onStop (#1652)");
    }
    return true;
  }

 private:
  bool logged_ = false;
};

QPointer<ExposeHolder>& heldExposes() {  // Qt thread only; the holder's parent is the window
  static QPointer<ExposeHolder> holder;
  return holder;
}

// What became of the held expose; ShellBridgeNative.heldExposeOutcomeForTest returns it to the test.
enum HeldExposeOutcome : int {
  kHeldExposeNone = 0,            // the seam has not run
  kHeldExposeAfterStop = 1,       // queued flagged exposed while Inactive, processed after super.onStop: the race
  kHeldExposeCapReleased = 2,     // the cap released the Qt thread, not onStop: Qt may still have been running
  kHeldExposeNotFlagged = 3,      // the expose was not flagged exposed when queued: Qt would never start rendering
  kHeldExposeNoWindow = 4,        // no held window, or the Qt thread did not take the task within the arm wait
  kHeldExposeNotStopped = 5,      // super.onStop returned with Qt not Suspended: nothing was raced
  kHeldExposeNotProcessed = 6,    // the Qt thread did not process the expose within 2 s of the release
  kHeldExposeNeverExposable = 7,  // the held window was not shown (exposable) within 3 s of onStop: nothing raced
};

struct HeldExposeLatch {
  std::mutex mutex;
  std::condition_variable changed;
  bool queued = false;     // the Qt thread has queued the expose and waits for the release (or gave up: no window)
  bool notReady = false;   // the held window is not shown yet: the UI thread asks again
  bool released = false;   // Java: super.onStop has returned
  bool suspended = false;  // Java: and Qt's state was Suspended then
  bool processed = false;  // the Qt thread has processed the expose
  bool abandoned = false;  // Java stopped waiting for `queued`
};

HeldExposeLatch& heldExposeLatch() {
  static HeldExposeLatch latch;
  return latch;
}

std::atomic<int>& heldExposeOutcome() {
  static std::atomic<int> outcome{kHeldExposeNone};
  return outcome;
}

constexpr auto kArmWait = std::chrono::seconds(2);        // UI thread, for the Qt thread to take the task
constexpr auto kExposableWait = std::chrono::seconds(3);  // UI thread, in onStop, for the held window to be shown
constexpr auto kExposableRetry = std::chrono::milliseconds(20);
constexpr auto kReleaseCap = std::chrono::seconds(5);  // Qt thread, for super.onStop to return

// Qt thread: gives the held window its exposes back, unraced (the seam gave up).
void releaseHeldWindow() {
  ExposeHolder* holder = heldExposes().data();
  heldExposes().clear();
  QWindow* window = holder == nullptr ? nullptr : static_cast<QWindow*>(holder->parent());
  delete holder;  // also removes the filter
  if (window != nullptr && window->handle() != nullptr) {
    QWindowSystemInterface::handleExposeEvent(window, QRegion(QRect(QPoint(), window->handle()->geometry().size())));
  }
}

// Qt thread. Once the held window is shown (Qt would flag its expose exposed), queues the held expose and waits for
// the release (or the cap), then processes it. A window not shown yet is left held: the UI thread asks again.
void replayHeldExpose() {
  HeldExposeLatch& latch = heldExposeLatch();
  ExposeHolder* holder = heldExposes().data();
  QWindow* window = holder == nullptr ? nullptr : static_cast<QWindow*>(holder->parent());
  std::unique_lock lock(latch.mutex);
  if (latch.abandoned) {
    lock.unlock();
    releaseHeldWindow();
    return;
  }
  if (window == nullptr || window->handle() == nullptr) {
    heldExposeOutcome() = kHeldExposeNoWindow;
    latch.queued = true;
    latch.changed.notify_all();
    qWarning("OVT: test seam: no held window; the expose is not replayed (#1652)");
    return;
  }
  // Qt takes an expose's exposed flag from the platform window when the event is created: visible, a size, and an
  // application state above Hidden. Before the window is shown it would be false, and nothing would race.
  if (!window->handle()->isExposed()) {
    latch.notReady = true;
    latch.changed.notify_all();
    return;
  }
  heldExposes().clear();
  delete holder;  // also removes the filter
  setMark(window, kForced);
  // Asynchronous: the event is queued, and Qt takes its exposed flag from the platform window now (Inactive).
  const bool flagged = window->handle()->isExposed();
  QWindowSystemInterface::handleExposeEvent(window, QRegion(QRect(QPoint(), window->handle()->geometry().size())));
  qWarning("OVT: test seam: held expose queued before onStop: flagged exposed=%d, Qt state=%d (#1652)",
           static_cast<int>(flagged), static_cast<int>(QGuiApplication::applicationState()));
  latch.queued = true;
  latch.changed.notify_all();
  const bool released = latch.changed.wait_for(lock, kReleaseCap, [&latch] { return latch.released; });
  const bool suspended = latch.suspended;
  lock.unlock();
  if (!released) {
    heldExposeOutcome() = kHeldExposeCapReleased;
    qWarning(
        "OVT: test seam: the 5 s cap released the Qt thread, not onStop: Qt may still run; the test fails (#1652)");
  } else {
    heldExposeOutcome() = !suspended ? kHeldExposeNotStopped : flagged ? kHeldExposeAfterStop : kHeldExposeNotFlagged;
    qWarning(
        "OVT: test seam: released after super.onStop, Qt suspended=%d; processing the held expose, flagged "
        "exposed=%d (#1652)",
        static_cast<int>(suspended), static_cast<int>(flagged));
  }
  QWindowSystemInterface::sendWindowSystemEvents(QEventLoop::AllEvents);
  {
    const std::scoped_lock done(latch.mutex);
    latch.processed = true;
    latch.changed.notify_all();
  }
  qWarning("OVT: test seam: held expose processed, window exposed=%d, Qt state=%d (#1652)",
           static_cast<int>(window->isExposed()), static_cast<int>(QGuiApplication::applicationState()));
}

// UI thread, in onStop before super.onStop. True once the Qt thread has queued the expose and waits for the release.
// Asks the Qt thread again every 20 ms while the held window is not shown yet (a newer Activity's window may still be
// loading its QML when the older Activity stops), for 3 s at most; the Qt thread runs meanwhile.
jboolean nativeArmHeldExposeForTest(JNIEnv* /*env*/, jclass /*clazz*/) {
  HeldExposeLatch& latch = heldExposeLatch();
  {
    const std::scoped_lock lock(latch.mutex);
    latch.released = false;
    latch.suspended = false;
    latch.processed = false;
    latch.abandoned = false;
  }
  heldExposeOutcome() = kHeldExposeNone;
  const auto deadline = std::chrono::steady_clock::now() + kExposableWait;
  int asks = 0;
  for (;;) {
    {
      const std::scoped_lock lock(latch.mutex);
      latch.queued = false;
      latch.notReady = false;
    }
    ++asks;
    shell_bridge::runOnQtThread(replayHeldExpose);
    std::unique_lock lock(latch.mutex);
    if (!latch.changed.wait_for(lock, kArmWait, [&latch] { return latch.queued || latch.notReady; })) {
      latch.abandoned = true;
      heldExposeOutcome() = kHeldExposeNoWindow;
      qWarning("OVT: test seam: the Qt thread did not take the held expose within 2 s; not replayed (#1652)");
      return JNI_FALSE;
    }
    if (latch.queued) {
      if (asks > 1) {
        qWarning("OVT: test seam: the held window was shown after %d asks (#1652)", asks);
      }
      return heldExposeOutcome().load() == kHeldExposeNone ? JNI_TRUE : JNI_FALSE;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      latch.abandoned = true;
      heldExposeOutcome() = kHeldExposeNeverExposable;
      lock.unlock();
      shell_bridge::runOnQtThread(releaseHeldWindow);
      qWarning("OVT: test seam: the held window was not shown within 3 s of onStop (%d asks); not replayed (#1652)",
               asks);
      return JNI_FALSE;
    }
    lock.unlock();
    std::this_thread::sleep_for(kExposableRetry);
  }
}

// UI thread, right after super.onStop: lets the Qt thread process the expose.
void nativeReleaseHeldExposeForTest(JNIEnv* /*env*/, jclass /*clazz*/, jboolean qt_suspended) {
  HeldExposeLatch& latch = heldExposeLatch();
  const std::scoped_lock lock(latch.mutex);
  latch.suspended = qt_suspended == JNI_TRUE;
  latch.released = true;
  latch.changed.notify_all();
}

// UI thread, after the release: waits until the Qt thread has processed the expose (its render thread has asked for
// its first surface by then), so that a caller's next step, such as putting Qt back to Active, cannot overtake it.
void nativeAwaitHeldExposeProcessedForTest(JNIEnv* /*env*/, jclass /*clazz*/) {
  HeldExposeLatch& latch = heldExposeLatch();
  std::unique_lock lock(latch.mutex);
  if (!latch.changed.wait_for(lock, kArmWait, [&latch] { return latch.processed; })) {
    heldExposeOutcome() = kHeldExposeNotProcessed;
    qWarning("OVT: test seam: the Qt thread did not process the held expose within 2 s of the release (#1652)");
  }
}

// The draw gate's question (MainActivity, UI thread, at every pre-draw): is the held window shown (Qt would flag its
// expose exposed)? Never waits: it returns the Qt thread's last answer and asks again, one question at a time, so a
// Qt thread still busy loading the window's QML just leaves the answer false.
std::atomic<bool>& heldWindowReady() {
  static std::atomic<bool> ready{false};
  return ready;
}

std::atomic<bool>& heldWindowAsked() {
  static std::atomic<bool> asked{false};
  return asked;
}

jboolean nativeHeldWindowReadyForTest(JNIEnv* /*env*/, jclass /*clazz*/) {
  if (!heldWindowAsked().exchange(true)) {
    shell_bridge::runOnQtThread([] {
      ExposeHolder* holder = heldExposes().data();
      auto* window = holder == nullptr ? nullptr : static_cast<QWindow*>(holder->parent());
      heldWindowReady() = window != nullptr && window->handle() != nullptr && window->handle()->isExposed();
      heldWindowAsked() = false;
    });
  }
  return heldWindowReady().load() ? JNI_TRUE : JNI_FALSE;
}

jint nativeHeldExposeOutcomeForTest(JNIEnv* /*env*/, jclass /*clazz*/) {
  return heldExposeOutcome().load();
}

std::atomic<int>& sceneGraphErrors() {
  static std::atomic<int> count{0};
  return count;
}

// Issue #1720 test seam (debuggable builds; the window armed by MainActivity.holdNextQtExposesForTest): replays the
// held window's first expose while Qt runs, holding Qt's process-wide deadlock protector, as the UI thread does
// during an IME call that Qt forwards to its thread. Qt 6.8.3's eglSurface() gives a window no first surface when it
// cannot take the protector, so the render thread fails to create its QRhi with no Activity stopped: the race of
// #1720, on purpose. The protector is held until the scene graph error is reported or the window draws (3 s at most),
// so no later try of the render thread can get the surface instead. Called from the test's thread; never the UI
// thread, which a first surface needs. True when the error was reported.
constexpr auto kProtectorWait = std::chrono::seconds(1);  // the Qt thread holds it briefly in every processEvents
constexpr auto kNoSurfaceCap = std::chrono::seconds(3);
constexpr auto kNoSurfacePoll = std::chrono::milliseconds(5);

jboolean nativeReplayHeldExposeWithoutSurfaceForTest(JNIEnv* /*env*/, jclass /*clazz*/) {
  const auto taken_by = std::chrono::steady_clock::now() + kProtectorWait;
  while (!QtAndroidPrivate::acquireAndroidDeadlockProtector()) {
    if (std::chrono::steady_clock::now() >= taken_by) {
      qWarning("OVT: test seam: Qt's deadlock protector stayed taken for 1 s; not replayed (#1720)");
      return JNI_FALSE;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  const int errors_before = sceneGraphErrors().load();
  // 0: not yet run, 1: replayed, -1: no held window shown. The window pointer is only compared, never used here.
  auto replayed = std::make_shared<std::atomic<int>>(0);
  auto replayed_window = std::make_shared<std::atomic<const void*>>(nullptr);
  shell_bridge::runOnQtThread([replayed, replayed_window] {
    ExposeHolder* holder = heldExposes().data();
    QWindow* window = holder == nullptr ? nullptr : static_cast<QWindow*>(holder->parent());
    if (window == nullptr || window->handle() == nullptr || !window->handle()->isExposed()) {
      *replayed = -1;
      return;
    }
    heldExposes().clear();
    delete holder;  // also removes the filter
    setMark(window, kForced);
    *replayed_window = window;
    QWindowSystemInterface::handleExposeEvent(window, QRegion(QRect(QPoint(), window->handle()->geometry().size())));
    QWindowSystemInterface::sendWindowSystemEvents(QEventLoop::AllEvents);
    *replayed = 1;
  });
  const auto cap = std::chrono::steady_clock::now() + kNoSurfaceCap;
  bool errored = false;
  while (std::chrono::steady_clock::now() < cap) {
    errored = sceneGraphErrors().load() > errors_before;
    const void* window = replayed_window->load();
    if (errored || replayed->load() < 0 || (window != nullptr && hasMark(window, kDrawn))) {
      break;
    }
    std::this_thread::sleep_for(kNoSurfacePoll);
  }
  QtAndroidPrivate::releaseAndroidDeadlockProtector();
  qWarning(
      "OVT: test seam: held expose replayed holding the deadlock protector: replayed=%d, scene graph error=%d "
      "(#1720)",
      replayed->load(), static_cast<int>(errored));
  return errored ? JNI_TRUE : JNI_FALSE;
}

// #1869 test seam (QtViewWindowRaceTest), from a test's thread: on the Qt thread, clears Qt's focus window and passes
// the key focus on as a deleted window's release does (passKeyFocus). 1: a window got it, 0: none did, -1: the Qt
// thread did not run it within 2 s.
jint nativePassKeyFocusForTest(JNIEnv* /*env*/, jclass /*clazz*/) {
  auto result = std::make_shared<std::promise<int>>();
  std::future<int> done = result->get_future();
  shell_bridge::runOnQtThread([result] {
    setFocusWindow(nullptr, true);
    result->set_value(passKeyFocus(nullptr) ? 1 : 0);
  });
  if (done.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
    qWarning("OVT: test seam: the Qt thread did not pass the key focus within 2 s (#1869)");
    return -1;
  }
  return done.get();
}

// #1869: whether a live MainActivity's Qt view shows `window` (ShellBridgeNative.windowHasLiveOwner, #1742), from the
// Qt thread. A recreated Activity's old window is already marked going away (#1650); the new Activity owns its own
// window once its QtView has stored it.
bool windowHasLiveOwner(const QWindow* window) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  const auto window_ref = static_cast<jlong>(reinterpret_cast<std::uintptr_t>(window));
  return QJniObject::callStaticMethod<jboolean>("org/openvideotools/studio/ShellBridgeNative", "windowHasLiveOwner",
                                                "(J)Z", window_ref) != JNI_FALSE;
}

}  // namespace

void noteSceneGraphError() {
  ++sceneGraphErrors();
}

bool windowGoingAway(const void* window) {
  return hasMark(window, kGoingAway);
}

bool windowDrawn(const void* window) {
  return hasMark(window, kDrawn);
}

void windowDrew(QWindow* window) {
  setMark(window, kDrawn);
}

bool windowForcedByTestSeam(const void* window) {
  return hasMark(window, kForced);
}

void markForcedByTestSeam(QWindow* window) {
  setMark(window, kForced);
}

void holdExposesIfAsked(QWindow* window) {
  // MainActivity sets the request (debuggable builds, armed by a test) before it creates its QtQuickView.
  if (window == nullptr || !QJniObject::callStaticMethod<jboolean>("org/openvideotools/studio/ShellBridgeNative",
                                                                   "takeHoldExposesForTest", "()Z")) {
    return;
  }
  auto* holder = new ExposeHolder(window);
  window->installEventFilter(holder);
  heldExposes() = holder;
  heldWindowReady() = false;
}

bool registerShellBridgeNatives() {
  // #1782: a window marked going away (#1650) neither keeps nor takes the key focus.
  setWindowGoingAwayCheck([](const QWindow* window) { return windowGoingAway(window); });
  // #1869: nor does a window that no live Activity owns, such as one Qt made for an Activity already destroyed.
  setWindowOwnedCheck(&windowHasLiveOwner);
  const std::array<JNINativeMethod, 9> methods{{
      {"write", "(Ljava/lang/String;Ljava/lang/Object;)V",
       reinterpret_cast<void*>(&nativeWrite)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"read", "(Ljava/lang/String;Lorg/openvideotools/studio/ShellValueReader;)V",
       reinterpret_cast<void*>(&nativeRead)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"hideWindow", "(J)V",
       reinterpret_cast<void*>(&nativeHideWindow)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"armHeldExposeForTest", "()Z",
       reinterpret_cast<void*>(&nativeArmHeldExposeForTest)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"releaseHeldExposeForTest", "(Z)V",
       reinterpret_cast<void*>(
           &nativeReleaseHeldExposeForTest)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"awaitHeldExposeProcessedForTest", "()V",
       reinterpret_cast<void*>(
           &nativeAwaitHeldExposeProcessedForTest)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"heldWindowReadyForTest", "()Z",
       reinterpret_cast<void*>(&nativeHeldWindowReadyForTest)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"heldExposeOutcomeForTest", "()I",
       reinterpret_cast<void*>(
           &nativeHeldExposeOutcomeForTest)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"replayHeldExposeWithoutSurfaceForTest", "()Z",
       reinterpret_cast<void*>(
           &nativeReplayHeldExposeWithoutSurfaceForTest)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  }};
  QJniEnvironment env;
  const bool ok = env.registerNativeMethods("org/openvideotools/studio/ShellBridgeNative", methods.data(),
                                            static_cast<int>(methods.size()));
  if (!ok) {
    qWarning("OVT: ShellBridgeNative natives not registered");
    return false;
  }
  // #1869's test seam exists in debuggable APKs only (Reviewer D, N2): a release build leaves it unregistered.
  if (apkIsDebuggable()) {
    const std::array<JNINativeMethod, 1> test_methods{{
        {"passKeyFocusForTest", "()I",
         reinterpret_cast<void*>(&nativePassKeyFocusForTest)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    }};
    if (!env.registerNativeMethods("org/openvideotools/studio/ShellBridgeNative", test_methods.data(),
                                   static_cast<int>(test_methods.size()))) {
      qWarning("OVT: ShellBridgeNative test natives not registered");
    }
  }
  return ok;
}

}  // namespace ovt::app

#endif  // defined(__ANDROID__)
