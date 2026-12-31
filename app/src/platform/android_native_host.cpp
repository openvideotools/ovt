// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Android backend of NativeSurfaceHost (WI-A.454; chapter 11 §11.5.5, chapter 10 §10.4.3): an *external* backend.
// The NATIVE window is the HDR sibling, a Kotlin SurfaceView below the Qt view (HdrSurfaceView.kt), not a child
// QWindow. Qt 6.8's QtQuickView draws through a non-opaque TextureView inside the Activity's window (MainActivity
// asks for one explicitly), so the picture area of the Qt window can be a transparent hole over the sibling.
//
//   - set_claimed() (GUI thread) tells Kotlin (SiblingWindow.setClaimed) that PictureHost wants the window. On the UI
//     thread HdrSurfaceView then takes the window from its native bookkeeping and hands it here: nativeAttach /
//     nativeResize / nativeDetach (surfaceCreated / surfaceChanged / surfaceDestroyed, or the claim itself).
//   - The window reaches PictureHost's renderer through one ExternalWindowHandover (render thread). nativeDetach waits
//     only for a frame in flight, at most 250 ms (§11.5.5 item 6); the renderer keeps its own ANativeWindow
//     reference until it has left the window.
//   - nativeSetDisplay (Kotlin DisplayCaps) says whether the display asks for HDR and which encoding (§10.4.3 rule:
//     1 Pq10, 2 Hlg10). It is the sibling's own copy of the display state: WI-4.458's probe feeds the app's
//     DisplayCaps from the same Kotlin report.
//   - set_content_light() (GUI thread, WI-A.404b) tells Kotlin the shown picture's peak, for the desired headroom.
// Every change reaches the host on the GUI thread through its listener (queued to the application object).

#include "platform/android_native_host.h"

#if defined(__ANDROID__)

#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <QCoreApplication>
#include <QJniEnvironment>
#include <QJniObject>
#include <QMetaObject>
#include <QSurface>
#include <QWindow>
#include <QtGlobal>

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

#include "native_surface_host.h"
#include "platform/android_egl.h"  // render/src: android_native_hdr_off_for_process
#include "platform/external_window_handover.h"

namespace ovt::app {

namespace {

constexpr int kAndroidWindowKind = 2;  // render::DisplayTarget::Kind::AndroidWindow (chapter 10 §10.2.2)
constexpr const char* kSiblingClass = "org/openvideotools/studio/SiblingWindow";

void acquire_window(void* window) {
  ANativeWindow_acquire(static_cast<ANativeWindow*>(window));
}
void release_window(void* window) {
  ANativeWindow_release(static_cast<ANativeWindow*>(window));
}

// The process's one sibling window. The UI thread writes it (JNI), the GUI thread reads it (the backend).
class Sibling {
 public:
  ExternalWindowHandover handover{&acquire_window, &release_window};

  void attach(ANativeWindow* window, int width, int height) {
    ANativeWindow* old = nullptr;
    {
      const std::scoped_lock lock(mutex_);
      old = std::exchange(window_, window);
      width_ = width;
      height_ = height;
    }
    if (old != nullptr && old != window) {
      withdraw_and_log();  // never two windows: the renderer leaves the old one first
    }
    handover.publish(window, width, height);
    if (old != nullptr) {
      ANativeWindow_release(old);  // our reference; the renderer holds its own while it uses the window
    }
    notify();
  }

  void resize(int width, int height) {
    void* window = nullptr;
    {
      const std::scoped_lock lock(mutex_);
      window = window_;
      width_ = width;
      height_ = height;
    }
    if (window != nullptr) {
      handover.publish(window, width, height);
      notify();
    }
  }

  void detach() {
    ANativeWindow* old = nullptr;
    {
      const std::scoped_lock lock(mutex_);
      old = std::exchange(window_, nullptr);
      width_ = 0;
      height_ = 0;
    }
    if (old == nullptr) {
      return;
    }
    withdraw_and_log();
    ANativeWindow_release(old);
    notify();
  }

  void set_display(bool hdr, int encoding) {
    {
      const std::scoped_lock lock(mutex_);
      hdr_ = hdr;
      encoding_ = encoding == 2 ? 2 : 1;
    }
    notify();
  }

