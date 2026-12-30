// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// See embedded_upload_timing.h. Moved here from hdr_surface.cpp in WI-A.454 part b2, which keeps no output code; the
// WI-A.407 probe check shares its embedded context.

#include "embedded_upload_timing.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <vector>

#if OVT_HDR_SURFACE_NATIVE
#include "hdr_frame.h"  // kH273* constants
#include "ovt/render/picture.h"
#include "ovt/render/video_surface.h"
#include "pipeline/plane_format_hooks.h"
#include "surface/output_download.h"
#endif

namespace ovt::android_shell {

#if OVT_HDR_SURFACE_NATIVE
namespace {

constexpr const char* kLogTag = "OVT";

bool has_extension(EGLDisplay display, const char* name) {
  const char* list = eglQueryString(display, EGL_EXTENSIONS);
  if (list == nullptr) {
    return false;
  }
  const std::string padded = std::string(" ") + list + " ";
  return padded.find(std::string(" ") + name + " ") != std::string::npos;
}

// Restores the EGL display, surfaces and context that were current when it was made (none: nothing current).
class ScopedCurrent {
 public:
  ScopedCurrent(EGLDisplay display, EGLSurface surface, EGLContext context)
      : prev_display_(eglGetCurrentDisplay()),
        prev_draw_(eglGetCurrentSurface(EGL_DRAW)),
        prev_read_(eglGetCurrentSurface(EGL_READ)),
        prev_context_(eglGetCurrentContext()),
        display_(display) {
    ok_ = display != EGL_NO_DISPLAY && eglMakeCurrent(display, surface, surface, context) == EGL_TRUE;
    if (!ok_) {
      __android_log_print(ANDROID_LOG_ERROR, kLogTag, "hdr_surface: eglMakeCurrent failed (0x%x)", eglGetError());
    }
  }
  ScopedCurrent(const ScopedCurrent&) = delete;
  ScopedCurrent& operator=(const ScopedCurrent&) = delete;
  ScopedCurrent(ScopedCurrent&&) = delete;
  ScopedCurrent& operator=(ScopedCurrent&&) = delete;
  ~ScopedCurrent() {
    if (prev_context_ != EGL_NO_CONTEXT && prev_display_ != EGL_NO_DISPLAY) {
      eglMakeCurrent(prev_display_, prev_draw_, prev_read_, prev_context_);
    } else if (display_ != EGL_NO_DISPLAY) {
      eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
  }
  [[nodiscard]] bool ok() const { return ok_; }

 private:
  EGLDisplay prev_display_;
  EGLSurface prev_draw_;
  EGLSurface prev_read_;
  EGLContext prev_context_;
  EGLDisplay display_;
  bool ok_ = false;
};

// The hook's own GLES 3 context, which its VideoSurface is init()ed on EMBEDDED: a 1x1 pbuffer, or no drawable where
// EGL_KHR_surfaceless_context exists and no ES3 config has EGL_PBUFFER_BIT. It draws nothing on screen and never
// refers to a window.
struct EmbeddedContext {
  EGLDisplay display = EGL_NO_DISPLAY;
  EGLContext context = EGL_NO_CONTEXT;
  EGLSurface surface = EGL_NO_SURFACE;

  EmbeddedContext() = default;
  EmbeddedContext(const EmbeddedContext&) = delete;
  EmbeddedContext& operator=(const EmbeddedContext&) = delete;
  EmbeddedContext(EmbeddedContext&&) = delete;
  EmbeddedContext& operator=(EmbeddedContext&&) = delete;
  ~EmbeddedContext() { destroy(); }

