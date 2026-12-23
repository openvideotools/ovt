// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.471 (chapter 11 §11.10): the code-value histogram of the visible region (FR-PLN-006). CPU only.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <numeric>

#include "measure/code_histogram.h"
#include "ovt/render/video_surface.h"
#include "render_test_support.h"

namespace {

using ovt::render::ViewState;
using ovt::render::detail::code_histogram;
using ovt::render::detail::CodeHistogram;
using ovt::render::detail::picture_area;
using ovt::render::detail::range_markers;
using ovt::render::detail::resolve_fit;
using ovt::render::detail::SampleRect;
using ovt::render::detail::visible_samples;
using ovt::render::test::OwnedPicture;

ViewState view_of(double zoom, double pan_x, double pan_y) {
  ViewState v;
  v.zoom = zoom;
  v.pan_x = pan_x;
  v.pan_y = pan_y;
  return v;
}

uint64_t sum(const CodeHistogram& h) {
  return std::accumulate(h.counts.begin(), h.counts.end(), uint64_t{0});
}

}  // namespace

TEST_CASE("WI-1.471: one bin per code value of the bit depth", "[fast][render][histogram]") {
  for (const uint8_t bd : {uint8_t{8}, uint8_t{10}, uint8_t{12}}) {
    const OwnedPicture p(16, 8, bd, 1, bd > 8 ? 2 : 1);
    const CodeHistogram h = code_histogram(p.pic, 0, SampleRect{0, 0, 16, 8});
    INFO("bit depth " << int{bd});
    CHECK(h.plane == 0);
    CHECK(h.counts.size() == (size_t{1} << bd));
    CHECK(h.samples == 128);
    CHECK(sum(h) == 128);
  }
}

TEST_CASE("WI-1.471: range markers per plane, bit depth and effective range (FR-PLN-006)",
          "[fast][render][histogram]") {
  CHECK(range_markers(0, 8, false).low == 16);
  CHECK(range_markers(0, 8, false).high == 235);
  CHECK(range_markers(1, 8, false).high == 240);
  CHECK(range_markers(0, 10, false).low == 64);
  CHECK(range_markers(0, 10, false).high == 940);
  CHECK(range_markers(2, 10, false).high == 960);
  CHECK(range_markers(0, 12, false).low == 256);
  CHECK(range_markers(0, 12, false).high == 3760);
  CHECK(range_markers(1, 12, false).high == 3840);
  CHECK_FALSE(range_markers(0, 10, false).full_range);
  // Full range: the whole code range (#1369).
  CHECK(range_markers(0, 10, true).low == 0);
  CHECK(range_markers(1, 10, true).high == 1023);
  CHECK(range_markers(0, 8, true).full_range);

  // The histogram reads the picture's effective colour description: a full-range picture (also one whose range the
  // user overrode, WI-1.472) carries full-range markers.
  OwnedPicture p(4, 4, 10, 1, 2);
  CHECK(code_histogram(p.pic, 0, SampleRect{0, 0, 4, 4}).markers.high == 940);
  p.pic.color.full_range = 1;
  CHECK(code_histogram(p.pic, 0, SampleRect{0, 0, 4, 4}).markers.high == 1023);
}

TEST_CASE("WI-1.471: counts only the samples of the region, in the plane's own grid", "[fast][render][histogram]") {
  // 10-bit 4:2:0, 16x8: luma code = x * 64, chroma code = 512 + y.
  OwnedPicture p(16, 8, 10, 1, 2);
  for (uint32_t y = 0; y < 8; ++y) {
    for (uint32_t x = 0; x < 16; ++x) {
      p.set(0, x, y, x * 64);
    }
  }
  for (uint32_t y = 0; y < 4; ++y) {
    for (uint32_t x = 0; x < 8; ++x) {
      p.set(1, x, y, 512 + y);
      p.set(2, x, y, 100);
    }
  }
  const SampleRect left_half{0, 0, 8, 8};
  const CodeHistogram y = code_histogram(p.pic, 0, left_half);
  CHECK(y.samples == 64);
  for (uint32_t x = 0; x < 16; ++x) {
    INFO("column " << x);
    CHECK(y.counts.at(static_cast<size_t>(x) * 64U) == (x < 8 ? 8U : 0U));
  }
  CHECK(y.peak == 8);
  CHECK(y.markers.low == 64);
  CHECK(y.markers.high == 940);

  // Luma rows 2..5 are chroma rows 1..2; an odd luma edge takes the covering chroma sample.
  const CodeHistogram u = code_histogram(p.pic, 1, SampleRect{1, 2, 5, 5});
  CHECK(u.region == SampleRect{0, 1, 3, 3});
  CHECK(u.samples == 6);
  CHECK(u.counts[513] == 3);
  CHECK(u.counts[514] == 3);
  CHECK(u.markers.high == 960);
  const CodeHistogram v = code_histogram(p.pic, 2, SampleRect{0, 0, 16, 8});
  CHECK(v.counts[100] == 32);

  // A region past the picture is clipped; one wholly outside counts nothing.
  CHECK(code_histogram(p.pic, 0, SampleRect{-4, -4, 100, 100}).samples == 128);
  CHECK(code_histogram(p.pic, 0, SampleRect{20, 0, 30, 8}).plane == -1);
}

