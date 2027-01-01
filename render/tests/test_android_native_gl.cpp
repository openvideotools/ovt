// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-A.401b (§10.4.3, #1630): the VideoSurface NATIVE GL path of Kind::AndroidWindow targets on Mesa's GLES
// 3.0 (ovt_tests_render_gles). A pbuffer EglBackend stands in for the window, so libplacebo's OpenGL swapchain
// presents for real and the test reads the pixels back before each swap; the rules of android_egl_rules.cpp run
// unchanged on top of it. The EMBEDDED side is the test's surfaceless context (gles_context.h), as Qt's is on Android.

// Linux only (Mesa's surfaceless EGL), like gles_context.h: the guard keeps the macOS clang-tidy job from parsing it.
#if defined(__linux__) && !defined(__ANDROID__)

#include <catch2/catch_test_macros.hpp>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <libplacebo/colorspace.h>
#include <libplacebo/dispatch.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ovt/render/display_caps.h"
#include "ovt/render/video_surface.h"
#include "pipeline/plane_format_hooks.h"
#include "platform/android_egl_rules.h"
#include "platform/gl_uniforms.h"
#include "render_test_support.h"
#include "surface/native_diag.h"
#include "surface/output_download.h"

namespace {

using ovt::render::DisplayCaps;
using ovt::render::DisplayTarget;
using ovt::render::OverlayPass;
using ovt::render::VideoSurface;
using ovt::render::ViewState;
using ovt::render::detail::EglBackend;
using ovt::render::detail::GlNativeOutput;
using ovt::render::test::OwnedPicture;
using ovt::render::test::surface_or_skip;
using Enc = DisplayTarget::OutputEncoding;

namespace d = ovt::render::detail;

constexpr int kW = 64;
constexpr int kH = 48;

// What the pbuffer "window" saw; shared between the test and the backends the factory makes.
struct Window {
  int dataspace_rc = 0;  // what ANativeWindow_setBuffersDataSpace returns
  std::vector<std::int32_t> dataspaces;
  int surfaces = 0;  // pbuffers created
  int live = 0;      // pbuffers alive (a window takes one EGL surface at a time)
  int max_live = 0;
  int bits = 0;  // config of the last surface
  int swaps = 0;
  std::array<std::uint8_t, 4> centre{};  // RGBA8 at the centre, read before the last swap
  std::vector<std::uint32_t> frame;      // on a 10-bit surface: every RGB10_A2 pixel of the last swap, bottom row first
  bool foreign_context_restored = true;  // release_current() always made the caller's context current again
  bool foreign_surfaces_restored = true;  // ... and the caller's draw and read surfaces (Reviewer D, P2, WI-A.454)
  std::vector<int> swap_intervals;        // every set_swap_interval() value
  std::vector<std::string> log;           // "<tag>: <line>" of every EglBackend::log() call
};

class PbufferBackend final : public EglBackend {
 public:
  explicit PbufferBackend(std::shared_ptr<Window> w) : w_(std::move(w)) {}
  PbufferBackend(const PbufferBackend&) = delete;
  PbufferBackend& operator=(const PbufferBackend&) = delete;
  PbufferBackend(PbufferBackend&&) = delete;
  PbufferBackend& operator=(PbufferBackend&&) = delete;
  ~PbufferBackend() override { destroy(); }

