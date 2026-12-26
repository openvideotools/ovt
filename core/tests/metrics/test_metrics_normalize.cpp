// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the normalisation pipeline without zimg (chapter 9 §9.2.4 steps 1, 4, 8; WI-3.301 acceptance tests
// 1-3): crop by pointer offsets, bit-depth promotion (scalar and Highway), frame pairing and the frame-rate policies.

#include <hwy/targets.h>

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "metrics/host/metric_job.h"
#include "metrics/host/plugin_registry.h"
#include "metrics/kernels/psnr_metric.h"
#include "metrics/normalize/domain.h"
#include "metrics/normalize/normalization_config.h"
#include "metrics/normalize/pipeline.h"
#include "ovt/cxx/jobs.hpp"
#include "ovt_metrics_generated.h"
#include "test_support/corpus.h"

namespace {

using namespace ovt::metrics;
using Json = nlohmann::json;

Json read_gz(const std::filesystem::path& path) {
  REQUIRE(std::filesystem::exists(path));
  const std::string cmd = "gzip -dc '" + path.string() + "'";
  std::unique_ptr<FILE, int (*)(FILE*)> pipe(popen(cmd.c_str(), "r"), pclose);  // NOLINT(cert-env33-c): fixed command
  REQUIRE(pipe != nullptr);
  std::string text;
  std::array<char, 65536> chunk{};
  size_t n = 0;
  while ((n = std::fread(chunk.data(), 1, chunk.size(), pipe.get())) > 0) {
    text.append(chunk.data(), n);
  }
  return Json::parse(text);
}

// An owned planar picture: chroma_format 1 (4:2:0) unless stated, samples pseudo-random below the peak.
struct Pic {
  std::array<std::vector<uint8_t>, 3> buf;
  PictureView view;
};

Pic make_pic(uint32_t w, uint32_t h, uint8_t depth, uint8_t chroma_format = 1, uint32_t seed = 1,
             uint32_t stride_pad = 0) {
  Pic p;
  const uint32_t bytes = depth > 8 ? 2 : 1;
  const uint32_t sw = (chroma_format == 1 || chroma_format == 2) ? 2 : 1;
  const uint32_t sh = chroma_format == 1 ? 2 : 1;
  std::mt19937 rng(seed);
  const uint32_t peak = (1U << depth) - 1;
  p.view.width = w;
  p.view.height = h;
  p.view.chroma_format = chroma_format;
  p.view.bit_depth = depth;
  p.view.sample_bytes = static_cast<uint8_t>(bytes);
  p.view.color.struct_size = sizeof(ovt_ColorDescription);
  p.view.color.matrix = 1;
  p.view.color.primaries = 1;
  p.view.color.transfer = 1;
  for (uint8_t i = 0; i < p.view.planes(); ++i) {
    const uint32_t pw = i == 0 ? w : (w + sw - 1) / sw;
    const uint32_t ph = i == 0 ? h : (h + sh - 1) / sh;
    const uint32_t stride = (pw * bytes) + stride_pad;
    p.buf.at(i).assign(static_cast<size_t>(stride) * ph, 0);
    for (uint32_t y = 0; y < ph; ++y) {
      for (uint32_t x = 0; x < pw; ++x) {
        const auto v = static_cast<uint32_t>(rng() % (uint64_t{peak} + 1));
        uint8_t* s = p.buf.at(i).data() + (static_cast<size_t>(y) * stride) + (static_cast<size_t>(x) * bytes);
        if (bytes == 1) {
          *s = static_cast<uint8_t>(v);
        } else {
          const auto w16 = static_cast<uint16_t>(v);
          std::memcpy(s, &w16, 2);
        }
      }
    }
    p.view.data.at(i) = p.buf.at(i).data();
    p.view.stride.at(i) = static_cast<ptrdiff_t>(stride);
    p.view.plane_w.at(i) = pw;
    p.view.plane_h.at(i) = ph;
  }
  return p;
}

uint32_t sample(const uint8_t* base, ptrdiff_t stride, uint32_t x, uint32_t y, uint32_t bytes) {
  const uint8_t* s = base + (static_cast<ptrdiff_t>(y) * stride) + (static_cast<ptrdiff_t>(x) * bytes);
  if (bytes == 1) {
    return *s;
  }
  uint16_t v = 0;
  std::memcpy(&v, s, 2);
  return v;
}

uint32_t sample(const PictureView& v, uint8_t plane, uint32_t x, uint32_t y) {
  return sample(v.data.at(plane), v.stride.at(plane), x, y, v.sample_bytes);
}

uint32_t sample(const ovt_MetricPlanes& m, uint8_t plane, uint32_t x, uint32_t y) {
  return sample(m.data[plane], m.stride_bytes[plane], x, y, m.sample_bytes);
}

StreamTiming timing(size_t n, int64_t tick_num, int64_t ticks_per_s, int64_t first = 0) {
  StreamTiming t;
  for (size_t i = 0; i < n; ++i) {
    t.pts_seconds.push_back(static_cast<double>(first + (static_cast<int64_t>(i) * tick_num)) /
                            static_cast<double>(ticks_per_s));
  }
  return t;
}

}  // namespace

TEST_CASE("normalize: 8-bit promoted to 10-bit equals the 10-bit samples (WI-3.301 AT1)",
          "[metrics][normalize][fast]") {
  Pic p8 = make_pic(35, 21, 8, 1, 7);
  // The same content as 10-bit: every 8-bit sample times four.
  Pic p10 = make_pic(35, 21, 10, 1, 9);
  for (uint8_t pl = 0; pl < 3; ++pl) {
    for (uint32_t y = 0; y < p10.view.plane_h.at(pl); ++y) {
      for (uint32_t x = 0; x < p10.view.plane_w.at(pl); ++x) {
        const auto v = static_cast<uint16_t>(sample(p8.view, pl, x, y) * 4);
        std::memcpy(p10.buf.at(pl).data() + (static_cast<size_t>(y) * static_cast<size_t>(p10.view.stride.at(pl))) +
                        (static_cast<size_t>(x) * 2),
                    &v, 2);
      }
    }
  }
  NormalizeConfig cfg;
  auto pipe = NormalizationPipeline::create(cfg, p8.view, p10.view);
  REQUIRE(pipe.has_value());
  REQUIRE(pipe.value().depths().ref == 10);
  REQUIRE(pipe.value().depths().dist == 10);
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(p8.view, p10.view, r, d).has_value());
  REQUIRE(r.planes().bit_depth == 10);
  REQUIRE(r.planes().sample_bytes == 2);
  REQUIRE(r.planes().domain == OVT_METRIC_DOMAIN_CODE_VALUE);
  for (uint8_t pl = 0; pl < 3; ++pl) {
    REQUIRE(r.planes().width[pl] == d.planes().width[pl]);
    for (uint32_t y = 0; y < r.planes().height[pl]; ++y) {
      for (uint32_t x = 0; x < r.planes().width[pl]; ++x) {
        REQUIRE(sample(r.planes(), pl, x, y) == sample(d.planes(), pl, x, y));
      }
    }
  }
  // The 10-bit stream needed no conversion: it is delivered in place.
  REQUIRE(d.planes().data[0] == p10.view.data[0]);
}

