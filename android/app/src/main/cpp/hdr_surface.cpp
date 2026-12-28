// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// HdrSurfaceView's native side (WI-0.052, WI-A.400, WI-A.401b); see hdr_surface.h. Two producers can hold the
// window, never both at once (Reviewer D, #1730 part 2 plan check):
//   - NATIVE (HDR display, Pq10/Hlg10): a VideoSurface that starts EMBEDDED on a context of its own (EmbeddedContext)
//     and is retarget()ed to the window (§10.4.3, #1630). It shows the pattern as a decoded frame (hdr_frame.h).
//   - SDR pattern (TEMPORARY, removed by WI-A.454): on an SDR display NATIVE is never requested (WI-A.401b AT2), so
//     the window keeps the WI-0.052 plain-GLES pattern, drawn as scissored clears. Builds without libovt-render
//     (OVT_HDR_SURFACE_NATIVE 0) use it for HDR displays too.
// Threading (D's C1): every entry point runs on the UI thread under State::mutex, and so does every VideoSurface
// call; each one leaves the context that was current before it (none, on the UI thread) current again. WI-A.454,
// which feeds decoded frames, must post them to this thread, never call set_frame() from a decoder or the Qt render
// thread.

#include "hdr_surface.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <android/data_space.h>
#include <android/log.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if OVT_HDR_SURFACE_NATIVE
#include "hdr_frame.h"
#include "ovt/render/picture.h"
#include "ovt/render/video_surface.h"
#include "pipeline/plane_format_hooks.h"
#include "platform/android_egl.h"
#include "platform/android_egl_rules.h"
#endif

// EGL_EXT_gl_colorspace_bt2020_pq / _hlg tokens, for NDK headers that predate them.
#ifndef EGL_GL_COLORSPACE_KHR
#define EGL_GL_COLORSPACE_KHR 0x309D
#endif
#ifndef EGL_GL_COLORSPACE_BT2020_PQ_EXT
#define EGL_GL_COLORSPACE_BT2020_PQ_EXT 0x3340
#endif
#ifndef EGL_GL_COLORSPACE_BT2020_HLG_EXT
#define EGL_GL_COLORSPACE_BT2020_HLG_EXT 0x3540
#endif

namespace ovt::android_shell {

// hdr_pattern.h spells the ADataSpace fields as numbers so that the host test can use them; they must be the NDK's.
static_assert(kStandardBt709 == STANDARD_BT709);
static_assert(kStandardBt2020 == STANDARD_BT2020);
static_assert(kTransferSmpte170m == TRANSFER_SMPTE_170M);
static_assert(kTransferSt2084 == TRANSFER_ST2084);
static_assert(kTransferHlg == TRANSFER_HLG);
static_assert(kRangeFull == RANGE_FULL);
static_assert(kRangeLimited == RANGE_LIMITED);
// The field combinations dataspace_for() returns are the NDK's named dataspaces.
static_assert((kStandardBt2020 | kTransferSt2084 | kRangeFull) == ADATASPACE_BT2020_PQ);
static_assert((kStandardBt2020 | kTransferHlg | kRangeFull) == ADATASPACE_BT2020_HLG);
static_assert((kStandardBt709 | kTransferSmpte170m | kRangeLimited) == ADATASPACE_BT709);

namespace {

constexpr const char* kLogTag = "OVT";
// Normative tag of the `dataspace=<name>` line (chapter 13 §13.4.4; chapter 14 §14.11 and the phase-0 demo grep it).
constexpr const char* kHdrLogTag = "OVT_HDR";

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

enum class Producer : std::uint8_t { None, SdrPattern, Native };

const char* producer_name(Producer p) {
  switch (p) {
    case Producer::SdrPattern:
      return "sdr-pattern";
    case Producer::Native:
      return "native";
    case Producer::None:
      break;
  }
  return "none";
}

#if OVT_HDR_SURFACE_NATIVE
// The GLES 3 context the VideoSurface is init()ed on before it is retargeted to the window (VideoSurface::init
// refuses a window target, #1630): a 1x1 pbuffer, or no drawable where EGL_KHR_surfaceless_context exists and no
// ES3 config has EGL_PBUFFER_BIT. It draws nothing on screen and never refers to the window.
struct EmbeddedContext {
  EGLDisplay display = EGL_NO_DISPLAY;
  EGLContext context = EGL_NO_CONTEXT;
  EGLSurface surface = EGL_NO_SURFACE;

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
#endif

struct State {
  std::mutex mutex;
  std::thread::id owner;  // the UI thread, set by the first entry point (C1)
  std::vector<std::int32_t> hdr_types;
  bool force_types = false;  // hdr_force_hdr_types_for_test
  std::vector<std::int32_t> forced_types;
  float headroom = 1.0F;
  bool hdr_disabled = false;  // set by RND-0050 for the rest of the process (§10.4.3 "for this session")