  int set_dataspace(std::int32_t dataspace) override {
    w_->dataspaces.push_back(dataspace);
    return dataspace == d::android_dataspace(Enc::Srgb8) ? 0 : w_->dataspace_rc;
  }
  bool init_display(std::string& error) override {
    display_ = eglGetCurrentDisplay();  // the test's surfaceless display
    if (display_ == EGL_NO_DISPLAY) {
      error = "no current EGL display";
      return false;
    }
    return true;
  }
  bool has_extension(const char* name) override {
    const char* ext = eglQueryString(display_, EGL_EXTENSIONS);
    return ext != nullptr && std::strstr(ext, name) != nullptr;
  }
  bool create_context(int bits, std::string& error) override {
    const EGLint alpha = bits == 10 ? 2 : 8;
    const std::array<EGLint, 13> attribs{EGL_RENDERABLE_TYPE,
                                         EGL_OPENGL_ES3_BIT,
                                         EGL_SURFACE_TYPE,
                                         EGL_PBUFFER_BIT,
                                         EGL_RED_SIZE,
                                         bits,
                                         EGL_GREEN_SIZE,
                                         bits,
                                         EGL_BLUE_SIZE,
                                         bits,
                                         EGL_ALPHA_SIZE,
                                         alpha,
                                         EGL_NONE};
    std::array<EGLConfig, 64> configs{};
    EGLint n = 0;
    eglChooseConfig(display_, attribs.data(), configs.data(), static_cast<EGLint>(configs.size()), &n);
    for (EGLint i = 0; i < n; ++i) {
      EGLint r = 0;
      EGLint a = 0;
      eglGetConfigAttrib(display_, configs.at(static_cast<std::size_t>(i)), EGL_RED_SIZE, &r);
      eglGetConfigAttrib(display_, configs.at(static_cast<std::size_t>(i)), EGL_ALPHA_SIZE, &a);
      if (r == bits && a == alpha) {
        config_ = configs.at(static_cast<std::size_t>(i));
        break;
      }
    }
    if (config_ == nullptr) {
      error = "no pbuffer config";
      return false;
    }
    const std::array<EGLint, 5> ctx_attribs{EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE};
    context_ = eglCreateContext(display_, config_, EGL_NO_CONTEXT, ctx_attribs.data());
    bits_ = bits;
    return context_ != EGL_NO_CONTEXT;
  }
  bool create_surface(std::int32_t colorspace, std::string& error) override {
    std::vector<EGLint> attribs{EGL_WIDTH, kW, EGL_HEIGHT, kH};
    if (colorspace != 0) {
      attribs.push_back(EGL_GL_COLORSPACE_KHR);
      attribs.push_back(colorspace);
    }
    attribs.push_back(EGL_NONE);
    surface_ = eglCreatePbufferSurface(display_, config_, attribs.data());
    if (surface_ == EGL_NO_SURFACE) {
      error = "eglCreatePbufferSurface failed";
      return false;
    }
    ++w_->surfaces;
    ++w_->live;
    w_->max_live = std::max(w_->max_live, w_->live);
    w_->bits = bits_;
    return true;
  }
  bool surface_attrib(std::int32_t /*attrib*/, std::int32_t /*value*/) override { return true; }
  void destroy() override {
    if (display_ == EGL_NO_DISPLAY) {
      return;
    }
    if (surface_ != EGL_NO_SURFACE) {
      eglDestroySurface(display_, surface_);
      --w_->live;
    }
    if (context_ != EGL_NO_CONTEXT) {
      eglDestroyContext(display_, context_);
    }
    surface_ = EGL_NO_SURFACE;
    context_ = EGL_NO_CONTEXT;
    config_ = nullptr;
  }
  bool make_current() override {
    prev_draw_ = eglGetCurrentSurface(EGL_DRAW);
    prev_read_ = eglGetCurrentSurface(EGL_READ);
    prev_context_ = eglGetCurrentContext();
    return eglMakeCurrent(display_, surface_, surface_, context_) == EGL_TRUE;
  }
  void release_current() override {
    if (eglGetCurrentContext() != context_) {
      return;
    }
    if (prev_context_ != EGL_NO_CONTEXT && prev_context_ != context_) {
      eglMakeCurrent(display_, prev_draw_, prev_read_, prev_context_);
      w_->foreign_context_restored = w_->foreign_context_restored && eglGetCurrentContext() == prev_context_;
      w_->foreign_surfaces_restored = w_->foreign_surfaces_restored && eglGetCurrentSurface(EGL_DRAW) == prev_draw_ &&
                                      eglGetCurrentSurface(EGL_READ) == prev_read_;
    } else {
      eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    prev_context_ = EGL_NO_CONTEXT;
  }
  bool set_swap_interval(int interval) override {
    w_->swap_intervals.push_back(interval);
    return eglSwapInterval(display_, interval) == EGL_TRUE;
  }
  bool swap_buffers() override {
    // libplacebo calls this with the window's context current.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glReadPixels(kW / 2, kH / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, w_->centre.data());
    if (bits_ == 10) {
      // GLES 3.0 always allows RGBA / UNSIGNED_INT_2_10_10_10_REV for an RGB10_A2 colour buffer.
      w_->frame.assign(static_cast<std::size_t>(kW) * kH, 0);
      glReadPixels(0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, w_->frame.data());
    }
    ++w_->swaps;
    return eglSwapBuffers(display_, surface_) == EGL_TRUE;
  }
  void log(Level /*level*/, const char* tag, const std::string& line) override {
    w_->log.push_back(std::string(tag) + ": " + line);
  }
  [[nodiscard]] void* egl_display() const override { return display_; }
  [[nodiscard]] void* egl_context() const override { return context_; }

 private:
  std::shared_ptr<Window> w_;
  EGLDisplay display_ = EGL_NO_DISPLAY;
  EGLConfig config_ = nullptr;
  EGLContext context_ = EGL_NO_CONTEXT;
  EGLSurface surface_ = EGL_NO_SURFACE;
  int bits_ = 0;
  EGLSurface prev_draw_ = EGL_NO_SURFACE;
  EGLSurface prev_read_ = EGL_NO_SURFACE;
  EGLContext prev_context_ = EGL_NO_CONTEXT;
};

// Installs the pbuffer window for one test and removes it (and the process-wide HDR state) afterwards.
class WindowScope {
 public:
  WindowScope() : w_(std::make_shared<Window>()) {
    d::android_reset_hdr_disabled_for_test();
    d::set_gl_native_factory_for_test([w = w_](const DisplayTarget& /*target*/) {
      return std::make_unique<GlNativeOutput>(std::make_unique<PbufferBackend>(w));
    });
  }
  WindowScope(const WindowScope&) = delete;
  WindowScope& operator=(const WindowScope&) = delete;
  WindowScope(WindowScope&&) = delete;
  WindowScope& operator=(WindowScope&&) = delete;
  ~WindowScope() {
    d::set_gl_native_factory_for_test({});
    d::android_reset_hdr_disabled_for_test();
  }
  Window& operator*() const { return *w_; }
  Window* operator->() const { return w_.get(); }

