// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Native side of HdrSurfaceView (WI-0.052, WI-A.400, WI-A.454; chapter 13 §13.4.4 item 2, chapter 10 §10.4.3): the
// bookkeeping of the sibling's ANativeWindow (surface_lifecycle.h) and the display's HDR types. Since WI-A.454 part b2
// nothing here draws: the window's only producer is PictureHost's VideoSurface, which libovt_studio retargets to it
// when it claims the window for NATIVE mode (SiblingWindow.kt, #1763), and libovt-render sets its dataspace and logs
// `OVT_HDR dataspace=<name>` then (SPEC-ASSUMPTION(#1845)). The WI-0.052 PQ test pattern stays a debug Picture
// source for PictureHost (hdr_frame.h). Called from the UI thread through ovt_jni.cpp; every function is noexcept and
// serialised by one mutex.

#pragma once

#include <android/native_window.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "hdr_pattern.h"  // OutputEncoding, choose_encoding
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

// Takes over one reference to `window` (from ANativeWindow_fromSurface) and records it as the attached window; the
// window that is already attached only drops the extra reference (surfaceChanged, surfaceRedrawNeeded). Nothing is
// drawn and no dataspace is set: on an SDR display the window stays empty under Qt's opaque EMBEDDED picture.
// Returns false only for a null window.
bool hdr_surface_attach(ANativeWindow* window) noexcept;

// Releases the window (surfaceDestroyed, or the claim by PictureHost: HdrSurfaceView hands the window over and keeps
// no reference of its own). No-op when nothing is attached.
void hdr_surface_detach() noexcept;

// surfaceChanged (§11.5.5 item 4): records the new size; false when nothing is attached.
bool hdr_surface_resize(int width, int height) noexcept;

// nativeSetVisible (popup rule, R-ARCH-3): recorded for the WI-A.400 tests.
void hdr_set_visible(bool visible) noexcept;

// The window bookkeeping (held references, initialisations, last size, visibility) for the WI-A.400 tests.
SurfaceLifecycle::Stats hdr_surface_stats() noexcept;

// Display.hdrSdrRatio (API 34+ listener), logged for the diagnostics; PictureHost reads the headroom from DisplayCaps.
void hdr_set_headroom(float hdr_sdr_ratio) noexcept;

// Test hooks (WI-A.401b part 2), reached only through the debug source set's OvtNativeTest (ovt_jni.cpp registers
// them when that class exists; release APKs have no such class, tools/tests/test_android_test_hooks_guard.py).
// Forces the display's HDR types (force=false: the real ones again) for the state line; ovt_jni.cpp forces
// libovt-render's display probe with them too.
void hdr_force_hdr_types_for_test(const std::int32_t* types, std::size_t count, bool force) noexcept;
// Faults in libovt-render's real EGL backend: a non-zero dataspace_rc for every HDR dataspace set (AT3); every
// eglCreateWindowSurface failing (a complete NATIVE failure, Reviewer D's C3).
void hdr_fail_for_test(int dataspace_rc, bool fail_window_surface) noexcept;
// Clears the faults, the forced types and libovt-render's process-wide HDR-disabled flag.
void hdr_reset_for_test() noexcept;
// WI-A.454 (D's F1): the R16F plane fallback forced for the whole process (libovt-render is one shared library, so
// PictureHost's surface sees it too), as OVT_RENDER_FORCE_NO_R16=1 does: a 12-bit picture is then refused on every
// GPU (RND-0001). hdr_reset_for_test() clears it.
void hdr_force_half_planes_for_test(bool force) noexcept;
// WI-A.454 part b1 (Reviewer D's four conditions): libovt-render's allow_sdr_native test switch, so that the
// emulator's hand-over tests keep NATIVE on the window without a 10-bit window config. hdr_reset_for_test() clears it.
void hdr_allow_sdr_native_for_test(bool allow) noexcept;
bool hdr_sdr_native_allowed_for_test() noexcept;
// One line of `key=value` fields (native_build, hdr_disabled, held, ready, wanted), then a "hdr_reason=<libovt-render's
// HDR-disabled reason>" line.
std::string hdr_surface_test_state() noexcept;

}  // namespace ovt::android_shell
