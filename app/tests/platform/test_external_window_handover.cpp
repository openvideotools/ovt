// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.454 (chapter 11 §11.5.5 item 6): the window handover between the owner thread (Android
// UI thread, surfaceCreated/Destroyed) and the renderer, with fake windows whose references are counted.
//   - An idle renderer: withdraw() returns at once (< 5 ms) and the next frame leaves the window.
//   - A frame in flight on the window: withdraw() waits for its end, and no longer than the bound.
//   - The renderer's own reference outlives the owner's until the renderer has left the window.

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "platform/external_window_handover.h"

namespace {

using ovt::app::ExternalWindowHandover;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

// Reference counts of the fake windows, by address.
std::mutex refs_mutex;
std::map<void*, int>& refs() {
  static std::map<void*, int> counts;
  return counts;
}
void acquire(void* w) {
  const std::scoped_lock lock(refs_mutex);
  ++refs()[w];
}
void release(void* w) {
  const std::scoped_lock lock(refs_mutex);
  --refs()[w];
}
int ref_count(void* w) {
  const std::scoped_lock lock(refs_mutex);
  return refs()[w];
}

struct FakeWindow {
  int id = 0;
};

}  // namespace

TEST_CASE("handover: the renderer takes its own reference and drops it after leaving the window",
          "[fast][threads][handover]") {
  FakeWindow w{1};
  {
    ExternalWindowHandover h(&acquire, &release);
    h.publish(&w, 640, 360);
    auto f = h.begin_frame();
    CHECK(f.window == &w);
    CHECK(f.width == 640);
    CHECK(f.height == 360);
    CHECK(ref_count(&w) == 1);
    CHECK(h.renderer_holds());
    h.end_frame();
    CHECK(ref_count(&w) == 1);  // still the renderer's target

    CHECK(h.withdraw());
    CHECK(ref_count(&w) == 1);  // the renderer has not left it yet
    f = h.begin_frame();
    CHECK(f.window == nullptr);  // the frame retargets away
    CHECK(ref_count(&w) == 1);
    h.end_frame();
    CHECK(ref_count(&w) == 0);
    CHECK_FALSE(h.renderer_holds());
  }
  CHECK(ref_count(&w) == 0);
}

TEST_CASE("handover: a renderer that left for EMBEDDED drops its reference and takes a new one later",
          "[fast][threads][handover]") {
  FakeWindow w{7};
  ExternalWindowHandover h(&acquire, &release);
  h.publish(&w, 100, 100);
  const auto taken = h.begin_frame();
  REQUIRE(taken.window == &w);
  REQUIRE(taken.take != 0);
  h.release_renderer(taken.take);  // inside a frame: refused
  CHECK(ref_count(&w) == 1);
  h.end_frame();
  h.release_renderer(taken.take);
  CHECK(ref_count(&w) == 0);  // the window is still published, but the renderer no longer holds it
  REQUIRE(h.begin_frame().window == &w);
  CHECK(ref_count(&w) == 1);
  h.end_frame();
  CHECK(h.withdraw());
  (void)h.begin_frame();
  h.end_frame();
  CHECK(ref_count(&w) == 0);
}

TEST_CASE("handover: an idle renderer does not make withdraw() wait", "[fast][threads][handover]") {
  FakeWindow w{2};
  ExternalWindowHandover h(&acquire, &release, milliseconds(250));
  h.publish(&w, 100, 100);
  (void)h.begin_frame();
  h.end_frame();
  const auto start = Clock::now();
  CHECK(h.withdraw());
  CHECK(Clock::now() - start < milliseconds(5));
  CHECK(h.begin_frame().window == nullptr);  // the next frame retargets
  h.end_frame();
  CHECK(ref_count(&w) == 0);
}

TEST_CASE("handover: withdraw() waits for a frame in flight on the window, then returns", "[fast][threads][handover]") {
  FakeWindow w{3};
  ExternalWindowHandover h(&acquire, &release, milliseconds(2000));
  h.publish(&w, 100, 100);
  REQUIRE(h.begin_frame().window == &w);
  std::atomic<bool> returned{false};
  auto owner = std::async(std::launch::async, [&] {
    const bool ok = h.withdraw();
    returned = true;
    return ok;
  });
  std::this_thread::sleep_for(milliseconds(50));
  CHECK_FALSE(returned.load());  // still waiting for the frame
  h.end_frame();
  CHECK(owner.get());
  CHECK(ref_count(&w) == 1);  // the renderer holds it until its next frame leaves it
  CHECK(h.begin_frame().window == nullptr);
  h.end_frame();
  CHECK(ref_count(&w) == 0);
}