  SurfaceLifecycle lifecycle;  // which window is attached and what the callbacks must do (WI-A.400)
  ANativeWindow* window = nullptr;
  OutputEncoding encoding = OutputEncoding::Srgb8;
  EGLDisplay display = EGL_NO_DISPLAY;
  EGLContext context = EGL_NO_CONTEXT;
  EGLSurface surface = EGL_NO_SURFACE;

  Producer producer = Producer::None;                        // what holds the window now
  bool attempted = false;                                    // a producer was started for this window (ready or not)
  OutputEncoding attempted_display = OutputEncoding::Srgb8;  // display_encoding() when that producer was started
  int native_failures = 0;                                   // full NATIVE failures in this process (C3)
  std::string native_error;                                  // the last one's reason, "" when none
  std::uint64_t presented = 0;  // NATIVE frames rendered without an error since the last start
  std::string render_error;     // the last NATIVE set_frame/render error since the last start, "" when none
#if OVT_HDR_SURFACE_NATIVE
  EmbeddedContext embedded;
  std::unique_ptr<ovt::render::VideoSurface> video;        // set while producer == Native
  HdrFrame frame;                                          // kept for the life of the surface (D's C5)
  OutputEncoding native_requested = OutputEncoding::Pq10;  // what the window was retargeted with
  std::uint64_t generation = 0;
#endif
};

State& state() {
  static State instance;
  return instance;
}

// A window-surface ES3 config with exactly `bits` per colour channel (10 + alpha 2 for HDR, 8 + alpha 8 for SDR).
// eglChooseConfig sorts larger depths first, so an exact match is picked by hand (no FP16 or 8-bit stand-in).
EGLConfig choose_config(EGLDisplay display, int bits) {
  const int alpha = bits == 10 ? 2 : 8;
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
  if (eglChooseConfig(display, attribs.data(), nullptr, 0, &count) != EGL_TRUE || count <= 0) {
    return nullptr;
  }
  std::vector<EGLConfig> configs(static_cast<std::size_t>(count));
  if (eglChooseConfig(display, attribs.data(), configs.data(), count, &count) != EGL_TRUE) {
    return nullptr;
  }
  for (EGLint i = 0; i < count; ++i) {
    EGLConfig config = configs[static_cast<std::size_t>(i)];
    EGLint red = 0;
    EGLint green = 0;
    EGLint blue = 0;
    EGLint alpha_size = 0;
    eglGetConfigAttrib(display, config, EGL_RED_SIZE, &red);
    eglGetConfigAttrib(display, config, EGL_GREEN_SIZE, &green);
    eglGetConfigAttrib(display, config, EGL_BLUE_SIZE, &blue);
    eglGetConfigAttrib(display, config, EGL_ALPHA_SIZE, &alpha_size);
    if (red == bits && green == bits && blue == bits && alpha_size == alpha) {
      return config;
    }
  }
  return nullptr;
}

// Sets the dataspace of `encoding` on the window. Returns ANativeWindow_setBuffersDataSpace's result (0 = success).
int set_dataspace(ANativeWindow* window, OutputEncoding encoding) {
  return ANativeWindow_setBuffersDataSpace(window, dataspace_for(encoding));
}

void report_rnd_0050(State& s, int rc) {
  if (!s.hdr_disabled) {
    __android_log_print(ANDROID_LOG_WARN, kLogTag,
                        "RND-0050 ANativeWindow_setBuffersDataSpace failed (%d); HDR output disabled for this session",
                        rc);
  }
  s.hdr_disabled = true;
}

void destroy_egl(State& s) {
  if (s.display != EGL_NO_DISPLAY) {
    if (eglGetCurrentContext() == s.context && s.context != EGL_NO_CONTEXT) {
      eglMakeCurrent(s.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    if (s.surface != EGL_NO_SURFACE) {
      eglDestroySurface(s.display, s.surface);
    }
    if (s.context != EGL_NO_CONTEXT) {
      eglDestroyContext(s.display, s.context);
    }
    // No eglTerminate: Qt's GLES context lives on the same EGLDisplay in this process.
  }
  s.surface = EGL_NO_SURFACE;
  s.context = EGL_NO_CONTEXT;
  s.display = EGL_NO_DISPLAY;
}

// Creates context and window surface for `encoding` on s.window. Returns false (and cleans up) on failure.
bool create_egl(State& s, OutputEncoding encoding) {
  s.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (s.display == EGL_NO_DISPLAY || eglInitialize(s.display, nullptr, nullptr) != EGL_TRUE) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "hdr_surface: eglInitialize failed (0x%x)", eglGetError());
    s.display = EGL_NO_DISPLAY;
    return false;
  }
  const bool hdr = encoding != OutputEncoding::Srgb8;
  EGLConfig config = choose_config(s.display, hdr ? 10 : 8);
  if (config == nullptr) {
    __android_log_print(ANDROID_LOG_WARN, kLogTag, "hdr_surface: no %s EGL config", hdr ? "RGB10A2" : "RGBA8");
    destroy_egl(s);
    return false;
  }
  const std::array<EGLint, 3> context_attribs{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  s.context = eglCreateContext(s.display, config, EGL_NO_CONTEXT, context_attribs.data());
  if (s.context == EGL_NO_CONTEXT) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "hdr_surface: eglCreateContext failed (0x%x)", eglGetError());
    destroy_egl(s);
    return false;
  }
  // Tag the EGL surface too when the driver knows the BT.2020 colourspaces (§10.4.3 step 3). The values are written
  // as they are: the pattern is already PQ/HLG encoded.
  const char* extension =
      encoding == OutputEncoding::Pq10 ? "EGL_EXT_gl_colorspace_bt2020_pq" : "EGL_EXT_gl_colorspace_bt2020_hlg";
  if (hdr && has_extension(s.display, extension)) {
    const std::array<EGLint, 3> surface_attribs{
        EGL_GL_COLORSPACE_KHR,
        encoding == OutputEncoding::Pq10 ? EGL_GL_COLORSPACE_BT2020_PQ_EXT : EGL_GL_COLORSPACE_BT2020_HLG_EXT,
        EGL_NONE};
    s.surface = eglCreateWindowSurface(s.display, config, s.window, surface_attribs.data());
  }
  if (s.surface == EGL_NO_SURFACE) {
    s.surface = eglCreateWindowSurface(s.display, config, s.window, nullptr);
  }
  if (s.surface == EGL_NO_SURFACE) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "hdr_surface: eglCreateWindowSurface failed (0x%x)", eglGetError());
    destroy_egl(s);
    return false;
  }
  return true;
}