  bool create(std::string& why) {
    if (context != EGL_NO_CONTEXT) {
      return true;
    }
    display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY || eglInitialize(display, nullptr, nullptr) != EGL_TRUE) {
      why = "eglInitialize failed";
      display = EGL_NO_DISPLAY;
      return false;
    }
    const std::array<EGLint, 15> pbuffer_attribs{EGL_RENDERABLE_TYPE,
                                                 EGL_OPENGL_ES3_BIT,
                                                 EGL_SURFACE_TYPE,
                                                 EGL_PBUFFER_BIT,
                                                 EGL_RED_SIZE,
                                                 8,
                                                 EGL_GREEN_SIZE,
                                                 8,
                                                 EGL_BLUE_SIZE,
                                                 8,
                                                 EGL_ALPHA_SIZE,
                                                 8,
                                                 EGL_NONE,
                                                 EGL_NONE,
                                                 EGL_NONE};
    EGLConfig config = nullptr;
    EGLint count = 0;
    const bool pbuffer = eglChooseConfig(display, pbuffer_attribs.data(), &config, 1, &count) == EGL_TRUE && count > 0;
    if (!pbuffer) {
      const std::array<EGLint, 3> any_attribs{EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE};
      if (!has_extension(display, "EGL_KHR_surfaceless_context") ||
          eglChooseConfig(display, any_attribs.data(), &config, 1, &count) != EGL_TRUE || count <= 0) {
        why = "no ES3 config with EGL_PBUFFER_BIT and no EGL_KHR_surfaceless_context";
        destroy();
        return false;
      }
    }
    const std::array<EGLint, 3> context_attribs{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attribs.data());
    if (context == EGL_NO_CONTEXT) {
      why = "eglCreateContext failed";
      destroy();
      return false;
    }
    if (pbuffer) {
      const std::array<EGLint, 5> size{EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
      surface = eglCreatePbufferSurface(display, config, size.data());
      if (surface == EGL_NO_SURFACE) {
        why = "eglCreatePbufferSurface failed";
        destroy();
        return false;
      }
    }
    return true;
  }

