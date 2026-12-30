// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// PictureHost's Android interop row (WI-A.403); see picture_host_android.h. Compiled only into Android builds, and
// guarded as well, because the macOS clang-tidy job parses every changed file under app/ without Android headers.

#if defined(__ANDROID__)

#include "picture_host_android.h"

#include <rhi/qrhi.h>
#include <QCoreApplication>
#include <QEvent>
#include <QObject>
#include <QOpenGLContext>
#include <QQuickWindow>
#include <QSurface>
#include <QVariant>
#include <QtGlobal>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <memory>
#include <string>

namespace ovt::app {

std::unique_ptr<AndroidGlInterop> AndroidGlInterop::create(QRhi* rhi, QString& reason) {
  if (rhi == nullptr || rhi->backend() != QRhi::OpenGLES2) {
    reason = QStringLiteral("Interop::GlTexture needs Qt Quick's OpenGL ES backend");
    return nullptr;
  }
  const auto* handles = static_cast<const QRhiGles2NativeHandles*>(rhi->nativeHandles());
  QOpenGLContext* qt_context = handles != nullptr ? handles->context : nullptr;
  const auto* egl = qt_context != nullptr ? qt_context->nativeInterface<QNativeInterface::QEGLContext>() : nullptr;
  if (egl == nullptr) {
    reason = QStringLiteral("Qt's OpenGL ES context is not an EGL context");
    return nullptr;
  }
  // Step 1 and the WI pitfall: Qt made its context on this (the render) thread; the shared one is made here from the
  // context current on it, which must be Qt's, or eglCreateContext fails with EGL_BAD_MATCH.
  if (!rhi->makeThreadLocalNativeContextCurrent() || eglGetCurrentContext() != egl->nativeContext()) {
    reason = QStringLiteral("Qt's EGL context is not current on the render thread");
    return nullptr;
  }
  auto interop = std::make_unique<AndroidGlInterop>();
  interop->qt_context_ = qt_context;
  interop->qt_egl_context_ = egl->nativeContext();
  std::string why;
  if (!interop->share_.create(egl->config(), why)) {
    reason = QString::fromStdString(why);
    return nullptr;
  }
  return interop;
}

void AndroidGlInterop::wait(QRhi* rhi, void* gl_sync) const {
  if (gl_sync == nullptr) {
    return;
  }
  // QRhi's GL backend keeps its context current during render(); make sure the wait lands on it, not on ours.
  if (eglGetCurrentContext() != share_.share_parent()) {
    rhi->makeThreadLocalNativeContextCurrent();
  }
  android_shell::GlShareContext::wait_on_current(gl_sync);
}

bool AndroidGlInterop::restore_qt_binding(void* arg, EGLContext previous) {
  const auto* self = static_cast<const AndroidGlInterop*>(arg);
  if (self == nullptr || self->qt_context_ == nullptr || previous != self->qt_egl_context_) {
    return false;
  }
  QSurface* surface = self->qt_context_->surface();
  if (surface == nullptr) {
    return false;  // Qt's context was current without a surface: the saved handles say so too
  }
  if (!self->qt_context_->makeCurrent(surface)) {
    // Qt logged why (on Android: "makeCurrent(): no EGLSurface, likely Surface destroyed by Android."). Leave nothing
    // of the shared context current, as Qt itself would have found it.
    eglMakeCurrent(eglGetCurrentDisplay(), EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  }
  return true;
}

void keep_strips_whole(QRhi* rhi) {
  if (rhi == nullptr || rhi->backend() != QRhi::OpenGLES2 || !rhi->isFeatureSupported(QRhi::PrimitiveRestart) ||
      !rhi->makeThreadLocalNativeContextCurrent()) {
    return;
  }
  if (glIsEnabled(GL_PRIMITIVE_RESTART_FIXED_INDEX) == GL_TRUE) {
    glDisable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    // Once per Qt GLES context: CI's logcat shows the fix reached each new context (#1784).
    qInfo("OVT: GLES primitive restart off on Qt's context %p (#1784)", static_cast<void*>(eglGetCurrentContext()));
  }
}

namespace {

// Hooks every QQuickWindow when it is first shown: its sceneGraphInitialized (render thread, Qt's context current)
// runs keep_strips_whole(), so the fix holds from the first frame of each window and again after each new scene
// graph (an Activity recreated, a lost surface, the #1720 rebuild), before any item draws.
class StripFixInstaller final : public QObject {
 public:
  using QObject::QObject;

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() == QEvent::Show) {
      auto* window = qobject_cast<QQuickWindow*>(watched);
      if (window != nullptr && !window->property(kHooked).toBool()) {
        window->setProperty(kHooked, true);
        QObject::connect(
            window, &QQuickWindow::sceneGraphInitialized, window, [window] { keep_strips_whole(window->rhi()); },
            Qt::DirectConnection);
      }
    }
    return QObject::eventFilter(watched, event);
  }

 private:
  static constexpr const char* kHooked = "_ovt_strip_fix";
};

}  // namespace

void install_strip_fix_for_windows() {
  QCoreApplication* app = QCoreApplication::instance();
  if (app != nullptr) {
    app->installEventFilter(new StripFixInstaller(app));  // NOLINT(cppcoreguidelines-owning-memory): app owns it
  }
}

}  // namespace ovt::app

#endif  // defined(__ANDROID__)