// The SDR pattern (TEMPORARY until WI-A.454, see the top of this file).
bool draw_pattern(State& s) {
  const ScopedCurrent current(s.display, s.surface, s.context);
  if (!current.ok()) {
    return false;
  }
  EGLint width = 0;
  EGLint height = 0;
  eglQuerySurface(s.display, s.surface, EGL_WIDTH, &width);
  eglQuerySurface(s.display, s.surface, EGL_HEIGHT, &height);
  glViewport(0, 0, width, height);
  glDisable(GL_DITHER);  // the codes are exact; GLES dithering would perturb them
  glDisable(GL_BLEND);
  glDisable(GL_SCISSOR_TEST);
  glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_SCISSOR_TEST);
  constexpr float kMaxCode = 1023.0F;
  for (const PatternRect& rect : build_test_pattern(width, height, s.encoding)) {
    // GL's scissor origin is the bottom-left corner; the pattern's is the top-left one.
    glScissor(rect.x, height - rect.y - rect.height, rect.width, rect.height);
    glClearColor(static_cast<float>(rect.code[0]) / kMaxCode, static_cast<float>(rect.code[1]) / kMaxCode,
                 static_cast<float>(rect.code[2]) / kMaxCode, 1.0F);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  glDisable(GL_SCISSOR_TEST);
  const bool swapped = eglSwapBuffers(s.display, s.surface) == EGL_TRUE;
  if (!swapped) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "hdr_surface: eglSwapBuffers failed (0x%x)", eglGetError());
  }
  return swapped;
}

ANativeWindow* as_window(SurfaceLifecycle::Window window) {
  return static_cast<ANativeWindow*>(window);
}

// Tears down the EGL state of the attached window and releases `window`, the reference the lifecycle handed back.
void stop_producer(State& s);

void teardown_locked(State& s, SurfaceLifecycle::Window window) {
  stop_producer(s);  // C2: nothing refers to the window before its reference goes
  s.attempted = false;
  if (window != nullptr) {
    ANativeWindow_release(as_window(window));
  }
  s.window = nullptr;
  s.encoding = OutputEncoding::Srgb8;
}

