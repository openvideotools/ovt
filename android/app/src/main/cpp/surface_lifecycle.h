// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// HdrSurfaceView's native window bookkeeping (WI-A.400, §11.5.5), free of NDK types for the host test
// test_surface_lifecycle.cpp. hdr_surface.cpp owns one under its mutex and does what each call returns. Every window
// arrives with one reference (ANativeWindow_fromSurface) and at most the current one is kept: held is 0 or 1 and
// acquired - released == held throughout, as HdrSurfaceGeometryTest checks after a rotation and a recreation.

#pragma once

#include <cstdint>

namespace ovt::android_shell {

class SurfaceLifecycle {
 public:
  using Window = void*;

  // What nativeSurfaceCreated must do with the window it was given.
  struct Created {
    Window release = nullptr;   // drop this reference now (the extra one of a window that is already attached)
    Window teardown = nullptr;  // release this previous window
    bool init = false;          // take the new window (false: the same window again)
  };

  struct Stats {
    int held = 0;                // window references held now (0 or 1)
    std::uint64_t acquired = 0;  // references taken over by created()
    std::uint64_t released = 0;  // references handed back for release
    std::uint64_t inits = 0;     // successful initialisations (init_result(true); since WI-A.454 b2: attaches)
    std::uint64_t failures = 0;  // failed initialisations
    std::uint64_t resizes = 0;   // nativeSurfaceChanged calls on an attached window
    int width = 0;               // last size from nativeSurfaceChanged (0 before the first)
    int height = 0;
    bool visible = true;  // nativeSetVisible; the sibling starts visible as a fresh View does
    bool ready = false;   // the current window was initialised successfully (since WI-A.454 b2: is attached)
  };

  // surfaceCreated (and the redraw of an attached window). `window` carries one reference; null is ignored.
  Created created(Window window) {
    Created out;
    if (window == nullptr) {
      return out;
    }
    ++stats_.acquired;
    if (window == current_) {
      out.release = hand_back(window);
      return out;
    }
    if (current_ != nullptr) {
      out.teardown = hand_back(current_);
      stats_.held = 0;
    }
    current_ = window;
    stats_.held = 1;
    stats_.ready = false;
    out.init = true;
    return out;
  }

  // The outcome of the initialisation that created() asked for.
  void init_result(bool ok) {
    stats_.ready = ok && current_ != nullptr;
    ++(ok ? stats_.inits : stats_.failures);
  }

  // surfaceChanged: the new buffer size. Returns true when the caller should redraw at it.
  bool resized(int width, int height) {
    stats_.width = width;
    stats_.height = height;
    if (current_ == nullptr) {
      return false;
    }
    ++stats_.resizes;
    return stats_.ready && stats_.visible;
  }

  // surfaceDestroyed: the window to tear down and release, or null when none is attached.
  Window destroyed() {
    if (current_ == nullptr) {
      return nullptr;
    }
    Window window = hand_back(current_);
    current_ = nullptr;
    stats_.held = 0;
    stats_.ready = false;
    return window;
  }

  // nativeSetVisible (popup rule, R-ARCH-3). Returns true when the sibling became visible over a ready window, so the
  // caller redraws it; while hidden nothing is drawn to the window.
  bool set_visible(bool visible) {
    const bool became = visible && !stats_.visible;
    stats_.visible = visible;
    return became && stats_.ready;
  }

  [[nodiscard]] bool should_draw() const { return stats_.ready && stats_.visible; }
  [[nodiscard]] Window current() const { return current_; }
  [[nodiscard]] const Stats& stats() const { return stats_; }

 private:
  Window hand_back(Window window) {
    ++stats_.released;
    return window;
  }

  Window current_ = nullptr;
  Stats stats_;
};

}  // namespace ovt::android_shell
