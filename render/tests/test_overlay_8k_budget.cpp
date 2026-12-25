// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.438 (chapter 10 §10.11), acceptance test 2: with synthetic_8k_mv.fb at a 4K viewport the viewport-culled
// instance set of R-8K-1 (§10.5.8) fits in 48 MB of instance textures. CPU only: the byte count is the one
// ArrowPass::upload() allocates (two RGBA32 textures, kInstanceTexWidth texels per row, the last row padded).

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "fixtures/make_synthetic.h"
#include "overlay/arrow_instances.h"
#include "overlay/pass_arrows.h"
#include "ovt/render/overlay_set.h"
#include "ovt_model_generated.h"

namespace {

namespace fb = ovt::fb;
using ovt::render::OverlayConfig;
using ovt::render::OverlayLayer;
using ovt::render::detail::ArrowInstances;

constexpr size_t kTextureBudgetBytes = 48'000'000;  // R-8K-1: 48 MB (the full 8K set is 66 MB)

// Bytes ArrowPass::upload() allocates for `n` instances: geom (rgba32f) + attr (rgba32u), 16 bytes a texel.
size_t instance_texture_bytes(size_t n) {
  const auto w = static_cast<size_t>(ovt::render::detail::kInstanceTexWidth);
  const size_t rows = (n + w - 1) / w;
  return 2U * rows * w * 16U;
}

// synthetic_8k_mv.fb when generate.py --fixtures has written it, else the in-memory twin.
std::vector<uint8_t> synthetic_8k_mv() {
  std::ifstream in(std::string(OVT_RENDER_FIXTURE_DIR) + "/synthetic_8k_mv.fb", std::ios::binary);
  if (in) {
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    flatbuffers::Verifier::Options opts;
    opts.max_tables = size_t{1} << 28U;
    flatbuffers::Verifier v(bytes.data(), bytes.size(), opts);
    if (fb::VerifyFrameAnalysisBuffer(v)) {
      return bytes;
    }
  }
  return ovt::render::test::make_synthetic_mv(7680, 4320);
}

}  // namespace

TEST_CASE("render_test_8k_budget: culled MV instances at a 4K viewport stay within 48 MB (R-8K-1, AT2)",
          "[fast][render][overlay]") {
  const std::vector<uint8_t> bytes = synthetic_8k_mv();
  const fb::FrameAnalysis* fa = fb::GetFrameAnalysis(bytes.data());
  OverlayConfig cfg;
  cfg.layers = static_cast<uint32_t>(OverlayLayer::MvL0) | static_cast<uint32_t>(OverlayLayer::MvL1) |
               static_cast<uint32_t>(OverlayLayer::MvBi);
  ArrowInstances all;
  std::vector<std::string> diag;
  ovt::render::detail::build_arrow_instances(*fa, cfg, all, diag);
  // The 8K frame is over the culling threshold and the whole set would not fit.
  REQUIRE(all.size() > ovt::render::detail::kCulledBuildCells);
  CHECK(instance_texture_bytes(all.size()) > kTextureBudgetBytes);

  // A 3840x2160 viewport at zoom 1 centred on the picture, expanded by 25 % on each side as ArrowPass::ensure_view().
  const std::array<float, 4> view = {1920.0F, 1080.0F, 5760.0F, 3240.0F};
  const float mx = (view[2] - view[0]) * 0.25F;
  const float my = (view[3] - view[1]) * 0.25F;
  ArrowInstances culled;
  ovt::render::detail::cull_instances(all, {view[0] - mx, view[1] - my, view[2] + mx, view[3] + my}, culled);
  REQUIRE(culled.size() > 0);
  CHECK(culled.size() < all.size());
  CHECK(instance_texture_bytes(culled.size()) <= kTextureBudgetBytes);
}
