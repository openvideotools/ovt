// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Android NATIVE target's EGL backend (chapter 10 §10.4.3, WI-A.401): EGL + ANativeWindow calls behind the
// EglBackend seam of android_egl_rules.h, which holds every decision. One window, its own EGLContext (not shared with
// Qt's: the EMBEDDED path's context belongs to WI-A.403), on the process's default EGLDisplay. Android only.
//
// SPEC-ASSUMPTION(#1630): libplacebo's OpenGL swapchain on top of this output, and the VideoSurface NATIVE path for
// DisplayTarget::Kind::AndroidWindow, arrive in the second part of the split (#1630).

// Built into Android builds only (render/CMakeLists.txt); the guard keeps the host-side clang-tidy job from parsing it.
#if defined(__ANDROID__)

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <android/data_space.h>
#include <android/log.h>
#include <android/native_window.h>

#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include <libplacebo/colorspace.h>

#include "platform/android_egl.h"
#include "platform/android_egl_rules.h"

#ifndef EGL_GL_COLORSPACE_BT2020_HLG_EXT
#define EGL_GL_COLORSPACE_BT2020_HLG_EXT 0x3540  // EGL_EXT_gl_colorspace_bt2020_hlg, newer than some NDK headers
#endif

namespace ovt::render::detail {

// The rules spell the NDK and EGL values out so that they compile on every host; they must be these.
static_assert(kDataspaceStandardBt709 == STANDARD_BT709);
static_assert(kDataspaceStandardBt2020 == STANDARD_BT2020);
static_assert(kDataspaceTransferSmpte170m == TRANSFER_SMPTE_170M);
static_assert(kDataspaceTransferSt2084 == TRANSFER_ST2084);
static_assert(kDataspaceTransferHlg == TRANSFER_HLG);
static_assert(kDataspaceRangeFull == RANGE_FULL);
static_assert(kDataspaceRangeLimited == RANGE_LIMITED);
static_assert((kDataspaceStandardBt2020 | kDataspaceTransferSt2084 | kDataspaceRangeFull) == ADATASPACE_BT2020_PQ);
static_assert((kDataspaceStandardBt2020 | kDataspaceTransferHlg | kDataspaceRangeFull) == ADATASPACE_BT2020_HLG);
static_assert((kDataspaceStandardBt709 | kDataspaceTransferSmpte170m | kDataspaceRangeLimited) == ADATASPACE_BT709);
static_assert(kEglGlColorspace == EGL_GL_COLORSPACE_KHR);
static_assert(kEglColorspaceBt2020Pq == EGL_GL_COLORSPACE_BT2020_PQ_EXT);
static_assert(kEglColorspaceBt2020Hlg == EGL_GL_COLORSPACE_BT2020_HLG_EXT);
static_assert(kEglSmpte2086PrimaryRx == EGL_SMPTE2086_DISPLAY_PRIMARY_RX_EXT);
static_assert(kEglSmpte2086PrimaryRy == EGL_SMPTE2086_DISPLAY_PRIMARY_RY_EXT);
static_assert(kEglSmpte2086PrimaryGx == EGL_SMPTE2086_DISPLAY_PRIMARY_GX_EXT);
static_assert(kEglSmpte2086PrimaryGy == EGL_SMPTE2086_DISPLAY_PRIMARY_GY_EXT);
static_assert(kEglSmpte2086PrimaryBx == EGL_SMPTE2086_DISPLAY_PRIMARY_BX_EXT);
static_assert(kEglSmpte2086PrimaryBy == EGL_SMPTE2086_DISPLAY_PRIMARY_BY_EXT);
static_assert(kEglSmpte2086WhiteX == EGL_SMPTE2086_WHITE_POINT_X_EXT);
static_assert(kEglSmpte2086WhiteY == EGL_SMPTE2086_WHITE_POINT_Y_EXT);
static_assert(kEglSmpte2086MaxLuminance == EGL_SMPTE2086_MAX_LUMINANCE_EXT);
static_assert(kEglSmpte2086MinLuminance == EGL_SMPTE2086_MIN_LUMINANCE_EXT);
static_assert(kEglCta8613MaxCll == EGL_CTA861_3_MAX_CONTENT_LIGHT_LEVEL_EXT);
static_assert(kEglCta8613MaxFall == EGL_CTA861_3_MAX_FRAME_AVERAGE_LEVEL_EXT);
static_assert(kEglMetadataScaling == EGL_METADATA_SCALING_EXT);

namespace {

std::string egl_error(const char* what) {
  std::array<char, 16> code{};
  (void)std::snprintf(code.data(), code.size(), "0x%x", static_cast<unsigned>(eglGetError()));
  return std::string(what) + " failed (" + code.data() + ")";
}

class AndroidEglBackend final : public EglBackend {
 public:
  explicit AndroidEglBackend(ANativeWindow* window) : window_(window) {}
  AndroidEglBackend(const AndroidEglBackend&) = delete;
  AndroidEglBackend& operator=(const AndroidEglBackend&) = delete;
  AndroidEglBackend(AndroidEglBackend&&) = delete;
  AndroidEglBackend& operator=(AndroidEglBackend&&) = delete;
  ~AndroidEglBackend() override {
    destroy();
    if (window_ != nullptr) {
      ANativeWindow_release(window_);
    }
  }

