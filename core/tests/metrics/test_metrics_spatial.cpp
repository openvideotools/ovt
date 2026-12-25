// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-3.305: spatial alignment and letterbox detection (chapter 9 §9.3.2) on synthetic planes.

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

#include "metrics/align/crop_detect.h"
#include "metrics/align/spatial.h"

namespace {

using namespace ovt::metrics;         // NOLINT(google-build-using-namespace)
using namespace ovt::metrics::align;  // NOLINT(google-build-using-namespace)

constexpr uint32_t kW = 64;
constexpr uint32_t kH = 48;
constexpr ptrdiff_t kStride16 = ptrdiff_t{kW} * 2;  // bytes per 16-bit row

// Deterministic textured content, defined for any integer coordinate so a shifted copy has no edge artefacts.
uint8_t content(int x, int y, uint32_t seed) {
  uint32_t s = (static_cast<uint32_t>(x) * 73856093U) ^ (static_cast<uint32_t>(y) * 19349663U) ^ (seed * 83492791U);
  s = s * 1664525U + 1013904223U;
  s ^= s >> 15;
  s = s * 2246822519U;
  return static_cast<uint8_t>(s >> 24);
}

// shift_x, shift_y: the distorted plane is the reference moved right/down by that many samples.
std::vector<uint8_t> plane(uint32_t seed, int moved_x = 0, int moved_y = 0) {
  std::vector<uint8_t> p(size_t{kW} * kH);
  for (uint32_t y = 0; y < kH; ++y) {
    for (uint32_t x = 0; x < kW; ++x) {
      p[y * kW + x] = content(static_cast<int>(x) - moved_x, static_cast<int>(y) - moved_y, seed);
    }
  }
  return p;
}

LumaPlane view(const std::vector<uint8_t>& p) {
  return {p.data(), kW, kW, kH, 1};
}

}  // namespace

TEST_CASE("spatial: dist moved right by 1 reports shift_x 1, shift_y 0", "[metrics][align][fast]") {
  const auto ref = plane(1);
  const auto dist = plane(1, 1, 0);
  const std::vector<FramePair> pairs{{view(ref), view(dist)}};
  AlignmentReport r;
  std::vector<AlignDiagnostic> diag;
  REQUIRE(align_spatial(SpatialConfig{true, 2}, pairs, r, diag).has_value());
  CHECK(r.shift_x == 1);
  CHECK(r.shift_y == 0);
  REQUIRE(diag.size() == 1);
  CHECK(diag[0].code == "VQ-ALIGN-0002");
  CHECK(diag[0].severity == 1);
  CHECK(diag[0].message == "distorted stream is shifted by (1,0) samples; crop adjusted");
}

TEST_CASE("spatial: VQ-ALIGN-0002 says chroma is approximate when the shift misses the chroma grid",
          "[metrics][align][fast]") {
  const auto ref = plane(1);
  const std::string approx =
      "; chroma is compared at the nearest whole chroma sample, so chroma metric values are approximate (up to half a "
      "chroma sample off)";
  struct Case {
    int dx, dy;
    uint8_t chroma_format;
    bool approximate;
  };
  for (const Case c : {Case{1, 0, 1, true}, Case{0, -1, 1, true}, Case{2, 2, 1, false}, Case{0, 1, 2, false},
                       Case{-1, 0, 2, true}, Case{1, 1, 3, false}, Case{1, 0, 0, false}}) {
    CAPTURE(c.dx, c.dy, c.chroma_format);
    const auto dist = plane(1, c.dx, c.dy);
    const std::vector<FramePair> pairs{{view(ref), view(dist)}};
    AlignmentReport r;
    std::vector<AlignDiagnostic> diag;
    REQUIRE(align_spatial(SpatialConfig{true, 2}, pairs, r, diag, c.chroma_format).has_value());
    REQUIRE(r.shift_x == c.dx);
    REQUIRE(r.shift_y == c.dy);
    REQUIRE(diag.size() == 1);
    const std::string base = "distorted stream is shifted by (" + std::to_string(c.dx) + "," + std::to_string(c.dy) +
                             ") samples; crop adjusted";
    CHECK(diag[0].message == (c.approximate ? base + approx : base));
  }
}

TEST_CASE("spatial: every candidate of the 5x5 grid is found over several pairs", "[metrics][align][fast]") {
  std::vector<std::vector<uint8_t>> refs;
  std::vector<std::vector<uint8_t>> dists;
  for (int dy = -2; dy <= 2; ++dy) {
    for (int dx = -2; dx <= 2; ++dx) {
      refs.clear();
      dists.clear();
      std::vector<FramePair> pairs;
      pairs.reserve(3);
      refs.reserve(3);
      dists.reserve(3);
      for (uint32_t k = 0; k < 3; ++k) {
        refs.push_back(plane(10 + k));
        dists.push_back(plane(10 + k, dx, dy));
      }
      for (size_t k = 0; k < refs.size(); ++k) {
        pairs.push_back({view(refs[k]), view(dists[k])});
      }
      AlignmentReport r;
      std::vector<AlignDiagnostic> diag;
      REQUIRE(align_spatial(SpatialConfig{true, 2}, pairs, r, diag).has_value());
      CHECK(r.shift_x == dx);
      CHECK(r.shift_y == dy);
      CHECK(diag.size() == ((dx != 0 || dy != 0) ? 1U : 0U));
    }
  }
}

