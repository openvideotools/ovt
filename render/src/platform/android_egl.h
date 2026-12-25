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
struct pl_hdr_metadata;

namespace ovt::render::detail {

// A GlNativeOutput on `window` (DisplayTarget.native of a Kind::AndroidWindow target) with the real EGL backend. It
// takes its own reference to the window (ANativeWindow_acquire) and releases it when destroyed, so the caller keeps
// and releases its own. nullptr for a null window. No EGL call is made before configure().
std::unique_ptr<GlNativeOutput> create_android_gl_output(ANativeWindow* window);

// libplacebo's static HDR metadata in the rules' units.
HdrStaticMetadata hdr_static_metadata(const struct pl_hdr_metadata& hdr);

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_PLATFORM_ANDROID_EGL_H
