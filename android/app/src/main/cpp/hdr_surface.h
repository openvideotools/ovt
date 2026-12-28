// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Native side of HdrSurfaceView (WI-0.052; chapter 13 §13.4.4 item 2, chapter 10 §10.4.3): tags the SurfaceView's
// ANativeWindow with the dataspace of the display's encoding before EGL touches it, creates an EGL window surface
// (RGB10A2 and EGL_EXT_gl_colorspace_bt2020_* for HDR) and draws the PQ test pattern of hdr_pattern.h with plain
// GLES. WI-A.401 replaces the pattern with libplacebo's OpenGL target on the same window. WI-A.400 adds the resize and
// visibility callbacks and the window bookkeeping of surface_lifecycle.h. Called from the UI thread through
// ovt_jni.cpp; every function is noexcept and serialised by one mutex.

#pragma once

#include <android/native_window.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "hdr_pattern.h"
#include "surface_lifecycle.h"

namespace ovt::android_shell {

// What the display can show (Kotlin DisplayCaps): the Display HDR_TYPE_* values, empty for an SDR panel, and the
// luminance figures for the diagnostics line (0 = unknown). Decides the encoding of the next attach (§10.4.3 rule).
struct DisplayInfo {
  float max_nits = 0.0F;
  float min_nits = 0.0F;
  float max_fall_nits = 0.0F;
  float hdr_sdr_ratio = 1.0F;
  int api_level = 0;
};
void hdr_set_display(std::span<const std::int32_t> hdr_types, const DisplayInfo& info) noexcept;

// Takes over one reference to `window` (from ANativeWindow_fromSurface). A new window gets its dataspace, the
// `OVT_HDR dataspace=<name>` log line and an EGL surface, then the pattern; the window that is already attached is
// only redrawn (surfaceChanged, surfaceRedrawNeeded). A non-zero ANativeWindow_setBuffersDataSpace result logs
// RND-0050 once and turns HDR off for the rest of the process (§10.4.3). Returns false when nothing could be drawn.
bool hdr_surface_attach(ANativeWindow* window) noexcept;

// Destroys the EGL surface and context and releases the window (surfaceDestroyed). No-op when nothing is attached.
void hdr_surface_detach() noexcept;

// surfaceChanged (§11.5.5 item 4): keeps the EGL surface and redraws at the new size while visible; false when
// nothing is attached or the redraw failed.
bool hdr_surface_resize(int width, int height) noexcept;

// nativeSetVisible (popup rule, R-ARCH-3): nothing is drawn while hidden; becoming visible redraws.
void hdr_set_visible(bool visible) noexcept;

// The window bookkeeping (held references, initialisations, last size, visibility) for the WI-A.400 tests.
SurfaceLifecycle::Stats hdr_surface_stats() noexcept;

// Display.hdrSdrRatio (API 34+ listener). Kept for DisplayTarget.headroom; the GLES pattern does not use it.
void hdr_set_headroom(float hdr_sdr_ratio) noexcept;

// The encoding of the attached surface (Srgb8 when none is attached).
OutputEncoding hdr_active_encoding() noexcept;

// Test hooks (WI-A.401b part 2), reached only through the debug source set's OvtNativeTest (ovt_jni.cpp registers
// them when that class exists; release APKs have no such class, tools/tests/test_android_test_hooks_guard.py).
// Forces the display's HDR types (force=false: the real ones again); a change of the wanted encoding while a window
// is attached switches producers as a DisplayCaps change does.
void hdr_force_hdr_types_for_test(const std::int32_t* types, std::size_t count, bool force) noexcept;
// Faults in libovt-render's real EGL backend: a non-zero dataspace_rc for every HDR dataspace set (AT3); every
// eglCreateWindowSurface failing (a complete NATIVE failure, Reviewer D's C3).
void hdr_fail_for_test(int dataspace_rc, bool fail_window_surface) noexcept;
// Clears the faults, the forced types, the last NATIVE error and the process's HDR-disabled flags.
void hdr_reset_for_test() noexcept;
// WI-A.454 (D's F1): the R16F plane fallback forced for the whole process (libovt-render is one shared library, so
// PictureHost's surface sees it too), as OVT_RENDER_FORCE_NO_R16=1 does: a 12-bit picture is then refused on every
// GPU (RND-0001). hdr_reset_for_test() clears it.
void hdr_force_half_planes_for_test(bool force) noexcept;
// WI-A.454 part b1 (Reviewer D's four conditions): libovt-render's allow_sdr_native test switch, so that the
// emulator's hand-over tests keep NATIVE on the window without a 10-bit window config. hdr_reset_for_test() clears it.
void hdr_allow_sdr_native_for_test(bool allow) noexcept;
bool hdr_sdr_native_allowed_for_test() noexcept;
// One line of `key=value` fields (producer, encoding, wanted, native_build, hdr_disabled, egl_surface, video,
// native_failures, presented), then "native_error=<reason>", "render_error=<last set_frame/render error>" and
// "hdr_reason=<DisplayCaps reason>" lines.
std::string hdr_surface_test_state() noexcept;
// WI-A.411's device record (#1736): while the NATIVE producer holds the window, uploads a 3840x2160 10-bit 4:2:0
// limited-range BT.2020 PQ picture `frames` times through its VideoSurface (set_frame, a new generation each time),
// with the R16F fallback forced when `force_half`, then puts the pattern frame back. Returns one line
// "frames= force_half= median_ms= max_ms= error=", or "error=<why>" when nothing was timed.
std::string hdr_time_upload_for_test(bool force_half, int frames) noexcept;

}  // namespace ovt::android_shell
