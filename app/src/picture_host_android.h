// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Android row of PictureHost's interop (chapter 10 §10.2.2 Android (EMBEDDED) row, WI-A.403). Qt Quick renders
// with OpenGL ES on Android; PictureHost's renderer then hands libovt-render a GL context shared with Qt's
// (Interop::GlTexture) and wraps the surface's output texture name with QRhiTexture::createFrom({GLuint, 0}):
//
//   - AndroidGlInterop::create() on the render thread, with Qt's context current, before VideoSurface::init();
//   - every VideoSurface call inside a SurfaceGlScope (the shared context current, Qt's restored after);
//   - AndroidGlInterop::wait() on Qt's context before Qt samples the texture (the §10.2.2 fence rule).
//
// On every other platform the types below are empty, so picture_host.cpp needs no #ifdef around the scopes.

#ifndef OVT_APP_PICTURE_HOST_ANDROID_H
#define OVT_APP_PICTURE_HOST_ANDROID_H

#include <QString>

#include <memory>

class QRhi;
class QOpenGLContext;

#if defined(__ANDROID__)
#include "gl_share.h"
#endif

namespace ovt::app {

#if defined(__ANDROID__)

class AndroidGlInterop {
 public:
  // The shared context for `rhi` (render thread, GLES backend only); nullptr with `reason` when the backend is not
  // OpenGL ES or the context cannot be made (the renderer then copies through the CPU).
  static std::unique_ptr<AndroidGlInterop> create(QRhi* rhi, QString& reason);

  [[nodiscard]] const android_shell::GlShareContext* share() const noexcept { return &share_; }

  // Queues, on Qt's context, the GPU wait for the surface's last render (ExternalTexture::handle2; nullptr with
  // OVT_RENDER_GL_FINISH=1). Call after the SurfaceGlScope of the render has ended.
  void wait(QRhi* rhi, void* gl_sync) const;

  // Issue #1968: a SurfaceGlScope's end puts Qt's context back through Qt (QOpenGLContext::makeCurrent on the surface
  // Qt last used), not through eglMakeCurrent with the handles saved at its start. Once Android destroys the Qt
  // window's surface (an Activity going away while the renderer tears down), Qt knows and refuses with its own
  // "no EGLSurface" warning; the saved handle would be bound again and fail with EGL_BAD_SURFACE. When Qt refuses,
  // nothing stays current. A previous context that is not Qt's goes back the plain way (returns false).
  // GlShareContext::RestoreFn; `arg` is the AndroidGlInterop.
  static bool restore_qt_binding(void* arg, EGLContext previous);

 private:
  android_shell::GlShareContext share_;
  QOpenGLContext* qt_context_ = nullptr;  // Qt Quick's, owned by the window's QRhi, which outlives the renderer
  EGLContext qt_egl_context_ = EGL_NO_CONTEXT;
};

// Issue #1784: turns GL_PRIMITIVE_RESTART_FIXED_INDEX off on Qt's context (`rhi`, GLES backend only). QRhi's GLES
// backend turns it on once, when it creates the context, and never touches it again. GL ES 3.0 §2.9 applies primitive
// restart to DrawElements only, but the x86_64 emulator's GLES translator (SwiftShader, the CI emulator) applies it to
// DrawArrays too and draws only the first triangle of a 4-vertex strip, such as the scene graph's quad that shows a
// QQuickRhiItem's texture (#1785: with restart off before the composite the window matches; nothing else helped).
// Safe: only an index buffer that holds the restart index (0xFFFF) depends on restart. The scene graph never writes
// that index (qsgbatchrenderer.cpp starts a new set after 65534 vertices for this reason) and Studio's own QRhi draws
// are not indexed; a new GL ES context has restart off. This departs from QRhi's contract: QRhi reports
// QRhi::PrimitiveRestart and documents restart as always on for indexed strips, so a later user of indexed strips
// with restart indices (Qt Quick 3D, a custom QRhi draw) does not get it in Studio on Android. Does nothing where QRhi
// reports no PrimitiveRestart (GL ES 2.0, where glIsEnabled would leave GL_INVALID_ENUM) or on other backends. Call on
// the render thread.
void keep_strips_whole(QRhi* rhi);

// keep_strips_whole() for every QQuickWindow's scene graph, each time it is initialized (QtQuickView's window, the HDR
// monitor window). Call once from main(), before Qt creates a window. PictureHostRenderer calls keep_strips_whole()
// too, for windows that are never shown (the self-check's QQuickRenderControl).
void install_strip_fix_for_windows();

// The shared context current around VideoSurface calls; nothing without an interop.
class SurfaceGlScope {
 public:
  explicit SurfaceGlScope(const std::unique_ptr<AndroidGlInterop>& gl)
      : scope_(gl != nullptr ? gl->share() : nullptr, &AndroidGlInterop::restore_qt_binding, gl.get()) {}

 private:
  android_shell::GlShareContext::Scope scope_;
};

#else

class AndroidGlInterop {  // never created off Android
 public:
  void wait(QRhi* /*rhi*/, void* /*gl_sync*/) const {}
};

inline void keep_strips_whole(QRhi* /*rhi*/) {}
inline void install_strip_fix_for_windows() {}

class SurfaceGlScope {
 public:
  explicit SurfaceGlScope(const std::unique_ptr<AndroidGlInterop>& /*gl*/) {}
};

#endif

}  // namespace ovt::app

#endif  // OVT_APP_PICTURE_HOST_ANDROID_H
