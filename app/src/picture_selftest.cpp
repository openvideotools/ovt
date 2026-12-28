// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.403's on-device self-check; see picture_selftest.h. Compiled only into Android builds with PictureHost, and
// guarded as well, because the macOS clang-tidy job parses every changed file under app/ without Android headers.

#if defined(__ANDROID__)

#include "picture_selftest.h"

#include <rhi/qrhi.h>
#include <sys/system_properties.h>
#include <unistd.h>
#include <QColor>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QJniObject>
#include <QLatin1String>
#include <QObject>
#include <QPoint>
#include <QQuickGraphicsConfiguration>
#include <QQuickRenderControl>
#include <QQuickRenderTarget>
#include <QQuickWindow>
#include <QRect>
#include <QSize>
#include <QStringList>
#include <QTimer>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "ovt/render/overlay_set.h"
#include "ovt/render/video_surface.h"
#include "ovt_model_generated.h"
#include "picture_frame.h"
#include "picture_host.h"
#include "picture_overlays.h"
#include "surface/output_download.h"  // ovt::render::detail::download_output (exported)

namespace ovt::app {

// ISSUE-1784 DIAGNOSTICS (defined in picture_host.cpp; patch for the Mini only, never merged).
namespace diag1784 {
extern bool g_triangle_list;
extern QRhiReadbackResult* g_item_readback;
extern QRhiReadbackResult* g_src_readback;
extern QRhi* g_rhi;
extern bool g_log_contexts;
}  // namespace diag1784

namespace {

constexpr int kAt2Frames = 300;
constexpr int kAt2Width = 320;
constexpr int kAt2Height = 180;
constexpr int kAt4Width = 320;  // whole 64x64 CTUs
constexpr int kAt4Height = 192;
constexpr int kStartDelayMs = 3000;  // after QtQuickView's window is up

bool enabled() {
  std::array<char, PROP_VALUE_MAX> value{};
  if (__system_property_get("debug.ovt.picture_selftest", value.data()) <= 0 || std::string(value.data()) != "1") {
    return false;
  }
  // Debuggable APKs only: the release APKs never run it, whatever the property says.
  const QJniObject context = QNativeInterface::QAndroidApplication::context();
  if (!context.isValid()) {
    return false;
  }
  const QJniObject info = context.callObjectMethod("getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;");
  constexpr jint kFlagDebuggable = 0x2;  // ApplicationInfo.FLAG_DEBUGGABLE
  return info.isValid() && (info.getField<jint>("flags") & kFlagDebuggable) != 0;
}

ovt_ColorDescription bt709_limited_420(std::uint8_t bit_depth) {
  ovt_ColorDescription color{};
  color.bit_depth = bit_depth;
  color.chroma_format = 1;
  color.primaries = 1;
  color.transfer = 1;
  color.matrix = 1;
  color.full_range = 0;
  color.chroma_siting = 1;
  return color;
}

// A 4:2:0 limited BT.709 picture of the given bit depth with luma luma(x, y) and neutral chroma.
template <typename Luma>
std::shared_ptr<PictureFrame> make_frame(int w, int h, std::uint8_t bit_depth, Luma luma) {
  auto frame =
      make_picture_frame(static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h), bt709_limited_420(bit_depth));
  for (std::uint32_t y = 0; y < static_cast<std::uint32_t>(h); ++y) {
    for (std::uint32_t x = 0; x < static_cast<std::uint32_t>(w); ++x) {
      frame->set(0, x, y, luma(x, y));
    }
  }
  const std::uint32_t neutral = 1U << (bit_depth - 1U);
  for (std::size_t plane = 1; plane < 3; ++plane) {
    const ovt::render::PlaneData& p = frame->picture.planes[plane];
    for (std::uint32_t y = 0; y < p.height; ++y) {
      for (std::uint32_t x = 0; x < p.width; ++x) {
        frame->set(plane, x, y, neutral);
      }
    }
  }
  return frame;
}

// Frame 0 of sdr709_ramp.mp4 (tests/corpora/patterns/sdr709_ramp.expected.json, which the APK does not carry):
// 1920x1080, code(x) = round(876 * x / 1919 + 64) on every row.
std::shared_ptr<PictureFrame> sdr709_ramp_frame0() {
  return make_frame(1920, 1080, 10, [](std::uint32_t x, std::uint32_t /*y*/) {
    return static_cast<std::uint32_t>(std::lround((876.0 * x / 1919.0) + 64.0));
  });
}

// Picture `f` of AT2: 8-bit diagonal stripes that move with f, so every picture differs from the one before
// everywhere along the stripes. 8-bit, because the fence path does not depend on the bit depth and GLES 3.0 GPUs
// without EXT_texture_norm16 (the SwiftShader emulator of CI among them) cannot sample 10-bit planes.
std::shared_ptr<PictureFrame> at2_frame(int f) {
  return make_frame(kAt2Width, kAt2Height, 8, [f](std::uint32_t x, std::uint32_t y) {
    return 16U + (((x * 3U) + (y * 5U) + (static_cast<std::uint32_t>(f) * 29U)) % 220U);
  });
}

// Pixels whose R, G or B differs by more than 1 (as WI-1.405's desktop test; alpha is the scene graph's).
std::size_t differing_pixels(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
  if (a.size() != b.size()) {
    return a.size() / 4;
  }
  std::size_t n = 0;
  for (std::size_t i = 0; i + 3 < a.size(); i += 4) {
    for (std::size_t c = 0; c < 3; ++c) {
      if (std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])) > 1) {
        ++n;
        break;
      }
    }
  }
  return n;
}