TEST_CASE("spatial: identical, flat and disabled inputs report no shift", "[metrics][align][fast]") {
  const auto ref = plane(3);
  const std::vector<uint8_t> flat(size_t{kW} * kH, 90);
  AlignmentReport r;
  std::vector<AlignDiagnostic> diag;
  const std::vector<FramePair> same{{view(ref), view(ref)}};
  REQUIRE(align_spatial(SpatialConfig{true, 2}, same, r, diag).has_value());
  CHECK((r.shift_x == 0 && r.shift_y == 0));
  const std::vector<FramePair> flats{{view(flat), view(flat)}};
  REQUIRE(align_spatial(SpatialConfig{true, 2}, flats, r, diag).has_value());
  CHECK((r.shift_x == 0 && r.shift_y == 0));
  // mode "none": nothing happens, even for a shifted pair.
  const auto dist = plane(3, 1, 1);
  const std::vector<FramePair> moved{{view(ref), view(dist)}};
  REQUIRE(align_spatial(SpatialConfig{false, 2}, moved, r, diag).has_value());
  CHECK((r.shift_x == 0 && r.shift_y == 0));
  CHECK(diag.empty());
  // Size mismatch is an error.
  const std::vector<uint8_t> small(size_t{32} * 24, 0);
  const std::vector<FramePair> bad{{view(ref), {small.data(), 32, 32, 24, 1}}};
  CHECK_FALSE(align_spatial(SpatialConfig{true, 2}, bad, r, diag).has_value());
  // Different sample sizes (8-bit codes against 16-bit codes) are an error too.
  const std::vector<uint16_t> wide(size_t{kW} * kH, 0);
  const std::vector<FramePair> mixed{
      {view(ref), {reinterpret_cast<const uint8_t*>(wide.data()), kStride16, kW, kH, 2}}};
  CHECK_FALSE(align_spatial(SpatialConfig{true, 2}, mixed, r, diag).has_value());
}

TEST_CASE("spatial: 16-bit samples, config, write-back, windows, pair selection", "[metrics][align][fast]") {
  const auto r8 = plane(5);
  const auto d8 = plane(5, 0, -1);
  std::vector<uint16_t> dist;
  dist.reserve(r8.size());
  for (const uint8_t v : d8) {
    dist.push_back(static_cast<uint16_t>(v * 4U));
  }
  std::vector<uint16_t> ref4;
  ref4.reserve(r8.size());
  for (const uint8_t v : r8) {
    ref4.push_back(static_cast<uint16_t>(v * 4U));
  }
  const LumaPlane a{reinterpret_cast<const uint8_t*>(ref4.data()), kStride16, kW, kH, 2};
  const LumaPlane b{reinterpret_cast<const uint8_t*>(dist.data()), kStride16, kW, kH, 2};
  const std::vector<FramePair> pairs{{a, b}};
  AlignmentReport rep;
  std::vector<AlignDiagnostic> diag;
  REQUIRE(align_spatial(SpatialConfig{true, 2}, pairs, rep, diag).has_value());
  CHECK(rep.shift_x == 0);
  CHECK(rep.shift_y == -1);

  nlohmann::json resolved = {{"spatial", {{"mode", "search"}, {"max_shift_px", 3}, {"shift_x", 0}, {"shift_y", 0}}}};
  const auto cfg = spatial_config_from_json(resolved);
  REQUIRE(cfg.has_value());
  CHECK(cfg.value().search);
  CHECK(cfg.value().max_shift_px == 3);
  CHECK_FALSE(spatial_config_from_json(nlohmann::json::object()).has_value());
  write_back_shift(resolved, rep);
  CHECK(resolved["spatial"]["shift_y"] == -1);

  const auto w = shift_windows(100, 50, 1, -2);
  CHECK((w.ref.x == 0 && w.ref.y == 2 && w.ref.w == 99 && w.ref.h == 48));
  CHECK((w.dist.x == 1 && w.dist.y == 0 && w.dist.w == 99 && w.dist.h == 48));

  const std::vector<double> scores{0.1, 0.9, 0.5, 0.9, 0.2};
  const auto best = select_best_pairs(scores, 3);
  CHECK(best == std::vector<uint32_t>{1, 3, 2});
  CHECK(select_best_pairs(scores, 8).size() == 5);
}