TEST_CASE("normalize: scalar and Highway bit-depth kernels are bit-identical", "[metrics][normalize][fast]") {
  struct Restore {
    ~Restore() { hwy::SetSupportedTargetsForTest(0); }
  } restore;
  // Every target this CPU supports and the build generated (a baseline of 0 is the CPU's own best).
  std::vector<int64_t> targets{0};
  for (const int64_t t : hwy::SupportedAndGeneratedTargets()) {
    targets.push_back(t);
  }
  for (const int64_t target : targets) {
    hwy::SetSupportedTargetsForTest(target);
    CAPTURE(target);
    const std::array<std::pair<uint8_t, uint8_t>, 9> depths{
        {{8, 10}, {8, 16}, {10, 12}, {12, 16}, {10, 8}, {16, 8}, {16, 12}, {12, 12}, {8, 8}}};
    for (const auto& [src_d, dst_d] : depths) {
      for (const uint32_t w : {1U, 3U, 17U, 64U, 129U}) {
        CAPTURE(int{src_d}, int{dst_d}, w);
        const uint32_t h = 3;
        const uint32_t sb = src_d > 8 ? 2 : 1;
        const uint32_t db = dst_d > 8 ? 2 : 1;
        std::vector<uint8_t> src(static_cast<size_t>(w) * sb * h + 5);
        std::mt19937 rng(w + src_d);
        for (uint8_t& byte : src) {
          byte = static_cast<uint8_t>(rng());  // includes values above the source peak: both clamp alike
        }
        // 16-bit samples at an odd byte offset exercise the unaligned loads.
        std::vector<uint8_t> a(static_cast<size_t>(w) * db * h, 0xAA);
        std::vector<uint8_t> b(a.size(), 0x55);
        PlaneConvert c;
        c.src = src.data() + 1;
        c.src_stride = static_cast<ptrdiff_t>(size_t{w} * sb);
        c.src_bytes = sb;
        c.src_depth = src_d;
        c.dst_stride = static_cast<ptrdiff_t>(size_t{w} * db);
        c.dst_bytes = db;
        c.dst_depth = dst_d;
        c.width = w;
        c.height = h;
        c.dst = a.data();
        convert_bit_depth(c, false);
        c.dst = b.data();
        convert_bit_depth(c, true);
        REQUIRE(a == b);
      }
    }
  }
}

TEST_CASE("normalize: bit-depth rules", "[metrics][normalize][fast]") {
  auto t = resolve_bit_depth(BitDepthRule::PromoteLower, 10, 8, 12);
  REQUIRE(t.has_value());
  REQUIRE(t.value().ref == 12);
  REQUIRE(t.value().dist == 12);
  t = resolve_bit_depth(BitDepthRule::Fixed, 10, 8, 12);
  REQUIRE(t.has_value());
  REQUIRE(t.value().ref == 10);
  REQUIRE(t.value().dist == 10);
  REQUIRE(resolve_bit_depth(BitDepthRule::Fixed, 9, 8, 8).status() == OVT_E_INVALID_ARG);
  REQUIRE(resolve_bit_depth(BitDepthRule::PromoteLower, 10, 7, 8).status() == OVT_E_INVALID_ARG);

  // Fixed down-conversion rounds: 10-bit 1023 -> 8-bit 255 (clamped), 2 -> 1 (0.5 rounds up), 1 -> 0.
  Pic p = make_pic(4, 2, 10, 0, 3);
  const std::array<uint16_t, 4> in{1023, 2, 1, 6};
  std::memcpy(p.buf[0].data(), in.data(), 8);
  std::vector<uint8_t> out(8, 0);
  PlaneConvert c;
  c.src = p.buf[0].data();
  c.src_stride = p.view.stride[0];
  c.src_bytes = 2;
  c.src_depth = 10;
  c.dst = out.data();
  c.dst_stride = 4;
  c.dst_bytes = 1;
  c.dst_depth = 8;
  c.width = 4;
  c.height = 1;
  for (const bool simd : {false, true}) {
    convert_bit_depth(c, simd);
    REQUIRE(out[0] == 255);
    REQUIRE(out[1] == 1);
    REQUIRE(out[2] == 0);
    REQUIRE(out[3] == 2);
  }
}