// The libplacebo download of a picture rendered 1:1 by an Interop::None surface (the surface's own Vulkan device).
class Reference {
 public:
  bool init(int w, int h, std::string& why) {
    surface_ = ovt::render::VideoSurface::create("selftest-reference");
    ovt::render::DisplayTarget target;
    target.width = w;
    target.height = h;
    if (!surface_->init(target)) {
      why = std::string(surface_->last_error());
      return false;
    }
    w_ = w;
    h_ = h;
    return true;
  }

  std::vector<std::uint8_t> pixels(const PictureFrame& frame, bool dither) {
    surface_->set_frame(frame.picture);
    ovt::render::ViewState view;
    view.zoom = 1.0;
    view.pan_x = w_ / 2.0;
    view.pan_y = h_ / 2.0;
    view.dither = dither;
    surface_->render(view);
    ovt::render::detail::OutputPixels px;
    if (!ovt::render::detail::download_output(*surface_, px) || px.texel_bytes != 4) {
      return {};
    }
    return px.bytes;
  }

 private:
  std::unique_ptr<ovt::render::VideoSurface> surface_;
  int w_ = 0;
  int h_ = 0;
};

// A QQuickWindow holding one PictureHost, rendered into a texture through QQuickRenderControl on this thread (the
// app's own window renders on Qt Quick's render thread with another context, so the two do not meet).
class Harness {
 public:
  Harness() = default;
  Harness(const Harness&) = delete;
  Harness& operator=(const Harness&) = delete;
  Harness(Harness&&) = delete;
  Harness& operator=(Harness&&) = delete;
  ~Harness() {
    window_.reset();  // the item and its renderer first, before the render target
    rp_.reset();
    rt_.reset();
    tex_.reset();
  }