TEST_CASE("crop detect: 140-row black bars", "[metrics][align][fast]") {
  constexpr uint32_t w = 96;
  constexpr uint32_t h = 400;
  std::vector<std::vector<uint8_t>> frames;
  frames.reserve(20);
  for (uint32_t k = 0; k < 20; ++k) {
    std::vector<uint8_t> f(size_t{w} * h, 16);
    for (uint32_t y = 140; y < h - 140; ++y) {
      for (uint32_t x = 0; x < w; ++x) {
        f[y * w + x] = static_cast<uint8_t>(40 + content(static_cast<int>(x), static_cast<int>(y), k) / 2);
      }
    }
    frames.push_back(std::move(f));
  }
  std::vector<LumaPlane> planes;
  planes.reserve(frames.size());
  for (const auto& f : frames) {
    planes.push_back({f.data(), w, w, h, 1});
  }
  const auto r = detect_letterbox(planes, 8);
  REQUIRE(r.has_value());
  CHECK((r.value().x == 0 && r.value().y == 140 && r.value().w == 96 && r.value().h == 120));
  // A 141-row bar: 4:2:0 keeps chroma whole, so each border rounds down to an even number; 4:4:4 keeps 141.
  std::vector<std::vector<uint8_t>> odd;
  odd.reserve(3);
  for (uint32_t k = 0; k < 3; ++k) {
    std::vector<uint8_t> f(size_t{w} * h, 16);
    for (uint32_t y = 141; y < h - 141; ++y) {
      for (uint32_t x = 0; x < w; ++x) {
        f[y * w + x] = static_cast<uint8_t>(40 + content(static_cast<int>(x), static_cast<int>(y), k) / 2);
      }
    }
    odd.push_back(std::move(f));
  }
  std::vector<LumaPlane> odd_planes;
  odd_planes.reserve(odd.size());
  for (const auto& f : odd) {
    odd_planes.push_back({f.data(), w, w, h, 1});
  }
  const auto r420 = detect_letterbox(odd_planes, 8, 1);
  REQUIRE(r420.has_value());
  CHECK((r420.value().y == 140 && r420.value().h == 120));
  const auto r444 = detect_letterbox(odd_planes, 8, 3);
  REQUIRE(r444.has_value());
  CHECK((r444.value().y == 141 && r444.value().h == 118));
}

TEST_CASE("crop detect: pillarbox, thresholds, 10-bit, degenerate inputs", "[metrics][align][fast]") {
  constexpr uint32_t w = 80;
  constexpr uint32_t h = 40;
  auto make = [&](uint8_t bar, uint32_t left, uint32_t right) {
    std::vector<uint8_t> f(size_t{w} * h, bar);
    for (uint32_t y = 0; y < h; ++y) {
      for (uint32_t x = left; x < w - right; ++x) {
        f[y * w + x] = static_cast<uint8_t>(100 + content(static_cast<int>(x), static_cast<int>(y), 7) / 4);
      }
    }
    return f;
  };
  const auto pb = make(16, 10, 6);
  std::vector<LumaPlane> one{{pb.data(), w, w, h, 1}};
  auto r = detect_letterbox(one, 8);
  REQUIRE(r.has_value());
  CHECK((r.value().x == 10 && r.value().y == 0 && r.value().w == 64 && r.value().h == 40));
  // Bars at 18 (the mean limit) still count, bars at 19 do not.
  const auto at18 = make(18, 10, 6);
  one = {{at18.data(), w, w, h, 1}};
  CHECK(detect_letterbox(one, 8).value().x == 10);
  const auto at19 = make(19, 10, 6);
  one = {{at19.data(), w, w, h, 1}};
  CHECK(detect_letterbox(one, 8).value().x == 0);
  // 10-bit: the same threshold scaled by 4.
  std::vector<uint16_t> wide(size_t{w} * h, 64);
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 20; x < w; ++x) {
      wide[y * w + x] = static_cast<uint16_t>(400 + content(static_cast<int>(x), static_cast<int>(y), 9));
    }
  }
  const std::vector<LumaPlane> w10{{reinterpret_cast<const uint8_t*>(wide.data()), ptrdiff_t{w} * 2, w, h, 2}};
  r = detect_letterbox(w10, 10);
  REQUIRE(r.has_value());
  CHECK((r.value().x == 20 && r.value().w == 60));
  // All black: no crop proposed. No frames: empty rectangle. Bad depth: error.
  const std::vector<uint8_t> black(size_t{w} * h, 16);
  const std::vector<LumaPlane> blk{{black.data(), w, w, h, 1}};
  r = detect_letterbox(blk, 8);
  REQUIRE(r.has_value());
  CHECK((r.value().w == 80 && r.value().h == 40));
  CHECK(detect_letterbox({}, 8).has_value());
  CHECK_FALSE(detect_letterbox(blk, 7).has_value());
}