TEST_CASE("normalize: crop by pointer offsets", "[metrics][normalize][fast]") {
  Pic p = make_pic(64, 48, 8, 1, 4, 16);
  p.view.crop_left = 4;
  p.view.crop_top = 2;
  p.view.crop_right = 8;
  p.view.crop_bottom = 6;
  SECTION("container crop") {
    auto v = crop_picture(p.view, true, std::nullopt);
    REQUIRE(v.has_value());
    REQUIRE(v.value().width == 52);
    REQUIRE(v.value().height == 40);
    REQUIRE(v.value().plane_w[1] == 26);
    REQUIRE(v.value().plane_h[1] == 20);
    REQUIRE(v.value().data[0] == p.view.data[0] + (2 * p.view.stride[0]) + 4);
    REQUIRE(sample(v.value(), 0, 0, 0) == sample(p.view, 0, 4, 2));
    REQUIRE(sample(v.value(), 1, 3, 5) == sample(p.view, 1, 2 + 3, 1 + 5));
    // honour_container_crop = false ignores the window.
    auto raw = crop_picture(p.view, false, std::nullopt);
    REQUIRE(raw.value().width == 64);
  }
  SECTION("user rectangle is relative to the container crop") {
    auto v = crop_picture(p.view, true, Rect{2, 4, 20, 10});
    REQUIRE(v.has_value());
    REQUIRE(v.value().width == 20);
    REQUIRE(v.value().height == 10);
    REQUIRE(sample(v.value(), 0, 0, 0) == sample(p.view, 0, 4 + 2, 2 + 4));
    REQUIRE(sample(v.value(), 2, 1, 1) == sample(p.view, 2, ((4 + 2) / 2) + 1, ((2 + 4) / 2) + 1));
  }
  SECTION("odd luma origin: exact luma, chroma from floor(origin / 2), ceil(size / 2) samples") {
    auto v = crop_picture(p.view, false, Rect{5, 3, 10, 7});
    REQUIRE(v.has_value());
    REQUIRE(v.value().width == 10);
    REQUIRE(v.value().height == 7);
    // SPEC-ASSUMPTION(#1375): chroma columns from floor(5/2)=2, ceil(10/2)=5 samples (was 6, to ceil(15/2)=8); rows
    // from floor(3/2)=1, ceil(7/2)=4 samples (unchanged).
    REQUIRE(v.value().plane_w[1] == 5);
    REQUIRE(v.value().plane_h[1] == 4);
    REQUIRE(v.value().plane_w[2] == 5);
    REQUIRE(v.value().plane_h[2] == 4);
    REQUIRE(sample(v.value(), 1, 0, 0) == sample(p.view, 1, 2, 1));
  }
  SECTION("rectangles that leave the picture are refused") {
    REQUIRE(crop_picture(p.view, true, Rect{0, 0, 53, 10}).status() == OVT_E_INVALID_ARG);
    REQUIRE(crop_picture(p.view, true, Rect{0, 0, 10, 0}).status() == OVT_E_INVALID_ARG);
    REQUIRE(crop_picture(p.view, true, Rect{-1, 0, 10, 10}).status() == OVT_E_INVALID_ARG);
  }
  SECTION("4:4:4 and 4:2:2") {
    Pic q = make_pic(16, 16, 10, 2, 5);
    auto v = crop_picture(q.view, false, Rect{3, 1, 9, 5});
    REQUIRE(v.has_value());
    REQUIRE(v.value().plane_w[1] == 5);  // from floor(3/2)=1, ceil(9/2)=5 samples
    REQUIRE(v.value().plane_h[1] == 5);  // 4:2:2 keeps full height
    REQUIRE(sample(v.value(), 1, 0, 0) == sample(q.view, 1, 1, 1));
  }
  SECTION("equal luma windows give equal chroma planes whatever the origin parity (#1375)") {
    for (const uint8_t cf : {uint8_t{1}, uint8_t{2}, uint8_t{3}}) {
      Pic q = make_pic(65, 33, 8, cf, 6);
      for (int w : {1, 2, 61, 62, 63}) {
        for (int h : {1, 2, 29, 30}) {
          const auto a = crop_picture(q.view, false, Rect{0, 0, w, h});
          const auto b = crop_picture(q.view, false, Rect{1, 1, w, h});
          const auto c = crop_picture(q.view, false, Rect{65 - w, 33 - h, w, h});  // touches the right and bottom edge
          REQUIRE((a.has_value() && b.has_value() && c.has_value()));
          const uint32_t sw = cf == 3 ? 1 : 2;
          const uint32_t sh = cf == 1 ? 2 : 1;
          for (uint8_t pl = 1; pl < 3; ++pl) {
            CHECK(a.value().plane_w.at(pl) == (static_cast<uint32_t>(w) + sw - 1) / sw);
            CHECK(a.value().plane_h.at(pl) == (static_cast<uint32_t>(h) + sh - 1) / sh);
            CHECK(b.value().plane_w.at(pl) == a.value().plane_w.at(pl));
            CHECK(b.value().plane_h.at(pl) == a.value().plane_h.at(pl));
            CHECK(c.value().plane_w.at(pl) == a.value().plane_w.at(pl));
            CHECK(c.value().plane_h.at(pl) == a.value().plane_h.at(pl));
          }
        }
      }
    }
  }
}

namespace {

// Reference against distorted on normalize_pair output: every plane has the same size on both sides.
void require_equal_planes(const NormalizedFrame& r, const NormalizedFrame& d) {
  REQUIRE(r.planes().planes == d.planes().planes);
  for (uint8_t pl = 0; pl < r.planes().planes; ++pl) {
    CHECK(r.planes().width[pl] == d.planes().width[pl]);
    CHECK(r.planes().height[pl] == d.planes().height[pl]);
  }
}

}  // namespace

TEST_CASE("normalize: user crops whose origins differ in parity give equal chroma planes (#1375)",
          "[metrics][normalize][fast]") {
  // Same format on both sides, so no zimg graph runs and normalize_one hands the cropped planes straight through.
  // With #1125's chroma end the reference got 31 chroma samples ([0,31)) and the distorted 32 ([0,32)).
  const Pic a = make_pic(64, 48, 8, 1, 1);
  const Pic b = make_pic(64, 48, 8, 1, 2);
  NormalizeConfig cfg;
  cfg.ref_crop = Rect{0, 0, 62, 47};
  cfg.dist_crop = Rect{1, 1, 62, 47};
  auto pipe = NormalizationPipeline::create(cfg, a.view, b.view);
  REQUIRE(pipe.has_value());
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(a.view, b.view, r, d).has_value());
  require_equal_planes(r, d);
  CHECK(r.planes().width[1] == 31);
  CHECK(r.planes().height[1] == 24);
  // The distorted chroma starts at floor(1 / 2) = 0 in both directions and is passed through in place.
  CHECK(d.planes().data[1] == b.view.data[1]);
  CHECK(d.planes().data[2] == b.view.data[2]);
}

TEST_CASE("normalize: chroma formats that differ are refused unless chroma_upsample is always",
          "[metrics][normalize][fast]") {
  const Pic a = make_pic(32, 32, 8, 1, 1);
  const Pic b = make_pic(32, 32, 8, 2, 2);
  NormalizeConfig cfg;
  auto r = NormalizationPipeline::create(cfg, a.view, b.view);
  REQUIRE(r.status() == OVT_E_UNSUPPORTED);
  REQUIRE(r.message().find("VQ-NORM-0003") != std::string::npos);
  cfg.chroma_upsample = "always";  // zimg up-samples both to 4:4:4 (test_metrics_zimg.cpp)
  REQUIRE(NormalizationPipeline::create(cfg, a.view, b.view).has_value());
}