  bool init(QSize size, std::string& why, bool no_depth_2d = false) {
    window_ = std::make_unique<QQuickWindow>(&control_);
    window_->setColor(QColor(0x00, 0xFF, 0x00));
    if (no_depth_2d) {  // ISSUE-1784 DIAGNOSTICS: no depth buffer for 2D, so no _qt_order attribute
      QQuickGraphicsConfiguration config = window_->graphicsConfiguration();
      config.setDepthBufferFor2D(false);
      window_->setGraphicsConfiguration(config);
    }
    if (!control_.initialize()) {
      why = "QQuickRenderControl::initialize failed";
      return false;
    }
    rhi_ = control_.rhi();
    tex_.reset(
        rhi_->newTexture(QRhiTexture::RGBA8, size, 1, QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
    rt_.reset(tex_->create() ? rhi_->newTextureRenderTarget({QRhiColorAttachment(tex_.get())}) : nullptr);
    if (rt_ == nullptr) {
      why = "could not create the render target texture";
      return false;
    }
    rp_.reset(rt_->newCompatibleRenderPassDescriptor());
    rt_->setRenderPassDescriptor(rp_.get());
    if (!rt_->create()) {
      why = "could not create the render target";
      return false;
    }
    // One window pixel per texel, whatever the screen's density (2.625 on the emulators): at the screen's ratio Qt
    // Quick renders the item larger and the scene graph scales it down into the texture, which blurs every picture
    // (the desktop test sets QT_SCALE_FACTOR=1 for the same reason).
    QQuickRenderTarget target = QQuickRenderTarget::fromRhiRenderTarget(rt_.get());
    target.setDevicePixelRatio(1.0);
    window_->setRenderTarget(target);
    window_->setGeometry(0, 0, size.width(), size.height());
    window_->contentItem()->setSize(size);
    host_ = new PictureHost(window_->contentItem());  // NOLINT(cppcoreguidelines-owning-memory): the item owns it
    host_->setSize(size);
    // The item's colour buffer follows the screen's density, not the render target's ratio: pin it to the target's
    // pixel size so the scene graph draws it 1:1 instead of scaling it down (which blurs AT2's stripes).
    host_->setFixedColorBufferWidth(size.width());
    host_->setFixedColorBufferHeight(size.height());
    size_ = size;
    return true;
  }

  // Renders one frame and returns its RGBA8 pixels, top row first (empty on a failed readback).
  std::vector<std::uint8_t> frame() {
    QCoreApplication::processEvents();
    control_.polishItems();
    control_.beginFrame();
    control_.sync();
    control_.render();
    QRhiReadbackResult result;
    QRhiResourceUpdateBatch* rub = rhi_->nextResourceUpdateBatch();
    rub->readBackTexture(QRhiReadbackDescription(tex_.get()), &result);
    control_.commandBuffer()->resourceUpdate(rub);
    control_.endFrame();  // an offscreen frame waits for the GPU, so the readback is complete
    QCoreApplication::processEvents();
    if (result.pixelSize != size_) {
      return {};
    }
    std::vector<std::uint8_t> pixels(result.data.cbegin(), result.data.cend());
    if (rhi_->isYUpInFramebuffer()) {
      // OpenGL reads a render target back bottom row first; the reference is top row first. AT1's ramp (constant
      // down each column) does not show the difference, AT2's diagonal stripes do.
      const auto row = static_cast<std::size_t>(size_.width()) * 4U;
      const auto rows = static_cast<std::size_t>(size_.height());
      for (std::size_t y = 0; y < rows / 2; ++y) {
        std::swap_ranges(pixels.begin() + static_cast<std::ptrdiff_t>(y * row),
                         pixels.begin() + static_cast<std::ptrdiff_t>((y + 1) * row),
                         pixels.begin() + static_cast<std::ptrdiff_t>((rows - 1 - y) * row));
      }
    }
    return pixels;
  }

  [[nodiscard]] PictureHost& host() const { return *host_; }
  [[nodiscard]] QRhi* rhi() const { return rhi_; }
  [[nodiscard]] QQuickWindow* window() const { return window_.get(); }
  [[nodiscard]] bool y_up_ndc() const { return rhi_ != nullptr && rhi_->isYUpInNDC(); }
  [[nodiscard]] bool y_up_fb() const { return rhi_ != nullptr && rhi_->isYUpInFramebuffer(); }
  [[nodiscard]] QString backend() const {
    return rhi_ != nullptr ? QString::fromLatin1(rhi_->backendName()) : QString();
  }
  // GL_RENDERER on the GLES backend; tells a software rasteriser (SwiftShader) from a GPU in the log.
  [[nodiscard]] QString device() const {
    return rhi_ != nullptr ? QString::fromUtf8(rhi_->driverInfo().deviceName) : QString();
  }

 private:
  QQuickRenderControl control_;
  std::unique_ptr<QQuickWindow> window_;
  QRhi* rhi_ = nullptr;
  PictureHost* host_ = nullptr;
  std::unique_ptr<QRhiTexture> tex_;
  std::unique_ptr<QRhiTextureRenderTarget> rt_;
  std::unique_ptr<QRhiRenderPassDescriptor> rp_;
  QSize size_;
};

// The first bad frame of AT2: three RGBA samples of each render, so a log tells a blank, shifted or mis-converted
// picture apart.
void log_first_bad(int f, const std::vector<std::uint8_t>& shown, const std::vector<std::uint8_t>& expected,
                   const QString& error) {
  const auto texel = [](const std::vector<std::uint8_t>& px, int x, int y) {
    const std::size_t i = ((static_cast<std::size_t>(y) * kAt2Width) + static_cast<std::size_t>(x)) * 4U;
    if (i + 3 >= px.size()) {
      return QStringLiteral("-");
    }
    return QStringLiteral("%1,%2,%3,%4").arg(px[i]).arg(px[i + 1]).arg(px[i + 2]).arg(px[i + 3]);
  };
  QString line;
  for (const auto& [x, y] :
       {std::pair{0, 0}, std::pair{kAt2Width / 2, kAt2Height / 2}, std::pair{kAt2Width - 1, kAt2Height - 1}}) {
    line +=
        QStringLiteral(" (%1,%2) shown=%3 expected=%4").arg(x).arg(y).arg(texel(shown, x, y), texel(expected, x, y));
  }
  qInfo("OVT: picture-selftest AT2 first_bad=%d shown_bytes=%zu expected_bytes=%zu error=\"%s\"%s", f, shown.size(),
        expected.size(), qPrintable(error), qPrintable(line));
}

// libovt-render writes libplacebo's messages to stderr, which Android discards. The self-check routes them to logcat
// (as "OVT-stderr: ..." lines) so a failed run says why.
void route_stderr_to_logcat() {
  std::array<int, 2> fds{};
  if (pipe(fds.data()) != 0) {
    return;
  }
  static_cast<void>(std::setvbuf(stderr, nullptr, _IOLBF, 0));
  if (dup2(fds[1], STDERR_FILENO) < 0) {
    close(fds[0]);
    close(fds[1]);
    return;
  }
  close(fds[1]);
  std::thread([fd = fds[0]] {
    std::array<char, 1024> buf{};
    std::string pending;
    for (ssize_t n = read(fd, buf.data(), buf.size()); n > 0; n = read(fd, buf.data(), buf.size())) {
      pending.append(buf.data(), static_cast<std::size_t>(n));
      for (std::size_t eol = pending.find('\n'); eol != std::string::npos; eol = pending.find('\n')) {
        qInfo("OVT-stderr: %s", pending.substr(0, eol).c_str());
        pending.erase(0, eol + 1);
      }
    }
  }).detach();
}

void fail(int at, const std::string& why) {
  qInfo("OVT: picture-selftest AT%d result=FAIL reason=\"%s\"", at, why.c_str());
}

// ISSUE-1784: where `shown` differs from `expected` (both top row first, w x h RGBA8): above or below the diagonal
// from the bottom-left to the top-right corner (the shared edge of the item quad's two triangles), plus the colours at
// the centre of each triangle and at the four corners.
void log_1784(const char* what, const std::vector<std::uint8_t>& shown, const std::vector<std::uint8_t>& expected,
              int w, int h) {
  if (shown.size() != expected.size() || shown.empty()) {
    qInfo("OVT: picture-selftest diag1784 %s bytes=%zu expected_bytes=%zu (no comparison)", what, shown.size(),
          expected.size());
    return;
  }
  std::size_t upper = 0;
  std::size_t lower = 0;
  std::size_t upper_total = 0;
  std::size_t lower_total = 0;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const std::size_t i =
          ((static_cast<std::size_t>(y) * static_cast<std::size_t>(w)) + static_cast<std::size_t>(x)) * 4U;
      bool bad = false;
      for (std::size_t c = 0; c < 3; ++c) {
        bad = bad || std::abs(static_cast<int>(shown[i + c]) - static_cast<int>(expected[i + c])) > 1;
      }
      // Above the BL-TR diagonal: x / w + y / h < 1.
      const bool is_upper = static_cast<long>(x) * h + static_cast<long>(y) * w < static_cast<long>(w) * h;
      (is_upper ? upper_total : lower_total) += 1;
      (is_upper ? upper : lower) += bad ? 1 : 0;
    }
  }
  const auto texel = [&](const std::vector<std::uint8_t>& px, int x, int y) {
    const std::size_t i =
        ((static_cast<std::size_t>(y) * static_cast<std::size_t>(w)) + static_cast<std::size_t>(x)) * 4U;
    return QStringLiteral("%1,%2,%3,%4").arg(px[i]).arg(px[i + 1]).arg(px[i + 2]).arg(px[i + 3]);
  };
  QString samples;
  for (const auto& [name, x, y] :
       {std::tuple{"upper", w / 4, h / 4}, std::tuple{"lower", (3 * w) / 4, (3 * h) / 4}, std::tuple{"tl", 1, 1},
        std::tuple{"tr", w - 2, 1}, std::tuple{"bl", 1, h - 2}, std::tuple{"br", w - 2, h - 2}}) {
    samples += QStringLiteral(" %1=%2/exp%3").arg(QLatin1String(name), texel(shown, x, y), texel(expected, x, y));
  }
  qInfo("OVT: picture-selftest diag1784 %s list=%d differ_upper=%zu/%zu differ_lower=%zu/%zu%s", what,
        diag1784::g_triangle_list ? 1 : 0, upper, upper_total, lower, lower_total, qPrintable(samples));
}

