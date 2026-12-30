// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.475b (chapter 11 §11.3.2, FR-PLN-004, #1947): while a probe is pinned the decode feed also decodes frame n−1
// (the frame before the shown one in the current order) after a back-step, a seek or a pin, and hands it to the host.
//
//   1. Probe pinned on frame 11, step back to 10, seek to 50: after each move frame n−1 is requested and delivered.
//   2. Probe unpinned: a frame change requests no second decode.
//   3. Decode order: the frame requested is decode index − 1, found through the index.
//   4. A frame that is already held is not decoded again (a forward single step keeps WI-1.475's picture).
//
// The decoder is scripted and the host is hooked, so the test runs without a GPU (ovt_tests_app_models). The equality
// with `ovt dump --pixel` is the decode-feed run recorded in docs/acceptance/wi/WI-1.475b.md.

#include <catch2/catch_test_macros.hpp>

#include <QPoint>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <vector>

#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "ovt/status.h"
#include "picture_controller.h"
#include "picture_decode_feed.h"
#include "picture_frame.h"
#include "qt_test_app.h"

namespace {

using namespace std::chrono_literals;
using ovt::app::FrameDecoder;
using ovt::app::JobsModel;
using ovt::app::PictureDecodeFeed;
using ovt::app::PictureFrame;
using ovt::app::testing::spin_until;

// Decode order of a GOP with two B-frames per P: display 0 3 1 2 6 4 5 9 7 8 ... is decode index 0 1 2 3 4 5 6 ...
int decode_of(int display) {
  if (display == 0) {
    return 0;
  }
  return display % 3 == 0 ? (display - 2) : (1 + 3 * (display / 3) + (display % 3));
}
int display_of(int decode) {
  if (decode == 0) {
    return 0;
  }
  const int g = (decode - 1) / 3;
  const int r = (decode - 1) % 3;
  return r == 0 ? 3 * (g + 1) : (3 * g) + r;
}

std::shared_ptr<PictureFrame> frame_of(int display_index) {
  ovt_ColorDescription color{};
  color.chroma_format = 1;
  color.bit_depth = 8;
  std::shared_ptr<PictureFrame> frame = ovt::app::make_picture_frame(16, 8, color);
  frame->picture.id = ovt::fb::FrameId(decode_of(display_index), display_index);
  return frame;
}

// Records the display indices asked for.
class RecordingDecoder final : public FrameDecoder {
 public:
  ovt_status decode(int display_index, std::shared_ptr<PictureFrame>& out, QString& /*error*/) override {
    std::unique_lock<std::mutex> lock(mutex_);
    targets_.push_back(display_index);
    ++in_flight_;
    in_flight_max_ = std::max(in_flight_max_, in_flight_);
    if (hold_after_ == 0) {
      hold_after_ = -1;
      gate_.wait(lock, [this] { return released_; });
    } else if (hold_after_ > 0) {
      --hold_after_;
    }
    --in_flight_;
    out = frame_of(display_index);
    return OVT_OK;
  }
  // The decode after the next `n` blocks until release().
  void hold_after(int n) {
    const std::lock_guard<std::mutex> lock(mutex_);
    hold_after_ = n;
    released_ = false;
  }
  void release() {
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      released_ = true;
    }
    gate_.notify_all();
  }
  [[nodiscard]] int in_flight_max() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return in_flight_max_;
  }
  [[nodiscard]] std::vector<int> targets() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return targets_;
  }

 private:
  std::mutex mutex_;
  std::vector<int> targets_;
  std::condition_variable gate_;
  int hold_after_ = -1;
  bool released_ = true;
  int in_flight_ = 0;
  int in_flight_max_ = 0;
};

// The feed, a controller on a selection, a recording decoder, and a host stand-in that keeps what is delivered.
struct Fixture {
  JobsModel jobs{2};
  ovt::app::SelectionModel selection;
  ovt::app::PictureController controller;
  PictureDecodeFeed feed;
  RecordingDecoder decoder;
  std::vector<int> shown;
  std::vector<int> previous;  // display indices of the frames n−1 delivered
  int held_prev = -2;         // the display index of the frame the host holds as the previous picture

  Fixture() {
    selection.set_lock_pixel_selection(true);  // the pinned probe survives frame changes (§11.4.1)
    controller.set_selection(&selection);
    feed.set_jobs(&jobs);
    feed.setSink([this](const std::shared_ptr<const PictureFrame>& frame) {
      shown.push_back(frame != nullptr ? frame->picture.id.display_index() : -1);
    });
    PictureDecodeFeed::PreviousHooks hooks;
    hooks.deliver = [this](const std::shared_ptr<const PictureFrame>& frame) {
      previous.push_back(frame->picture.id.display_index());
      held_prev = frame->picture.id.display_index();
    };
    hooks.present = [this](bool display_order) {
      const int shown_now = feed.shownDisplayIndex();
      return held_prev == (display_order ? shown_now - 1 : display_of(decode_of(shown_now) - 1));
    };
    feed.setPreviousHooks(std::move(hooks));
    feed.set_controller(&controller);
    feed.setDisplayOfDecode(display_of);
    feed.setSource(&decoder, QStringLiteral("clip#1"));
  }
  bool settle() {
    return spin_until([this] { return !feed.loading(); }, 5s);
  }
  // Selects display frame `n` (decode index decode_of(n)) and waits until it and its frame n−1 job have ended.
  void go_to(int n) {
    ovt::app::FrameId id;
    id.decode_index = decode_of(n);
    id.display_index = n;
    selection.setFrame(id, QStringLiteral("test"));
    REQUIRE(
        spin_until([&] { return feed.shownDisplayIndex() == n && !feed.loading() && !feed.previousRunning(); }, 5s));
  }
};

}  // namespace