TEST_CASE("normalize: config from the resolved NormalizationConfig and the applied description",
          "[metrics][normalize][fast]") {
  auto def = resolve_normalization_config("{}");
  REQUIRE(def.has_value());
  auto cfg = normalize_config_from_json(def.value());
  REQUIRE(cfg.has_value());
  REQUIRE(cfg.value().honour_container_crop);
  REQUIRE(!cfg.value().ref_crop.has_value());
  REQUIRE(cfg.value().bit_depth_rule == BitDepthRule::PromoteLower);
  REQUIRE(cfg.value().pairing.policy == FrameRatePolicy::MatchTimestamps);
  REQUIRE(cfg.value().pairing.offset_frames == 0);

  auto set = resolve_normalization_config(
      R"({"crop":{"ref":{"x":2,"y":0,"w":16,"h":16}},"bit_depth":{"rule":"fixed","fixed_depth":12},)"
      R"("frame_rate":{"policy":"refuse"},"temporal":{"mode":"fixed","offset_frames":3}})");
  REQUIRE(set.has_value());
  cfg = normalize_config_from_json(set.value());
  REQUIRE(cfg.has_value());
  REQUIRE(cfg.value().ref_crop.has_value());
  REQUIRE(cfg.value().ref_crop->x == 2);
  REQUIRE(cfg.value().bit_depth_rule == BitDepthRule::Fixed);
  REQUIRE(cfg.value().fixed_depth == 12);
  REQUIRE(cfg.value().pairing.policy == FrameRatePolicy::Refuse);
  REQUIRE(cfg.value().pairing.offset_frames == 3);

  const Pic a = make_pic(32, 32, 8, 1, 1);
  const Pic b = make_pic(16, 16, 10, 1, 2);
  auto pipe = NormalizationPipeline::create(cfg.value(), a.view, b.view);
  REQUIRE(pipe.has_value());
  const nlohmann::json applied = pipe.value().applied();
  REQUIRE(applied["ref"]["crop"] == nlohmann::json({{"h", 16}, {"w", 16}, {"x", 2}, {"y", 0}}));
  REQUIRE(applied["ref"]["bit_depth_source"] == 8);
  REQUIRE(applied["ref"]["bit_depth"] == 12);
  REQUIRE(applied["dist"]["bit_depth_source"] == 10);
  REQUIRE(applied["dist"]["width"] == 16);
  REQUIRE(applied["dist"]["range"] == "limited");
  REQUIRE(!applied["ref"].contains("fps"));
  PairingPlan plan;
  plan.ref_fps = 30.0;
  plan.dist_fps = 25.0;
  pipe.value().record_frame_rates(plan);
  REQUIRE(pipe.value().applied()["dist"]["fps"] == 25.0);
}

TEST_CASE("pairing: by display index with offset_frames", "[metrics][normalize][fast]") {
  const StreamTiming ref = timing(10, 1000, 30000);
  const StreamTiming dist = timing(6, 1000, 30000);
  PairingConfig cfg;
  cfg.offset_frames = 3;  // dist i <-> ref i + 3
  auto plan = plan_frame_pairs(ref, dist, cfg);
  REQUIRE(plan.has_value());
  const auto& p = plan.value();
  REQUIRE(!p.rates_differ);
  REQUIRE(p.pairs.size() == 6);
  REQUIRE(p.pairs.front() == std::make_pair(3U, 0U));
  REQUIRE(p.pairs.back() == std::make_pair(8U, 5U));
  REQUIRE(p.skipped_ref_frames == 4);  // ref 0,1,2 lead, ref 9 trails
  REQUIRE(p.skipped_dist_frames == 0);
  REQUIRE(p.frame_count_mismatch);

  cfg.offset_frames = -2;  // the first two dist frames have no reference
  plan = plan_frame_pairs(ref, dist, cfg);
  REQUIRE(plan.value().pairs.size() == 4);
  REQUIRE(plan.value().pairs.front() == std::make_pair(0U, 2U));
  REQUIRE(plan.value().skipped_dist_frames == 2);
  REQUIRE(plan.value().skipped_ref_frames == 6);

  AlignmentReport rep;
  fill_alignment_counts(plan.value(), rep);
  REQUIRE(rep.ref_frames == 10);
  REQUIRE(rep.dist_frames == 6);
  REQUIRE(rep.paired_frames == 4);
  REQUIRE(rep.skipped_ref_frames == 6);
  REQUIRE(rep.skipped_dist_frames == 2);
}

TEST_CASE("pairing: frame rate is the median pts delta, not the nominal rate", "[metrics][normalize][fast]") {
  StreamTiming t = timing(100, 1000, 30000);
  t.pts_seconds[50] += 0.004;  // one jittered frame moves two deltas, the median ignores it
  REQUIRE(median_frame_rate(t) > 29.99);
  REQUIRE(median_frame_rate(t) < 30.01);
  REQUIRE(median_frame_rate(timing(1, 1000, 30000)) == 0.0);
}

TEST_CASE("pairing: 29.97 against 30 fps skips one reference frame in 1000 (WI-3.301 AT2)",
          "[metrics][normalize][fast]") {
  const StreamTiming ref = timing(1000, 1000, 30000);  // 30 fps
  const StreamTiming dist = timing(999, 1001, 30000);  // 30000/1001 fps, the same 33.33 s
  PairingConfig cfg;
  cfg.policy = FrameRatePolicy::MatchTimestamps;
  auto plan = plan_frame_pairs(ref, dist, cfg);
  REQUIRE(plan.has_value());
  const auto& p = plan.value();
  REQUIRE(p.rates_differ);
  REQUIRE(p.skipped_ref_frames == 1);
  REQUIRE(p.skipped_dist_frames == 0);
  REQUIRE(p.pairs.size() == 999);
  // Pairs are strictly increasing on both sides: no dist frame is used twice, nothing is interpolated.
  for (size_t i = 1; i < p.pairs.size(); ++i) {
    REQUIRE(p.pairs[i].first > p.pairs[i - 1].first);
    REQUIRE(p.pairs[i].second > p.pairs[i - 1].second);
  }
  AlignmentReport rep;
  fill_alignment_counts(p, rep);
  REQUIRE(rep.skipped_ref_frames == 1);
  REQUIRE(rep.paired_frames == 999);
}

TEST_CASE("pairing: policy refuse reports VQ-FPS-0001 (WI-3.301 AT3)", "[metrics][normalize][fast]") {
  const StreamTiming ref = timing(1000, 1000, 30000);
  const StreamTiming dist = timing(999, 1001, 30000);
  PairingConfig cfg;
  cfg.policy = FrameRatePolicy::Refuse;
  const auto plan = plan_frame_pairs(ref, dist, cfg);
  REQUIRE(plan.status() == OVT_E_UNSUPPORTED);
  REQUIRE(plan.message().find("VQ-FPS-0001") == 0);
  // The same policy with equal rates pairs by index.
  REQUIRE(plan_frame_pairs(ref, timing(1000, 1000, 30000), cfg).has_value());
}

TEST_CASE("pairing: resample_to_reference repeats and drops distorted frames", "[metrics][normalize][fast]") {
  const StreamTiming ref = timing(60, 1000, 30000);   // 30 fps
  const StreamTiming dist = timing(30, 2000, 30000);  // 15 fps
  PairingConfig cfg;
  cfg.policy = FrameRatePolicy::ResampleToReference;
  const auto plan = plan_frame_pairs(ref, dist, cfg);
  REQUIRE(plan.has_value());
  const auto& p = plan.value();
  REQUIRE(p.rates_differ);
  REQUIRE(p.pairs.size() == 60);
  REQUIRE(p.skipped_ref_frames == 0);
  REQUIRE(p.skipped_dist_frames == 0);
  REQUIRE(p.duplicated_dist_frames == 30);  // every dist frame serves two reference frames
  REQUIRE(p.pairs[0].second == 0);
  REQUIRE(p.pairs[59].second == 29);
}

