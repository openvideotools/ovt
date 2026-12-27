// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Android-only entry points of the NATIVE GL target (chapter 10 §10.4.3, WI-A.401); the rules and the GlNativeOutput
// class are in android_egl_rules.h. Internal to libovt-render.

#ifndef OVT_RENDER_SRC_PLATFORM_ANDROID_EGL_H
#define OVT_RENDER_SRC_PLATFORM_ANDROID_EGL_H

#include <memory>

#include "platform/android_egl_rules.h"

struct ANativeWindow;

namespace ovt::render::detail {

// A GlNativeOutput on `window` (DisplayTarget.native of a Kind::AndroidWindow target) with the real EGL backend. It
// takes its own reference to the window (ANativeWindow_acquire) and releases it when destroyed, so the caller keeps
// and releases its own. nullptr for a null window. No EGL call is made before configure().
std::unique_ptr<GlNativeOutput> create_android_gl_output(ANativeWindow* window);

// Fault injection for the device test of WI-A.401b AT3 (HdrSurfaceTest.kt, debug APKs only): while `rc` is non-zero,
// the real backend answers every HDR dataspace set with `rc` instead of calling ANativeWindow_setBuffersDataSpace, as a
// window without HDR support would. The SRGB set still reaches the window. 0 turns it off.
OVT_RENDER_API void android_fail_hdr_dataspace_for_test(int rc);

// Fault injection for Reviewer D's C3 (a device where NATIVE fails completely): while true, every
// eglCreateWindowSurface of the real backend fails, SDR included, so GlNativeOutput::configure() fails.
OVT_RENDER_API void android_fail_window_surface_for_test(bool fail);

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_PLATFORM_ANDROID_EGL_H