  int set_dataspace(std::int32_t dataspace) override { return ANativeWindow_setBuffersDataSpace(window_, dataspace); }

  bool init_display(std::string& error) override {
    if (display_ != EGL_NO_DISPLAY) {
      return true;
    }
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY || eglInitialize(display, nullptr, nullptr) != EGL_TRUE) {
      error = egl_error("eglInitialize");
      return false;
    }
    display_ = display;
    return true;
  }

  bool has_extension(const char* name) override {
    const char* list = display_ != EGL_NO_DISPLAY ? eglQueryString(display_, EGL_EXTENSIONS) : nullptr;
    if (list == nullptr) {
      return false;
    }
    const std::string padded = std::string(" ") + list + " ";
    return padded.find(std::string(" ") + name + " ") != std::string::npos;
  }

  bool create_context(int bits, std::string& error) override {
    destroy();
    config_ = choose_config(bits);
    if (config_ == nullptr) {
      error = std::string("no ") + (bits == 10 ? "RGB10A2" : "RGBA8") + " ES3 window config";
      return false;
    }
    const std::array<EGLint, 3> attribs{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    context_ = eglCreateContext(display_, config_, EGL_NO_CONTEXT, attribs.data());
    if (context_ == EGL_NO_CONTEXT) {
      error = egl_error("eglCreateContext");
      return false;
    }
    return true;
  }

  bool create_surface(std::int32_t colorspace, std::string& error) override {
    const std::array<EGLint, 3> attribs{EGL_GL_COLORSPACE_KHR, colorspace, EGL_NONE};
    surface_ = eglCreateWindowSurface(display_, config_, window_, colorspace != 0 ? attribs.data() : nullptr);
    if (surface_ == EGL_NO_SURFACE) {
      error = egl_error("eglCreateWindowSurface");
      return false;
    }
    return true;
  }

  bool surface_attrib(std::int32_t attrib, std::int32_t value) override {
    return eglSurfaceAttrib(display_, surface_, attrib, value) == EGL_TRUE;
  }

  void destroy() override {
    if (display_ == EGL_NO_DISPLAY) {
      return;
    }
    if (eglGetCurrentContext() == context_ && context_ != EGL_NO_CONTEXT) {
      eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    if (surface_ != EGL_NO_SURFACE) {
      eglDestroySurface(display_, surface_);
    }
    if (context_ != EGL_NO_CONTEXT) {
      eglDestroyContext(display_, context_);
    }
    surface_ = EGL_NO_SURFACE;
    context_ = EGL_NO_CONTEXT;
    config_ = nullptr;
    // No eglTerminate: Qt's GLES context lives on the same EGLDisplay in this process.
  }

  bool make_current() override { return eglMakeCurrent(display_, surface_, surface_, context_) == EGL_TRUE; }

  void release_current() override {
    if (display_ != EGL_NO_DISPLAY && eglGetCurrentContext() == context_ && context_ != EGL_NO_CONTEXT) {
      eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
  }

  bool swap_buffers() override { return eglSwapBuffers(display_, surface_) == EGL_TRUE; }

  void log(Level level, const char* tag, const std::string& line) override {
    const int priority = level == Level::Error  ? ANDROID_LOG_ERROR
                         : level == Level::Warn ? ANDROID_LOG_WARN
                                                : ANDROID_LOG_INFO;
    __android_log_write(priority, tag, line.c_str());
  }

 private:
  // An ES3 window config with exactly `bits` per colour channel. eglChooseConfig sorts larger depths first, so the
  // exact match is picked by hand (no FP16 or 8-bit stand-in for a 10-bit request).
  EGLConfig choose_config(int bits) {
    const EGLint alpha = bits == 10 ? 2 : 8;
    const std::array<EGLint, 13> attribs{EGL_RENDERABLE_TYPE,
                                         EGL_OPENGL_ES3_BIT,
                                         EGL_SURFACE_TYPE,
                                         EGL_WINDOW_BIT,
                                         EGL_RED_SIZE,
                                         bits,
                                         EGL_GREEN_SIZE,
                                         bits,
                                         EGL_BLUE_SIZE,
                                         bits,
                                         EGL_ALPHA_SIZE,
                                         alpha,
                                         EGL_NONE};
    EGLint count = 0;
    if (eglChooseConfig(display_, attribs.data(), nullptr, 0, &count) != EGL_TRUE || count <= 0) {
      return nullptr;
    }
    std::vector<EGLConfig> configs(static_cast<std::size_t>(count));
    if (eglChooseConfig(display_, attribs.data(), configs.data(), count, &count) != EGL_TRUE) {
      return nullptr;
    }
    for (EGLConfig config : configs) {
      EGLint red = 0;
      EGLint green = 0;
      EGLint blue = 0;
      EGLint alpha_size = 0;
      eglGetConfigAttrib(display_, config, EGL_RED_SIZE, &red);
      eglGetConfigAttrib(display_, config, EGL_GREEN_SIZE, &green);
      eglGetConfigAttrib(display_, config, EGL_BLUE_SIZE, &blue);
      eglGetConfigAttrib(display_, config, EGL_ALPHA_SIZE, &alpha_size);
      if (red == bits && green == bits && blue == bits && alpha_size == alpha) {
        return config;
      }
    }
    return nullptr;
  }

  ANativeWindow* window_ = nullptr;
  EGLDisplay display_ = EGL_NO_DISPLAY;
  EGLConfig config_ = nullptr;
  EGLContext context_ = EGL_NO_CONTEXT;
  EGLSurface surface_ = EGL_NO_SURFACE;
};

}  // namespace

std::unique_ptr<GlNativeOutput> create_android_gl_output(ANativeWindow* window) {
  if (window == nullptr) {
    return nullptr;
  }
  ANativeWindow_acquire(window);  // the output holds its own reference, released with it
  return std::make_unique<GlNativeOutput>(std::make_unique<AndroidEglBackend>(window));
}

HdrStaticMetadata hdr_static_metadata(const struct pl_hdr_metadata& hdr) {
  HdrStaticMetadata m;
  m.red_x = hdr.prim.red.x;
  m.red_y = hdr.prim.red.y;
  m.green_x = hdr.prim.green.x;
  m.green_y = hdr.prim.green.y;
  m.blue_x = hdr.prim.blue.x;
  m.blue_y = hdr.prim.blue.y;
  m.white_x = hdr.prim.white.x;
  m.white_y = hdr.prim.white.y;
  m.max_luma = hdr.max_luma;
  m.min_luma = hdr.min_luma;
  m.max_cll = hdr.max_cll;
  m.max_fall = hdr.max_fall;
  return m;
}

}  // namespace ovt::render::detail

#endif  // defined(__ANDROID__)