TEST_CASE("pairing: match_timestamps applies the offset as a time shift", "[metrics][normalize][fast]") {
  // 24 fps reference, 25 fps distorted missing the first 12 reference frames (offset +12).
  const StreamTiming ref = timing(240, 1250, 30000);   // 24 fps
  const StreamTiming dist = timing(150, 1200, 30000);  // 25 fps
  PairingConfig cfg;
  cfg.offset_frames = 12;
  const auto plan = plan_frame_pairs(ref, dist, cfg);
  REQUIRE(plan.has_value());
  REQUIRE(plan.value().rates_differ);
  // Dist frame 0 sits at reference frame 12: the first pair is (12, 0).
  REQUIRE(plan.value().pairs.front() == std::make_pair(12U, 0U));
  for (const auto& pr : plan.value().pairs) {
    REQUIRE(pr.first >= 12);
  }
}

TEST_CASE("normalize: the spatial shift is applied through the crop step (4:2:0)", "[metrics][normalize][fast]") {
  const Pic a = make_pic(64, 48, 8, 1, 1);
  const Pic b = make_pic(64, 48, 8, 1, 2);
  auto run = [&](int sx, int sy) {
    NormalizeConfig cfg;
    cfg.shift_x = sx;
    cfg.shift_y = sy;
    auto pipe = NormalizationPipeline::create(cfg, a.view, b.view);
    REQUIRE(pipe.has_value());
    return pipe.value().applied();
  };
  // normalize_pair output of the same-format pair (passthrough, no zimg graph): reference and distorted planes must
  // have the same sizes, and the distorted chroma must start at floor(shift / 2) (Reviewer D on #1342).
  auto pair = [&](int sx, int sy) {
    NormalizeConfig cfg;
    cfg.shift_x = sx;
    cfg.shift_y = sy;
    auto pipe = NormalizationPipeline::create(cfg, a.view, b.view);
    REQUIRE(pipe.has_value());
    std::pair<NormalizedFrame, NormalizedFrame> out;
    REQUIRE(pipe.value().normalize_pair(a.view, b.view, out.first, out.second).has_value());
    require_equal_planes(out.first, out.second);
    const ovt_MetricPlanes& dm = out.second.planes();
    const auto cx = static_cast<ptrdiff_t>(std::max(0, sx) / 2);
    const auto cy = static_cast<ptrdiff_t>(std::max(0, sy) / 2);
    for (uint8_t pl = 1; pl < 3; ++pl) {
      CHECK(dm.data[pl] == b.view.data.at(pl) + (cy * b.view.stride.at(pl)) + cx);
    }
    const ovt_MetricPlanes& rm = out.first.planes();
    const auto rx = static_cast<ptrdiff_t>(std::max(0, -sx) / 2);
    const auto ry = static_cast<ptrdiff_t>(std::max(0, -sy) / 2);
    for (uint8_t pl = 1; pl < 3; ++pl) {
      CHECK(rm.data[pl] == a.view.data.at(pl) + (ry * a.view.stride.at(pl)) + rx);
    }
    return out;
  };
  SECTION("normalize_pair: equal planes for odd, even and negative shifts in both directions") {
    for (const auto& [sx, sy] : std::vector<std::pair<int, int>>{
             {1, 0}, {0, 1}, {1, 1}, {2, 2}, {3, 0}, {0, 3}, {3, 3}, {-1, 0}, {0, -1}, {-3, -1}, {-2, 1}}) {
      CAPTURE(sx, sy);
      const auto out = pair(sx, sy);
      const uint32_t lw = 64U - static_cast<uint32_t>(std::abs(sx));
      CHECK(out.first.planes().width[0] == lw / 2 * 2);
      CHECK(out.first.planes().width[1] == lw / 2);
    }
  }
  SECTION("shift 1 is not divisible by the chroma subsampling: luma moves, chroma keeps its origin") {
    const nlohmann::json j = run(1, 0);
    CHECK(pair(1, 0).first.planes().width[1] == 31);
    CHECK(j["ref"]["crop"] == nlohmann::json({{"h", 48}, {"w", 62}, {"x", 0}, {"y", 0}}));
    CHECK(j["dist"]["crop"] == nlohmann::json({{"h", 48}, {"w", 62}, {"x", 1}, {"y", 0}}));
    CHECK(j["dist"]["width"] == 62);
    CHECK(j["spatial"] == nlohmann::json({{"chroma_siting_mismatch", true}, {"shift_x", 1}, {"shift_y", 0}}));
    // The distorted chroma window keeps the reference's origin (floor(1 / 2) = 0).
    const auto rc = crop_picture(a.view, true, Rect{0, 0, 62, 48});
    const auto dc = crop_picture(b.view, true, Rect{1, 0, 62, 48});
    REQUIRE((rc.has_value() && dc.has_value()));
    CHECK(dc.value().data[1] == b.view.data[1]);
  }
  SECTION("shift 2 is divisible: chroma follows by one sample") {
    const nlohmann::json j = run(2, 2);
    CHECK(j["ref"]["crop"] == nlohmann::json({{"h", 46}, {"w", 62}, {"x", 0}, {"y", 0}}));
    CHECK(j["dist"]["crop"] == nlohmann::json({{"h", 46}, {"w", 62}, {"x", 2}, {"y", 2}}));
    CHECK(j["spatial"]["chroma_siting_mismatch"] == false);
    const auto dc = crop_picture(b.view, true, Rect{2, 2, 62, 46});
    REQUIRE(dc.has_value());
    CHECK(dc.value().data[1] == b.view.data[1] + b.view.stride[1] + 1);
    CHECK(dc.value().plane_w[1] == 31);
  }
  SECTION("shift 3 is odd: chroma follows by one sample, and the mismatch is flagged") {
    const nlohmann::json j = run(3, 0);
    CHECK(pair(3, 0).first.planes().width[1] == 30);
    CHECK(j["dist"]["crop"] == nlohmann::json({{"h", 48}, {"w", 60}, {"x", 3}, {"y", 0}}));
    CHECK(j["spatial"]["chroma_siting_mismatch"] == true);
    const auto dc = crop_picture(b.view, true, Rect{3, 0, 60, 48});
    const auto rc = crop_picture(a.view, true, Rect{0, 0, 60, 48});
    REQUIRE((rc.has_value() && dc.has_value()));
    CHECK(dc.value().data[1] == b.view.data[1] + 1);
  }
  SECTION("negative shifts move the reference window, and compose with a user crop") {
    NormalizeConfig cfg;
    cfg.shift_x = -2;
    cfg.ref_crop = Rect{4, 4, 40, 30};
    cfg.dist_crop = Rect{4, 4, 40, 30};
    auto pipe = NormalizationPipeline::create(cfg, a.view, b.view);
    REQUIRE(pipe.has_value());
    const nlohmann::json j = pipe.value().applied();
    CHECK(j["ref"]["crop"] == nlohmann::json({{"h", 30}, {"w", 38}, {"x", 6}, {"y", 4}}));
    CHECK(j["dist"]["crop"] == nlohmann::json({{"h", 30}, {"w", 38}, {"x", 4}, {"y", 4}}));
  }
  SECTION("a shift composed with user crops at odd origins still gives equal planes") {
    NormalizeConfig cfg;
    cfg.shift_x = 1;
    cfg.shift_y = -3;
    cfg.ref_crop = Rect{3, 5, 41, 31};
    cfg.dist_crop = Rect{3, 5, 41, 31};
    auto pipe = NormalizationPipeline::create(cfg, a.view, b.view);
    REQUIRE(pipe.has_value());
    const nlohmann::json j = pipe.value().applied();
    CHECK(j["ref"]["crop"] == nlohmann::json({{"h", 28}, {"w", 40}, {"x", 3}, {"y", 8}}));
    CHECK(j["dist"]["crop"] == nlohmann::json({{"h", 28}, {"w", 40}, {"x", 4}, {"y", 5}}));
    NormalizedFrame r;
    NormalizedFrame d;
    REQUIRE(pipe.value().normalize_pair(a.view, b.view, r, d).has_value());
    require_equal_planes(r, d);
    CHECK(r.planes().width[1] == 20);
    CHECK(r.planes().height[1] == 14);
    CHECK(r.planes().data[1] == a.view.data[1] + (4 * a.view.stride[1]) + 1);  // floor(3/2), floor(8/2)
    CHECK(d.planes().data[1] == b.view.data[1] + (2 * b.view.stride[1]) + 2);  // floor(4/2), floor(5/2)
  }
  SECTION("no shift leaves the applied description alone; a shift larger than the picture is an error") {
    CHECK_FALSE(run(0, 0).contains("spatial"));
    NormalizeConfig cfg;
    cfg.shift_x = 64;
    CHECK_FALSE(NormalizationPipeline::create(cfg, a.view, b.view).has_value());
  }
  SECTION("the resolved config carries the shift") {
    auto set = resolve_normalization_config(R"({"spatial":{"mode":"search","shift_x":1,"shift_y":-1}})");
    REQUIRE(set.has_value());
    const auto cfg = normalize_config_from_json(set.value());
    REQUIRE(cfg.has_value());
    CHECK(cfg.value().shift_x == 1);
    CHECK(cfg.value().shift_y == -1);
  }
}

