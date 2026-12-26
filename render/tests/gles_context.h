// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-A.408a (SPEC-ASSUMPTION(#1530)): one GLES 3.0 context on Mesa's surfaceless platform, current on the test thread
// for the life of the process, for the render tests built against ovt_render_gles_test. A VideoSurface with
// Interop::GlTexture then runs on libplacebo's GL backend, as on Android. GLSL ES is pinned to 3.00, the minimum of
// FR-AND-014, even where Mesa offers 3.20.

#ifndef OVT_RENDER_TESTS_GLES_CONTEXT_H
#define OVT_RENDER_TESTS_GLES_CONTEXT_H

// Linux only (Mesa's surfaceless EGL), like test_placebo_gles.cpp; ovt_tests_render_gles is built only there.
#if defined(__linux__) && !defined(__ANDROID__)

#include <array>
#include <cstdlib>
#include <cstring>
#include <string>

#include <EGL/egl.h>
#include <EGL/eglext.h>

namespace ovt::render::test {

// Returns "" once the context is current, else why it cannot be made.
inline const std::string& make_gles_current() {
  static const std::string reason = []() -> std::string {
    // Before the first EGL call: Mesa reads these when the driver loads. An explicit value from the caller wins.
    setenv("MESA_GLES_VERSION_OVERRIDE", "3.0", 0);                        // NOLINT(concurrency-mt-unsafe): setup
    setenv("MESA_EXTENSION_OVERRIDE", "-GL_EXT_disjoint_timer_query", 0);  // NOLINT(concurrency-mt-unsafe): setup
    const char* client_ext = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    if (client_ext == nullptr || std::strstr(client_ext, "EGL_MESA_platform_surfaceless") == nullptr) {
      return "EGL has no EGL_MESA_platform_surfaceless (Mesa's libegl-mesa0 is not installed)";
    }
    auto get_platform_display =
        reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
            eglGetProcAddress("eglGetPlatformDisplayEXT"));
    if (get_platform_display == nullptr) {
      return "eglGetPlatformDisplayEXT is missing";
    }
    EGLDisplay display = get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
    if (display == EGL_NO_DISPLAY || eglInitialize(display, nullptr, nullptr) != EGL_TRUE) {
      return "the surfaceless EGL display does not initialise (no Mesa GL driver?)";
    }
    const char* display_ext = eglQueryString(display, EGL_EXTENSIONS);
    if (display_ext == nullptr || std::strstr(display_ext, "EGL_KHR_surfaceless_context") == nullptr ||
        eglBindAPI(EGL_OPENGL_ES_API) != EGL_TRUE) {
      return "no EGL_KHR_surfaceless_context or no GLES API";
    }
    const std::array<EGLint, 3> config_attrs = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE};
    EGLConfig config = EGL_NO_CONFIG_KHR;
    EGLint count = 0;
    if (eglChooseConfig(display, config_attrs.data(), &config, 1, &count) != EGL_TRUE || count < 1) {
      config = EGL_NO_CONFIG_KHR;
      if (std::strstr(display_ext, "EGL_KHR_no_config_context") == nullptr) {
        return "no GLES 3 EGL config and no EGL_KHR_no_config_context";
      }
    }
    const std::array<EGLint, 5> context_attrs = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE};
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attrs.data());
    if (context == EGL_NO_CONTEXT || eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context) != EGL_TRUE) {
      return "cannot make a GLES 3.0 context current without a surface";
    }
    // The context and display live until the process exits, like Mesa's driver (see test_placebo_gles.cpp).
    return "";
  }();
  return reason;
}

}  // namespace ovt::render::test

#endif  // defined(__linux__) && !defined(__ANDROID__)

#endif  // OVT_RENDER_TESTS_GLES_CONTEXT_H