// SPEC-ASSUMPTION(#436): tags s.window with `encoding` and logs the normative line. The tag is applied before the EGL
// surface exists (§10.4.3 step 1) and again after it, because libEGL's eglCreateWindowSurface sets the window dataspace
// from EGL_GL_COLORSPACE (UNKNOWN when none is given) and SurfaceFlinger takes the dataspace of each queued buffer.
// Returns false when an HDR tag was refused (RND-0050) and the caller must fall back to Srgb8.
bool tag_and_create(State& s, OutputEncoding encoding) {
  int rc = set_dataspace(s.window, encoding);
  if (rc == 0 && create_egl(s, encoding)) {
    rc = set_dataspace(s.window, encoding);
    if (rc != 0) {
      destroy_egl(s);
    }
  } else if (rc == 0) {
    return false;  // EGL failed; logged by create_egl
  }
  if (rc != 0) {
    if (encoding != OutputEncoding::Srgb8) {
      report_rnd_0050(s, rc);
    } else {
      __android_log_print(ANDROID_LOG_WARN, kLogTag, "hdr_surface: SDR dataspace refused (%d)", rc);
    }
    return false;
  }
  s.encoding = encoding;
  __android_log_print(ANDROID_LOG_INFO, kHdrLogTag, "dataspace=%s", dataspace_log_name(encoding));
  return true;
}

void check_owner(State& s) {
  const std::thread::id self = std::this_thread::get_id();
  if (s.owner == std::thread::id{}) {
    s.owner = self;
  } else if (s.owner != self) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "hdr_surface: called off its owner thread (C1)");
    assert(false && "hdr_surface: every call must come from the UI thread");
  }
}

// The encoding the display's HDR types ask for (§10.4.3 rule), whether or not HDR output was disabled since.
OutputEncoding display_encoding(const State& s) {
  return choose_encoding(s.force_types ? s.forced_types : s.hdr_types);
}

// The encoding the display asks for, Srgb8 once HDR output was disabled in this process (RND-0050 or no 10-bit
// surface, here or in libovt-render).
OutputEncoding wanted_encoding(const State& s) {
  bool disabled = s.hdr_disabled;
#if OVT_HDR_SURFACE_NATIVE
  disabled = disabled || ovt::render::detail::android_hdr_disabled();
#endif
  return disabled ? OutputEncoding::Srgb8 : display_encoding(s);
}

#if OVT_HDR_SURFACE_NATIVE
using RenderEncoding = ovt::render::DisplayTarget::OutputEncoding;

OutputEncoding from_render(RenderEncoding e) {
  switch (e) {
    case RenderEncoding::Pq10:
      return OutputEncoding::Pq10;
    case RenderEncoding::Hlg10:
      return OutputEncoding::Hlg10;
    default:
      return OutputEncoding::Srgb8;
  }
}

ovt::render::DisplayTarget window_target(const State& s, OutputEncoding encoding) {
  ovt::render::DisplayTarget t;
  t.kind = ovt::render::DisplayTarget::Kind::AndroidWindow;
  t.native = s.window;
  t.width = std::max(1, ANativeWindow_getWidth(s.window));
  t.height = std::max(1, ANativeWindow_getHeight(s.window));
  t.encoding = encoding == OutputEncoding::Pq10 ? RenderEncoding::Pq10 : RenderEncoding::Hlg10;
  t.hdr_capable = true;
  t.headroom = std::max(1.0F, s.headroom);
  return t;
}

// The pattern frame as a Picture; the planes stay in s.frame (set_frame copies them before it returns).
ovt::render::Picture pattern_picture(State& s) {
  const HdrFrame& f = s.frame;
  ovt::render::Picture pic;
  pic.coded_width = static_cast<std::uint32_t>(f.width);
  pic.coded_height = static_cast<std::uint32_t>(f.height);
  pic.crop = ovt::fb::Rect(0, 0, f.width, f.height);
  pic.num_planes = 3;
  pic.color.struct_size = sizeof(ovt_ColorDescription);
  pic.color.primaries = kH273PrimariesBt2020;
  pic.color.transfer = f.transfer;
  pic.color.matrix = kH273MatrixIdentity;
  pic.color.full_range = 1;
  pic.color.chroma_siting = 0;  // 4:4:4: no siting
  pic.color.chroma_format = 3;
  pic.color.bit_depth = 10;
  for (std::size_t p = 0; p < 3; ++p) {
    ovt::render::PlaneData& plane = pic.planes[p];  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
    plane.data = f.planes.at(p).data();
    plane.width = pic.coded_width;
    plane.height = pic.coded_height;
    plane.sample_bytes = 2;
    plane.stride_bytes = pic.coded_width * 2U;
  }
  pic.generation = ++s.generation;
  return pic;
}