// WI-3.592 acceptance test 1 (SPEC-ASSUMPTION(#1536), Reviewer D comment 8057794883). The 1e-5 limit is against
// exact double-precision PQ math: zimg's own PQ EOTF is only good to about 4e-5 relative, so zscale is a cross-check
// at 1e-4 (§9.2.5) and not the limit. The fixture is tests/oracles/zscale_ref.py pq-linear: a 64x36 10-bit limited
// BT.2020 PQ picture (4:4:4, so no chroma resampler is involved) and FFmpeg's `zscale=t=linear:npl=100,
// format=gbrpf32le` output for it (FFmpeg's 1.0 is 100 cd/m^2).

namespace {

// ST 2084 EOTF in double precision, as written in the standard; E' in [0, 1] -> cd/m^2.
double exact_pq_eotf(double e) {
  constexpr double kM1 = 2610.0 / 16384.0;
  constexpr double kM2 = 2523.0 / 4096.0 * 128.0;
  constexpr double kC1 = 3424.0 / 4096.0;
  constexpr double kC2 = 2413.0 / 4096.0 * 32.0;
  constexpr double kC3 = 2392.0 / 4096.0 * 32.0;
  const double p = std::pow(std::clamp(e, 0.0, 1.0), 1.0 / kM2);
  return 10000.0 * std::pow(std::max(p - kC1, 0.0) / (kC2 - (kC3 * p)), 1.0 / kM1);
}

}  // namespace

TEST_CASE(
    "WI-3.592 AT1: a 10-bit PQ frame normalised to LinearLight is within 1e-5 of exact PQ math, zscale within 1e-4",
    "[metrics][normalize][golden][fast]") {
  const Json g = read_gz(std::filesystem::path(OVT_METRICS_GOLDEN_DIR) / "pq10_linear_zscale.json.gz");
  const auto w = g.at("width").get<uint32_t>();
  const auto h = g.at("height").get<uint32_t>();
  const size_t n = static_cast<size_t>(w) * h;
  const double npl = g.at("npl").get<double>();
  std::array<std::vector<uint16_t>, 3> codes;
  PictureView pic;
  pic.width = w;
  pic.height = h;
  pic.chroma_format = 3;
  pic.bit_depth = 10;
  pic.sample_bytes = 2;
  pic.color.struct_size = sizeof(ovt_ColorDescription);
  pic.color.primaries = 9;  // BT.2020
  pic.color.transfer = 16;  // PQ
  pic.color.matrix = 9;     // BT.2020 non-constant luminance
  pic.color.full_range = 0;
  for (uint8_t p = 0; p < 3; ++p) {
    const Json& c = g.at("codes").at(p);
    REQUIRE(c.size() == n);
    codes.at(p).resize(n);
    for (size_t i = 0; i < n; ++i) {
      codes.at(p)[i] = c.at(i).get<uint16_t>();
    }
    pic.data.at(p) = reinterpret_cast<const uint8_t*>(codes.at(p).data());
    pic.stride.at(p) = static_cast<ptrdiff_t>(w) * 2;
    pic.plane_w.at(p) = w;
    pic.plane_h.at(p) = h;
  }
  // pq_10000: no clipping to a display peak, so the comparison is of the transfer and the matrix only.
  auto resolved = resolve_normalization_config(R"({"display_model":{"preset":"pq_10000"}})");
  REQUIRE(resolved.has_value());
  auto cfg = normalize_config_from_json(resolved.value());
  REQUIRE(cfg.has_value());
  cfg.value().domains = 1U << OVT_METRIC_DOMAIN_LINEAR_LIGHT;
  auto pipe = NormalizationPipeline::create(cfg.value(), pic, pic);
  REQUIRE(pipe.has_value());
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(pic, pic, r, d, OVT_METRIC_DOMAIN_LINEAR_LIGHT).has_value());
  const ovt_MetricPlanes& mp = d.planes();
  REQUIRE(mp.domain == OVT_METRIC_DOMAIN_LINEAR_LIGHT);
  REQUIRE(mp.sample_format == OVT_METRIC_SAMPLE_FLOAT32);
  REQUIRE(mp.planes == 3);
  double worst_exact = 0.0;
  double worst_zscale = 0.0;
  const std::array<const char*, 3> names{"r", "g", "b"};  // LinearLight plane order: R, G, B
  constexpr double kKr = 0.2627;
  constexpr double kKb = 0.0593;
  constexpr double kKg = 1.0 - kKr - kKb;
  for (size_t i = 0; i < n; ++i) {
    const double y = (static_cast<double>(codes[0][i]) - 64.0) / 876.0;
    const double cb = (static_cast<double>(codes[1][i]) - 512.0) / 896.0;
    const double cr = (static_cast<double>(codes[2][i]) - 512.0) / 896.0;
    const double rp = y + (2.0 * (1.0 - kKr) * cr);
    const double bp = y + (2.0 * (1.0 - kKb) * cb);
    const double gp = (y - (kKr * rp) - (kKb * bp)) / kKg;
    const std::array<double, 3> exact{exact_pq_eotf(rp), exact_pq_eotf(gp), exact_pq_eotf(bp)};
    for (uint8_t p = 0; p < 3; ++p) {
      float v = 0.0F;
      // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-bounds-constant-array-index)
      std::memcpy(&v, mp.data[p] + (i * sizeof(float)), sizeof v);
      const double ours = static_cast<double>(v) / 10000.0;  // normalised: 1.0 = 10 000 cd/m^2
      worst_exact = std::max(worst_exact, std::abs(ours - (exact.at(p) / 10000.0)));
      const double zs = g.at(names.at(p)).at(i).get<double>() * npl / 10000.0;
      worst_zscale = std::max(worst_zscale, std::abs(ours - zs));
    }
  }
  INFO("max |delta| vs exact " << worst_exact << ", vs " << g.at("ffmpeg_version").get<std::string>() << " (libzimg "
                               << g.at("zimg_version").get<std::string>() << ") zscale " << worst_zscale);
  CHECK(worst_exact <= 1e-5);
  CHECK(worst_zscale <= 1e-4);
}

