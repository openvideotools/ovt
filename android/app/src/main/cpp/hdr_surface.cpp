// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// HdrSurfaceView's native side (WI-0.052, WI-A.400, WI-A.454); see hdr_surface.h. Since WI-A.454 part b2 it only
// keeps the books of the sibling's window: the WI-0.052 GLES pattern producer and the sibling's own NATIVE
// VideoSurface are gone (#1763 ruling), and PictureHost's renderer is the window's only producer.
// tools/tests/test_android_test_hooks_guard.py keeps it that way: no drawing or output call may come back here.
// Threading (D's C1): every entry point runs on the UI thread under State::mutex.

#include "hdr_surface.h"

#include <android/data_space.h>
#include <android/log.h>

#include <cassert>
#include <exception>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if OVT_HDR_SURFACE_NATIVE
#include "pipeline/plane_format_hooks.h"
#include "platform/android_egl.h"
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

struct State {
  std::mutex mutex;
  std::thread::id owner;  // the UI thread, set by the first entry point (C1)
  std::vector<std::int32_t> hdr_types;
  bool force_types = false;  // hdr_force_hdr_types_for_test
  std::vector<std::int32_t> forced_types;
  float headroom = 1.0F;
  SurfaceLifecycle lifecycle;  // which window is attached (WI-A.400)
};

State& state() {
  static State instance;
  return instance;
}

ANativeWindow* as_window(SurfaceLifecycle::Window window) {
  return static_cast<ANativeWindow*>(window);
}

void release(SurfaceLifecycle::Window window) {
  if (window != nullptr) {
    ANativeWindow_release(as_window(window));
  }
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

// libovt-render's process-wide HDR-off flag (RND-0050 or no 10-bit window surface on PictureHost's NATIVE start).
bool render_hdr_disabled() {
#if OVT_HDR_SURFACE_NATIVE
  return ovt::render::detail::android_hdr_disabled();
#else
  return false;
#endif
}

// The encoding the display's HDR types ask for (§10.4.3 rule), Srgb8 once HDR output was disabled in this process.
OutputEncoding wanted_encoding(const State& s) {
  return render_hdr_disabled() ? OutputEncoding::Srgb8 : choose_encoding(s.force_types ? s.forced_types : s.hdr_types);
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
                        render_hdr_disabled() ? " (HDR disabled for this session)" : "");
  } catch (const std::exception&) {
    s.hdr_types.clear();  // out of memory: SDR is always safe
  }
  check_owner(s);
}

bool hdr_surface_attach(ANativeWindow* window) noexcept {
  if (window == nullptr) {
    return false;
  }
  State& s = state();
  const std::lock_guard lock(s.mutex);
  check_owner(s);
  const SurfaceLifecycle::Created step = s.lifecycle.created(window);
  release(step.release);  // the extra reference of ANativeWindow_fromSurface for the window already attached
  if (!step.init) {
    return true;
  }
  release(step.teardown);  // per #849: a new Surface without surfaceDestroyed for the old one
  s.lifecycle.init_result(true);
  __android_log_print(ANDROID_LOG_INFO, kLogTag, "hdr_surface: window attached %dx%d (nothing drawn until claimed)",
                      ANativeWindow_getWidth(window), ANativeWindow_getHeight(window));
  return true;
}

void hdr_surface_detach() noexcept {
  State& s = state();
  const std::lock_guard lock(s.mutex);
  check_owner(s);
  release(s.lifecycle.destroyed());  // ANativeWindow_fromSurface's reference goes here (WI-A.400 pitfall)
}

bool hdr_surface_resize(int width, int height) noexcept {
  State& s = state();
  const std::lock_guard lock(s.mutex);
  check_owner(s);
  static_cast<void>(s.lifecycle.resized(width, height));
  __android_log_print(ANDROID_LOG_DEBUG, kLogTag, "hdr_surface: resize %dx%d", width, height);
  return s.lifecycle.stats().held > 0;
}

void hdr_set_visible(bool visible) noexcept {
  State& s = state();
  const std::lock_guard lock(s.mutex);
  check_owner(s);
  static_cast<void>(s.lifecycle.set_visible(visible));
  __android_log_print(ANDROID_LOG_INFO, kLogTag, "hdr_surface: visible=%d", visible ? 1 : 0);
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
  hdr_fail_for_test(0, false);
#if OVT_HDR_SURFACE_NATIVE
  ovt::render::detail::native_readback_points_for_test({});  // #1968
#endif
  State& s = state();
  const std::lock_guard lock(s.mutex);
  s.force_types = false;
  s.forced_types.clear();
#if OVT_HDR_SURFACE_NATIVE
  ovt::render::detail::android_reset_hdr_disabled_for_test();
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
    const SurfaceLifecycle::Stats stats = s.lifecycle.stats();
    return std::string("native_build=") + (native_build ? "1" : "0") +
           " hdr_disabled=" + (render_hdr_disabled() ? "1" : "0") + " held=" + std::to_string(stats.held) +
           " ready=" + (stats.ready ? "1" : "0") + " wanted=" + dataspace_log_name(wanted_encoding(s)) +
           "\nhdr_reason=" + reason;
  } catch (const std::exception&) {
    return {};
  }
}

}  // namespace ovt::android_shell
