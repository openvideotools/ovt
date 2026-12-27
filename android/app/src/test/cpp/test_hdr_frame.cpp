// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.401b part 2 (Reviewer D's C5): the pattern frame that hdr_surface.cpp sends to VideoSurface carries the
// pattern's R'G'B' codes unchanged, in the renderer's G, B, R plane order.

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "hdr_frame.h"
#include "hdr_pattern.h"

using ovt::android_shell::build_pattern_frame;
using ovt::android_shell::build_test_pattern;
using ovt::android_shell::code10;
using ovt::android_shell::HdrFrame;
using ovt::android_shell::OutputEncoding;
using ovt::android_shell::PatternRect;

TEST_CASE("hdr_frame: every pattern rectangle's centre holds its R'G'B' codes as G, B, R planes", "[fast][android]") {
  const OutputEncoding encoding = GENERATE(OutputEncoding::Pq10, OutputEncoding::Hlg10);
  const HdrFrame frame = build_pattern_frame(encoding);
  REQUIRE(frame.width == ovt::android_shell::kFrameWidth);
  REQUIRE(frame.height == ovt::android_shell::kFrameHeight);
  CHECK(frame.encoding == encoding);
  CHECK(frame.transfer == (encoding == OutputEncoding::Pq10 ? ovt::android_shell::kH273TransferPq
                                                            : ovt::android_shell::kH273TransferHlg));
  for (const auto& plane : frame.planes) {
    REQUIRE(plane.size() == static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height));
  }
  const auto rects = build_test_pattern(frame.width, frame.height, encoding);
  REQUIRE(!rects.empty());
  std::size_t checked = 0;
  for (std::size_t i = 0; i < rects.size(); ++i) {
    const PatternRect& r = rects[i];
    const int cx = r.x + (r.width / 2);
    const int cy = r.y + (r.height / 2);
    bool covered_later = false;  // a later rectangle (a digit of a label) may paint over this centre
    for (std::size_t j = i + 1; j < rects.size(); ++j) {
      const PatternRect& q = rects[j];
      covered_later = covered_later || (cx >= q.x && cx < q.x + q.width && cy >= q.y && cy < q.y + q.height);
    }
    if (covered_later || r.width <= 0 || r.height <= 0) {
      continue;
    }
    INFO("rect " << i << " at " << cx << "," << cy);
    CHECK(frame.at(0, cx, cy) == r.code[1]);  // G
    CHECK(frame.at(1, cx, cy) == r.code[2]);  // B
    CHECK(frame.at(2, cx, cy) == r.code[0]);  // R
    ++checked;
  }
  CHECK(checked > 10);
}

TEST_CASE("hdr_frame: the 1000 and 203 cd/m2 PQ patches keep their WI-0.052 codes", "[fast][android]") {
  const HdrFrame frame = build_pattern_frame(OutputEncoding::Pq10);
  bool found_1000 = false;
  bool found_203 = false;
  for (const std::uint16_t code : frame.planes[0]) {
    found_1000 = found_1000 || code == code10(OutputEncoding::Pq10, 1000.0);
    found_203 = found_203 || code == code10(OutputEncoding::Pq10, 203.0);
  }
  CHECK(code10(OutputEncoding::Pq10, 1000.0) == 769);
  CHECK(found_1000);
  CHECK(found_203);
  std::uint16_t max_code = 0;
  for (const auto& plane : frame.planes) {
    for (const std::uint16_t code : plane) {
      max_code = std::max(max_code, code);
    }
  }
  CHECK(max_code <= 1023);  // 10-bit codes in the low bits of each 16-bit word
}

TEST_CASE("hdr_frame: Srgb8 has no frame (the SDR display keeps the plain-GLES pattern until WI-A.454)",
          "[fast][android]") {
  const HdrFrame frame = build_pattern_frame(OutputEncoding::Srgb8);
  CHECK(frame.width == 0);
  CHECK(frame.planes[0].empty());
}
