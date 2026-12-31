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
#include <QJniObject>
#include <QObject>
#include <QOpenGLContext>
#include <QQuickWindow>
#include <QSurface>
#include <QVariant>
#include <QtGlobal>

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <sys/system_properties.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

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

namespace {

constexpr int kProbeLines = 400;  // per probing stretch (#2061): a NATIVE start and its watch, with room to spare
constexpr std::size_t kProbePending = 4;  // readbacks in flight; more in one frame are skipped (and said so)
constexpr int kDrawnLuma = 20;            // a texel of a drawn row: brighter than the background (as the #2061 diff)

bool debuggable_app() {
  // Once: the APK's flags do not change while it runs (picture_selftest.cpp's check).
  static const bool debuggable = [] {
    const QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid()) {
      return false;
    }
    const QJniObject info = context.callObjectMethod("getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;");
    constexpr jint kFlagDebuggable = 0x2;  // ApplicationInfo.FLAG_DEBUGGABLE
    return info.isValid() && (info.getField<jint>("flags") & kFlagDebuggable) != 0;
  }();
  return debuggable;
}

void probe_log(const std::string& line) {
  __android_log_write(ANDROID_LOG_INFO, "OVT", line.c_str());
}

// The fence and sync extensions #2061 asks about, of an extension list: the listed ones, or "none".
std::string sync_words(const char* list) {
  if (list == nullptr) {
    return "?";
  }
  std::string out;
  for (const char* name :
       {"GL_OES_EGL_sync", "EGL_KHR_fence_sync", "EGL_KHR_wait_sync", "EGL_ANDROID_native_fence_sync"}) {
    if (std::strstr(list, name) != nullptr) {
      out += out.empty() ? name : std::string(" ") + name;
    }
  }
  return out.empty() ? "none" : out;
}

const char* sync_status(void* gl_sync) {
  if (gl_sync == nullptr) {
    return "none";
  }
  auto* const sync = static_cast<GLsync>(gl_sync);
  if (glIsSync(sync) != GL_TRUE) {
    return "not-a-sync";
  }
  // No GL_SYNC_FLUSH_COMMANDS_BIT and no timeout: asks, does not wait or flush.
  switch (glClientWaitSync(sync, 0, 0)) {
    case GL_ALREADY_SIGNALED:
      return "signaled";
    case GL_CONDITION_SATISFIED:
      return "satisfied";
    case GL_TIMEOUT_EXPIRED:
      return "unsignaled";
    default:
      return "wait-failed";
  }
}

// The luma of texel `i` of RGBA8 bytes.
int luma(const std::vector<unsigned char>& bytes, std::size_t i) {
  return (bytes[(i * 4) + 0] + bytes[(i * 4) + 1] + bytes[(i * 4) + 2]) / 3;
}

// A readback's middle row (`width` texels) and middle column (`height`) as one log field: the row's luma at the six
// patch centres (where the picture fills the width), then the column's drawn (d) and empty (e) rows as run lengths, row
// 0 first (the item's uv (0, 0)), as #2061's comment counts them in the screenshots.
std::string describe_readback(const std::vector<unsigned char>& bytes, int width, int height) {
  const auto row = static_cast<std::size_t>(width);
  std::string out = "row=[";
  for (std::size_t i = 0; i < 6; ++i) {
    out += (i == 0 ? "" : ",") + std::to_string(luma(bytes, row * ((2 * i) + 1) / 12));
  }
  std::string runs;
  int drawn = 0;
  char run = 0;
  int count = 0;
  for (std::size_t y = 0; y < static_cast<std::size_t>(height); ++y) {
    const char now = luma(bytes, row + y) > kDrawnLuma ? 'd' : 'e';
    drawn += now == 'd' ? 1 : 0;
    if (now != run && count > 0) {
      runs += run + std::to_string(count);
      count = 0;
    }
    run = now;
    ++count;
  }
  if (count > 0) {
    runs += run + std::to_string(count);
  }
  return out + "] column drawn=" + std::to_string(drawn) + "/" + std::to_string(height) + " runs=" + runs;
}

const char* str(const unsigned char* gl_string) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): GL returns its strings as GLubyte
  return gl_string != nullptr ? reinterpret_cast<const char*>(gl_string) : "?";
}

}  // namespace

int EmbeddedProbe::level(QRhi* rhi) {
  if (!debuggable_app()) {
    return 0;  // a release APK never reads the property (Reviewer D); debuggable_app() is cached after its first call
  }
  std::array<char, PROP_VALUE_MAX> value{};
  int now = 0;
  if (__system_property_get("debug.ovt.embedded_probe", value.data()) > 0) {
    const std::string v(value.data());
    now = v == "1" ? 1 : (v == "2" ? 2 : 0);
  }
  if (now == 0 && level_ != 0) {
    if (!pending_.empty() && rhi != nullptr && rhi->makeThreadLocalNativeContextCurrent()) {
      collect(true);  // the stretch ends: what is still in flight is read now (the watch is over)
    }
    pending_.clear();  // without Qt's context: its buffers go with it
    lines_ = 0;
  }
  level_ = now;
  return level_;
}

void EmbeddedProbe::readback_not_done(const EmbeddedProbeFrame& frame, const std::string& why) {
  if (line_allowed()) {
    probe_log("OVT: embedded probe readback q=" + std::to_string(frame.qt_frame) + " " + why + " (#2061)");
  }
}

