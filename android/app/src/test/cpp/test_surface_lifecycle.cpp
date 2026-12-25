// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.400: the window bookkeeping of HdrSurfaceView's native side (android/app/src/main/cpp/surface_lifecycle.h).
// Host half of acceptance test 2: whatever order the SurfaceHolder callbacks arrive in (rotation keeps the Surface and
// only resizes it; a recreation destroys it and creates a new one; a platform may hand over a new Surface without
// destroying the old one), every reference ANativeWindow_fromSurface added is handed back exactly once and at most one
// is held. The device half (leak check, real ANativeWindow) is HdrSurfaceGeometryTest.

#include <array>
#include <cstdint>
#include <map>

#include <catch2/catch_test_macros.hpp>

#include "surface_lifecycle.h"

namespace {

using ovt::android_shell::SurfaceLifecycle;

// Fake windows with reference counts, as ANativeWindow_fromSurface / ANativeWindow_release keep them.
struct Windows {
  std::array<int, 3> storage{};  // three distinct addresses
  std::map<SurfaceLifecycle::Window, int> refs;

  SurfaceLifecycle::Window acquire(std::size_t i) {
    SurfaceLifecycle::Window window = &storage.at(i);
    ++refs[window];
    return window;
  }
  void release(SurfaceLifecycle::Window window) {
    if (window != nullptr) {
      --refs[window];
    }
  }
  [[nodiscard]] int total() const {
    int sum = 0;
    for (const auto& [window, count] : refs) {
      sum += count;
    }
    return sum;
  }
};

// What hdr_surface_attach does with the result of created().
void attach(SurfaceLifecycle& life, Windows& windows, std::size_t i, bool init_ok = true) {
  const SurfaceLifecycle::Created step = life.created(windows.acquire(i));
  windows.release(step.release);
  windows.release(step.teardown);
  if (step.init) {
    life.init_result(init_ok);
  }
}

void check_balanced(const SurfaceLifecycle& life, const Windows& windows) {
  const SurfaceLifecycle::Stats& s = life.stats();
  CHECK(s.acquired - s.released == static_cast<std::uint64_t>(s.held));
  CHECK(windows.total() == s.held);
  CHECK(s.held <= 1);
}

}  // namespace

TEST_CASE("surface lifecycle: create, resize, destroy", "[fast][android][wi-a.400]") {
  SurfaceLifecycle life;
  Windows windows;
  attach(life, windows, 0);
  CHECK(life.stats().inits == 1);
  CHECK(life.should_draw());
  check_balanced(life, windows);

  CHECK(life.resized(1280, 720));  // surfaceChanged on the attached window: redraw, no re-init
  CHECK(life.stats().width == 1280);
  CHECK(life.stats().height == 720);
  CHECK(life.stats().resizes == 1);
  CHECK(life.stats().inits == 1);

  windows.release(life.destroyed());
  CHECK(life.stats().held == 0);
  CHECK_FALSE(life.should_draw());
  CHECK_FALSE(life.resized(10, 10));   // nothing attached
  CHECK(life.destroyed() == nullptr);  // a second surfaceDestroyed is a no-op
  check_balanced(life, windows);
}

TEST_CASE("surface lifecycle: the attached window again only redraws", "[fast][android][wi-a.400]") {
  SurfaceLifecycle life;
  Windows windows;
  attach(life, windows, 0);
  const SurfaceLifecycle::Created step = life.created(windows.acquire(0));
  CHECK_FALSE(step.init);
  CHECK(step.release != nullptr);  // the extra reference goes back at once
  CHECK(step.teardown == nullptr);
  windows.release(step.release);
  CHECK(life.stats().inits == 1);
  check_balanced(life, windows);
}

TEST_CASE("surface lifecycle: rotation and recreation never leak a window", "[fast][android][wi-a.400]") {
  SurfaceLifecycle life;
  Windows windows;
  // Start, rotate (same Surface, new size), recreate (destroy + new Surface), rotate back.
  attach(life, windows, 0);
  CHECK(life.resized(2560, 1600));
  CHECK(life.resized(1600, 2560));
  windows.release(life.destroyed());
  attach(life, windows, 1);
  CHECK(life.resized(2560, 1600));
  check_balanced(life, windows);
  CHECK(life.stats().inits == 2);

  // A new Surface without surfaceDestroyed for the old one: the old window is torn down and released.
  attach(life, windows, 2);
  CHECK(life.current() == &windows.storage[2]);
  CHECK(windows.refs[&windows.storage[1]] == 0);
  check_balanced(life, windows);

  windows.release(life.destroyed());
  CHECK(windows.total() == 0);
  CHECK(life.stats().acquired == life.stats().released);
}

TEST_CASE("surface lifecycle: a failed init holds the window until it is destroyed", "[fast][android][wi-a.400]") {
  SurfaceLifecycle life;
  Windows windows;
  attach(life, windows, 0, /*init_ok=*/false);
  CHECK(life.stats().failures == 1);
  CHECK_FALSE(life.stats().ready);
  CHECK_FALSE(life.should_draw());
  CHECK_FALSE(life.resized(100, 100));
  check_balanced(life, windows);
  windows.release(life.destroyed());
  CHECK(windows.total() == 0);
}

TEST_CASE("surface lifecycle: hidden sibling draws nothing, showing it redraws", "[fast][android][wi-a.400]") {
  SurfaceLifecycle life;
  Windows windows;
  CHECK(life.stats().visible);
  CHECK_FALSE(life.set_visible(true));  // already visible, nothing attached
  attach(life, windows, 0);
  CHECK_FALSE(life.set_visible(false));
  CHECK_FALSE(life.should_draw());
  CHECK_FALSE(life.resized(640, 360));  // a resize while hidden is recorded but not drawn
  CHECK(life.stats().width == 640);
  CHECK(life.set_visible(true));  // shown again over a ready window: redraw
  CHECK(life.should_draw());
  CHECK_FALSE(life.set_visible(true));
  windows.release(life.destroyed());
  CHECK_FALSE(life.set_visible(false));
  CHECK_FALSE(life.set_visible(true));  // no window: nothing to redraw
  check_balanced(life, windows);
}
