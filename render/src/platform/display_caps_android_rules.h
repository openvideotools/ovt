// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// display_probe() on Android (chapter 10 §10.4.5, WI-4.458): the native side of the Android display probe. Kotlin's
// DisplayCaps.query() reads android.view.Display (Mode.supportedHdrTypes, HdrCapabilities luminance, hdrSdrRatio) and
// pushes the figures through JNI (OvtNative.setDisplayCaps, ovt_jni.cpp) on launch and on every display change; they
// are kept here, process-wide, and display_probe() turns the last report into a DisplayCaps. The store and the rules
// are portable so that the host tests run them; display_caps_android.cpp is the Android-only display_probe() /
// watch_display() pair. Internal to libovt-render.
//
// The store exists once per process only because libovt-render is a SHARED library that both libovt_jni (the writer)
// and libovt_studio (display_probe() through DisplayCapsModel) link: a static link into either would split it, and the
// app would then always read an empty copy.
//
// SPEC-ASSUMPTION(#1770): WI-4.458 names a JNI entry ovt_render_set_display_caps inside libovt-render. The JNI
// registration stays in the shell (ovt_jni.cpp registers OvtNative's methods once and marshals the arrays), which
// forwards to set_android_display() here, so libovt-render itself has no JNI.

#ifndef OVT_RENDER_SRC_PLATFORM_DISPLAY_CAPS_ANDROID_RULES_H
#define OVT_RENDER_SRC_PLATFORM_DISPLAY_CAPS_ANDROID_RULES_H

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ovt/render/display_caps.h"
#include "ovt/render/render_api.h"
#include "platform/display_caps_rules.h"

namespace ovt::render::detail {

// One report of Kotlin's DisplayCaps.query() (the arguments of nativeSetDisplayCaps, §10.4.5 / WI-4.458).
struct AndroidDisplayReport {
  std::vector<std::int32_t> hdr_types;  // HdrCapabilities.HDR_TYPE_*; empty when !Display.isHdr
  float max_nits = 0.0F;                // desiredMaxLuminance; 0 = unknown
  float min_nits = 0.0F;                // desiredMinLuminance
  float max_fall_nits = 0.0F;           // desiredMaxAverageLuminance
  float hdr_sdr_ratio = 1.0F;           // Display.getHdrSdrRatio() (API 34+), else 1
  int api_level = 0;                    // Build.VERSION.SDK_INT
  bool forced_types = false;            // hdr_types were replaced by force_android_hdr_types_for_test()
};

// The §10.4.5 rules for Android. `report` is null before Kotlin's first report. The RND-0050 override
// (apply_android_hdr_disabled) is not part of the rules; display_probe() applies it on top.
OVT_RENDER_API DisplayCaps caps_from_android(const AndroidDisplayReport* report);

// The process-wide "HDR output disabled" state of the NATIVE path (RND-0050 or no 10-bit window surface, WI-A.401;
// android_hdr_disabled()) on top of the rules: it overrides only caps the display itself would make capable. A display
// without HDR keeps its own reason ("display has no HDR mode"), so a reason left over from an earlier HDR display or a
// forced test display never shows on an SDR one.
OVT_RENDER_API void apply_hdr_disabled_to_android_caps(DisplayCaps& caps, bool hdr_disabled,
                                                       const std::string& disabled_reason);

// Stores a report and returns whether the caps derived from it changed (headroom: by more than 5 %,
// headroom_changed()). On a change every watcher's callback runs, on the calling thread, before this returns.
OVT_RENDER_API bool set_android_display(std::span<const std::int32_t> hdr_types, float max_nits, float min_nits,
                                        float max_fall_nits, float hdr_sdr_ratio, int api_level);
// The HdrSdrRatioChangedListener path (OvtNative.setHeadroom): replaces the last report's hdr_sdr_ratio.
OVT_RENDER_API bool set_android_headroom(float hdr_sdr_ratio);
// The last report, the forced types applied; nullopt before the first report.
OVT_RENDER_API std::optional<AndroidDisplayReport> android_display_report();

// Debug test seam (OvtNativeTest.forceHdrTypes, next to the sibling's own): replaces the reported HDR types until
// called again with force == false. Returns whether the caps changed (the watchers run as for a report).
OVT_RENDER_API bool force_android_hdr_types_for_test(std::span<const std::int32_t> hdr_types, bool force);
// Forgets every report and the forced types (host tests). Watchers stay registered.
OVT_RENDER_API void reset_android_display_for_test();

// The re-probe hook (§10.4.5 step 4, WI-4.458 step 2) behind watch_display() on Android: `on_change` runs after every
// report that changed the caps, on the thread that delivered it (the Android main thread), outside the store's lock
// (it may call display_probe()). Once the watcher's destructor has returned, `on_change` is not running and is never
// called again, so it may capture state that dies right after the watcher: the destructor waits for a callback of its
// own in flight. So `on_change` must only post work (never block on the thread that destroys the watcher), and must
// not destroy its own watcher.
OVT_RENDER_API std::unique_ptr<DisplayWatcher> watch_android_display(const std::function<void()>& on_change);

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_PLATFORM_DISPLAY_CAPS_ANDROID_RULES_H
