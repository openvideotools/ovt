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
// SPEC-ASSUMPTION(#1947): after a back-step or a seek the picture before the current one is not kept, so there are no
// previous values until the next forward step (reviewer D accepted this for WI-1.475; the on-demand decode is
// WI-1.475b). "The previous frame in the current order" is display index − 1 in display order, decode index − 1 in
// decode order.

#include <catch2/catch_test_macros.hpp>

#include <QGuiApplication>
#include <QPoint>
#include <QVariantList>

#include <cstdint>
#include <memory>

#include "ovt/decode.h"
#include "picture_frame.h"
#include "picture_host.h"

// test_picture_host.cpp: the executable's QGuiApplication, created on first use; nullptr when Linux has no display.
QGuiApplication* ovt_picture_test_app();

namespace {

using ovt::app::PictureFrame;
using ovt::app::PictureHost;

// A frame with the given decode and display indices and Y/U/V at luma (100, 100).
std::shared_ptr<PictureFrame> frame_with(int decode, int display, std::uint32_t y, std::uint32_t u, std::uint32_t v) {
  ovt_ColorDescription color{};
  color.bit_depth = 8;
  color.chroma_format = 1;  // 4:2:0
  auto frame = ovt::app::make_picture_frame(128, 128, color);
  REQUIRE(frame != nullptr);
  frame->picture.id = ovt::fb::FrameId(decode, display);
  frame->set(0, 100, 100, y);
  frame->set(1, 50, 50, u);  // the chroma sample covering luma (100..101, 100..101)
  frame->set(2, 50, 50, v);
  return frame;
}

}  // namespace

// Catch2's REQUIRE/CHECK expand to branches; the test itself is straight-line.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("pinned_probe_keeps_the_previous_frame", "[fast][gui][picture]") {
  if (ovt_picture_test_app() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  PictureHost host;
  constexpr bool kDisplay = true;
  constexpr bool kDecode = false;
  // Display order: decode index = 2 * display index here, so the two orders pick different neighbours.
  host.set_picture(frame_with(20, 10, 40, 120, 130));
  CHECK(host.previousCodeValues(100, 100, kDisplay).isEmpty());  // nothing pinned, nothing kept
  host.set_probe(QPoint(100, 100));
  host.set_picture(frame_with(22, 11, 43, 120, 129));
  CHECK(host.codeValues(100, 100) == QVariantList{43, 120, 129});
  CHECK(host.previousCodeValues(100, 100, kDisplay) == QVariantList{40, 120, 130});
  CHECK(host.previousCodeValues(100, 100, kDecode).isEmpty());  // decode 20 is not 22 - 1

  // AT2: the view moves, the pinned sample and what is read there do not.
  host.set_zoom(4.0);
  host.set_pan_x(10.0);
  CHECK(host.probe() == QPoint(100, 100));
  CHECK(host.codeValues(100, 100) == QVariantList{43, 120, 129});
  CHECK(host.previousCodeValues(100, 100, kDisplay) == QVariantList{40, 120, 130});

  // Decode order: the previous picture is the one with decode index − 1 (display indices need not be adjacent).
  host.set_picture(frame_with(23, 30, 50, 100, 100));
  CHECK(host.previousCodeValues(100, 100, kDecode) == QVariantList{43, 120, 129});
  CHECK(host.previousCodeValues(100, 100, kDisplay).isEmpty());

  // A seek keeps no previous values; the next forward step shows them again.
  host.set_picture(frame_with(60, 41, 52, 100, 101));
  CHECK(host.previousCodeValues(100, 100, kDisplay).isEmpty());
  CHECK(host.previousCodeValues(100, 100, kDecode).isEmpty());
  host.set_picture(frame_with(62, 42, 53, 100, 102));
  CHECK(host.previousCodeValues(100, 100, kDisplay) == QVariantList{52, 100, 101});

  // The same frame again (a re-decode) keeps the previous one; a step back has none.
  host.set_picture(frame_with(62, 42, 53, 100, 102));
  CHECK(host.previousCodeValues(100, 100, kDisplay) == QVariantList{52, 100, 101});
  host.set_picture(frame_with(60, 41, 52, 100, 101));
  CHECK(host.previousCodeValues(100, 100, kDisplay).isEmpty());

  // Unpinning releases the previous picture; so does a new file.
  host.set_picture(frame_with(62, 42, 53, 100, 102));
  CHECK_FALSE(host.previousCodeValues(100, 100, kDisplay).isEmpty());
  host.set_probe(QPoint(-1, -1));
  CHECK(host.previousCodeValues(100, 100, kDisplay).isEmpty());
  host.set_probe(QPoint(100, 100));
  host.set_picture(frame_with(64, 43, 60, 90, 90));
  CHECK_FALSE(host.previousCodeValues(100, 100, kDisplay).isEmpty());
  host.beginPictureSource();
  host.set_picture(frame_with(66, 44, 61, 91, 91));
  CHECK(host.previousCodeValues(100, 100, kDisplay).isEmpty());
}
