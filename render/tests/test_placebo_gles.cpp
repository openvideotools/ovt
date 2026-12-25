// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// libplacebo's GLES backend on a surfaceless EGL context, the situation of OVT's shared context on Android
// (§10.2.2 Android row, WI-A.403): the context has no default framebuffer, so nothing is bound for reading unless
// libplacebo binds it. Mesa's llvmpipe stands in for the device GPU: MESA_GLES_VERSION_OVERRIDE=3.0 gives the GLES
// version of the oldest devices, and hiding GL_EXT_disjoint_timer_query leaves libplacebo with GL_TIME_ELAPSED only.
//
// Unpatched v7.349.0 fails all three cases (third_party/patches/libplacebo/0003): pl_gpu_create_gl logs an OpenGL
// error from its readback probe, rgba8 host_readable textures fail ("implementation-defined pixel read format
// (type=0x0, fmt=0x0)"), and a pass with a timer raises GL_INVALID_ENUM.

// Built on Linux only (render/tests/CMakeLists.txt); the guard keeps the macOS clang-tidy job, which parses every
// changed file without EGL headers, from failing on it.
#if defined(__linux__) && !defined(__ANDROID__)

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <libplacebo/dispatch.h>
#include <libplacebo/gpu.h>
#include <libplacebo/log.h>
#include <libplacebo/opengl.h>
#include <libplacebo/shaders/custom.h>