  [[nodiscard]] bool ready() const {
    const std::scoped_lock lock(mutex_);
    return window_ != nullptr && width_ > 0 && height_ > 0;
  }
  [[nodiscard]] int width() const {
    const std::scoped_lock lock(mutex_);
    return width_;
  }
  [[nodiscard]] int height() const {
    const std::scoped_lock lock(mutex_);
    return height_;
  }
  [[nodiscard]] bool hdr() const {
    const std::scoped_lock lock(mutex_);
    return hdr_;
  }
  [[nodiscard]] int encoding() const {
    const std::scoped_lock lock(mutex_);
    return encoding_;
  }

  // Any thread: the listeners run on the GUI thread, read there, so a host that went away is never called.
  void notify() {
    QCoreApplication* app = QCoreApplication::instance();
    if (app == nullptr) {
      return;
    }
    QMetaObject::invokeMethod(
        app,
        [this] {
          const auto copy = listeners_;  // a listener may remove itself
          for (const auto& [owner, listener] : copy) {
            if (listeners_.contains(owner)) {
              listener();
            }
          }
        },
        Qt::QueuedConnection);
  }

  // GUI thread only. One listener per host (a Dual View's second panel has a host too); an empty one removes it.
  void set_listener(const void* owner, std::function<void()> listener) {
    if (listener) {
      listeners_[owner] = std::move(listener);
    } else {
      listeners_.erase(owner);
    }
  }

 private:
  void withdraw_and_log() {
    if (!handover.withdraw()) {
      // #2049: and what that frame was doing, so a slow frame can be told from one blocked in its swap.
      qWarning("OVT: sibling window: a frame in flight did not end within %d ms; handed over anyway (#1762): %s",
               static_cast<int>(ExternalWindowHandover::kDefaultBound.count()), handover.frame_in_flight().c_str());
    }
  }

  mutable std::mutex mutex_;
  ANativeWindow* window_ = nullptr;  // our reference (ANativeWindow_fromSurface)
  int width_ = 0;
  int height_ = 0;
  bool hdr_ = false;
  int encoding_ = 1;
  std::map<const void*, std::function<void()>> listeners_;
};

Sibling& sibling() {
  static Sibling instance;
  return instance;
}

class AndroidNativeBackend final : public NativeWindowBackend {
 public:
  ~AndroidNativeBackend() override { set_claimed(false); }
  AndroidNativeBackend() = default;
  AndroidNativeBackend(const AndroidNativeBackend&) = delete;
  AndroidNativeBackend& operator=(const AndroidNativeBackend&) = delete;
  AndroidNativeBackend(AndroidNativeBackend&&) = delete;
  AndroidNativeBackend& operator=(AndroidNativeBackend&&) = delete;

  [[nodiscard]] QSurface::SurfaceType surface_type() const override { return QSurface::RasterSurface; }
  [[nodiscard]] int target_kind() const override { return kAndroidWindowKind; }
  [[nodiscard]] void* native_handle(QWindow& /*window*/, QString& error) override {
    error = QStringLiteral("the Android NATIVE window is the HDR sibling, not a child window");
    return nullptr;
  }

  [[nodiscard]] bool external() const override { return true; }
  void set_claimed(bool claimed) override {
    if (claimed == claimed_) {
      return;
    }
    claimed_ = claimed;
    QJniObject::callStaticMethod<void>(kSiblingClass, "setClaimed", "(Z)V", static_cast<jboolean>(claimed));
    if (!claimed) {
      sibling().notify();  // another host may be waiting for the window
    }
  }
  [[nodiscard]] ExternalWindowHandover* handover() override { return &sibling().handover; }
  [[nodiscard]] bool window_ready() const override { return sibling().ready(); }
  [[nodiscard]] int window_width() const override { return sibling().width(); }
  [[nodiscard]] int window_height() const override { return sibling().height(); }
  // The display asks for HDR (Kotlin DisplayCaps) and NATIVE is not off for the process: after a refused dataspace
  // (RND-0050) or a missing 10-bit config, the renderer has turned HDR off (§10.4.3), so the host stays EMBEDDED and
  // does not claim the window again until the process restarts (WI-A.454 part b1).
  [[nodiscard]] bool display_hdr_capable() const override {
    return sibling().hdr() && !ovt::render::detail::android_native_hdr_off_for_process();
  }
  [[nodiscard]] int display_encoding() const override { return sibling().encoding(); }
  void set_listener(std::function<void()> changed) override { sibling().set_listener(this, std::move(changed)); }
  // WI-A.404b: Kotlin asks the compositor for min(peak / 203, layout cap) from this (SiblingWindow.setContentLight).
  void set_content_light(bool hdr, float peak_nits) override {
    QJniObject::callStaticMethod<void>(kSiblingClass, "setContentLight", "(ZF)V", static_cast<jboolean>(hdr),
                                       static_cast<jfloat>(peak_nits));
  }