// Fit the frame into the window, centred.
ovt::render::ViewState pattern_view(const State& s) {
  ovt::render::ViewState v;
  const double w = std::max(1, ANativeWindow_getWidth(s.window));
  const double h = std::max(1, ANativeWindow_getHeight(s.window));
  v.zoom = std::min(w / s.frame.width, h / s.frame.height);
  v.pan_x = s.frame.width / 2.0;
  v.pan_y = s.frame.height / 2.0;
  v.background_rgba = 0x000000FF;
  return v;
}

void close_native(State& s) {
  if (s.video != nullptr) {
    // The VideoSurface's NATIVE output destroys its swapchain, EGL surface and context and releases its own window
    // reference; its EMBEDDED state needs the embedded context current.
    const ScopedCurrent current(s.embedded.display, s.embedded.surface, s.embedded.context);
    s.video.reset();
  }
  s.embedded.destroy();
}

// C3: NATIVE failed completely (no EGL window surface, pl_opengl or swapchain). Nothing is drawn into the window:
// the sibling is not ready, and the user keeps seeing the Qt EMBEDDED picture, which covers the sibling until
// WI-A.454 cuts the NATIVE-mode hole (AndroidShell.qml) - which it must do only for a ready sibling. Retried on the
// next surfaceCreated or a DisplayCaps change of the wanted encoding, never per draw.
bool native_failed(State& s, const std::string& why) {
  ++s.native_failures;
  s.native_error = why.empty() ? std::string("RND-0002 NATIVE target failed") : why;
  __android_log_print(ANDROID_LOG_ERROR, kLogTag, "hdr_surface: NATIVE failed, sibling not drawn: %s",
                      s.native_error.c_str());
  close_native(s);
  return false;
}

bool open_native(State& s, OutputEncoding wanted) {
  std::string why;
  if (!s.embedded.create(why)) {
    return native_failed(s, "RND-0002 hdr_surface: embedded context: " + why);
  }
  const ScopedCurrent current(s.embedded.display, s.embedded.surface, s.embedded.context);
  if (!current.ok()) {
    return native_failed(s, "RND-0002 hdr_surface: embedded context: eglMakeCurrent failed");
  }
  auto video = ovt::render::VideoSurface::create("hdr_surface");
  if (video == nullptr) {
    return native_failed(s, "RND-0002 hdr_surface: VideoSurface::create failed");
  }
  ovt::render::DisplayTarget offscreen;
  offscreen.width = kFrameWidth;
  offscreen.height = kFrameHeight;
  offscreen.interop = ovt::render::DisplayTarget::Interop::GlTexture;
  s.video = std::move(video);
  if (!s.video->init(offscreen)) {
    return native_failed(s, s.video->last_error());
  }
  s.native_requested = wanted;
  s.video->retarget(window_target(s, wanted));
  if (*s.video->last_error() != '\0') {
    return native_failed(s, s.video->last_error());
  }
  s.encoding = from_render(s.video->active_encoding());
  if (s.encoding == OutputEncoding::Srgb8) {
    s.hdr_disabled = true;  // RND-0050 or no 10-bit surface: libovt-render logged it and drew SRGB on the window
  }
  s.native_error.clear();
  s.frame = build_pattern_frame(wanted);
  // The new pl_gpu starts with empty slots (#1630): the frame goes in the same locked section as the retarget.
  s.presented = 0;
  s.render_error.clear();
  s.video->set_frame(pattern_picture(s));
  if (*s.video->last_error() != '\0') {
    // A refused frame (e.g. RND-0001 without a sampleable r16, #1736) is not a NATIVE failure: the window is set up,
    // but nothing is presented. The device ATs read it (HdrSurfaceTest): never a PASS without a presented frame.
    s.render_error = s.video->last_error();
    __android_log_print(ANDROID_LOG_WARN, kLogTag, "hdr_surface: set_frame: %s", s.render_error.c_str());
  }
  return true;
}

bool draw_native(State& s) {
  const ScopedCurrent current(s.embedded.display, s.embedded.surface, s.embedded.context);
  if (!current.ok()) {
    return false;
  }
  s.video->render(pattern_view(s));
  const char* error = s.video->last_error();
  if (*error != '\0') {
    if (s.render_error != error) {
      __android_log_print(ANDROID_LOG_WARN, kLogTag, "hdr_surface: render: %s", error);
    }
    s.render_error = error;
    return false;
  }
  ++s.presented;
  return true;
}
#endif