std::vector<std::uint8_t> readback_rows(const QRhiReadbackResult& r, bool flip) {
  std::vector<std::uint8_t> px(r.data.cbegin(), r.data.cend());
  const auto row = static_cast<std::size_t>(r.pixelSize.width()) * 4U;
  const auto rows = static_cast<std::size_t>(r.pixelSize.height());
  if (flip && px.size() == row * rows) {
    for (std::size_t y = 0; y < rows / 2; ++y) {
      std::swap_ranges(px.begin() + static_cast<std::ptrdiff_t>(y * row),
                       px.begin() + static_cast<std::ptrdiff_t>((y + 1) * row),
                       px.begin() + static_cast<std::ptrdiff_t>((rows - 1 - y) * row));
    }
  }
  return px;
}

// ISSUE-1784 (DIAGNOSTICS, do not merge): the GL state of the current (Qt's) context that a draw of a non-indexed
// 4-vertex strip depends on and that QRhi's GLES backend may assume it set itself.
void log_gl_state(const char* what) {
  const auto geti = [](GLenum e) {
    GLint v = -1;
    glGetIntegerv(e, &v);
    return static_cast<int>(v);
  };
  std::array<GLint, 4> vp{};
  glGetIntegerv(GL_VIEWPORT, vp.data());
  std::array<GLint, 4> sc{};
  glGetIntegerv(GL_SCISSOR_BOX, sc.data());
  QString attribs;
  const int n = std::min(geti(GL_MAX_VERTEX_ATTRIBS), 8);
  for (int i = 0; i < n; ++i) {
    GLint enabled = -1;
    GLint divisor = -1;
    GLint buffer = -1;
    GLint size = -1;
    GLint stride = -1;
    glGetVertexAttribiv(static_cast<GLuint>(i), GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled);
    glGetVertexAttribiv(static_cast<GLuint>(i), GL_VERTEX_ATTRIB_ARRAY_DIVISOR, &divisor);
    glGetVertexAttribiv(static_cast<GLuint>(i), GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &buffer);
    glGetVertexAttribiv(static_cast<GLuint>(i), GL_VERTEX_ATTRIB_ARRAY_SIZE, &size);
    glGetVertexAttribiv(static_cast<GLuint>(i), GL_VERTEX_ATTRIB_ARRAY_STRIDE, &stride);
    attribs +=
        QStringLiteral(" a%1=e%2/d%3/b%4/s%5/st%6").arg(i).arg(enabled).arg(divisor).arg(buffer).arg(size).arg(stride);
  }
  qInfo(
      "OVT: picture-selftest diag1784 gl %s ctx=%p vao=%d array_buf=%d elem_buf=%d program=%d fbo=%d "
      "prim_restart=%d scissor=%d box=%d,%d,%d,%d viewport=%d,%d,%d,%d cull=%d cull_mode=0x%x front=0x%x "
      "discard=%d blend=%d depth=%d stencil=%d tf_active=%d unpack_buf=%d err=0x%x%s",
      what, static_cast<void*>(eglGetCurrentContext()), geti(GL_VERTEX_ARRAY_BINDING), geti(GL_ARRAY_BUFFER_BINDING),
      geti(GL_ELEMENT_ARRAY_BUFFER_BINDING), geti(GL_CURRENT_PROGRAM), geti(GL_DRAW_FRAMEBUFFER_BINDING),
      glIsEnabled(GL_PRIMITIVE_RESTART_FIXED_INDEX) ? 1 : 0, glIsEnabled(GL_SCISSOR_TEST) ? 1 : 0, sc[0], sc[1], sc[2],
      sc[3], vp[0], vp[1], vp[2], vp[3], glIsEnabled(GL_CULL_FACE) ? 1 : 0,
      static_cast<unsigned>(geti(GL_CULL_FACE_MODE)), static_cast<unsigned>(geti(GL_FRONT_FACE)),
      glIsEnabled(GL_RASTERIZER_DISCARD) ? 1 : 0, glIsEnabled(GL_BLEND) ? 1 : 0, glIsEnabled(GL_DEPTH_TEST) ? 1 : 0,
      glIsEnabled(GL_STENCIL_TEST) ? 1 : 0, geti(GL_TRANSFORM_FEEDBACK_ACTIVE), geti(GL_PIXEL_UNPACK_BUFFER_BINDING),
      static_cast<unsigned>(glGetError()), qPrintable(attribs));
}