// Catch2's REQUIRE/CHECK expand to branches; the test itself is straight-line.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.475b AT1: back-step, seek and pin decode frame n-1", "[fast][gui][picture]") {
  Fixture fx;
  REQUIRE(fx.settle());
  fx.go_to(11);
  CHECK(fx.previous.empty());  // not pinned: no second decode

  fx.selection.setProbe(QPoint(100, 100), QStringLiteral("test"));
  REQUIRE(spin_until([&] { return fx.previous.size() == 1; }, 5s));
  CHECK(fx.previous.back() == 10);  // pinning on the shown frame fetches its previous

  fx.go_to(10);  // a back-step: the picture before the new one is frame 9
  REQUIRE(spin_until([&] { return fx.previous.size() == 2; }, 5s));
  CHECK(fx.previous.back() == 9);

  fx.go_to(50);  // a seek
  REQUIRE(spin_until([&] { return fx.previous.size() == 3; }, 5s));
  CHECK(fx.previous.back() == 49);

  fx.go_to(0);  // the first frame has no previous one
  CHECK(fx.previous.size() == 3);
}

TEST_CASE("WI-1.475b AT2: no second decode while the probe is unpinned", "[fast][gui][picture]") {
  Fixture fx;
  REQUIRE(fx.settle());
  fx.go_to(11);
  fx.go_to(10);
  fx.go_to(50);
  CHECK(fx.feed.previousJobsStarted() == 0);
  CHECK(fx.previous.empty());

  fx.selection.setProbe(QPoint(100, 100), QStringLiteral("test"));
  REQUIRE(spin_until([&] { return fx.feed.previousJobsStarted() == 1; }, 5s));
  fx.selection.setProbe(QPoint(-1, -1), QStringLiteral("test"));  // unpinned: later changes ask for nothing
  REQUIRE(fx.settle());
  const int started = fx.feed.previousJobsStarted();
  fx.go_to(20);
  CHECK(fx.feed.previousJobsStarted() == started);
}

TEST_CASE("WI-1.475b: a frame n-1 the host already holds is not decoded again", "[fast][gui][picture]") {
  Fixture fx;
  REQUIRE(fx.settle());
  fx.selection.setProbe(QPoint(1, 1), QStringLiteral("test"));
  fx.go_to(11);
  REQUIRE(spin_until([&] { return fx.previous.size() == 1; }, 5s));
  // A forward single step: the host keeps frame 11 as the previous picture of 12 (PictureHost::set_picture), so the
  // feed decodes nothing for it.
  const int before = fx.feed.previousJobsStarted();
  fx.held_prev = 11;
  fx.go_to(12);
  CHECK(fx.feed.previousJobsStarted() == before);
  CHECK(fx.previous.size() == 1);
}

// Decode order (the Dec toggle): the frame before the shown one is decode index − 1, which with B-frames is not display
// index − 1. Display 4 is decode 5; decode 4 is display 6.
TEST_CASE("WI-1.475b: in decode order the frame requested is decode index - 1", "[fast][gui][picture]") {
  Fixture fx;
  REQUIRE(fx.settle());
  fx.selection.setProbe(QPoint(100, 100), QStringLiteral("test"));
  fx.go_to(4);
  REQUIRE(spin_until([&] { return fx.previous.size() == 1; }, 5s));
  CHECK(fx.previous.back() == 3);                                  // display order: display 4 - 1
  fx.selection.selectDisplayOrder(false, QStringLiteral("test"));  // Dec
  REQUIRE(spin_until([&] { return fx.previous.size() == 2 && !fx.feed.previousRunning(); }, 5s));
  CHECK(fx.previous.back() == 6);  // decode 5 - 1 = decode 4 = display 6
  fx.go_to(7);                     // decode 8 -> decode 7 = display 9
  REQUIRE(spin_until([&] { return fx.previous.size() == 3; }, 5s));
  CHECK(fx.previous.back() == 9);
}

// The shown picture's request never runs beside the frame n−1 job on the one decoder (FrameDecoder's rule): it waits
// in the pending slot and starts when that job ends.
TEST_CASE("WI-1.475b: a request that arrives during the frame n-1 job waits for it", "[fast][gui][picture]") {
  Fixture fx;
  REQUIRE(fx.settle());
  fx.selection.setProbe(QPoint(100, 100), QStringLiteral("test"));
  fx.go_to(11);
  fx.decoder.hold_after(1);  // the next decode (frame n−1 of 12) blocks until released
  fx.selection.setFrame(ovt::app::FrameId{decode_of(12), 12}, QStringLiteral("test"));
  REQUIRE(spin_until([&] { return fx.feed.shownDisplayIndex() == 12 && fx.feed.previousRunning(); }, 5s));
  fx.selection.setFrame(ovt::app::FrameId{decode_of(30), 30}, QStringLiteral("test"));
  CHECK(fx.decoder.in_flight_max() == 1);
  fx.decoder.release();
  REQUIRE(spin_until([&] { return fx.feed.shownDisplayIndex() == 30 && !fx.feed.loading(); }, 5s));
  CHECK(fx.decoder.in_flight_max() == 1);
}