TEST_CASE("handover: a frame that never ends costs the bound, and the window stays referenced",
          "[fast][threads][handover]") {
  FakeWindow w{4};
  ExternalWindowHandover h(&acquire, &release, milliseconds(60));
  h.publish(&w, 100, 100);
  REQUIRE(h.begin_frame().window == &w);
  const auto start = Clock::now();
  CHECK_FALSE(h.withdraw());
  const auto waited = Clock::now() - start;
  CHECK(waited >= milliseconds(60));
  CHECK(waited < milliseconds(1000));
  CHECK(ref_count(&w) == 1);  // memory-safe: the late frame's window is still alive
  h.end_frame();
  (void)h.begin_frame();
  h.end_frame();
  CHECK(ref_count(&w) == 0);
}

TEST_CASE("handover: after a timed-out withdraw, the frame in flight says how long it ran and its stage (#2049)",
          "[fast][threads][handover]") {
  FakeWindow w{9};
  ExternalWindowHandover h(&acquire, &release, milliseconds(40));
  h.publish(&w, 100, 100);
  REQUIRE(h.begin_frame().window == &w);
  h.mark_stage("native render (draw + swap)");
  CHECK_FALSE(h.withdraw());
  const std::string line = h.frame_in_flight();
  INFO(line);
  CHECK(line.rfind("ran ", 0) == 0);
  CHECK(line.find(" ms, in 'native render (draw + swap)' for ") != std::string::npos);
  const long long ran = std::stoll(line.substr(4));
  CHECK(ran >= 40);
  CHECK(ran < 1000);
  h.end_frame();
  CHECK(h.frame_in_flight() == "the frame has ended since");
  h.mark_stage("outside a frame");  // ignored: the next frame starts at "begin"
  (void)h.begin_frame();
  CHECK(h.frame_in_flight().find("in 'begin' for ") != std::string::npos);
  h.end_frame();
  CHECK(ref_count(&w) == 0);
}

TEST_CASE("handover: a frame in flight with no window, or another window, does not make withdraw() wait",
          "[fast][threads][handover]") {
  FakeWindow a{5};
  FakeWindow b{6};
  ExternalWindowHandover h(&acquire, &release, milliseconds(2000));
  REQUIRE(h.begin_frame().window == nullptr);  // EMBEDDED frame in flight
  h.publish(&a, 10, 10);
  auto start = Clock::now();
  CHECK(h.withdraw());
  CHECK(Clock::now() - start < milliseconds(5));
  h.end_frame();

  h.publish(&a, 10, 10);
  REQUIRE(h.begin_frame().window == &a);
  h.end_frame();
  h.publish(&b, 20, 20);                  // a new window replaces a
  REQUIRE(h.begin_frame().window == &b);  // the frame leaves a for b
  CHECK(ref_count(&a) == 1);              // a is dropped at the end of the frame that left it
  CHECK(ref_count(&b) == 1);
  h.end_frame();
  CHECK(ref_count(&a) == 0);
  h.publish(&a, 10, 10);
  h.publish(&b, 20, 20);  // a was published again and replaced before any frame saw it: never referenced
  CHECK(ref_count(&a) == 0);
  CHECK(h.withdraw());
  (void)h.begin_frame();
  h.end_frame();
  CHECK(ref_count(&b) == 0);
}

TEST_CASE("handover: a window published again at the same address after a withdraw is a new window",
          "[fast][threads][handover]") {
  FakeWindow w{11};
  ExternalWindowHandover h(&acquire, &release);
  h.publish(&w, 640, 360);
  auto f = h.begin_frame();
  h.end_frame();
  const auto first = f.generation;

  // surfaceDestroyed and surfaceCreated while the renderer is idle, and the same address comes back.
  CHECK(h.withdraw());
  h.publish(&w, 640, 360);
  f = h.begin_frame();
  CHECK(f.window == nullptr);  // the renderer leaves the old surface first ...
  h.end_frame();
  CHECK(ref_count(&w) == 0);
  CHECK_FALSE(h.renderer_holds());
  f = h.begin_frame();
  CHECK(f.window == &w);  // ... and takes it as a new one in the next frame
  CHECK(f.generation > first);
  CHECK(ref_count(&w) == 1);
  h.end_frame();

  // A resize (publish without a withdraw) stays the same window.
  h.publish(&w, 320, 180);
  f = h.begin_frame();
  CHECK(f.window == &w);
  CHECK(f.width == 320);
  h.end_frame();
  CHECK(ref_count(&w) == 1);
  h.release_renderer(f.take);  // the resize kept the hold of the frame that took it
  CHECK(ref_count(&w) == 0);
}