namespace {

// Every message at PL_LOG_WARN or worse; the cases below expect none.
struct LogSink {
  std::vector<std::string> problems;
};

void log_cb(void* priv, enum pl_log_level level, const char* msg) {
  if (level <= PL_LOG_WARN) {
    static_cast<LogSink*>(priv)->problems.emplace_back(msg);
  }
}

std::string joined(const std::vector<std::string>& lines) {
  std::string out;
  for (const auto& l : lines) {
    out += l;
    out += '\n';
  }
  return out;
}

// A GLES 3.0 context on Mesa's surfaceless platform, current with no surface, and a pl_opengl on it.
class SurfacelessGles {
 public:
  SurfacelessGles() {
    // Before the first EGL call: Mesa reads these when the driver loads. An explicit value from the caller wins.
    setenv("MESA_GLES_VERSION_OVERRIDE", "3.0", 0);                        // NOLINT(concurrency-mt-unsafe): setup
    setenv("MESA_EXTENSION_OVERRIDE", "-GL_EXT_disjoint_timer_query", 0);  // NOLINT(concurrency-mt-unsafe): setup

    const char* client_ext = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    if (client_ext == nullptr || std::strstr(client_ext, "EGL_MESA_platform_surfaceless") == nullptr) {
      skip_reason_ = "EGL has no EGL_MESA_platform_surfaceless (Mesa's libegl-mesa0 is not installed)";
      return;
    }
    auto get_platform_display =
        reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
            eglGetProcAddress("eglGetPlatformDisplayEXT"));
    if (get_platform_display == nullptr) {
      skip_reason_ = "eglGetPlatformDisplayEXT is missing";
      return;
    }
    display_ = get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
    if (display_ == EGL_NO_DISPLAY || eglInitialize(display_, nullptr, nullptr) != EGL_TRUE) {
      display_ = EGL_NO_DISPLAY;
      skip_reason_ = "the surfaceless EGL display does not initialise (no Mesa GL driver?)";
      return;
    }
    const char* display_ext = eglQueryString(display_, EGL_EXTENSIONS);
    if (display_ext == nullptr || std::strstr(display_ext, "EGL_KHR_surfaceless_context") == nullptr ||
        eglBindAPI(EGL_OPENGL_ES_API) != EGL_TRUE) {
      skip_reason_ = "no EGL_KHR_surfaceless_context or no GLES API";
      return;
    }
    // Mesa's surfaceless platform may offer no config at all; a context needs none with EGL_KHR_no_config_context.
    const std::array<EGLint, 3> config_attrs = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE};
    EGLConfig config = EGL_NO_CONFIG_KHR;
    EGLint count = 0;
    if (eglChooseConfig(display_, config_attrs.data(), &config, 1, &count) != EGL_TRUE || count < 1) {
      config = EGL_NO_CONFIG_KHR;
      if (std::strstr(display_ext, "EGL_KHR_no_config_context") == nullptr) {
        skip_reason_ = "no GLES 3 EGL config and no EGL_KHR_no_config_context";
        return;
      }
    }
    const std::array<EGLint, 5> context_attrs = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE};
    context_ = eglCreateContext(display_, config, EGL_NO_CONTEXT, context_attrs.data());
    if (context_ == EGL_NO_CONTEXT || eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, context_) != EGL_TRUE) {
      skip_reason_ = "cannot make a GLES 3.0 context current without a surface";
      return;
    }

    struct pl_log_params log_params = {};
    log_params.log_cb = log_cb;
    log_params.log_priv = &sink_;
    log_params.log_level = PL_LOG_WARN;
    log_ = pl_log_create(PL_API_VER, &log_params);

    struct pl_opengl_params gl_params = pl_opengl_default_params;
    gl_params.get_proc_addr = eglGetProcAddress;
    gl_params.egl_display = display_;
    gl_params.egl_context = context_;
    gl_params.allow_software = true;  // llvmpipe
    gl_ = pl_opengl_create(log_, &gl_params);
  }

  ~SurfacelessGles() {
    pl_opengl_destroy(&gl_);
    pl_log_destroy(&log_);
    if (display_ != EGL_NO_DISPLAY) {
      eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
      if (context_ != EGL_NO_CONTEXT) {
        eglDestroyContext(display_, context_);
      }
      // No eglTerminate(): it dlclose()s Mesa's driver, whose globals still hold allocations (the GL dispatch, the
      // llvmpipe screen), and LeakSanitizer then reports them as leaks from '<unknown module>' (asan-ubsan on the
      // ubuntu-22.04 runner's Mesa). The display lives until the process exits, like the driver.
    }
  }

  SurfacelessGles(const SurfacelessGles&) = delete;
  SurfacelessGles& operator=(const SurfacelessGles&) = delete;
  SurfacelessGles(SurfacelessGles&&) = delete;
  SurfacelessGles& operator=(SurfacelessGles&&) = delete;

  // Skips the case where the host has no Mesa EGL; CI hosts (OVT_REQUIRE_VULKAN, set by setup-ovt next to the Mesa
  // packages of tools/apt-packages.txt) fail instead.
  void require() const {
    if (skip_reason_.empty()) {
      REQUIRE(gl_ != nullptr);
      return;
    }
    if (std::getenv("OVT_REQUIRE_VULKAN") != nullptr) {  // NOLINT(concurrency-mt-unsafe): test setup
      FAIL("CI host without a surfaceless Mesa GLES context: " << skip_reason_);
    }
    SKIP(skip_reason_);
  }

  [[nodiscard]] pl_gpu gpu() const { return gl_->gpu; }
  [[nodiscard]] const std::vector<std::string>& problems() const { return sink_.problems; }

 private:
  EGLDisplay display_ = EGL_NO_DISPLAY;
  EGLContext context_ = EGL_NO_CONTEXT;
  std::string skip_reason_;
  LogSink sink_;
  pl_log log_ = nullptr;
  pl_opengl gl_ = nullptr;
};

}  // namespace

TEST_CASE("libplacebo GLES: capability detection on a surfaceless context raises no GL error",
          "[fast][third_party][gles]") {
  const SurfacelessGles ctx;
  ctx.require();
  INFO(joined(ctx.problems()));
  CHECK(ctx.problems().empty());
  // The readback probe reads r8 through a framebuffer; with readback off, no 8-bit format is host-readable.
  pl_fmt r8 = pl_find_named_fmt(ctx.gpu(), "r8");
  REQUIRE(r8 != nullptr);
  CHECK((r8->caps & PL_FMT_CAP_HOST_READABLE) != 0);
}