// GL ES 3.0 defaults for the state above (what a fresh context has); QRhi sets what it draws with itself.
void reset_gl_state() {
  glBindVertexArray(0);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
  glDisable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_CULL_FACE);
  glDisable(GL_RASTERIZER_DISCARD);
  GLint n = 0;
  glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &n);
  for (GLint i = 0; i < n; ++i) {
    glVertexAttribDivisor(static_cast<GLuint>(i), 0);
    glDisableVertexAttribArray(static_cast<GLuint>(i));
  }
}

// ISSUE-1784 (DIAGNOSTICS, do not merge): AT1 once more with three readbacks (the window, the PictureHost item's own
// colour buffer, the surface's output texture), the item's quad drawn as a 4-vertex strip or a 6-vertex list.
// hook 0: nothing more. hook 1: at the start of the window's main pass (before Qt composites the item), flush QRhi
// (beginExternalCommands: the item's pass has run), log Qt's GL state and end the external section, which makes QRhi
// forget the state it believes is set. hook 2: as 1, and also set that state back to the GL ES defaults. hook 3: only
// log the state there, with no flush (QRhi's GLES backend runs its commands at endFrame, so this is the state the
// previous frame and our own calls on Qt's context left). hooks 4 and 5: as 1, and also only disable
// GL_PRIMITIVE_RESTART_FIXED_INDEX (4) or only vertex attribute array 7, Qt's _qt_order (5). hook 6: no hook, but a
// window without the 2D depth buffer (QQuickGraphicsConfiguration::setDepthBufferFor2D(false)): no _qt_order at all.
void run_at1_diag(const std::shared_ptr<PictureFrame>& frame, const std::vector<std::uint8_t>& expected, bool list,
                  int hook = 0) {
  const int w = static_cast<int>(frame->picture.coded_width);
  const int h = static_cast<int>(frame->picture.coded_height);
  diag1784::g_triangle_list = list;  // latched when the renderer creates its vertex buffer
  Harness harness;
  std::string why;
  if (!harness.init(QSize(w, h), why, hook == 6)) {
    qInfo("OVT: picture-selftest diag1784 list=%d harness failed: %s", list ? 1 : 0, why.c_str());
    diag1784::g_triangle_list = false;
    return;
  }
  harness.host().set_picture(frame);
  static_cast<void>(harness.frame());
  harness.host().update();
  QRhiReadbackResult item_rb;
  QRhiReadbackResult src_rb;
  diag1784::g_rhi = harness.rhi();
  diag1784::g_item_readback = &item_rb;
  diag1784::g_src_readback = &src_rb;
  diag1784::g_log_contexts = true;
  QMetaObject::Connection hooked;
  if (hook != 0 && hook != 6) {
    QQuickWindow* win = harness.window();
    hooked = QObject::connect(
        win, &QQuickWindow::beforeRenderPassRecording, win,
        [win, hook] {
          if (hook == 3) {
            log_gl_state("before-composite(no-flush)");
            return;
          }
          win->beginExternalCommands();
          log_gl_state(hook == 2   ? "before-composite(reset)"
                       : hook == 4 ? "before-composite(no-restart)"
                       : hook == 5 ? "before-composite(no-attrib7)"
                                   : "before-composite");
          if (hook == 2) {
            reset_gl_state();
          } else if (hook == 4) {
            glDisable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
          } else if (hook == 5) {
            glDisableVertexAttribArray(7);
          }
          win->endExternalCommands();
        },
        Qt::DirectConnection);
  }
  const std::vector<std::uint8_t> shown = harness.frame();
  if (hooked) {
    QObject::disconnect(hooked);
  }
  diag1784::g_log_contexts = false;
  diag1784::g_item_readback = nullptr;
  diag1784::g_src_readback = nullptr;
  diag1784::g_rhi = nullptr;
  diag1784::g_triangle_list = false;
  qInfo(
      "OVT: picture-selftest diag1784 list=%d hook=%d backend=%s device=\"%s\" ndc_y_up=%d fb_y_up=%d item=%dx%d "
      "src=%dx%d",
      list ? 1 : 0, hook, qPrintable(harness.backend()), qPrintable(harness.device()), harness.y_up_ndc() ? 1 : 0,
      harness.y_up_fb() ? 1 : 0, item_rb.pixelSize.width(), item_rb.pixelSize.height(), src_rb.pixelSize.width(),
      src_rb.pixelSize.height());
  log_1784("window", shown, expected, w, h);
  log_1784("item", readback_rows(item_rb, harness.y_up_fb()), expected, w, h);
  log_1784("item-noflip", readback_rows(item_rb, false), expected, w, h);
  log_1784("src", readback_rows(src_rb, false), expected, w, h);
  log_1784("src-flip", readback_rows(src_rb, true), expected, w, h);
}