TEST_CASE("handover: one owner at a time; presented only while the renderer holds the window",
          "[fast][threads][handover]") {
  FakeWindow w{12};
  ExternalWindowHandover h(&acquire, &release);
  const int first = 1;
  const int second = 2;
  CHECK(h.owner() == nullptr);
  CHECK(h.claim(&first));
  CHECK(h.claim(&first));  // again: still the owner
  CHECK_FALSE(h.claim(&second));
  CHECK_FALSE(h.unclaim(&second));  // not the owner: nothing changes
  CHECK(h.owner() == &first);
  CHECK(h.unclaim(&first));
  CHECK_FALSE(h.unclaim(&first));
  CHECK(h.claim(&second));

  h.set_presented(true);
  CHECK_FALSE(h.presented());  // no window
  h.publish(&w, 64, 36);
  static_cast<void>(h.begin_frame());
  h.set_presented(true);
  CHECK(h.presented());
  h.end_frame();
  CHECK(h.withdraw());
  static_cast<void>(h.begin_frame());  // leaves the window
  CHECK_FALSE(h.presented());
  h.end_frame();
}

TEST_CASE("handover: a renderer that goes late drops only its own hold, not the new shell's renderer's (#1868)",
          "[fast][threads][handover]") {
  FakeWindow old_window{1};
  FakeWindow new_window{2};
  ExternalWindowHandover h(&acquire, &release);

  SECTION("destroyed while NATIVE with no frame after the withdraw: it releases its hold") {
    h.publish(&old_window, 64, 64);
    const auto old_frame = h.begin_frame();  // the old shell's renderer
    h.set_presented(true);
    h.end_frame();
    CHECK(h.withdraw());  // surfaceDestroyed, no frame in flight
    CHECK(h.renderer_holds());
    h.release_renderer(old_frame.take);  // ~PictureHostRenderer
    CHECK_FALSE(h.renderer_holds());
    CHECK_FALSE(h.presented());
    CHECK(ref_count(&old_window) == 0);
  }

  SECTION("the new shell's renderer took the new window first: the old one's release does nothing") {
    h.publish(&old_window, 64, 64);
    const auto old_frame = h.begin_frame();
    h.end_frame();
    CHECK(h.withdraw());
    h.publish(&new_window, 64, 64);          // the relaunched Activity's window, with a file open
    const auto new_frame = h.begin_frame();  // the new renderer: takes it, leaves the old one
    REQUIRE(new_frame.window == &new_window);
    h.set_presented(true);
    h.end_frame();
    CHECK(ref_count(&old_window) == 0);
    CHECK(new_frame.take != old_frame.take);

    h.release_renderer(old_frame.take);  // the old renderer is destroyed late
    CHECK(h.renderer_holds());           // the new renderer still holds its window
    CHECK(h.presented());
    CHECK(ref_count(&new_window) == 1);

    CHECK(h.withdraw());
    static_cast<void>(h.begin_frame());  // the new renderer leaves it in its next frame
    h.end_frame();
    CHECK(ref_count(&new_window) == 0);
  }
  CHECK(ref_count(&old_window) == 0);
  CHECK(ref_count(&new_window) == 0);
}

TEST_CASE("handover: a hold another renderer continues on the same window is no longer the first one's (#1868)",
          "[fast][threads][handover]") {
  FakeWindow w{3};
  FakeWindow w2{4};
  const int old_renderer = 1;
  const int new_renderer = 2;
  ExternalWindowHandover h(&acquire, &release);

  SECTION("same window: the old renderer's late release leaves the new renderer's hold") {
    h.publish(&w, 64, 64);
    const auto old_frame = h.begin_frame(&old_renderer);
    h.end_frame();
    const auto new_frame = h.begin_frame(&new_renderer);  // the same window still published
    REQUIRE(new_frame.window == &w);
    CHECK(new_frame.take != old_frame.take);
    h.end_frame();
    h.release_renderer(old_frame.take);
    CHECK(ref_count(&w) == 1);
    CHECK(h.renderer_holds());
    h.release_renderer(new_frame.take);
    CHECK(ref_count(&w) == 0);
  }

  SECTION("the same renderer keeps its take frame after frame") {
    h.publish(&w, 64, 64);
    const auto first = h.begin_frame(&old_renderer);
    h.end_frame();
    const auto second = h.begin_frame(&old_renderer);
    h.end_frame();
    CHECK(first.take == second.take);
    h.release_renderer(first.take);
    CHECK(ref_count(&w) == 0);
  }

  SECTION("a release refused during another renderer's frame: that frame resolves the old window (T1)") {
    h.publish(&w, 64, 64);
    const auto old_frame = h.begin_frame(&old_renderer);
    h.end_frame();
    CHECK(h.withdraw());
    h.publish(&w2, 64, 64);
    const auto new_frame = h.begin_frame(&new_renderer);  // in flight: takes w2, leaves w
    REQUIRE(new_frame.window == &w2);
    h.release_renderer(old_frame.take);  // refused: a frame is in flight
    CHECK(ref_count(&w) == 1);
    h.end_frame();
    CHECK(ref_count(&w) == 0);
    CHECK(ref_count(&w2) == 1);
    h.release_renderer(new_frame.take);
    CHECK(ref_count(&w2) == 0);
  }
  CHECK(ref_count(&w) == 0);
  CHECK(ref_count(&w2) == 0);
}