// Gives the window to the producer the display asks for. Exactly one producer holds the window: the caller stopped
// the previous one (D's condition 1 on option 1).
bool start_producer(State& s) {
  const OutputEncoding wanted = wanted_encoding(s);
  bool ready = false;
#if OVT_HDR_SURFACE_NATIVE
  if (wanted != OutputEncoding::Srgb8) {
    ready = open_native(s, wanted);
    s.producer = ready ? Producer::Native : Producer::None;
    s.attempted = true;
    s.attempted_display = display_encoding(s);
    return ready;
  }
#endif
  // TEMPORARY until WI-A.454: the SDR display keeps the WI-0.052 plain-GLES pattern (NATIVE is never requested there,
  // WI-A.401b AT2). Builds without libovt-render use it for HDR too.
  ready = tag_and_create(s, wanted);
  if (!ready && wanted != OutputEncoding::Srgb8) {
    ready = tag_and_create(s, OutputEncoding::Srgb8);  // RND-0050 or no 10-bit config: SDR fallback
  }
  s.producer = ready ? Producer::SdrPattern : Producer::None;
  s.attempted = true;
  s.attempted_display = display_encoding(s);
  return ready;
}

void stop_producer(State& s) {
#if OVT_HDR_SURFACE_NATIVE
  close_native(s);
#endif
  destroy_egl(s);
  s.producer = Producer::None;
  s.encoding = OutputEncoding::Srgb8;
}

bool draw(State& s) {
  switch (s.producer) {
    case Producer::SdrPattern:
      return draw_pattern(s);
    case Producer::Native:
#if OVT_HDR_SURFACE_NATIVE
      return draw_native(s);
#else
      return false;
#endif
    case Producer::None:
      break;
  }
  return false;
}

// The producer start_producer() gives the window to for `wanted`.
Producer producer_for(OutputEncoding wanted) {
#if OVT_HDR_SURFACE_NATIVE
  return wanted != OutputEncoding::Srgb8 ? Producer::Native : Producer::SdrPattern;
#else
  static_cast<void>(wanted);
  return Producer::SdrPattern;
#endif
}

// A DisplayCaps change (or a forced one in a test) while a window is attached. It acts only when the display's own
// encoding changed since the current producer was started. When the producer or encoding the display now gets differs
// from the current one, the old producer lets go of the window completely, then the new one takes it, under the same
// lock (D's condition 1); the window reference stays with the lifecycle. The display's encoding is the trigger, not the
// wanted one: a NATIVE start that fell back to SRGB (RND-0050, no 10-bit surface) disables HDR, so it already wants
// Srgb8, and it must still give the window to the SDR pattern when the display itself turns SDR (option 1: NATIVE only
// for Pq10/Hlg10; seen in the Mini's emulator run 1, 12-27).
void reconfigure_locked(State& s) {
  if (s.window == nullptr || !s.attempted || display_encoding(s) == s.attempted_display) {
    return;
  }
  const OutputEncoding wanted = wanted_encoding(s);
  if (s.producer != Producer::None && s.producer == producer_for(wanted) && s.encoding == wanted) {
    s.attempted_display = display_encoding(s);  // the same producer and encoding: nothing to hand over
    return;
  }
  __android_log_print(ANDROID_LOG_INFO, kLogTag, "hdr_surface: display now wants %s, switching from %s",
                      dataspace_log_name(wanted), producer_name(s.producer));
  stop_producer(s);
  const bool ready = start_producer(s);
  s.lifecycle.init_result(ready);
  if (ready && s.lifecycle.should_draw()) {
    static_cast<void>(draw(s));
  }
}

}  // namespace

void hdr_set_display(std::span<const std::int32_t> hdr_types, const DisplayInfo& info) noexcept {
  State& s = state();
  const std::lock_guard lock(s.mutex);
  try {
    s.hdr_types.assign(hdr_types.begin(), hdr_types.end());
    s.headroom = info.hdr_sdr_ratio;
    std::string types;
    for (const std::int32_t type : s.hdr_types) {
      types += (types.empty() ? "" : ",") + std::to_string(type);
    }
    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                        "display: api=%d hdr_types=[%s] max_nits=%.1f min_nits=%.4f max_fall_nits=%.1f "
                        "hdr_sdr_ratio=%.3f encoding=%s%s",
                        info.api_level, types.c_str(), static_cast<double>(info.max_nits),
                        static_cast<double>(info.min_nits), static_cast<double>(info.max_fall_nits),
                        static_cast<double>(info.hdr_sdr_ratio), dataspace_log_name(choose_encoding(s.hdr_types)),
                        s.hdr_disabled ? " (HDR disabled: RND-0050)" : "");
  } catch (const std::exception&) {
    s.hdr_types.clear();  // out of memory: SDR is always safe
  }
  check_owner(s);
  reconfigure_locked(s);
}