// AT1: the Qt Quick window showing frame 0 of sdr709_ramp equals the Interop::None render within 0.1 %.
void run_at1() {
  const std::shared_ptr<PictureFrame> frame = sdr709_ramp_frame0();
  const int w = static_cast<int>(frame->picture.coded_width);
  const int h = static_cast<int>(frame->picture.coded_height);
  Harness harness;
  std::string why;
  if (!harness.init(QSize(w, h), why)) {
    fail(1, why);
    return;
  }
  harness.host().set_picture(frame);
  static_cast<void>(harness.frame());
  harness.host().update();  // the renderer's stats reach the item in the next synchronize()
  const std::vector<std::uint8_t> shown = harness.frame();
  const QString interop = harness.host().interop();
  Reference reference;
  if (!reference.init(w, h, why)) {
    fail(1, "reference surface: " + why);
    return;
  }
  const std::vector<std::uint8_t> expected = reference.pixels(*frame, true);
  const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
  const std::size_t differ = differing_pixels(shown, expected);
  const bool pass = !shown.empty() && !expected.empty() && interop == QStringLiteral("gl-texture") &&
                    harness.host().last_error().isEmpty() && differ * 1000 <= total;
  qInfo(
      "OVT: picture-selftest AT1 backend=%s device=\"%s\" interop=%s size=%dx%d differ=%zu/%zu error=\"%s\" "
      "result=%s",
      qPrintable(harness.backend()), qPrintable(harness.device()), qPrintable(interop), w, h, differ, total,
      qPrintable(harness.host().last_error()), pass ? "PASS" : "FAIL");
  if (!pass && !shown.empty() && !expected.empty()) {
    // ISSUE-1784: where the failing pixels are, with the item's quad as the usual strip and as a triangle list.
    run_at1_diag(frame, expected, false);
    run_at1_diag(frame, expected, true);
    run_at1_diag(frame, expected, false, 3);
    run_at1_diag(frame, expected, false, 1);
    run_at1_diag(frame, expected, false, 2);
    run_at1_diag(frame, expected, false, 4);
    run_at1_diag(frame, expected, false, 5);
    run_at1_diag(frame, expected, false, 6);
  }
}

// AT2: 300 pictures through the fence path; every presented frame equals its Interop::None render (dither off in
// both, so the two renders are deterministic).
void run_at2() {
  Harness harness;
  std::string why;
  if (!harness.init(QSize(kAt2Width, kAt2Height), why)) {
    fail(2, why);
    return;
  }
  Reference reference;
  if (!reference.init(kAt2Width, kAt2Height, why)) {
    fail(2, "reference surface: " + why);
    return;
  }
  harness.host().set_dither(false);
  int bad = 0;
  int exact = 0;
  int first_bad = -1;
  std::size_t worst = 0;
  for (int f = 0; f < kAt2Frames; ++f) {
    const std::shared_ptr<PictureFrame> frame = at2_frame(f);
    harness.host().set_picture(frame);
    const std::vector<std::uint8_t> shown = harness.frame();
    const std::vector<std::uint8_t> expected = reference.pixels(*frame, false);
    const std::size_t differ = expected.empty() ? shown.size() / 4 : differing_pixels(shown, expected);
    if (shown.empty() || differ != 0) {
      ++bad;
      if (first_bad < 0) {
        log_first_bad(f, shown, expected, harness.host().last_error());
      }
      first_bad = first_bad < 0 ? f : first_bad;
      worst = differ > worst ? differ : worst;
    } else if (shown == expected) {
      ++exact;
    }
  }
  const QString interop = harness.host().interop();
  const bool pass = bad == 0 && interop == QStringLiteral("gl-texture");
  qInfo(
      "OVT: picture-selftest AT2 device=\"%s\" interop=%s frames=%d rendered=%d bad=%d first_bad=%d worst_differ=%zu "
      "exact=%d gl_finish=%s result=%s",
      qPrintable(harness.device()), qPrintable(interop), kAt2Frames, harness.host().frames_rendered(), bad, first_bad,
      worst, exact, qEnvironmentVariableIsSet("OVT_RENDER_GL_FINISH") ? "1" : "0", pass ? "PASS" : "FAIL");
}