bool EmbeddedProbe::line_allowed() {
  if (lines_ == kProbeLines) {
    probe_log("OVT: embedded probe: " + std::to_string(kProbeLines) +
              " lines, no more until debug.ovt.embedded_probe is cleared (#2061)");
  }
  return lines_++ < kProbeLines;
}

void EmbeddedProbe::note(QRhi* rhi, const EmbeddedProbeFrame& frame) {
  if (level_ == 0 || rhi == nullptr || !rhi->makeThreadLocalNativeContextCurrent()) {
    return;
  }
  collect(false);
  void* context = eglGetCurrentContext();
  if (context != strings_context_ && line_allowed()) {
    strings_context_ = context;
    std::ostringstream line;
    line << "OVT: embedded probe gl context=" << context << " renderer='" << str(glGetString(GL_RENDERER))
         << "' version='" << str(glGetString(GL_VERSION)) << "' gl sync='"
         << sync_words(str(glGetString(GL_EXTENSIONS))) << "' egl sync='"
         << sync_words(eglQueryString(eglGetCurrentDisplay(), EGL_EXTENSIONS)) << "' (#2061)";
    probe_log(line.str());
  }
  if (line_allowed()) {
    std::ostringstream line;
    line << "OVT: embedded probe frame q=" << frame.qt_frame << " source=" << frame.source << " tex=" << frame.texture
         << ' ' << frame.width << 'x' << frame.height << " from_render=" << frame.texture_render
         << " renders=" << frame.surface_render << " gen=" << frame.generation << " sync=" << sync_status(frame.gl_sync)
         << " (#2061)";
    probe_log(line.str());
  }
  if (level_ >= 2 && lines_ < kProbeLines) {
    read_back(frame);  // past the cap nothing would be logged, and its round trips change the timing (Reviewer D)
  }
}

void EmbeddedProbe::read_back(const EmbeddedProbeFrame& frame) {
  if (!frame.rgba8 || frame.texture == 0 || frame.width <= 0 || frame.height <= 0) {
    readback_not_done(frame, "skipped (not an RGBA8 texture)");
    return;
  }
  if (pending_.size() >= kProbePending) {
    readback_not_done(frame, "skipped (" + std::to_string(pending_.size()) + " in flight)");
    return;
  }
  // Qt's GL state that this touches, put back below: QRhi's GLES backend binds its own framebuffers per pass.
  GLint read_fbo = 0;
  GLint pack_buffer = 0;
  GLint pack_alignment = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
  glGetIntegerv(GL_PACK_ALIGNMENT, &pack_alignment);
  GLuint fbo = 0;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, static_cast<GLuint>(frame.texture),
                         0);
  const bool complete = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  Pending p;
  p.frame = frame;
  if (complete) {
    glGenBuffers(1, &p.buffer);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, p.buffer);
    const auto row_bytes = static_cast<GLsizeiptr>(frame.width) * 4;
    const auto column_bytes = static_cast<GLsizeiptr>(frame.height) * 4;
    glBufferData(GL_PIXEL_PACK_BUFFER, row_bytes + column_bytes, nullptr, GL_STREAM_READ);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    // GL's y here counts texture rows from row 0, which the item shows at uv (0, 0) (the top, as picture_host.cpp
    // says).
    glReadPixels(0, frame.height / 2, frame.width, 1, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    // NOLINTNEXTLINE(performance-no-int-to-ptr): an offset into the bound pixel pack buffer, as GL takes it
    glReadPixels(frame.width / 2, 0, 1, frame.height, GL_RGBA, GL_UNSIGNED_BYTE, reinterpret_cast<void*>(row_bytes));
    p.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  }
  glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read_fbo));
  glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(pack_buffer));
  glPixelStorei(GL_PACK_ALIGNMENT, pack_alignment);
  glDeleteFramebuffers(1, &fbo);
  if (!complete || p.fence == nullptr) {
    if (p.buffer != 0) {
      glDeleteBuffers(1, &p.buffer);
    }
    readback_not_done(frame, std::string("failed (framebuffer ") + (complete ? "complete" : "incomplete") +
                                 ", GL error " + std::to_string(glGetError()) + ")");
    return;
  }
  pending_.push_back(p);
}

void EmbeddedProbe::collect(bool all) {
  while (!pending_.empty()) {
    const Pending& p = pending_.front();
    auto* const fence = static_cast<GLsync>(p.fence);
    if (!all && glClientWaitSync(fence, 0, 0) == GL_TIMEOUT_EXPIRED) {
      return;  // in order: a later one cannot be done before this one
    }
    if (all) {
      glClientWaitSync(fence, GL_SYNC_FLUSH_COMMANDS_BIT, GLuint64{1000000000});  // the stretch is over: up to 1 s
    }
    GLint pack_buffer = 0;
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, p.buffer);
    const int w = p.frame.width;
    const int h = p.frame.height;
    const auto size = static_cast<GLsizeiptr>(w + h) * 4;
    const void* mapped = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, size, GL_MAP_READ_BIT);
    std::vector<unsigned char> bytes;
    if (mapped != nullptr) {
      bytes.resize(static_cast<std::size_t>(size));
      std::memcpy(bytes.data(), mapped, bytes.size());
      glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(pack_buffer));
    if (line_allowed()) {
      probe_log("OVT: embedded probe readback q=" + std::to_string(p.frame.qt_frame) + " source=" + p.frame.source +
                " " + (bytes.empty() ? std::string("map failed") : describe_readback(bytes, w, h)) + " (#2061)");
    }
    glDeleteBuffers(1, &p.buffer);
    glDeleteSync(fence);
    pending_.pop_front();
  }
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