  void destroy() {
    if (display != EGL_NO_DISPLAY) {
      if (surface != EGL_NO_SURFACE) {
        eglDestroySurface(display, surface);
      }
      if (context != EGL_NO_CONTEXT) {
        eglDestroyContext(display, context);
      }
    }
    surface = EGL_NO_SURFACE;
    context = EGL_NO_CONTEXT;
    display = EGL_NO_DISPLAY;  // no eglTerminate: Qt's context lives on the same EGLDisplay
  }
};

// "EMBEDDED GL: GL_VERSION <v>, compute yes|no, r16 yes|no|forced, subnormals yes|no|n/a" of the current context:
// the NATIVE GL line's words (libovt-render's gl_caps_words), so that these rows compare with the NATIVE ones.
std::string gl_line() {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): GL returns the version as const GLubyte*
  const auto* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
  const std::string words = ovt::render::detail::gl_caps_on_current_context_for_test();
  return std::string("EMBEDDED GL: GL_VERSION ") + (version != nullptr ? version : "?") + ", " +
         (words.empty() ? std::string("caps n/a") : words);
}

// WI-A.407's ramps: distinct codes everywhere (every luma code 0..1023 over 256 x 128), as in
// render/tests/test_pick_gles.cpp.
std::uint16_t luma_code(std::uint32_t x, std::uint32_t y) {
  return static_cast<std::uint16_t>(((x * 7U) + (y * 131U)) % 1024U);
}
std::uint16_t cb_code(std::uint32_t x, std::uint32_t y) {
  return static_cast<std::uint16_t>(((x * 13U) + (y * 5U) + 3U) % 1024U);
}
std::uint16_t cr_code(std::uint32_t x, std::uint32_t y) {
  return static_cast<std::uint16_t>(1023U - (((x * 3U) + (y * 29U)) % 1024U));
}

}  // namespace
#endif

std::string probe_codes_for_test(bool force_half) noexcept {
#if OVT_HDR_SURFACE_NATIVE
  EmbeddedContext embedded;  // destroyed last, as in hdr_time_upload_for_test
  try {
    std::string why;
    if (!embedded.create(why)) {
      return "error=embedded context: " + why;
    }
    const ScopedCurrent current(embedded.display, embedded.surface, embedded.context);
    if (!current.ok()) {
      return "error=cannot make the embedded context current";
    }
    const std::string gl = gl_line();
    constexpr std::uint32_t kW = 256;
    constexpr std::uint32_t kH = 128;
    const std::unique_ptr<ovt::render::VideoSurface> video = ovt::render::VideoSurface::create("probe_codes");
    if (video == nullptr) {
      return "error=VideoSurface::create failed";
    }
    ovt::render::DisplayTarget offscreen;
    offscreen.width = static_cast<int>(kW);  // zoom 1 on a surface of the picture's size: device pixel = sample
    offscreen.height = static_cast<int>(kH);
    offscreen.interop = ovt::render::DisplayTarget::Interop::GlTexture;
    if (!video->init(offscreen)) {
      return std::string("error=init: ") + video->last_error();
    }
    std::array<std::vector<std::uint16_t>, 3> planes;
    planes[0].resize(static_cast<std::size_t>(kW) * kH);
    planes[1].resize(static_cast<std::size_t>(kW / 2) * (kH / 2));
    planes[2].resize(planes[1].size());
    for (std::uint32_t y = 0; y < kH; ++y) {
      for (std::uint32_t x = 0; x < kW; ++x) {
        planes[0][(static_cast<std::size_t>(y) * kW) + x] = luma_code(x, y);
      }
    }
    for (std::uint32_t y = 0; y < kH / 2; ++y) {
      for (std::uint32_t x = 0; x < kW / 2; ++x) {
        planes[1][(static_cast<std::size_t>(y) * (kW / 2)) + x] = cb_code(x, y);
        planes[2][(static_cast<std::size_t>(y) * (kW / 2)) + x] = cr_code(x, y);
      }
    }
    ovt::render::Picture pic;
    pic.coded_width = kW;
    pic.coded_height = kH;
    pic.crop = ovt::fb::Rect(0, 0, static_cast<std::int32_t>(kW), static_cast<std::int32_t>(kH));
    pic.num_planes = 3;
    pic.color.struct_size = sizeof(ovt_ColorDescription);
    pic.color.primaries = kH273PrimariesBt2020;
    pic.color.transfer = kH273TransferPq;
    pic.color.matrix = 9;  // BT.2020 NCL
    pic.color.full_range = 0;
    pic.color.chroma_siting = 1;
    pic.color.chroma_format = 1;
    pic.color.bit_depth = 10;
    pic.generation = 1;
    for (std::size_t p = 0; p < 3; ++p) {
      ovt::render::PlaneData& plane = pic.planes[p];  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
      plane.width = p == 0 ? kW : kW / 2;
      plane.height = p == 0 ? kH : kH / 2;
      plane.sample_bytes = 2;
      plane.stride_bytes = plane.width * 2U;
      plane.data = planes.at(p).data();
    }
    const ovt::render::detail::ScopedHalfPlanesForTest forced(force_half);  // reset on every way out
    video->set_frame(pic);
    ovt::render::ViewState view;
    view.zoom = 1.0;
    view.pan_x = kW / 2.0;
    view.pan_y = kH / 2.0;
    view.dither = false;
    if (std::string(video->last_error()).empty()) {
      video->render(view);
    }
    const std::string error = video->last_error();
    if (!error.empty()) {
      return "error=" + error;
    }
    int wrong = 0;
    std::string first_wrong;
    for (std::uint32_t y = 0; y < kH; ++y) {
      for (std::uint32_t x = 0; x < kW; ++x) {
        const ovt::render::Pick p = video->pick(static_cast<int>(x), static_cast<int>(y));
        const std::array<std::int32_t, 3> want = {luma_code(x, y), cb_code(x / 2, y / 2), cr_code(x / 2, y / 2)};
        const bool ok = p.hit && p.code[0] == want[0] && p.code[1] == want[1] && p.code[2] == want[2];
        if (!ok && first_wrong.empty()) {
          first_wrong = std::to_string(x) + "," + std::to_string(y) + " got " + std::to_string(p.code[0]) + " " +
                        std::to_string(p.code[1]) + " " + std::to_string(p.code[2]) + " want " +
                        std::to_string(want[0]) + " " + std::to_string(want[1]) + " " + std::to_string(want[2]);
        }
        wrong += ok ? 0 : 1;
      }
    }
    const ovt::render::Pick centre = video->pick(static_cast<int>(kW / 2), static_cast<int>(kH / 2));
    std::array<char, 200> numbers{};
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    std::snprintf(numbers.data(), numbers.size(),
                  "samples=%u wrong=%d force_half=%d window_bytes=%zu downloads=%llu centre_nits=%.2f", kW * kH, wrong,
                  force_half ? 1 : 0, ovt::render::detail::probe_window_plane_bytes(*video),
                  static_cast<unsigned long long>(ovt::render::detail::probe_window_downloads(*video)),
                  static_cast<double>(centre.nits_luminance));
    return std::string(numbers.data()) + " gl='" + gl + "' first_wrong='" + first_wrong + "' error=";
  } catch (const std::exception& e) {
    return std::string("error=") + e.what();
  }
#else
  static_cast<void>(force_half);
  return "error=built without libovt-render";
#endif
}

std::string hdr_time_upload_for_test(bool force_half, int frames) noexcept {
#if OVT_HDR_SURFACE_NATIVE
  EmbeddedContext embedded;  // destroyed last: after the VideoSurface and once no context of it is current
  try {
    std::string why;
    if (!embedded.create(why)) {
      return "error=embedded context: " + why;
    }
    const ScopedCurrent current(embedded.display, embedded.surface, embedded.context);
    if (!current.ok()) {
      return "error=cannot make the embedded context current";
    }
    const std::string gl = gl_line();
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "%s", gl.c_str());
    // Declared after `current`, so its EMBEDDED state goes while the context is still current.
    const std::unique_ptr<ovt::render::VideoSurface> video = ovt::render::VideoSurface::create("upload_timing");
    if (video == nullptr) {
      return "error=VideoSurface::create failed";
    }
    ovt::render::DisplayTarget offscreen;
    offscreen.width = 64;
    offscreen.height = 64;
    offscreen.interop = ovt::render::DisplayTarget::Interop::GlTexture;
    if (!video->init(offscreen)) {
      return std::string("error=init: ") + video->last_error();
    }
    constexpr std::uint32_t kW = 3840;
    constexpr std::uint32_t kH = 2160;
    // A luma ramp and neutral chroma, LSB-aligned 10-bit codes in 16-bit little-endian samples.
    std::array<std::vector<std::uint16_t>, 3> planes;
    planes[0].resize(static_cast<std::size_t>(kW) * kH);
    for (std::size_t i = 0; i < planes[0].size(); ++i) {
      planes[0][i] = static_cast<std::uint16_t>(64U + (i % kW) * (940U - 64U) / (kW - 1U));
    }
    planes[1].assign(static_cast<std::size_t>(kW / 2) * (kH / 2), 512);
    planes[2] = planes[1];
    ovt::render::Picture pic;
    pic.coded_width = kW;
    pic.coded_height = kH;
    pic.crop = ovt::fb::Rect(0, 0, static_cast<std::int32_t>(kW), static_cast<std::int32_t>(kH));
    pic.num_planes = 3;
    pic.color.struct_size = sizeof(ovt_ColorDescription);
    pic.color.primaries = kH273PrimariesBt2020;
    pic.color.transfer = kH273TransferPq;
    pic.color.matrix = 9;  // BT.2020 NCL
    pic.color.full_range = 0;
    pic.color.chroma_siting = 1;
    pic.color.chroma_format = 1;
    pic.color.bit_depth = 10;
    for (std::size_t p = 0; p < 3; ++p) {
      ovt::render::PlaneData& plane = pic.planes[p];  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
      plane.width = p == 0 ? kW : kW / 2;
      plane.height = p == 0 ? kH : kH / 2;
      plane.sample_bytes = 2;
      plane.stride_bytes = plane.width * 2U;
      plane.data = planes.at(p).data();
    }
    const ovt::render::detail::ScopedHalfPlanesForTest forced(force_half);  // reset on every way out
    std::vector<double> ms;
    std::string error;
    for (int i = 0; i < frames && error.empty(); ++i) {
      pic.generation = 1000U + static_cast<std::uint64_t>(i);
      const auto start = std::chrono::steady_clock::now();
      video->set_frame(pic);
      const auto end = std::chrono::steady_clock::now();
      error = video->last_error();
      ms.push_back(std::chrono::duration<double, std::milli>(end - start).count());
    }
    std::sort(ms.begin(), ms.end());
    const double median = ms.empty() ? 0.0 : ms[ms.size() / 2];
    const double worst = ms.empty() ? 0.0 : ms.back();
    std::array<char, 160> numbers{};
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    std::snprintf(numbers.data(), numbers.size(), "frames=%zu force_half=%d median_ms=%.2f max_ms=%.2f", ms.size(),
                  force_half ? 1 : 0, median, worst);
    return std::string(numbers.data()) + " gl='" + gl + "' error=" + error;
  } catch (const std::exception& e) {
    return std::string("error=") + e.what();
  }
#else
  static_cast<void>(force_half);
  static_cast<void>(frames);
  return "error=built without libovt-render";
#endif
}

}  // namespace ovt::android_shell