// AT4 of WI-A.408 (Spec rc126 (#1530)): a FrameAnalysis of 64x64 CTUs split into 32x32 CUs, intra and inter in a
// checkerboard, with a QP each and deblocking edges on the CU boundaries, so that the fill (prediction tint, QP
// heatmap), lines (CTU and CU grids) and misc (deblocking edges, probe, selection) passes all have something to draw.
std::shared_ptr<const std::vector<std::uint8_t>> at4_analysis(int w, int h) {
  namespace fb = ovt::fb;
  auto fa = std::make_unique<fb::FrameAnalysisT>();
  fa->schema_version = 1;
  fa->plugin_id = "ovt.selftest";
  auto grid = std::make_unique<fb::CellGridT>();
  grid->cells_w = static_cast<std::uint32_t>((w + 3) / 4);
  grid->cells_h = static_cast<std::uint32_t>((h + 3) / 4);
  fa->grid = std::move(grid);
  const auto block = [&fa](std::int32_t parent, fb::BlockKind kind, const fb::Rect& r, std::uint8_t level) {
    auto b = std::make_unique<fb::BlockT>();
    b->id = static_cast<std::uint32_t>(fa->blocks.size());
    b->parent = parent;
    b->kind = kind;
    b->rect = std::make_unique<fb::Rect>(r);
    b->level = level;
    if (parent >= 0) {
      fa->blocks[static_cast<std::size_t>(parent)]->children.push_back(b->id);
    }
    fb::BlockT& ref = *b;
    fa->blocks.push_back(std::move(b));
    return &ref;
  };
  block(-1, fb::BlockKind::Other, fb::Rect(0, 0, w, h), 0);
  for (std::int32_t y = 0; y < h; y += 64) {
    for (std::int32_t x = 0; x < w; x += 64) {
      const auto ctu = static_cast<std::int32_t>(block(0, fb::BlockKind::CTU, fb::Rect(x, y, 64, 64), 1)->id);
      for (std::int32_t dy = 0; dy < 64; dy += 32) {
        for (std::int32_t dx = 0; dx < 64; dx += 32) {
          fb::BlockT* cu = block(ctu, fb::BlockKind::CU, fb::Rect(x + dx, y + dy, 32, 32), 2);
          cu->pred = ((x + dx + y + dy) / 32) % 2 == 0 ? fb::PredKind::Intra : fb::PredKind::Inter;
          cu->qp = static_cast<std::int16_t>(20 + (((x + dx) / 32 + (y + dy) / 32) % 20));
          if (cu->pred == fb::PredKind::Inter) {
            // WI-A.408b: one L0 vector per inter CU, 16 samples to the right of its centre.
            auto mv = std::make_unique<fb::MotionVectorT>();
            mv->block_id = cu->id;
            mv->rect = std::make_unique<fb::Rect>(*cu->rect);
            mv->mv_x = 16 * 16;  // 1/16 luma samples
            fa->mvs.push_back(std::move(mv));
          }
        }
      }
    }
  }
  fb::CellGridT& cells = *fa->grid;
  for (std::uint32_t cy = 0; cy < cells.cells_h; ++cy) {
    for (std::uint32_t cx = 0; cx < cells.cells_w; ++cx) {
      // The leaf CU over this cell: CTUs in raster order after the root, four CUs (raster order) after each.
      const std::uint32_t ctus_w = (cells.cells_w + 15) / 16;
      const std::uint32_t ctu = ((cy / 16) * ctus_w) + (cx / 16);
      const std::uint32_t id = 1 + (ctu * 5) + 1 + (((cy / 8) % 2) * 2) + ((cx / 8) % 2);
      const fb::BlockT& cu = *fa->blocks.at(id);
      cells.block_id.push_back(id);
      cells.pred.push_back(static_cast<std::uint8_t>(cu.pred));
      cells.qp.push_back(cu.qp);
      cells.deblock_bs_v.push_back(cx % 8 == 0 ? 2 : 0);
      cells.deblock_bs_h.push_back(cy % 8 == 0 ? 2 : 0);
    }
  }
  flatbuffers::FlatBufferBuilder fbb;
  fb::FinishFrameAnalysisBuffer(fbb, fb::FrameAnalysis::Pack(fbb, fa.get()));
  const std::span<const std::uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  return std::make_shared<const std::vector<std::uint8_t>>(bytes.begin(), bytes.end());
}

// The overlay snapshot the host reads; set() bumps the revision, so the renderer rebuilds the set in synchronize().
class SelftestOverlays final : public QObject, public OverlaySnapshotSource {
 public:
  [[nodiscard]] OverlaySnapshot overlay_snapshot() const override { return snapshot_; }
  void set(ovt::render::OverlayConfig config, std::shared_ptr<const std::vector<std::uint8_t>> analysis) {
    snapshot_.config = config;
    snapshot_.analysis = std::move(analysis);
    ++snapshot_.revision;
  }

 private:
  OverlaySnapshot snapshot_;
};

// The pass names of RND-0080 (video_surface_impl.cpp), by OverlayPass bit index.
QString pass_names(quint32 bits) {
  static constexpr std::array<const char*, ovt::render::kOverlayPassCount> kNames = {"fill",   "lines",  "misc",
                                                                                     "arrows", "labels", "id buffer"};
  QStringList names;
  for (std::size_t i = 0; i < kNames.size(); ++i) {
    if ((bits & (1U << i)) != 0) {
      names << QString::fromLatin1(kNames.at(i));
    }
  }
  return names.isEmpty() ? QStringLiteral("none") : names.join(QLatin1Char(','));
}

// Whether `a` and `b` differ by more than 2 in R, G or B anywhere in the texels within `r` of (x, y) (RGBA, top row
// first): the 3x3 around it by default.
bool differs_near(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b, int x, int y, int r = 1) {
  if (a.size() != b.size() || a.empty()) {
    return false;
  }
  for (int dy = -r; dy <= r; ++dy) {
    for (int dx = -r; dx <= r; ++dx) {
      const int px = std::clamp(x + dx, 0, kAt4Width - 1);
      const int py = std::clamp(y + dy, 0, kAt4Height - 1);
      const std::size_t i = ((static_cast<std::size_t>(py) * kAt4Width) + static_cast<std::size_t>(px)) * 4U;
      for (std::size_t c = 0; c < 3; ++c) {
        if (std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])) > 2) {
          return true;
        }
      }
    }
  }
  return false;
}