// SPEC-ASSUMPTION(#1536), Reviewer D comment 8057938702: the limit per code is derived from float32 instead of a
// flat 2e-5 (which our kernel misses by 8 % at E' 0.8, where the exponent 1/m1 = 6.3 amplifies the roundings):
// b(c) = 1.5 u (kN + kE + 4/m1 + 1) with u = 2^-24, where L = (N / D)^(1/m1), N = p - c1, D = c2 - c3 p,
// p = E'^(1/m2), kN = (p / N) / m1 and kE = (c3 p / D) / m1 are the sensitivities of L to a relative error of N and
// D, computed exactly here for each code; 4/m1 + 1 covers the roundings of the powers and the quotient.
TEST_CASE("WI-3.592 AT1: the PQ EOTF stays within its float32 bound for all 1024 10-bit codes",
          "[metrics][normalize][golden][fast]") {
  constexpr double kM1 = 2610.0 / 16384.0;
  constexpr double kM2 = 2523.0 / 4096.0 * 128.0;
  constexpr double kC1 = 3424.0 / 4096.0;
  constexpr double kC2 = 2413.0 / 4096.0 * 32.0;
  constexpr double kC3 = 2392.0 / 4096.0 * 32.0;
  constexpr double kU = 1.0 / 16777216.0;  // 2^-24
  std::vector<float> e(1024);
  for (size_t c = 0; c < e.size(); ++c) {
    e[c] = static_cast<float>(static_cast<double>(c) / 1023.0);
  }
  std::vector<float> out(e.size());
  pq_eotf_plane(e.data(), out.data(), e.size());
  CHECK(out[0] == 0.0F);
  double worst_ratio = 0.0;
  for (size_t c = 1; c < e.size(); ++c) {  // code 0 is exactly 0
    const auto ec = static_cast<double>(e[c]);
    const double want = exact_pq_eotf(ec);
    const double p = std::pow(ec, 1.0 / kM2);
    const double num = p - kC1;
    const double den = kC2 - (kC3 * p);
    const double kn = num > 0.0 ? (p / num) / kM1 : 0.0;
    const double ke = ((kC3 * p) / den) / kM1;
    const double bound = 1.5 * kU * (kn + ke + (4.0 / kM1) + 1.0);
    if (want <= 0.0) {
      CHECK(out[c] == 0.0F);
      continue;
    }
    const double rel = std::abs(static_cast<double>(out[c]) - want) / want;
    worst_ratio = std::max(worst_ratio, rel / bound);
    INFO("code " << c << ": relative error " << rel << ", bound " << bound);
    CHECK(rel <= bound);
  }
  INFO("worst error / bound " << worst_ratio);
  CHECK(worst_ratio <= 1.0);
}

// ---- WI-3.592 acceptance test 3: syn_metrics_scale_range_pair -------------------------------------------------------
//
// The reference is the 1920x1080 limited-range source, the distorted a 1280x720 full-range encode of it
// (§14.3.3 recipe 56). The oracle is written here in double precision, independent of zimg: the Y plane of the
// distorted picture is mapped full -> limited (16 + 219/255 y) and scaled to 1920x1080 with the resolved default
// kernel (bicubic B = C = 1/3, centre-aligned taps, edges replicated); its Y-PSNR against the reference is the
// "matched-range PSNR". FR-VQ-002's acceptance names FFmpeg's scale filter for this, but its command converts the
// range twice and swscale's bicubic is not zimg's default, so the oracle is written here (#1536); it also keeps the
// result independent of the x264 build that made the corpus.