 private:
  std::shared_ptr<Window> w_;
};

int window_tag = 0;  // stands in for the ANativeWindow* of DisplayTarget.native

DisplayTarget window_target(Enc encoding) {
  DisplayTarget t;
  t.kind = DisplayTarget::Kind::AndroidWindow;
  t.native = &window_tag;
  t.width = kW;
  t.height = kH;
  t.encoding = encoding;
  t.hdr_capable = encoding != Enc::Srgb8;
  return t;
}

DisplayTarget embedded_target() {
  DisplayTarget t;
  t.width = kW;
  t.height = kH;
  t.interop = DisplayTarget::Interop::GlTexture;
  return t;
}

ViewState view() {
  ViewState v;
  v.zoom = 1.0;
  v.pan_x = kW / 2.0;
  v.pan_y = kH / 2.0;
  v.dither = false;
  return v;
}

void set_grey(VideoSurface& surface, OwnedPicture& pic, uint64_t generation) {
  pic.fill_plane(0, 180);
  pic.fill_plane(1, 128);
  pic.fill_plane(2, 128);
  pic.pic.generation = generation;
  surface.set_frame(pic.pic);
}

}  // namespace

TEST_CASE("render_android_native_gl: EMBEDDED -> NATIVE -> EMBEDDED on the GL path (Pq10 on a 10-bit surface)",
          "[fast][render][gles]") {
  const WindowScope w;
  OwnedPicture pic(kW, kH, 8, 1, 1);
  auto surface = surface_or_skip(kW, kH);
  auto* const host = eglGetCurrentContext();
  // Reviewer D, P2 (WI-A.454): Qt's render thread has a window surface bound, so the host gets a draw and read surface
  // here too (a pbuffer on its own config); every NATIVE call must leave exactly that binding behind.
  EGLDisplay const host_display = eglGetCurrentDisplay();
  // The fixture's context may be config-less (EGL_KHR_no_config_context: config id 0), which takes any config.
  EGLint config_id = 0;
  REQUIRE(eglQueryContext(host_display, host, EGL_CONFIG_ID, &config_id) == EGL_TRUE);
  const std::array<EGLint, 3> by_id{EGL_CONFIG_ID, config_id, EGL_NONE};
  const std::array<EGLint, 13> any_pbuffer{EGL_SURFACE_TYPE,
                                           EGL_PBUFFER_BIT,
                                           EGL_RENDERABLE_TYPE,
                                           EGL_OPENGL_ES3_BIT,
                                           EGL_RED_SIZE,
                                           8,
                                           EGL_GREEN_SIZE,
                                           8,
                                           EGL_BLUE_SIZE,
                                           8,
                                           EGL_ALPHA_SIZE,
                                           8,
                                           EGL_NONE};
  EGLConfig host_config = nullptr;
  EGLint found = 0;
  REQUIRE(eglChooseConfig(host_display, config_id > 0 ? by_id.data() : any_pbuffer.data(), &host_config, 1, &found) ==
          EGL_TRUE);
  REQUIRE(found == 1);
  const std::array<EGLint, 5> pb_size{EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
  EGLSurface const host_surface = eglCreatePbufferSurface(host_display, host_config, pb_size.data());
  REQUIRE(host_surface != EGL_NO_SURFACE);
  REQUIRE(eglMakeCurrent(host_display, host_surface, host_surface, host) == EGL_TRUE);
  const auto host_bound = [&] {
    return eglGetCurrentContext() == host && eglGetCurrentSurface(EGL_DRAW) == host_surface &&
           eglGetCurrentSurface(EGL_READ) == host_surface;
  };
  set_grey(*surface, pic, 1);

  surface->retarget(window_target(Enc::Pq10));
  REQUIRE(std::string(surface->last_error()).empty());
  CHECK(surface->active_encoding() == Enc::Pq10);
  CHECK(w->bits == 10);
  // §10.4.3: the dataspace before and after the EGL surface (#436).
  CHECK(w->dataspaces == std::vector<std::int32_t>{d::android_dataspace(Enc::Pq10), d::android_dataspace(Enc::Pq10)});
  CHECK(host_bound());  // the host's context and its draw and read surfaces are current again
  CHECK(surface->output_texture().handle == nullptr);  // a NATIVE target presents itself

  // #1630: the new pl_gpu starts with empty slots until the host sends the picture again.
  surface->render(view());
  REQUIRE(w->swaps == 1);
  const std::array<std::uint8_t, 4> empty = w->centre;
  set_grey(*surface, pic, 2);
  surface->render(view());
  REQUIRE(w->swaps == 2);
  CHECK(w->centre != empty);
  CHECK(std::string(surface->last_error()).empty());
  CHECK(host_bound());

  // A size change on the same window keeps the surface; a new encoding builds a new one, never two at a time.
  DisplayTarget smaller = window_target(Enc::Pq10);
  smaller.width = kW / 2;
  surface->retarget(smaller);
  CHECK(w->surfaces == 1);
  surface->retarget(window_target(Enc::Hlg10));
  CHECK(surface->active_encoding() == Enc::Hlg10);
  CHECK(w->surfaces == 2);
  CHECK(w->max_live == 1);

  // Back to EMBEDDED: the GPU state is rebuilt on the host's context and the texture is drawn again.
  surface->retarget(embedded_target());
  REQUIRE(std::string(surface->last_error()).empty());
  CHECK(w->live == 0);
  CHECK(host_bound());
  set_grey(*surface, pic, 3);
  surface->render(view());
  ovt::render::detail::OutputPixels px;
  REQUIRE(ovt::render::detail::download_output(*surface, px));
  const size_t centre = ((static_cast<size_t>(kH / 2) * static_cast<size_t>(px.width)) + kW / 2) * 4;
  CHECK(px.bytes.at(centre) > 100);
  CHECK(w->foreign_context_restored);
  CHECK(w->foreign_surfaces_restored);
  CHECK(w->swap_intervals == std::vector<int>{0, 0});  // one per window surface built (PQ, then HLG)
  surface.reset();
  CHECK(host_bound());
  eglMakeCurrent(host_display, EGL_NO_SURFACE, EGL_NO_SURFACE, host);  // as the fixture made it
  eglDestroySurface(host_display, host_surface);
}

// WI-A.401b part 2, Reviewer D's R1: the device ATs send a 4:4:4 GBR pattern frame; real HDR10 video is 10-bit 4:2:0
// limited-range BT.2020 NCL PQ YCbCr. This case puts that shape through the NATIVE GLES pl_gpu (chroma-plane upload,
// 16-bit limited-range samples) after the EMBEDDED -> NATIVE switch.
TEST_CASE("render_android_native_gl: a 10-bit 4:2:0 limited-range BT.2020 PQ frame renders on the NATIVE GL path",
          "[fast][render][gles][gles_r16]") {
  const WindowScope w;
  OwnedPicture pic(kW, kH, 10, 1, 2);
  pic.pic.color.primaries = 9;  // BT.2020
  pic.pic.color.transfer = 16;  // PQ
  pic.pic.color.matrix = 9;     // BT.2020 NCL
  pic.pic.color.full_range = 0;
  pic.pic.color.chroma_siting = 1;
  auto surface = surface_or_skip(kW, kH);
  surface->retarget(window_target(Enc::Pq10));
  REQUIRE(std::string(surface->last_error()).empty());
  REQUIRE(surface->active_encoding() == Enc::Pq10);
  pic.fill_plane(0, 64 + ((940 - 64) * 3 / 4));  // a bright grey in limited range
  pic.fill_plane(1, 512);
  pic.fill_plane(2, 512);
  pic.pic.generation = 1;
  surface->set_frame(pic.pic);
  surface->render(view());
  const std::string error = surface->last_error();
  CHECK(surface->active_encoding() == Enc::Pq10);
  // Two registrations of this case (gles/CMakeLists.txt): the harness's GLES 3.0 lane has no EXT_texture_norm16
  // under Mesa's version override, so the 10-bit planes take WI-A.411's R16F fallback (#1736); the GLES 3.2 lane
  // (OVT_REQUIRE_R16) has the extension and uses R16 UNORM. Both must draw.
  INFO("last_error: " << error);
  CHECK(error.empty());
  CHECK(w->swaps == 1);
  CHECK(w->centre != std::array<std::uint8_t, 4>{});  // something was drawn
}

// WI-A.411, Reviewer D's addition to the R16 vs R16F comparison (test_plane_format.cpp): the same comparison on a PQ
// picture, drawn to a Pq10 window whose peak (10000 cd/m², the PQ source's without metadata) and primaries (BT.2020)
// equal the source's, with ToneMap::None, so that nothing is tone- or gamut-mapped. R16 UNORM and the forced R16F
// fallback must then agree within 1/1023 per channel (2/1023 at most).
TEST_CASE("render_android_native_gl: R16 and the forced R16F fallback agree on a PQ picture at zoom 1.5 to Pq10",
          "[fast][render][gles_r16]") {
  if (std::getenv("OVT_REQUIRE_R16") == nullptr) {  // NOLINT(concurrency-mt-unsafe): test
    SKIP("needs R16 UNORM: the GLES 3.2 lane (OVT_REQUIRE_R16) runs it");
  }
  const WindowScope w;
  OwnedPicture pic(kW, kH, 10, 1, 2);
  pic.pic.color.primaries = 9;  // BT.2020
  pic.pic.color.transfer = 16;  // PQ
  pic.pic.color.matrix = 9;     // BT.2020 NCL
  for (std::uint32_t y = 0; y < kH; ++y) {
    for (std::uint32_t x = 0; x < kW; ++x) {
      pic.set(0, x, y, 64U + (((x * 13U) + (y * 7U)) % 877U));
    }
  }
  for (std::uint8_t p = 1; p < 3; ++p) {
    for (std::uint32_t y = 0; y < kH / 2; ++y) {
      for (std::uint32_t x = 0; x < kW / 2; ++x) {
        pic.set(p, x, y, 64U + ((((x + p) * 29U) + (y * 11U)) % 897U));
      }
    }
  }
  auto surface = surface_or_skip(kW, kH);
  DisplayTarget target = window_target(Enc::Pq10);
  target.sdr_white_nits = 203.0F;
  target.headroom = 10000.0F / 203.0F;  // display peak = the PQ source's 10000 cd/m²
  surface->retarget(target);
  REQUIRE(std::string(surface->last_error()).empty());
  REQUIRE(surface->active_encoding() == Enc::Pq10);
  REQUIRE(w->bits == 10);
  ViewState v = view();
  v.zoom = 1.5;
  v.tone_map = ovt::render::ToneMap::None;
  std::array<std::vector<std::uint32_t>, 2> frames;
  const d::ScopedHalfPlanesForTest forced(false);  // reset also when a REQUIRE below fails
  for (std::size_t i = 0; i < frames.size(); ++i) {
    d::ScopedHalfPlanesForTest::set(i == 1);
    pic.pic.generation = 1 + i;  // uploaded again, on the other format
    surface->set_frame(pic.pic);
    surface->render(v);
    INFO("last_error: " << surface->last_error());
    REQUIRE(std::string(surface->last_error()).empty());
    REQUIRE(w->frame.size() == static_cast<std::size_t>(kW) * kH);
    frames.at(i) = w->frame;
  }
  d::ScopedHalfPlanesForTest::set(false);
  int worst = 0;
  std::size_t over_one = 0;
  std::uint32_t brightest = 0;
  for (std::size_t i = 0; i < frames[0].size(); ++i) {
    for (unsigned shift = 0; shift < 30; shift += 10) {
      const auto a = static_cast<int>((frames[0][i] >> shift) & 0x3FFU);
      const auto b = static_cast<int>((frames[1][i] >> shift) & 0x3FFU);
      worst = std::max(worst, std::abs(a - b));
      over_one += std::abs(a - b) > 1 ? 1U : 0U;
      brightest = std::max(brightest, static_cast<std::uint32_t>(a));
    }
  }
  INFO("worst " << worst << "/1023, channels over 1/1023: " << over_one << " of " << (3 * frames[0].size())
                << ", brightest code " << brightest);
  CHECK(brightest > 0U);  // something was drawn
  CHECK(worst <= 2);
  CHECK(over_one == 0U);
}

TEST_CASE("render_android_native_gl: a refused dataspace is SRGB with RND-0050, and DisplayCaps tells why",
          "[fast][render][gles]") {
  const WindowScope w;
  w->dataspace_rc = -22;  // -EINVAL, as a window without HDR support answers
  auto surface = surface_or_skip(kW, kH);
  surface->retarget(window_target(Enc::Pq10));
  REQUIRE(std::string(surface->last_error()).empty());
  CHECK(surface->active_encoding() == Enc::Srgb8);
  CHECK(w->bits == 8);
  CHECK(w->dataspaces.back() == d::android_dataspace(Enc::Srgb8));
  CHECK(d::android_hdr_disabled_reason() == d::kHdrReasonDataspace);
  DisplayCaps caps = {};
  caps.hdr_capable = true;
  d::apply_android_hdr_disabled(caps);
  CHECK_FALSE(caps.hdr_capable);
  CHECK(std::string(&caps.reason[0]) == d::kHdrReasonDataspace);
  surface->render(view());
  CHECK(w->swaps == 1);
}

TEST_CASE("render_android_native_gl: an SDR display gets an 8-bit SRGB surface without asking for HDR",
          "[fast][render][gles]") {
  const WindowScope w;
  auto surface = surface_or_skip(kW, kH);
  surface->retarget(window_target(Enc::Srgb8));
  REQUIRE(std::string(surface->last_error()).empty());
  CHECK(surface->active_encoding() == Enc::Srgb8);
  CHECK(w->bits == 8);
  CHECK(w->dataspaces == std::vector<std::int32_t>{d::android_dataspace(Enc::Srgb8), d::android_dataspace(Enc::Srgb8)});
  CHECK_FALSE(d::android_hdr_disabled());
}

// The Mini's emulator run 2 (12-27): the device records read b1's "NATIVE GL: GL_VERSION …, r16 yes|no" line in
// logcat, but libovt-render's own lines went to stderr (now the host logger, WI-1.400b), neither of which is logcat.
// The line now also goes through the EglBackend log (logcat tag OVT), on the HDR start and on the SRGB fallback after a
// refused dataspace alike.
TEST_CASE("render_android_native_gl: the NATIVE GL line reaches the platform log, also after an SRGB fallback",
          "[fast][render][gles]") {
  for (const int rc : {0, -22}) {
    INFO("dataspace rc " << rc);
    const WindowScope w;
    w->dataspace_rc = rc;
    auto surface = surface_or_skip(kW, kH);
    surface->retarget(window_target(Enc::Pq10));
    REQUIRE(std::string(surface->last_error()).empty());
    CHECK(surface->active_encoding() == (rc == 0 ? Enc::Pq10 : Enc::Srgb8));
    const auto gl_lines = std::count_if(w->log.begin(), w->log.end(), [](const std::string& line) {
      return line.rfind("OVT: NATIVE GL: GL_VERSION ", 0) == 0 && line.find(", r16 ") != std::string::npos;
    });
    INFO("log: " << w->log.size() << " lines");
    CHECK(gl_lines == 1);
  }
}

// #1968 (Reviewer D): the debug readback of a NATIVE frame reads what the frame drew before the swap, as the pbuffer
// window itself does at its centre, logs it, and stops when the points are cleared.
TEST_CASE("render_android_native_gl: the debug readback reports what each NATIVE frame drew (#1968)",
          "[fast][render][gles]") {
  const WindowScope w;
  OwnedPicture pic(kW, kH, 8, 1, 1);
  auto surface = surface_or_skip(kW, kH);
  surface->retarget(window_target(Enc::Srgb8));
  REQUIRE(std::string(surface->last_error()).empty());
  CHECK(d::native_readback_for_test().empty());

  // The pbuffer reads GL's (kW / 2, kH / 2), which is (kW / 2, kH - 1 - kH / 2) from the top left.
  constexpr int kCentreY = kH - 1 - (kH / 2);
  d::native_readback_points_for_test({{kW / 2, kCentreY}, {kW, 0}});
  surface->render(view());  // the new pl_gpu has no picture yet (#1630)
  const std::string empty = d::native_readback_for_test();
  CHECK(empty.rfind("frame=1 picture=0 size=64x48 ", 0) == 0);
  CHECK(d::native_first_readback_for_test() == empty);
  set_grey(*surface, pic, 1);
  surface->render(view());
  const std::string drawn = d::native_readback_for_test();
  INFO("readback: " << drawn);
  const std::string centre = std::to_string(kW / 2) + "," + std::to_string(kCentreY) + "=" +
                             std::to_string(w->centre[0]) + "," + std::to_string(w->centre[1]) + "," +
                             std::to_string(w->centre[2]);
  // Slot A's tone-mapping inputs come first (Reviewer D), then the points.
  const std::string::size_type inputs = drawn.find(" in{src=");
  const std::string::size_type inputs_end = drawn.find("} ");
  REQUIRE(inputs != std::string::npos);
  REQUIRE(inputs_end != std::string::npos);
  CHECK(drawn.substr(0, inputs) == "frame=2 picture=1 size=64x48");
  CHECK(drawn.substr(inputs_end + 2) == centre + " 64,0=out");
  const std::string in = drawn.substr(inputs, inputs_end - inputs);
  const std::string bt709_srgb = std::to_string(static_cast<int>(PL_COLOR_PRIM_BT_709)) + "/" +
                                 std::to_string(static_cast<int>(PL_COLOR_TRC_SRGB));
  CHECK(in.find(" tgt=" + bt709_srgb + " ") != std::string::npos);
  CHECK(in.find(" peak=") != std::string::npos);
  CHECK(in.find(" cll=") != std::string::npos);
  CHECK(in.find(" mdl=") != std::string::npos);
  CHECK(in.find(" tm=") != std::string::npos);
  CHECK(in.find(" enc=Srgb8") != std::string::npos);
  CHECK(empty.find(" in{} ") != std::string::npos);  // no picture drawn on frame 1
  CHECK(w->centre[0] > 100);                         // the grey picture, not the empty frame
  const auto logged = std::count(w->log.begin(), w->log.end(), "OVT: NATIVE readback " + drawn);
  CHECK(logged == 1);
  CHECK(d::native_first_readback_for_test() == empty);  // frame=1 is kept beside the last line

  // A retarget to a window starts the count again: its first frame is frame=1.
  surface->retarget(embedded_target());
  surface->retarget(window_target(Enc::Srgb8));
  REQUIRE(std::string(surface->last_error()).empty());
  set_grey(*surface, pic, 2);
  surface->render(view());
  CHECK(d::native_first_readback_for_test().rfind("frame=1 ", 0) == 0);
  CHECK(d::native_first_readback_for_test() == d::native_readback_for_test());

  d::native_readback_points_for_test({});
  CHECK(d::native_readback_for_test().empty());
  CHECK(d::native_first_readback_for_test().empty());
  surface->render(view());
  CHECK(d::native_readback_for_test().empty());
}

// #1989 (debug tests, log only): with the switch set, the first NATIVE draw after frame 1 on a window surface adds its
// passes, the source planes and its offscreen twins at the points to the readback line, once, and keeps them on the
// later lines (Reviewer D: frame 1 is never delayed by it); the twins draw what the window drew.
TEST_CASE("render_android_native_gl: the #1989 diagnostic records the first draw's planes, passes and twins",
          "[fast][render][gles]") {
  const WindowScope w;
  OwnedPicture pic(kW, kH, 8, 1, 1);
  auto surface = surface_or_skip(kW, kH);
  REQUIRE(setenv("OVT_RENDER_NATIVE_DIAG", "1", 1) == 0);  // NOLINT(concurrency-mt-unsafe): single-threaded test
  surface->retarget(window_target(Enc::Srgb8));
  REQUIRE(std::string(surface->last_error()).empty());
  constexpr int kCentreY = kH - 1 - (kH / 2);
  d::native_readback_points_for_test({{kW / 2, kCentreY}, {kW, 0}});
  set_grey(*surface, pic, 1);
  surface->render(view());
  const std::string frame1 = d::native_readback_for_test();
  surface->render(view());
  const std::string first = d::native_readback_for_test();
  surface->render(view());
  const std::string second = d::native_readback_for_test();
  d::native_readback_points_for_test({});
  REQUIRE(unsetenv("OVT_RENDER_NATIVE_DIAG") == 0);  // NOLINT(concurrency-mt-unsafe)
  INFO("first: " << first);
  INFO("second: " << second);

  CHECK(frame1.find(" diag{") == std::string::npos);  // frame 1 is never delayed by the diagnostic
  const std::string::size_type at = first.find(" diag{frame=2 ms=");
  REQUIRE(at != std::string::npos);
  CHECK(first.find(" gl=", at) != std::string::npos);
  CHECK(first.back() == '}');
  // Recorded once per window surface and kept on its later lines (AT1's failure message carries the last frame's).
  CHECK(second.rfind("frame=3 ", 0) == 0);
  CHECK(second.substr(second.find(" diag{")) == first.substr(at));
  const std::string diag = first.substr(at);
  CHECK(diag.find(" passes=") != std::string::npos);
  CHECK(frame1.rfind("frame=1 ", 0) == 0);
  CHECK(first.rfind("frame=2 ", 0) == 0);
  CHECK(diag.find(" passes=0[") == std::string::npos);
  CHECK(diag.find("planes[") != std::string::npos);
  CHECK(diag.find(" out]") != std::string::npos);  // the point outside the window
  // The six-value pattern the device test reads appears only in the points before diag{.
  CHECK(diag.find(',') == std::string::npos);
  // Every twin draws what the window drew at the centre (llvmpipe: no #1989 fault).
  const std::string centre =
      std::to_string(w->centre[0]) + "/" + std::to_string(w->centre[1]) + "/" + std::to_string(w->centre[2]) + " out";
  for (const char* name :
       {" twin[", " nodither[", " nodeband[", " noscale[", " clip[", " nolut[", " fresh[", " fresh2["}) {
    CHECK(diag.find(std::string(name) + centre) != std::string::npos);
  }
  // No cached render errors on a working GL, and the same shaders for the live renderer's twin and a fresh
  // renderer's two draws (the same params), each with a signature per pass.
  CHECK(diag.find(" errors[live:0/0]") != std::string::npos);
  CHECK(diag.find(" errors[fresh:0/0]") != std::string::npos);
  const auto signatures = [&diag](const std::string& name) {
    const std::size_t from = diag.find(" " + name + "[");
    const std::size_t s = from == std::string::npos ? from : diag.find(" s:", from);
    const std::size_t end = s == std::string::npos ? s : diag.find(']', s);
    return end == std::string::npos ? std::string() : diag.substr(s, end - s);
  };
  CHECK(signatures("twin").size() > 4);
  CHECK(signatures("fresh") == signatures("twin"));
  CHECK(signatures("fresh2") == signatures("twin"));
  // A clean draw leaves the live renderer alone: no lowbit, no suspect word (Reviewer D).
  CHECK(diag.find("suspect") == std::string::npos);
  CHECK(diag.find(" lowbit[") == std::string::npos);
}

// #1989 (Reviewer D): a suspect draw (the seam stands in for a twin far from the fresh renderer's) says "suspect" and
// only then runs lowbit on the live renderer, last.
TEST_CASE("render_android_native_gl: a suspect #1989 diagnostic says so and runs nocache, then lowbit last",
          "[fast][render][gles]") {
  const WindowScope w;
  OwnedPicture pic(kW, kH, 8, 1, 1);
  auto surface = surface_or_skip(kW, kH);
  REQUIRE(setenv("OVT_RENDER_NATIVE_DIAG", "1", 1) == 0);  // NOLINT(concurrency-mt-unsafe): single-threaded test
  d::native_diag_force_suspect_for_test(true);
  surface->retarget(window_target(Enc::Srgb8));
  REQUIRE(std::string(surface->last_error()).empty());
  d::native_readback_points_for_test({{kW / 2, kH - 1 - (kH / 2)}});
  set_grey(*surface, pic, 1);
  surface->render(view());
  surface->render(view());
  const std::string line = d::native_readback_for_test();
  d::native_readback_points_for_test({});
  d::native_diag_force_suspect_for_test(false);
  REQUIRE(unsetenv("OVT_RENDER_NATIVE_DIAG") == 0);  // NOLINT(concurrency-mt-unsafe)
  INFO("line: " << line);
  const std::string::size_type suspect = line.find(" suspect nocache[");
  REQUIRE(suspect != std::string::npos);
  CHECK(line.find(" errors[fresh:") < suspect);  // after every other variant
  // nocache pushed uniforms and drew what twin drew (llvmpipe keeps its uniforms), then lowbit, last.
  const std::string::size_type nocache = suspect + std::string(" suspect ").size();
  const std::string::size_type nocache_end = line.find(']', nocache);
  const std::string nocache_words = line.substr(nocache, nocache_end - nocache);
  INFO("nocache: " << nocache_words);
  const std::string::size_type u = nocache_words.find(" u:");
  REQUIRE(u != std::string::npos);
  CHECK(std::stoull(nocache_words.substr(u + 3)) > 0);
  const std::string::size_type twin = line.find(" twin[") + std::string(" twin[").size();
  CHECK(line.substr(twin, line.find(" s:", twin) - twin) ==
        nocache_words.substr(std::string("nocache[").size(), u - std::string("nocache[").size()));
  CHECK(line.find(" lowbit[") == nocache_end + 1);
  CHECK(line.substr(line.find(']', line.find(" lowbit["))) == "]}");
}

// #1989: OpenGL passes push every uniform (libplacebo patch 0004's switch) unless the debug switch keeps libplacebo's
// skip of unchanged ones, and the picture is the same either way.
TEST_CASE("render_android_native_gl: GL passes push every uniform by default, and the picture is the same (#1989)",
          "[fast][render][gles]") {
  struct Run {
    unsigned long long third = 0;   // uniform updates pushed by frame 3
    unsigned long long second = 0;  // and by frame 2
    std::vector<std::uint32_t> frame;
  };
  const auto run = [](bool keep_cache) {
    d::keep_gl_uniform_cache_for_test(keep_cache);
    Run r;
    {
      const WindowScope w;
      OwnedPicture pic(kW, kH, 10, 1, 2);  // a tone-mapped 10-bit PQ picture, as #1989's AT1 draws
      pic.pic.color.primaries = 9;         // BT.2020
      pic.pic.color.transfer = 16;         // PQ
      pic.pic.color.matrix = 9;            // BT.2020 NCL
      pic.pic.color.full_range = 0;
      for (std::uint32_t y = 0; y < static_cast<std::uint32_t>(kH); ++y) {
        for (std::uint32_t x = 0; x < static_cast<std::uint32_t>(kW); ++x) {
          pic.set(0, x, y, 64U + (x * 876U / static_cast<std::uint32_t>(kW)));
        }
      }
      pic.fill_plane(1, 512);
      pic.fill_plane(2, 512);
      pic.pic.generation = 1;
      auto surface = surface_or_skip(kW, kH);
      surface->retarget(window_target(Enc::Pq10));
      REQUIRE(std::string(surface->last_error()).empty());
      REQUIRE(w->bits == 10);
      ViewState v = view();
      v.tone_map = ovt::render::ToneMap::Auto;
      v.target_peak_override = 400.0F;
      surface->set_frame(pic.pic);
      surface->render(v);
      unsigned long long before = pl_dispatch_ovt_var_updates();
      surface->render(v);
      r.second = pl_dispatch_ovt_var_updates() - before;
      before = pl_dispatch_ovt_var_updates();
      surface->render(v);
      r.third = pl_dispatch_ovt_var_updates() - before;
      REQUIRE(std::string(surface->last_error()).empty());
      REQUIRE(w->swaps == 3);
      r.frame = w->frame;
    }
    d::clear_gl_uniform_cache_for_test();
    return r;
  };
  if (std::getenv("OVT_RENDER_GL_UNIFORM_CACHE") == nullptr) {  // NOLINT(concurrency-mt-unsafe): single-threaded
    CHECK_FALSE(d::gl_uniform_cache_kept());                    // the default pushes every uniform
  }
  const Run pushed = run(false);
  const Run cached = run(true);
  INFO("pushed " << pushed.second << "/" << pushed.third << ", cached " << cached.second << "/" << cached.third);
  CHECK(pushed.third > 0);
  CHECK(pushed.third == pushed.second);  // every uniform of every pass, each frame
  CHECK(cached.third < pushed.third);    // libplacebo's skip left some out
  REQUIRE(pushed.frame.size() == static_cast<std::size_t>(kW) * kH);
  CHECK(pushed.frame == cached.frame);
}

// #1995: right after a file opens on the Android emulator, the EMBEDDED picture read (0, 56, 38, 0, 0, 0) at the six
// patch centres of pq_patches_1000.mp4 for about 300 ms. The same shape here (10-bit 4:2:0 limited-range BT.2020 PQ,
// six vertical patches rising left to right) on the GLES 3.0 lane, which has no EXT_texture_norm16 and so takes
// WI-A.411's R16F upload as the emulator does: every EMBEDDED frame before the first picture draws only the
// background, and the first frame with the picture already has the six rising levels and equals the later frames.
TEST_CASE("render_android_native_gl: the first EMBEDDED frame after a PQ picture arrives is already right (#1995)",
          "[fast][render][gles]") {
  constexpr int kPatches = 6;
  OwnedPicture pic(kW, kH, 10, 1, 2);
  pic.pic.color.primaries = 9;  // BT.2020
  pic.pic.color.transfer = 16;  // PQ
  pic.pic.color.matrix = 9;     // BT.2020 NCL
  pic.pic.color.full_range = 0;
  pic.pic.color.chroma_siting = 1;
  for (uint32_t y = 0; y < static_cast<uint32_t>(kH); ++y) {
    for (uint32_t x = 0; x < static_cast<uint32_t>(kW); ++x) {
      const uint32_t patch = x * kPatches / static_cast<uint32_t>(kW);
      pic.set(0, x, y, 64 + ((patch + 1) * (940 - 64) / (kPatches + 1)));  // limited-range luma, rising
    }
  }
  pic.fill_plane(1, 512);
  pic.fill_plane(2, 512);
  auto surface = surface_or_skip(kW, kH);

  const auto frame = [&surface]() {
    surface->render(view());
    INFO("last_error: " << surface->last_error());
    REQUIRE(std::string(surface->last_error()).empty());
    ovt::render::detail::OutputPixels px;
    REQUIRE(ovt::render::detail::download_output(*surface, px));
    return px;
  };
  const auto luma_at = [](const ovt::render::detail::OutputPixels& px, int x) {
    const size_t at = ((static_cast<size_t>(kH / 2) * static_cast<size_t>(px.width)) + static_cast<size_t>(x)) * 4;
    return (int{px.bytes.at(at)} + int{px.bytes.at(at + 1)} + int{px.bytes.at(at + 2)}) / 3;
  };
  const auto patches = [&luma_at](const ovt::render::detail::OutputPixels& px) {
    std::array<int, kPatches> l{};
    for (int i = 0; i < kPatches; ++i) {
      l.at(static_cast<size_t>(i)) = luma_at(px, ((2 * i) + 1) * kW / (2 * kPatches));
    }
    return l;
  };

  // Before the first picture: the background only, the same everywhere.
  for (int i = 0; i < 3; ++i) {
    const ovt::render::detail::OutputPixels empty = frame();
    const std::array<int, kPatches> l = patches(empty);
    INFO("frame " << i << " before the picture: " << l[0] << " " << l[1] << " " << l[2] << " " << l[3] << " " << l[4]
                  << " " << l[5]);
    CHECK(std::all_of(l.begin(), l.end(), [&l](int v) { return v == l[0]; }));
  }

  pic.pic.generation = 1;
  surface->set_frame(pic.pic);
  const ovt::render::detail::OutputPixels first = frame();
  const std::array<int, kPatches> f = patches(first);
  INFO("first frame with the picture: " << f[0] << " " << f[1] << " " << f[2] << " " << f[3] << " " << f[4] << " "
                                        << f[5]);
  for (int i = 1; i < kPatches; ++i) {
    CHECK(f.at(static_cast<size_t>(i)) > f.at(static_cast<size_t>(i - 1)));
  }
  CHECK(f[0] > 0);
  for (int i = 0; i < 5; ++i) {
    const ovt::render::detail::OutputPixels later = frame();
    CHECK(later.bytes == first.bytes);  // no later frame differs from the first (no peak detection: #1985)
  }
}

TEST_CASE("render_android_native_gl: overlay gaps survive the GPU change; init() on the window is refused",
          "[fast][render][gles]") {
  const WindowScope w;
  auto surface = surface_or_skip(kW, kH);
  REQUIRE(ovt::render::detail::force_overlay_pass_failure(*surface, OverlayPass::Labels, "forced by the test"));
  surface->retarget(window_target(Enc::Pq10));
  REQUIRE(std::string(surface->last_error()).empty());
  CHECK((surface->caps().unavailable_overlay_passes & static_cast<uint32_t>(OverlayPass::Labels)) != 0);
  CHECK(std::string(surface->overlay_pass_error(OverlayPass::Labels)) == "forced by the test");
  CHECK_FALSE(surface->caps().measurements_available);  // GLES: no compute (#1534), as EMBEDDED

  auto direct = VideoSurface::create("render-test");
  CHECK_FALSE(direct->init(window_target(Enc::Pq10)));
  CHECK(std::string(direct->last_error()).find("retarget()") != std::string::npos);
}

// #1985 (§10.3.4 rule R-TM-1, FR-PLN-101): ToneMap::Auto uses no peak detection, on screen too, so a given HDR frame
// draws the same whatever was shown before it. A PQ picture without brightness metadata, tone-mapped to a 400 cd/m²
// target on the NATIVE window, is drawn after eight dark frames on one surface and after eight bright frames on
// another; its two frames must be byte-identical. Peak detection would make the detected peak follow the frames
// before. On GLES libplacebo has no compute shaders (#1534), so it never ran there even before #1985; the case guards
// the rule on the path Android uses, and test_render_params.cpp pins the parameter for every tone map.
TEST_CASE("render_android_native_gl: Auto draws an HDR frame the same after different frames before it (#1985)",
          "[fast][render][gles]") {
  constexpr std::array<std::uint32_t, 2> kBefore{300, 940};  // about 40 and 10000 cd/m² (10-bit limited PQ)
  constexpr int kBeforeFrames = 8;
  std::array<std::vector<std::uint32_t>, 2> drawn;
  for (std::size_t k = 0; k < kBefore.size(); ++k) {
    const WindowScope w;
    OwnedPicture pic(kW, kH, 10, 1, 2);
    pic.pic.color.primaries = 9;  // BT.2020
    pic.pic.color.transfer = 16;  // PQ, no MaxCLL / mastering metadata
    pic.pic.color.matrix = 9;     // BT.2020 NCL
    pic.pic.color.full_range = 0;
    auto surface = surface_or_skip(kW, kH);
    surface->retarget(window_target(Enc::Pq10));
    REQUIRE(std::string(surface->last_error()).empty());
    REQUIRE(w->bits == 10);
    ViewState v = view();
    v.tone_map = ovt::render::ToneMap::Auto;
    v.target_peak_override = 400.0F;  // below the source's 10000 cd/m²: Auto tone-maps
    std::uint64_t generation = 1;
    pic.fill_plane(1, 512);
    pic.fill_plane(2, 512);
    for (int f = 0; f < kBeforeFrames; ++f) {
      pic.fill_plane(0, kBefore.at(k));
      pic.pic.generation = generation++;
      surface->set_frame(pic.pic);
      surface->render(v);
    }
    // The frame compared: a dark left half and a 10000 cd/m² right half.
    for (std::uint32_t y = 0; y < static_cast<std::uint32_t>(kH); ++y) {
      for (std::uint32_t x = 0; x < static_cast<std::uint32_t>(kW); ++x) {
        pic.set(0, x, y, x < static_cast<std::uint32_t>(kW) / 2 ? 450U : 940U);
      }
    }
    pic.pic.generation = generation;
    surface->set_frame(pic.pic);
    surface->render(v);
    INFO("after code " << kBefore.at(k) << ": last_error " << surface->last_error());
    REQUIRE(std::string(surface->last_error()).empty());
    REQUIRE(w->swaps == kBeforeFrames + 1);
    drawn.at(k) = w->frame;
  }
  REQUIRE(drawn[0].size() == static_cast<std::size_t>(kW) * kH);
  CHECK(drawn[0].front() != drawn[0].back());  // both halves were drawn, apart
  CHECK(drawn[0] == drawn[1]);
}

#endif  // defined(__linux__) && !defined(__ANDROID__)