TEST_CASE("WI-1.471: missing planes and bad input count nothing", "[fast][render][histogram]") {
  const OwnedPicture mono(8, 8, 8, 0, 1);
  CHECK(code_histogram(mono.pic, 0, SampleRect{0, 0, 8, 8}).samples == 64);
  CHECK(code_histogram(mono.pic, 1, SampleRect{0, 0, 8, 8}).plane == -1);  // 4:0:0 has no chroma
  OwnedPicture p(8, 8, 8, 1, 1);
  p.pic.color.bit_depth = 0;
  CHECK(code_histogram(p.pic, 0, SampleRect{0, 0, 8, 8}).plane == -1);
  // A value above the bit depth's maximum (malformed upload) lands in the last bin.
  OwnedPicture hi(4, 4, 10, 0, 2);
  for (uint32_t y = 0; y < 4; ++y) {
    for (uint32_t x = 0; x < 4; ++x) {
      hi.set(0, x, y, 1);
    }
  }
  hi.set(0, 0, 0, 0xFFFF);
  const CodeHistogram h = code_histogram(hi.pic, 0, SampleRect{0, 0, 4, 4});
  CHECK(h.counts[1023] == 1);
  CHECK(h.counts[1] == 15);
  CHECK(h.samples == 16);
}

TEST_CASE("WI-1.471: the visible region follows zoom, pan and the crop", "[fast][render][histogram]") {
  OwnedPicture p(1920, 1088, 8, 1, 1);
  p.pic.crop = ovt::fb::Rect(0, 0, 1920, 1080);
  const SampleRect cropped = picture_area(p.pic, true);
  CHECK(cropped == SampleRect{0, 0, 1920, 1080});
  CHECK(picture_area(p.pic, false) == SampleRect{0, 0, 1920, 1088});

  // Fit (the host's zoom 0) shows the whole area, whatever the viewport's aspect.
  const ViewState fit = resolve_fit(view_of(0.0, 0.0, 0.0), 800, 800, cropped);
  CHECK(fit.zoom == 800.0 / 1920.0);
  CHECK(visible_samples(fit, 800, 800, cropped) == cropped);

  // 1:1 at the centre: 800x600 samples around (960, 540).
  CHECK(visible_samples(view_of(1.0, 960, 540), 800, 600, cropped) == SampleRect{560, 240, 1360, 840});
  // 2x: half the samples; a pan by 100 device pixels moves the region by 50 samples.
  CHECK(visible_samples(view_of(2.0, 960, 540), 800, 600, cropped) == SampleRect{760, 390, 1160, 690});
  CHECK(visible_samples(view_of(2.0, 1010, 540), 800, 600, cropped) == SampleRect{810, 390, 1210, 690});
  // Partly visible edge samples count; the region never leaves the area.
  CHECK(visible_samples(view_of(3.0, 100.5, 50.25), 301, 301, cropped) == SampleRect{50, 0, 151, 101});
  CHECK(visible_samples(view_of(1.0, 1900, 1070), 800, 600, cropped) == SampleRect{1500, 770, 1920, 1080});
  // Panned off the picture, or no viewport: empty.
  CHECK(visible_samples(view_of(1.0, 5000, 540), 800, 600, cropped).empty());
  CHECK(visible_samples(view_of(1.0, 960, 540), 0, 600, cropped).empty());
}