 private:
  bool claimed_ = false;
};

// ---- JNI (UI thread) ----------------------------------------------------------------------------------------------

void nativeAttach(JNIEnv* env, jclass /*clazz*/, jobject surface, jint width, jint height) {
  ANativeWindow* window = surface != nullptr ? ANativeWindow_fromSurface(env, surface) : nullptr;
  if (window == nullptr) {
    qWarning("OVT: sibling window: no ANativeWindow for the surface");
    return;
  }
  sibling().attach(window, width, height);
}

void nativeResize(JNIEnv* /*env*/, jclass /*clazz*/, jint width, jint height) {
  sibling().resize(width, height);
}

void nativeDetach(JNIEnv* /*env*/, jclass /*clazz*/) {
  sibling().detach();
}

void nativeSetDisplay(JNIEnv* /*env*/, jclass /*clazz*/, jboolean hdr, jint encoding) {
  sibling().set_display(hdr != JNI_FALSE, encoding);
}

// Diagnostics and SiblingSurfaceTest: PictureHost's renderer holds the window (NATIVE, presenting to the sibling).
jboolean nativeRendererHoldsWindow(JNIEnv* /*env*/, jclass /*clazz*/) {
  return sibling().handover.renderer_holds() ? JNI_TRUE : JNI_FALSE;
}

// HdrSurfaceTest (C2): the renderer holds no withdrawn window, only none or the one published now.
jboolean nativeRendererHoldsOnlyPublished(JNIEnv* /*env*/, jclass /*clazz*/) {
  return sibling().handover.renderer_holds_only_published() ? JNI_TRUE : JNI_FALSE;
}

// SiblingSurfaceTest (M1): the renderer's last NATIVE render into the window presented without an error, the condition
// for the hole over the picture.
jboolean nativeRendererPresented(JNIEnv* /*env*/, jclass /*clazz*/) {
  return sibling().handover.presented() ? JNI_TRUE : JNI_FALSE;
}

}  // namespace

std::unique_ptr<NativeWindowBackend> make_platform_native_backend() {
  return std::make_unique<AndroidNativeBackend>();
}

bool registerSiblingWindowNatives() {
  const std::array<JNINativeMethod, 7> methods{{
      {"nativeAttach", "(Landroid/view/Surface;II)V",
       reinterpret_cast<void*>(&nativeAttach)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"nativeResize", "(II)V",
       reinterpret_cast<void*>(&nativeResize)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"nativeDetach", "()V",
       reinterpret_cast<void*>(&nativeDetach)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"nativeSetDisplay", "(ZI)V",
       reinterpret_cast<void*>(&nativeSetDisplay)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"nativeRendererHoldsWindow", "()Z",
       reinterpret_cast<void*>(&nativeRendererHoldsWindow)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"nativeRendererPresented", "()Z",
       reinterpret_cast<void*>(&nativeRendererPresented)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      {"nativeRendererHoldsOnlyPublished", "()Z",
       reinterpret_cast<void*>(
           &nativeRendererHoldsOnlyPublished)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  }};
  QJniEnvironment env;
  const bool ok = env.registerNativeMethods(kSiblingClass, methods.data(), static_cast<int>(methods.size()));
  if (!ok) {
    qWarning("OVT: SiblingWindow natives not registered");
    return false;
  }
  // Kotlin pushes the display state it already has, and from now on routes the window here when claimed.
  QJniObject::callStaticMethod<void>(kSiblingClass, "onNativesRegistered", "()V");
  return true;
}

}  // namespace ovt::app

#endif  // defined(__ANDROID__)