namespace {

struct Y4mLuma {
  uint32_t w = 0;
  uint32_t h = 0;
  std::string header;
  std::vector<std::vector<uint8_t>> frames;  // luma planes of the first frames
};

Y4mLuma read_y4m_luma(const std::filesystem::path& path, size_t count) {
  Y4mLuma out;
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  std::getline(in, out.header);
  for (size_t at = out.header.find(' '); at != std::string::npos; at = out.header.find(' ', at + 1)) {
    if (out.header.at(at + 1) == 'W') {
      out.w = static_cast<uint32_t>(std::stoul(out.header.substr(at + 2)));
    } else if (out.header.at(at + 1) == 'H') {
      out.h = static_cast<uint32_t>(std::stoul(out.header.substr(at + 2)));
    }
  }
  REQUIRE(out.w > 0);
  REQUIRE(out.h > 0);
  const size_t luma = static_cast<size_t>(out.w) * out.h;
  const size_t skip = luma / 2;  // 4:2:0 chroma
  std::string marker;
  for (size_t i = 0; i < count; ++i) {
    std::getline(in, marker);
    REQUIRE(marker.rfind("FRAME", 0) == 0);
    std::vector<uint8_t> y(luma);
    in.read(reinterpret_cast<char*>(y.data()), static_cast<std::streamsize>(luma));
    in.ignore(static_cast<std::streamsize>(skip));
    REQUIRE(in.good());
    out.frames.push_back(std::move(y));
  }
  return out;
}

double mitchell(double x) {
  constexpr double kB = 1.0 / 3.0;
  constexpr double kC = 1.0 / 3.0;
  x = std::abs(x);
  if (x < 1.0) {
    return (((12.0 - (9.0 * kB) - (6.0 * kC)) * x * x * x) + ((-18.0 + (12.0 * kB) + (6.0 * kC)) * x * x) +
            (6.0 - (2.0 * kB))) /
           6.0;
  }
  if (x < 2.0) {
    return (((-kB - (6.0 * kC)) * x * x * x) + (((6.0 * kB) + (30.0 * kC)) * x * x) + ((-12.0 * kB - (48.0 * kC)) * x) +
            ((8.0 * kB) + (24.0 * kC))) /
           6.0;
  }
  return 0.0;
}

// One separable pass: `in` is (w x h) doubles, the result (nw x h) along x, or (w x nh) along y.
std::vector<double> resample(const std::vector<double>& in, uint32_t w, uint32_t h, uint32_t n, bool along_x) {
  const uint32_t len = along_x ? w : h;
  const double ratio = static_cast<double>(len) / n;
  const uint32_t ow = along_x ? n : w;
  const uint32_t oh = along_x ? h : n;
  std::vector<double> out(static_cast<size_t>(ow) * oh);
  for (uint32_t o = 0; o < n; ++o) {
    const double centre = ((o + 0.5) * ratio) - 0.5;
    const auto first = static_cast<int64_t>(std::floor(centre)) - 1;
    std::array<double, 4> wt{};
    double sum = 0.0;
    for (int64_t k = 0; k < 4; ++k) {
      wt.at(static_cast<size_t>(k)) = mitchell(centre - static_cast<double>(first + k));
      sum += wt.at(static_cast<size_t>(k));
    }
    const uint32_t lines = along_x ? h : w;
    for (uint32_t l = 0; l < lines; ++l) {
      double acc = 0.0;
      for (int64_t k = 0; k < 4; ++k) {
        const auto src = static_cast<uint32_t>(std::clamp<int64_t>(first + k, 0, static_cast<int64_t>(len) - 1));
        const size_t idx = along_x ? (static_cast<size_t>(l) * w) + src : (static_cast<size_t>(src) * w) + l;
        acc += wt.at(static_cast<size_t>(k)) * in[idx] / sum;
      }
      out[along_x ? (static_cast<size_t>(l) * ow) + o : (static_cast<size_t>(o) * ow) + l] = acc;
    }
  }
  return out;
}

double matched_range_psnr_y(const std::vector<uint8_t>& ref, uint32_t rw, uint32_t rh, const std::vector<uint8_t>& dist,
                            uint32_t dw, uint32_t dh) {
  std::vector<double> limited(dist.size());
  for (size_t i = 0; i < dist.size(); ++i) {
    limited[i] = 16.0 + (static_cast<double>(dist[i]) * 219.0 / 255.0);
  }
  const std::vector<double> wide = resample(limited, dw, dh, rw, true);
  const std::vector<double> full = resample(wide, rw, dh, rh, false);
  double sse = 0.0;
  for (size_t i = 0; i < ref.size(); ++i) {
    const double v = std::clamp(std::round(full[i]), 0.0, 255.0);
    const double d = v - static_cast<double>(ref[i]);
    sse += d * d;
  }
  return 10.0 * std::log10(255.0 * 255.0 / (sse / static_cast<double>(ref.size())));
}

}  // namespace

TEST_CASE("WI-3.592 AT3: syn_metrics_scale_range_pair is converted and its PSNR equals the matched-range PSNR",
          "[metrics][normalize][golden][needs-corpus]") {
  const std::filesystem::path dir = ovt::test::corpus_or_skip("syn_metrics_scale_range_pair").parent_path();
  const auto ref_path = dir / "syn_metrics_scale_range_ref.y4m";
  const auto dist_path = dir / "syn_metrics_scale_range_dist.y4m";
  REQUIRE(std::filesystem::exists(ref_path));
  REQUIRE(std::filesystem::exists(dist_path));
  constexpr int kFrames = 6;  // 1080p frames are large; six cover the whole chain
  ovt::jobs::Pool pool{1};
  ovt::metrics::PluginRegistry::Options options;
  options.ovt_metric_path = std::string();
  options.ovt_plugin_path = std::string();
  options.defaults = std::vector<std::string>{};
  ovt::metrics::PluginRegistry registry{options};
  ovt::metrics::register_builtin_kernels(registry);
  const Y4mLuma ref = read_y4m_luma(ref_path, kFrames);
  const Y4mLuma dist = read_y4m_luma(dist_path, kFrames);
  REQUIRE(ref.w == 1920);
  REQUIRE(dist.w == 1280);
  // SPEC-ASSUMPTION(#1536), Reviewer D comment 8057938702: the gate is 0.02 dB with the dither off (then the only
  // difference from the oracle is the rounding); the default error-diffusion dither into 8 bits adds noise of its own
  // (about 0.05 dB here) and is checked at the 0.05 dB of the acceptance test.
  for (const auto& [normalization, tolerance] :
       {std::pair<const char*, double>{"{}", 0.05}, {R"({"colour":{"dither":"none"}})", 0.02}}) {
    INFO("normalization " << normalization);
    ovt::metrics::JobSpec spec;
    spec.ref_path = ref_path.string();
    spec.dist_path = dist_path.string();
    spec.metrics.push_back({"psnr", "{}"});
    spec.normalization_json = normalization;
    spec.frame_end = kFrames;
    auto job = ovt::metrics::MetricJob::create(spec, pool, {}, registry);
    REQUIRE(job != nullptr);
    REQUIRE(job->run(nullptr) == OVT_OK);
    const ovt::fb::MetricsResultT& r = job->results().front();
    REQUIRE(r.frames.size() == kFrames);
    // Normalisation converts: scale 1280x720 -> 1920x1080 (bicubic) and range full -> limited, recorded in `applied`.
    const Json applied = Json::parse(r.normalization).at("applied");
    CHECK(applied.at("scale").at("kernel") == "bicubic");
    CHECK(applied.at("dist").at("width") == 1920);
    CHECK(applied.at("dist").at("height") == 1080);
    CHECK(applied.at("dist").at("range") == "limited");
    for (size_t i = 0; i < kFrames; ++i) {
      const double oracle = matched_range_psnr_y(ref.frames.at(i), ref.w, ref.h, dist.frames.at(i), dist.w, dist.h);
      const double ours = r.frames.at(i)->values.front();
      INFO("frame " << i << ": OVT " << ours << " dB, matched-range oracle " << oracle << " dB");
      CHECK(std::abs(ours - oracle) <= tolerance);
    }
  }
}
