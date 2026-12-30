// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-A.407 (chapter 10 §10.11): Pick.code[] where the plane textures cannot be downloaded as they are (§10.5.7,
// #1089). On GLES the probe reads its 64 x 64-sample windows through a renderable RGBA8 copy (render/src/gl/
// probe_readback.cpp). These cases run in ovt_tests_render_gles on Mesa's surfaceless GLES 3.0 (planes R16F: no
// EXT_texture_norm16), again on its GLES 3.2 lane (planes R16 UNORM, [gles_r16]), and in ovt_tests_render on lavapipe
// with the copy forced, so the pass is proven on both libplacebo backends; 12- and 16-bit pictures where R16 exists.
// The expected values are the CPU copy of the frame, as in AT1.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>

#include "ovt/render/video_surface.h"
#include "pipeline/plane_format_hooks.h"
#include "render_test_support.h"
#include "surface/output_download.h"

namespace {

using ovt::render::Pick;
using ovt::render::VideoSurface;
using ovt::render::ViewState;
using ovt::render::test::OwnedPicture;
using ovt::render::test::surface_or_skip;
namespace d = ovt::render::detail;

constexpr size_t kPlaneBudget = size_t{8} * 1024;  // §10.5.7: <= 3 x 8 KB per download

// Distinct codes everywhere: the luma ramp takes every value 0 .. 2^bits - 1 over a 256 x 128 picture, the chroma
// ramps differ from it and from each other, so a swapped plane, axis, byte or neighbour shows.
uint32_t luma_code(uint32_t x, uint32_t y, uint32_t max) {
  return ((x * 7U) + (y * 131U)) % (max + 1U);
}
uint32_t cb_code(uint32_t x, uint32_t y, uint32_t max) {
  return ((x * 13U) + (y * 5U) + 3U) % (max + 1U);
}
uint32_t cr_code(uint32_t x, uint32_t y, uint32_t max) {
  return max - (((x * 3U) + (y * 29U)) % (max + 1U));
}

// A 4:2:0 picture of bit depth `bits` (one or two bytes per sample) holding the ramps above.
OwnedPicture ramps(uint32_t w, uint32_t h, uint8_t bits) {
  OwnedPicture op(w, h, bits, 1, bits > 8 ? 2 : 1);
  const uint32_t max = (1U << bits) - 1U;
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      op.set(0, x, y, luma_code(x, y, max));
    }
  }
  for (uint32_t y = 0; y < op.pic.planes[1].height; ++y) {
    for (uint32_t x = 0; x < op.pic.planes[1].width; ++x) {
      op.set(1, x, y, cb_code(x, y, max));
      op.set(2, x, y, cr_code(x, y, max));
    }
  }
  op.pic.generation = 1;
  return op;
}

ViewState centred(uint32_t w, uint32_t h) {
  ViewState v;
  v.zoom = 1.0;
  v.pan_x = w / 2.0;
  v.pan_y = h / 2.0;
  v.dither = false;
  return v;
}

// Shows `pic` at zoom 1 on a surface of its own size, so device pixel (x, y) is sample (x, y).
std::unique_ptr<VideoSurface> shown(const OwnedPicture& pic, bool force_copy) {
  auto surface = surface_or_skip(static_cast<int>(pic.pic.coded_width), static_cast<int>(pic.pic.coded_height));
  d::force_probe_code_copy(*surface, force_copy);
  surface->set_frame(pic.pic);
  REQUIRE(std::string(surface->last_error()).empty());
  surface->render(centred(pic.pic.coded_width, pic.pic.coded_height));
  REQUIRE(std::string(surface->last_error()).empty());
  return surface;
}

// Every sample of the picture, picked: Y, U and V equal the CPU copy (4:2:0: the chroma sample covering it).
void check_every_sample(VideoSurface& surface, uint32_t w, uint32_t h, uint8_t bits) {
  const uint32_t max = (1U << bits) - 1U;
  int wrong = 0;
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      const Pick p = surface.pick(static_cast<int>(x), static_cast<int>(y));
      const bool ok = p.hit && p.image_x == static_cast<int>(x) && p.image_y == static_cast<int>(y) &&
                      p.code[0] == static_cast<int32_t>(luma_code(x, y, max)) &&
                      p.code[1] == static_cast<int32_t>(cb_code(x / 2, y / 2, max)) &&
                      p.code[2] == static_cast<int32_t>(cr_code(x / 2, y / 2, max));
      if (!ok && wrong < 5) {
        UNSCOPED_INFO("sample " << x << "," << y << ": got " << p.code[0] << " " << p.code[1] << " " << p.code[2]
                                << ", want " << luma_code(x, y, max) << " " << cb_code(x / 2, y / 2, max) << " "
                                << cr_code(x / 2, y / 2, max));
      }
      wrong += ok ? 0 : 1;
    }
  }
  CHECK(wrong == 0);
}

}  // namespace

TEST_CASE("render_test_pick_gles: 10-bit codes under the cursor equal the CPU copy (WI-A.407 AT1)",
          "[fast][vulkan][gles][gles_r16][render][pick]") {
  // GLES: the planes are R16F on the 3.0 lane and R16 on the 3.2 lane, and neither is read back as it is. Vulkan:
  // the copy is forced, since lavapipe can download R16.
  constexpr uint32_t kW = 256;
  constexpr uint32_t kH = 128;
  const OwnedPicture pic = ramps(kW, kH, 10);
  auto surface = shown(pic, true);
  check_every_sample(*surface, kW, kH, 10);
  CHECK(d::probe_window_plane_bytes(*surface) <= kPlaneBudget);
}