TEST_CASE("libplacebo GLES: an rgba8 host_readable texture is created, rendered with a timer and read back",
          "[fast][third_party][gles]") {
  const SurfacelessGles ctx;
  ctx.require();
  pl_gpu gpu = ctx.gpu();
  pl_fmt rgba8 = pl_find_named_fmt(gpu, "rgba8");
  REQUIRE(rgba8 != nullptr);
  REQUIRE((rgba8->caps & PL_FMT_CAP_RENDERABLE) != 0);

  constexpr int kSize = 16;
  struct pl_tex_params tex_params = {};
  tex_params.w = kSize;
  tex_params.h = kSize;
  tex_params.format = rgba8;
  tex_params.renderable = true;
  tex_params.host_readable = true;
  tex_params.blit_dst = true;  // as OffscreenGpu::create_host_texture asks
  pl_tex tex = pl_tex_create(gpu, &tex_params);
  INFO(joined(ctx.problems()));
  REQUIRE(tex != nullptr);

  // GLES has no GL_TIME_ELAPSED: without GL_EXT_disjoint_timer_query libplacebo hands out no timer, and a pass run
  // with whatever it handed out must not raise a GL error.
  pl_timer timer = pl_timer_create(gpu);
  CHECK(timer == nullptr);

  pl_dispatch dp = pl_dispatch_create(gpu->log, gpu);
  REQUIRE(dp != nullptr);
  pl_shader sh = pl_dispatch_begin(dp);
  struct pl_custom_shader custom = {};
  custom.body = "color = vec4(0.25, 0.5, 0.75, 1.0);";
  custom.output = PL_SHADER_SIG_COLOR;
  REQUIRE(pl_shader_custom(sh, &custom));
  struct pl_dispatch_params run = {};
  run.shader = &sh;
  run.target = tex;
  run.timer = timer;
  CHECK(pl_dispatch_finish(dp, &run));

  std::vector<uint8_t> pixels(static_cast<size_t>(kSize) * kSize * 4);
  struct pl_tex_transfer_params xfer = {};
  xfer.tex = tex;
  xfer.ptr = pixels.data();
  REQUIRE(pl_tex_download(gpu, &xfer));
  // 0.25/0.5/0.75 in unorm8, ±1 for the rounding of the GL implementation.
  for (size_t i = 0; i < pixels.size(); i += 4) {
    INFO("pixel " << i / 4);
    CHECK(pixels[i] >= 63);
    CHECK(pixels[i] <= 65);
    CHECK(pixels[i + 1] >= 127);
    CHECK(pixels[i + 1] <= 129);
    CHECK(pixels[i + 2] >= 190);
    CHECK(pixels[i + 2] <= 192);
    CHECK(pixels[i + 3] == 255);
  }

  pl_timer_destroy(gpu, &timer);
  pl_dispatch_destroy(&dp);
  pl_tex_destroy(gpu, &tex);
  CHECK(ctx.problems().empty());
}

TEST_CASE("libplacebo GLES: a pass run with a timer raises no GL error", "[fast][third_party][gles]") {
  const SurfacelessGles ctx;
  ctx.require();
  pl_gpu gpu = ctx.gpu();
  pl_fmt rgba8 = pl_find_named_fmt(gpu, "rgba8");
  REQUIRE(rgba8 != nullptr);
  struct pl_tex_params tex_params = {};
  tex_params.w = 16;
  tex_params.h = 16;
  tex_params.format = rgba8;
  tex_params.renderable = true;  // not host_readable: this case is about the timer only
  pl_tex tex = pl_tex_create(gpu, &tex_params);
  REQUIRE(tex != nullptr);

  pl_timer timer = pl_timer_create(gpu);
  pl_dispatch dp = pl_dispatch_create(gpu->log, gpu);
  REQUIRE(dp != nullptr);
  // Two runs: libplacebo reads a timer's previous result when the next pass starts.
  for (int i = 0; i < 2; ++i) {
    pl_shader sh = pl_dispatch_begin(dp);
    struct pl_custom_shader custom = {};
    custom.body = "color = vec4(1.0);";
    custom.output = PL_SHADER_SIG_COLOR;
    REQUIRE(pl_shader_custom(sh, &custom));
    struct pl_dispatch_params run = {};
    run.shader = &sh;
    run.target = tex;
    run.timer = timer;
    CHECK(pl_dispatch_finish(dp, &run));
  }
  pl_gpu_finish(gpu);
  (void)pl_timer_query(gpu, timer);
  INFO(joined(ctx.problems()));
  CHECK(ctx.problems().empty());
  CHECK(timer == nullptr);

  pl_timer_destroy(gpu, &timer);
  pl_dispatch_destroy(&dp);
  pl_tex_destroy(gpu, &tex);
}

#endif  // defined(__linux__) && !defined(__ANDROID__)
