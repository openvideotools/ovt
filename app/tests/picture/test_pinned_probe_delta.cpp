// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.475 (chapter 11 §11.3.2, §11.3.6; FR-PLN-004): the previous frame kept by PictureHost while a probe is pinned.
//
//   1. With the probe pinned at (100, 100) on frame 10, when frame 11 is shown, the host returns frame 11's Y/U/V from
//      codeValues() and frame 10's from previousCodeValues(); the Δ text built from them is in test_picture_controller.
//   2. A pan or zoom moves neither the pinned position nor the values read there.
//
// The frames are built in memory (what the decode feed delivers); the AT1 equality with `ovt dump --pixel` on
// syn_h264_gop60_1080p is the decode-feed run recorded in docs/acceptance/wi/WI-1.475.md.
//
// SPEC-ASSUMPTION(#1369): "the previous frame in the current order" is the picture with display index − 1; stepping
// backwards, or seeking, shows no previous values (the previous picture is only the one that was on screen).

#include <catch2/catch_test_macros.hpp>

#include <QGuiApplication>
#include <QPoint>
#include <QVariantList>

#include <cstdint>
#include <memory>

#include "ovt/decode.h"
#include "picture_frame.h"
#include "picture_host.h"

namespace {

using ovt::app::PictureFrame;
using ovt::app::PictureHost;

std::shared_ptr<PictureFrame> frame_with(std::uint32_t y, std::uint32_t u, std::uint32_t v) {
  ovt_ColorDescription color{};
  color.bit_depth = 8;
  color.chroma_format = 1;  // 4:2:0
  auto frame = ovt::app::make_picture_frame(128, 128, color);
  REQUIRE(frame != nullptr);
  frame->set(0, 100, 100, y);
  frame->set(1, 50, 50, u);  // the chroma sample covering luma (100..101, 100..101)
  frame->set(2, 50, 50, v);
  return frame;
}

void show(PictureHost& host, const std::shared_ptr<PictureFrame>& frame, int display_index) {
  host.note_picture_display_index(display_index);
  host.set_picture(frame);
}

}  // namespace

// Catch2's REQUIRE/CHECK expand to branches; the test itself is straight-line.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("pinned_probe_keeps_the_previous_frame", "[fast][gui][picture]") {
  if (QGuiApplication::instance() == nullptr) {
    SKIP("no application (the picture host tests create it; run under xvfb-run)");
  }
  PictureHost host;
  show(host, frame_with(40, 120, 130), 10);
  CHECK(host.previousCodeValues(100, 100).isEmpty());  // nothing pinned, nothing kept
  host.set_probe(QPoint(100, 100));
  show(host, frame_with(43, 120, 129), 11);
  CHECK(host.codeValues(100, 100) == QVariantList{43, 120, 129});
  CHECK(host.previousCodeValues(100, 100) == QVariantList{40, 120, 130});

  // AT2: the view moves, the pinned sample and what is read there do not.
  host.set_zoom(4.0);
  host.set_pan_x(10.0);
  CHECK(host.probe() == QPoint(100, 100));
  CHECK(host.codeValues(100, 100) == QVariantList{43, 120, 129});
  CHECK(host.previousCodeValues(100, 100) == QVariantList{40, 120, 130});

  // Not the frame right before: a seek keeps no previous values; the next step shows them again.
  show(host, frame_with(50, 100, 100), 30);
  CHECK(host.previousCodeValues(100, 100).isEmpty());
  show(host, frame_with(52, 100, 101), 31);
  CHECK(host.previousCodeValues(100, 100) == QVariantList{50, 100, 100});

  // The same frame again (a re-decode) keeps the previous one; a step back has no previous.
  show(host, frame_with(52, 100, 101), 31);
  CHECK(host.previousCodeValues(100, 100) == QVariantList{50, 100, 100});
  show(host, frame_with(50, 100, 100), 30);
  CHECK(host.previousCodeValues(100, 100).isEmpty());

  // Unpinning releases the previous picture; so does a new file.
  show(host, frame_with(52, 100, 101), 31);
  CHECK_FALSE(host.previousCodeValues(100, 100).isEmpty());
  host.set_probe(QPoint(-1, -1));
  CHECK(host.previousCodeValues(100, 100).isEmpty());
  host.set_probe(QPoint(100, 100));
  show(host, frame_with(60, 90, 90), 32);
  CHECK_FALSE(host.previousCodeValues(100, 100).isEmpty());
  host.beginPictureSource();
  show(host, frame_with(61, 91, 91), 33);
  CHECK(host.previousCodeValues(100, 100).isEmpty());
}