// #2129: presented() describes the current hold only. A hold that changes hands (another renderer continues on the
// same window, or a new claim begins) starts unpresented, so a frame presented under an earlier hold, for instance by
// an earlier Activity's renderer whose late release was refused, never reads as this one's.
TEST_CASE("handover: presented starts false when the hold changes hands (#2129)", "[fast][threads][handover]") {
  FakeWindow w{5};
  const int old_renderer = 1;
  const int new_renderer = 2;
  const int first_owner = 3;
  const int second_owner = 4;
  ExternalWindowHandover h(&acquire, &release);

  SECTION("another renderer continues the hold on the same window") {
    h.publish(&w, 64, 64);
    const auto old_frame = h.begin_frame(&old_renderer);
    h.set_presented(true);
    h.end_frame();
    REQUIRE(h.presented());
    const auto new_frame = h.begin_frame(&new_renderer);  // the same window still published
    REQUIRE(new_frame.window == &w);
    CHECK_FALSE(h.presented());  // nothing presented by the new renderer yet
    h.end_frame();
    h.release_renderer(old_frame.take);  // the old renderer goes late: refused, the hold is the new one's
    CHECK_FALSE(h.presented());
    h.release_renderer(new_frame.take);
  }

  SECTION("a new claim of the window") {
    CHECK(h.claim(&first_owner));
    h.publish(&w, 64, 64);
    const auto frame = h.begin_frame(&old_renderer);
    h.set_presented(true);
    h.end_frame();
    CHECK(h.unclaim(&first_owner));
    CHECK(h.presented());  // the renderer still holds the window it presented to
    CHECK(h.claim(&second_owner));
    CHECK_FALSE(h.presented());     // the new claim waits for its own present
    CHECK(h.claim(&second_owner));  // claiming again as the owner keeps what was presented since
    h.release_renderer(frame.take);
  }
  CHECK(ref_count(&w) == 0);
}

TEST_CASE("handover: renderer_holds_only_published tells a withdrawn window from the one published now",
          "[fast][threads][handover]") {
  FakeWindow old_window{1};
  FakeWindow new_window{2};
  ExternalWindowHandover h(&acquire, &release);
  CHECK(h.renderer_holds_only_published());  // nothing held

  h.publish(&old_window, 64, 64);
  static_cast<void>(h.begin_frame());
  h.end_frame();
  CHECK(h.renderer_holds_only_published());  // the published window

  CHECK(h.withdraw());  // surfaceDestroyed with no frame in flight: the renderer still holds it
  CHECK(h.renderer_holds());
  CHECK_FALSE(h.renderer_holds_only_published());
  h.publish(&new_window, 64, 64);  // the new Activity's window, before the renderer ran
  CHECK_FALSE(h.renderer_holds_only_published());

  auto f = h.begin_frame();  // takes the new window, leaves the old one at end_frame()
  CHECK(f.window == &new_window);
  CHECK_FALSE(h.renderer_holds_only_published());  // the old reference is not dropped yet
  h.end_frame();
  CHECK(ref_count(&old_window) == 0);
  CHECK(h.renderer_holds_only_published());

  CHECK(h.withdraw());
  h.publish(&new_window, 64, 64);  // the same address again: another surface
  CHECK_FALSE(h.renderer_holds_only_published());
  static_cast<void>(h.begin_frame());  // leaves it
  h.end_frame();
  CHECK(h.renderer_holds_only_published());
  CHECK(ref_count(&new_window) == 0);
}