bool hdr_surface_attach(ANativeWindow* window) noexcept {
  if (window == nullptr) {
    return false;
  }
  State& s = state();
  const std::lock_guard lock(s.mutex);
  check_owner(s);
  const SurfaceLifecycle::Created step = s.lifecycle.created(window);
  if (step.release != nullptr) {
    ANativeWindow_release(as_window(step.release));  // the extra reference of ANativeWindow_fromSurface
  }
  if (!step.init) {
    return s.lifecycle.should_draw() && draw(s);  // the attached window: only redraw
  }
  if (step.teardown != nullptr) {
    // Per #849: a new Surface without surfaceDestroyed for the old one: release the old window now.
    teardown_locked(s, step.teardown);
  }
  s.window = window;
  const bool ready = start_producer(s);
  s.lifecycle.init_result(ready);
  return ready && (!s.lifecycle.should_draw() || draw(s));
}

void hdr_surface_detach() noexcept {
  State& s = state();
  const std::lock_guard lock(s.mutex);
  check_owner(s);
  teardown_locked(s, s.lifecycle.destroyed());  // ANativeWindow_fromSurface's reference goes here (WI-A.400 pitfall)
}

bool hdr_surface_resize(int width, int height) noexcept {
  State& s = state();
  const std::lock_guard lock(s.mutex);
  check_owner(s);
  const bool redraw = s.lifecycle.resized(width, height);
  __android_log_print(ANDROID_LOG_DEBUG, kLogTag, "hdr_surface: resize %dx%d", width, height);
#if OVT_HDR_SURFACE_NATIVE
  if (s.producer == Producer::Native && s.window != nullptr) {
    // Same window, new size: the VideoSurface keeps its EGL surface and swapchain (§11.5.5 item 4).
    const ScopedCurrent current(s.embedded.display, s.embedded.surface, s.embedded.context);
    s.video->retarget(window_target(s, s.native_requested));
    const char* error = s.video->last_error();
    if (*error != '\0') {
      __android_log_print(ANDROID_LOG_WARN, kLogTag, "hdr_surface: resize retarget: %s", error);
    }
  }
#endif
  return redraw && draw(s);
}

void hdr_set_visible(bool visible) noexcept {
  State& s = state();
  const std::lock_guard lock(s.mutex);
  check_owner(s);
  const bool redraw = s.lifecycle.set_visible(visible);
  __android_log_print(ANDROID_LOG_INFO, kLogTag, "hdr_surface: visible=%d", visible ? 1 : 0);
  if (redraw) {
    static_cast<void>(draw(s));  // a failure is logged there
  }
}

SurfaceLifecycle::Stats hdr_surface_stats() noexcept {
  State& s = state();
  const std::lock_guard lock(s.mutex);
  return s.lifecycle.stats();
}

void hdr_set_headroom(float hdr_sdr_ratio) noexcept {
  State& s = state();
  const std::lock_guard lock(s.mutex);
  s.headroom = hdr_sdr_ratio;
  __android_log_print(ANDROID_LOG_DEBUG, kLogTag, "display: hdr_sdr_ratio=%.3f", static_cast<double>(hdr_sdr_ratio));
}

OutputEncoding hdr_active_encoding() noexcept {
  State& s = state();
  const std::lock_guard lock(s.mutex);
  return s.producer != Producer::None ? s.encoding : OutputEncoding::Srgb8;
}

void hdr_force_hdr_types_for_test(const std::int32_t* types, std::size_t count, bool force) noexcept {
  State& s = state();
  const std::lock_guard lock(s.mutex);
  check_owner(s);
  try {
    s.force_types = force;
    s.forced_types.assign(types,
                          types + (force ? count : 0));  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  } catch (const std::exception&) {
    s.force_types = false;
  }
  reconfigure_locked(s);
}

void hdr_fail_for_test(int dataspace_rc, bool fail_window_surface) noexcept {
#if OVT_HDR_SURFACE_NATIVE
  ovt::render::detail::android_fail_hdr_dataspace_for_test(dataspace_rc);
  ovt::render::detail::android_fail_window_surface_for_test(fail_window_surface);
#else
  static_cast<void>(dataspace_rc);
  static_cast<void>(fail_window_surface);
#endif
}

