// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-A.408a acceptance test 3, render side (SPEC-ASSUMPTION(#1530), D's addendum to the ruling): VideoSurface::caps()
// and the unavailable overlay passes. Built twice: in ovt_tests_render on lavapipe, and in ovt_tests_render_gles on
// Mesa's GLES 3.0 (OVT_RENDER_GLES_TEST), where the measurements are unavailable until WI-A.409.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "fixtures/make_synthetic.h"
#include "overlay/overlay_set_impl.h"
#include "ovt/render/overlay_set.h"
#include "ovt/render/video_surface.h"
#include "render_test_support.h"
#include "surface/output_download.h"

namespace {

using ovt::render::OverlayBuilder;
using ovt::render::OverlayConfig;
using ovt::render::OverlayLayer;
using ovt::render::OverlayPass;
using ovt::render::RendererCaps;
using ovt::render::VideoSurface;
using ovt::render::ViewState;
using ovt::render::detail::OutputPixels;
using ovt::render::test::OwnedPicture;
using ovt::render::test::surface_or_skip;

constexpr int kPicW = 128;
constexpr int kPicH = 96;
constexpr int kZoom = 4;

constexpr uint32_t bit(OverlayLayer l) {
  return static_cast<uint32_t>(l);
}
constexpr uint32_t bit(OverlayPass p) {
  return static_cast<uint32_t>(p);
}

// The 408a groups: fills, grid lines, deblocking edges and the selection marks.
constexpr uint32_t kLayers = bit(OverlayLayer::RefIdxFill) | bit(OverlayLayer::GridCU) | bit(OverlayLayer::GridCTU) |
                             bit(OverlayLayer::DeblockEdges) | bit(OverlayLayer::Selection);

void set_misc_overlays(VideoSurface& surface) {
  const std::vector<uint8_t> fa = ovt::render::test::make_misc_fixture();
  OverlayConfig cfg;
  cfg.layers = kLayers;
  cfg.selected_block = 8;
  OverlayBuilder builder(surface);
  auto set = builder.build(fa.data(), fa.size(), cfg);
  REQUIRE(set != nullptr);
  surface.set_overlays(std::move(set));
}

ViewState view() {
  ViewState v;
  v.zoom = kZoom;
  v.pan_x = kPicW / 2.0;
  v.pan_y = kPicH / 2.0;
  v.dither = false;
  return v;
}

std::unique_ptr<VideoSurface> grey_surface(OwnedPicture& pic) {
  auto surface = surface_or_skip(kPicW * kZoom, kPicH * kZoom);
  pic.fill_plane(0, 126);
  pic.fill_plane(1, 128);
  pic.fill_plane(2, 128);
  pic.pic.generation = 1;
  surface->set_frame(pic.pic);
  return surface;
}

}  // namespace

TEST_CASE("render_test_caps: a failed overlay pass is skipped, the others and the picture still draw",
          "[fast][render][vulkan][gles][overlay]") {
  OwnedPicture pic(kPicW, kPicH, 8, 1, 1);
  auto surface = grey_surface(pic);
  set_misc_overlays(*surface);
  surface->render(view());
  const uint32_t before = surface->caps().unavailable_overlay_passes;
  CHECK((before & bit(OverlayPass::Fill)) == 0);

  REQUIRE(ovt::render::detail::force_overlay_pass_failure(*surface, OverlayPass::Fill, "forced by the test"));
  for (int i = 0; i < 3; ++i) {
    surface->render(view());
  }
  const RendererCaps caps = surface->caps();
  CHECK(caps.unavailable_overlay_passes == (before | bit(OverlayPass::Fill)));
  CHECK(std::string(surface->overlay_pass_error(OverlayPass::Fill)) == "forced by the test");
  CHECK(std::string(surface->overlay_pass_error(OverlayPass::Lines)).empty());
  // No error: the picture keeps rendering and the app shows no badge (#1533).
  CHECK(std::string(surface->last_error()).empty());

  // The picture is drawn, and the marks still are: the grey picture shows inside a cell, the selection outline
  // (device x = 128, as in the selection golden) is not grey.
  OutputPixels px;
  REQUIRE(ovt::render::detail::download_output(*surface, px));
  const auto at = [&](int x, int y) {
    const size_t i = ((static_cast<size_t>(y) * static_cast<size_t>(px.width)) + static_cast<size_t>(x)) * 4;
    return std::vector<int>{px.bytes.at(i), px.bytes.at(i + 1), px.bytes.at(i + 2)};
  };
  const std::vector<int> grey = at(8, 8);
  CHECK(grey.at(0) > 90);
  CHECK(grey.at(0) < 160);
  CHECK(grey.at(0) == grey.at(1));
  CHECK(at(128, 192) != grey);
  // No fill was drawn: a ref-slot cell (the refidx_fill golden's slot 1 at x = 72) shows the picture.
  CHECK(at(72, 8) == grey);
}

TEST_CASE("render_test_caps: what the GPU runs (lavapipe all, Mesa GLES 3.0 the 408a passes and no measurements)",
          "[fast][render][vulkan][gles][overlay]") {
  OwnedPicture pic(kPicW, kPicH, 8, 1, 1);
  auto surface = grey_surface(pic);
  set_misc_overlays(*surface);
  surface->render(view());
  static_cast<void>(surface->measure());
  surface->render(view());
  const RendererCaps caps = surface->caps();
  constexpr uint32_t k408a = bit(OverlayPass::Fill) | bit(OverlayPass::Lines) | bit(OverlayPass::Misc);
  CHECK((caps.unavailable_overlay_passes & k408a) == 0);
  CHECK(std::string(surface->last_error()).empty());
#if defined(OVT_RENDER_GLES_TEST)
  // #1534: libplacebo's GLES backend reports no compute shaders, so the scopes read "n/a (renderer)".
  CHECK_FALSE(caps.measurements_available);
  CHECK_FALSE(std::string(surface->measurements_error()).empty());
#else
  CHECK(caps.unavailable_overlay_passes == 0);
  CHECK(caps.measurements_available);
  CHECK(std::string(surface->measurements_error()).empty());
#endif
}