// AT4: with the overlays on, a shown frame raises no renderer error (RND-0002), no overlay pass is unavailable
// (RND-0080; the id buffer is drawn with every overlay frame), and each pass visibly draws: against the same frame with
// no overlay, the fill-only render differs inside a CU, the lines-only render on a CTU grid line, the misc-only render
// on the selection's edge, the arrows-only render on an arrow's shaft and the labels-only render around a CU's QP
// label (passes fail lazily, so a frame alone proves nothing). Only the measurements stay allowed (#1534, WI-A.409).
void run_at4() {
  const std::shared_ptr<PictureFrame> frame =
      make_frame(kAt4Width, kAt4Height, 8, [](std::uint32_t x, std::uint32_t y) { return 16U + ((x + y) % 220U); });
  Harness harness;
  std::string why;
  if (!harness.init(QSize(kAt4Width, kAt4Height), why)) {
    fail(4, why);
    return;
  }
  using ovt::render::OverlayLayer;
  const auto layers = [](std::initializer_list<OverlayLayer> list) {
    std::uint32_t bits = 0;
    for (const OverlayLayer l : list) {
      bits |= static_cast<std::uint32_t>(l);
    }
    return bits;
  };
  const std::shared_ptr<const std::vector<std::uint8_t>> analysis = at4_analysis(kAt4Width, kAt4Height);
  SelftestOverlays overlays;
  harness.host().set_overlay_source(&overlays);
  harness.host().set_picture(frame);
  // Renders the frame with `bits` (and the selection when `selection`), twice: stats reach the item one frame late.
  const auto render = [&](std::uint32_t bits, bool selection) {
    ovt::render::OverlayConfig config;
    config.layers = bits;
    config.heatmap = (bits & static_cast<std::uint32_t>(OverlayLayer::Heatmap)) != 0 ? ovt::render::HeatmapSource::QP
                                                                                     : ovt::render::HeatmapSource::None;
    // QP labels at 1:1 (4 px cells): the threshold at the cell size, so every 32x32 CU carries its label.
    config.label = (bits & static_cast<std::uint32_t>(OverlayLayer::Labels)) != 0 ? ovt::render::LabelContent::QP
                                                                                  : ovt::render::LabelContent::None;
    config.label_zoom_threshold = 4.0F;
    overlays.set(config, bits != 0 ? analysis : nullptr);
    harness.host().set_selection_rect(selection ? QRect(70, 38, 100, 60) : QRect());
    harness.host().update();
    static_cast<void>(harness.frame());
    harness.host().update();
    return harness.frame();
  };
  const std::vector<std::uint8_t> plain = render(0, false);
  const std::vector<std::uint8_t> fill = render(layers({OverlayLayer::PredFill, OverlayLayer::Heatmap}), false);
  const std::vector<std::uint8_t> lines = render(layers({OverlayLayer::GridCU, OverlayLayer::GridCTU}), false);
  const std::vector<std::uint8_t> misc = render(layers({OverlayLayer::DeblockEdges}), true);
  const std::vector<std::uint8_t> arrows = render(layers({OverlayLayer::MvL0}), false);
  const std::vector<std::uint8_t> labels = render(layers({OverlayLayer::Labels}), false);
  const bool fill_drawn = differs_near(plain, fill, 16, 16);         // the centre of the first CU
  const bool lines_drawn = differs_near(plain, lines, 64, 112);      // the vertical grid line at x = 64, mid-CU in y
  const bool misc_drawn = differs_near(plain, misc, 70, 52);         // the selection's left edge, off every CU edge
  const bool arrows_drawn = differs_near(plain, arrows, 54, 16);     // the shaft of CU (32, 0)'s arrow, from (48, 16)
  const bool labels_drawn = differs_near(plain, labels, 16, 16, 6);  // the first CU's "20", centred on (16, 16)
  const quint32 unavailable = harness.host().renderer_unavailable_passes();
  const QString error = harness.host().last_error();
  const bool pass =
      fill_drawn && lines_drawn && misc_drawn && arrows_drawn && labels_drawn && error.isEmpty() && unavailable == 0;
  qInfo(
      "OVT: picture-selftest AT4 device=\"%s\" interop=%s fill_drawn=%d lines_drawn=%d misc_drawn=%d arrows_drawn=%d "
      "labels_drawn=%d unavailable=%s error=\"%s\" result=%s",
      qPrintable(harness.device()), qPrintable(harness.host().interop()), fill_drawn ? 1 : 0, lines_drawn ? 1 : 0,
      misc_drawn ? 1 : 0, arrows_drawn ? 1 : 0, labels_drawn ? 1 : 0, qPrintable(pass_names(unavailable)),
      qPrintable(error), pass ? "PASS" : "FAIL");
  harness.host().set_overlay_source(nullptr);
}

}  // namespace

void maybe_schedule_picture_selftest() {
  if (!enabled()) {
    return;
  }
  route_stderr_to_logcat();
  qInfo("OVT: picture-selftest scheduled in %d ms", kStartDelayMs);
  QTimer::singleShot(kStartDelayMs, qApp, [] {
    run_at1();
    run_at2();
    run_at4();
    qInfo("OVT: picture-selftest done");
  });
}

}  // namespace ovt::app

#endif  // defined(__ANDROID__)