void hdr_force_half_planes_for_test(bool force) noexcept {
#if OVT_HDR_SURFACE_NATIVE
  ovt::render::detail::force_half_planes_for_test(force);
#else
  static_cast<void>(force);
#endif
}

void hdr_allow_sdr_native_for_test(bool allow) noexcept {
#if OVT_HDR_SURFACE_NATIVE
  ovt::render::detail::android_allow_sdr_native_for_test(allow);
#else
  static_cast<void>(allow);
#endif
}

bool hdr_sdr_native_allowed_for_test() noexcept {
#if OVT_HDR_SURFACE_NATIVE
  return ovt::render::detail::android_sdr_native_allowed_for_test();
#else
  return false;
#endif
}

void hdr_reset_for_test() noexcept {
  hdr_force_half_planes_for_test(false);
  hdr_allow_sdr_native_for_test(false);
  State& s = state();
  const std::lock_guard lock(s.mutex);
  hdr_fail_for_test(0, false);
  s.hdr_disabled = false;
  s.force_types = false;
  s.forced_types.clear();
  s.native_error.clear();
#if OVT_HDR_SURFACE_NATIVE
  ovt::render::detail::android_reset_hdr_disabled_for_test();
#endif
}

std::string hdr_time_upload_for_test(bool force_half, int frames) noexcept {
#if OVT_HDR_SURFACE_NATIVE
  State& s = state();
  const std::lock_guard lock(s.mutex);
  check_owner(s);
  if (s.producer != Producer::Native || s.video == nullptr) {
    return "error=the NATIVE producer does not hold the window";
  }
  try {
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
    const ScopedCurrent current(s.embedded.display, s.embedded.surface, s.embedded.context);
    if (!current.ok()) {
      return "error=cannot make the embedded context current";
    }
    const ovt::render::detail::ScopedHalfPlanesForTest forced(force_half);  // reset on every way out
    std::vector<double> ms;
    std::string error;
    for (int i = 0; i < frames && error.empty(); ++i) {
      pic.generation = 1000U + static_cast<std::uint64_t>(i);
      const auto start = std::chrono::steady_clock::now();
      s.video->set_frame(pic);
      const auto end = std::chrono::steady_clock::now();
      error = s.video->last_error();
      ms.push_back(std::chrono::duration<double, std::milli>(end - start).count());
    }
    ovt::render::detail::ScopedHalfPlanesForTest::set(false);
    s.video->set_frame(pattern_picture(s));  // the pattern again, on the normal path
    std::sort(ms.begin(), ms.end());
    const double median = ms.empty() ? 0.0 : ms[ms.size() / 2];
    const double worst = ms.empty() ? 0.0 : ms.back();
    std::array<char, 160> line{};
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    std::snprintf(line.data(), line.size(), "frames=%zu force_half=%d median_ms=%.2f max_ms=%.2f", ms.size(),
                  force_half ? 1 : 0, median, worst);
    return std::string(line.data()) + " error=" + error;
  } catch (const std::exception& e) {
    return std::string("error=") + e.what();
  }
#else
  static_cast<void>(force_half);
  static_cast<void>(frames);
  return "error=built without libovt-render";
#endif
}

std::string hdr_surface_test_state() noexcept {
  State& s = state();
  const std::lock_guard lock(s.mutex);
  try {
    bool native_build = false;
    std::string reason;
#if OVT_HDR_SURFACE_NATIVE
    native_build = true;
    reason = ovt::render::detail::android_hdr_disabled_reason();
#endif
    return std::string("producer=") + producer_name(s.producer) + " encoding=" + dataspace_log_name(s.encoding) +
           " wanted=" + dataspace_log_name(wanted_encoding(s)) + " native_build=" + (native_build ? "1" : "0") +
           " hdr_disabled=" + (s.hdr_disabled ? "1" : "0") +
           " egl_surface=" + (s.surface != EGL_NO_SURFACE ? "1" : "0") +
#if OVT_HDR_SURFACE_NATIVE
           " video=" + (s.video != nullptr ? "1" : "0") +
#endif
           " native_failures=" + std::to_string(s.native_failures) + " presented=" + std::to_string(s.presented) +
           "\nnative_error=" + s.native_error + "\nrender_error=" + s.render_error + "\nhdr_reason=" + reason;
  } catch (const std::exception&) {
    return {};
  }
}

}  // namespace ovt::android_shell