TEST_CASE("render_test_pick_gles: R16F planes give their codes, not their half-float bits",
          "[fast][vulkan][gles][gles_r16][render][pick]") {
  // WI-A.411's fallback holds code / 65535. Where the driver can read R16F back (lavapipe, Mesa), a plain download
  // returned the half floats' bits; the probe now always reads R16F through the copy, without the test hook.
  const d::ScopedHalfPlanesForTest half(true);
  constexpr uint32_t kW = 256;
  constexpr uint32_t kH = 128;
  const OwnedPicture pic = ramps(kW, kH, 10);
  auto surface = shown(pic, false);
  check_every_sample(*surface, kW, kH, 10);
}

TEST_CASE("render_test_pick_gles: 8-bit codes through the copy", "[fast][vulkan][gles][gles_r16][render][pick]") {
  constexpr uint32_t kW = 256;
  constexpr uint32_t kH = 128;
  const OwnedPicture pic = ramps(kW, kH, 8);
  auto surface = shown(pic, true);
  check_every_sample(*surface, kW, kH, 8);
}

TEST_CASE("render_test_pick_gles: a picture smaller and narrower than the window, odd sizes",
          "[fast][vulkan][gles][gles_r16][render][pick]") {
  // 45 x 27: luma windows of 45 x 27, chroma 23 x 14. An odd window's last copy texel reads one sample past it,
  // clamped to the plane.
  constexpr uint32_t kW = 45;
  constexpr uint32_t kH = 27;
  const OwnedPicture pic = ramps(kW, kH, 10);
  auto surface = shown(pic, true);
  check_every_sample(*surface, kW, kH, 10);
}

TEST_CASE("render_test_pick_gles: 300 cursor moves keep the §10.5.7 download budget (WI-A.407 AT2)",
          "[fast][vulkan][gles][gles_r16][render][pick]") {
  constexpr uint32_t kW = 1024;
  constexpr uint32_t kH = 512;
  const OwnedPicture pic = ramps(kW, kH, 10);
  auto surface = shown(pic, true);
  const uint32_t max = 1023;
  // The same walk every run: steps of -48 .. 48 samples from a 32-bit LCG (Numerical Recipes constants).
  uint32_t state = 1407U;
  const auto step = [&state]() {
    state = (state * 1664525U) + 1013904223U;
    return static_cast<int>((state >> 16U) % 97U) - 48;
  };
  int x = kW / 2;
  int y = kH / 2;
  bool have = false;
  int cx = 0;  // centre of the current window, as SampleWindows keeps it
  int cy = 0;
  int downloads = 0;
  int wrong = 0;
  for (int move = 0; move < 300; ++move) {
    x = std::clamp(x + step(), 0, static_cast<int>(kW) - 1);
    y = std::clamp(y + step(), 0, static_cast<int>(kH) - 1);
    const uint64_t before = d::probe_window_downloads(*surface);
    const Pick p = surface->pick(x, y);
    const uint64_t fetched = d::probe_window_downloads(*surface) - before;
    // One download, and only when the cursor is 32 or more samples from the window centre (idbuffer.cpp).
    const bool stale = !have || std::abs(x - cx) >= 32 || std::abs(y - cy) >= 32;
    CHECK(fetched == (stale ? 1U : 0U));
    if (stale) {
      ++downloads;
      cx = x;
      cy = y;
      have = true;
      CHECK(d::probe_window_plane_bytes(*surface) <= kPlaneBudget);
    }
    const auto ux = static_cast<uint32_t>(x);
    const auto uy = static_cast<uint32_t>(y);
    wrong += p.code[0] == static_cast<int32_t>(luma_code(ux, uy, max)) &&
                     p.code[1] == static_cast<int32_t>(cb_code(ux / 2, uy / 2, max)) &&
                     p.code[2] == static_cast<int32_t>(cr_code(ux / 2, uy / 2, max))
                 ? 0
                 : 1;
  }
  CHECK(wrong == 0);
  CHECK(downloads > 100);  // the walk really leaves its windows
  CHECK(downloads < 300);  // ... and really reuses them
}

TEST_CASE("render_test_pick_gles: 12- and 16-bit codes through the copy, or refused on the R16F lane",
          "[fast][vulkan][gles][gles_r16][render][pick]") {
  // Reviewer C: the copy keeps every bit of R16 UNORM (lavapipe with the copy forced, the GLES 3.2 lane). The GLES 3.0
  // lane has R16F planes only, which hold 11 bits exactly, so there the picture is refused (WI-A.411 AT2).
  constexpr uint32_t kW = 256;
  constexpr uint32_t kH = 128;
#if defined(OVT_RENDER_GLES_TEST)
  const bool r16f_lane = std::getenv("OVT_REQUIRE_R16") == nullptr;  // NOLINT(concurrency-mt-unsafe): test
#else
  const bool r16f_lane = false;
#endif
  for (const uint8_t bits : {uint8_t{12}, uint8_t{16}}) {
    INFO(static_cast<int>(bits) << "-bit");
    const OwnedPicture pic = ramps(kW, kH, bits);
    auto surface = surface_or_skip(static_cast<int>(kW), static_cast<int>(kH));
    d::force_probe_code_copy(*surface, true);
    surface->set_frame(pic.pic);
    if (r16f_lane) {
      CHECK(std::string(surface->last_error()) ==
            "RND-0001 picture rejected: " + std::to_string(bits) + "-bit planes need a sampleable r16 format");
      continue;
    }
    REQUIRE(std::string(surface->last_error()).empty());
    surface->render(centred(kW, kH));
    REQUIRE(std::string(surface->last_error()).empty());
    check_every_sample(*surface, kW, kH, bits);
    CHECK(d::probe_window_plane_bytes(*surface) <= kPlaneBudget);
  }
}
