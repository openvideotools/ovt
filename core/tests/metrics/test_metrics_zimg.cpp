// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the zimg stage of the normalisation pipeline (chapter 9 §9.2.4 steps 2, 3, 5, 6; WI-3.302 acceptance
// tests 1-3): scale to the reference size, range conversion, the own `area` filter, the graph cache.

#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <nlohmann/json.hpp>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "metrics/normalize/normalization_config.h"
#include "metrics/normalize/pipeline.h"
#include "metrics/normalize/resample_area.h"
#include "metrics/normalize/zimg_convert.h"

namespace {

using namespace ovt::metrics;

struct Pic {
  std::array<std::vector<uint8_t>, 3> buf;
  PictureView view;
};

uint32_t sub_w(uint8_t cf) {
  return (cf == 1 || cf == 2) ? 2U : 1U;
}
uint32_t sub_h(uint8_t cf) {
  return cf == 1 ? 2U : 1U;
}

// A smooth picture: sample(x, y, plane) is a function of the position, so scaled and converted copies of the same
// content can be compared. `gen` returns the code value for a normalised position in [0,1]^2.
template <typename Gen>
Pic make_pic(uint32_t w, uint32_t h, uint8_t depth, uint8_t cf, bool full_range, Gen gen) {
  Pic p;
  const uint32_t bytes = depth > 8 ? 2 : 1;
  p.view.width = w;
  p.view.height = h;
  p.view.chroma_format = cf;
  p.view.bit_depth = depth;
  p.view.sample_bytes = static_cast<uint8_t>(bytes);
  p.view.color.struct_size = sizeof(ovt_ColorDescription);
  p.view.color.matrix = 1;
  p.view.color.primaries = 1;
  p.view.color.transfer = 1;
  p.view.color.full_range = full_range ? 1 : 0;
  for (uint8_t i = 0; i < p.view.planes(); ++i) {
    const uint32_t pw = i == 0 ? w : (w + sub_w(cf) - 1) / sub_w(cf);
    const uint32_t ph = i == 0 ? h : (h + sub_h(cf) - 1) / sub_h(cf);
    const uint32_t stride = pw * bytes;
    p.buf.at(i).assign(static_cast<size_t>(stride) * ph, 0);
    for (uint32_t y = 0; y < ph; ++y) {
      for (uint32_t x = 0; x < pw; ++x) {
        const uint32_t v = gen(static_cast<double>(x) / pw, static_cast<double>(y) / ph, i);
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

uint32_t at(const ovt_MetricPlanes& m, uint32_t plane, uint32_t x, uint32_t y) {
  const uint32_t bytes = m.sample_bytes;
  const uint8_t* s =
      m.data[plane] + (static_cast<ptrdiff_t>(y) * m.stride_bytes[plane]) + (static_cast<ptrdiff_t>(x) * bytes);
  if (bytes == 1) {
    return *s;
  }
  uint16_t v = 0;
  std::memcpy(&v, s, 2);
  return v;
}

double psnr_y(const ovt_MetricPlanes& a, const ovt_MetricPlanes& b) {
  REQUIRE(a.width[0] == b.width[0]);
  REQUIRE(a.height[0] == b.height[0]);
  double sse = 0;
  for (uint32_t y = 0; y < a.height[0]; ++y) {
    for (uint32_t x = 0; x < a.width[0]; ++x) {
      const double d = static_cast<double>(at(a, 0, x, y)) - static_cast<double>(at(b, 0, x, y));
      sse += d * d;
    }
  }
  const double mse = sse / (static_cast<double>(a.width[0]) * a.height[0]);
  const double peak = std::pow(2.0, a.bit_depth) - 1.0;
  return mse == 0 ? 99.0 : 10.0 * std::log10(peak * peak / mse);
}

NormalizeConfig config_from(const std::string& json) {
  auto resolved = resolve_normalization_config(json);
  REQUIRE(resolved.has_value());
  auto cfg = normalize_config_from_json(resolved.value());
  REQUIRE(cfg.has_value());
  return cfg.value();
}

// A luma ramp with a diagonal gradient, in full-range 8-bit code values; chroma is mid-grey.
uint32_t gradient_full(double x, double y, uint8_t plane) {
  if (plane != 0) {
    return 128;
  }
  return static_cast<uint32_t>(std::lround(255.0 * (0.5 * x + 0.5 * y)));
}

}  // namespace

TEST_CASE("zimg: a 1280x720 dist is scaled to the 1920x1080 reference with bicubic (WI-3.302 AT1)",
          "[metrics][normalize][zimg][fast]") {
  auto gen = [](double x, double y, uint8_t plane) -> uint32_t {
    return plane == 0 ? 16U + static_cast<uint32_t>(200.0 * (0.5 * x + 0.5 * y)) : 128U;
  };
  const Pic ref = make_pic(1920, 1080, 8, 1, false, gen);
  const Pic dist = make_pic(1280, 720, 8, 1, false, gen);
  const NormalizeConfig cfg = config_from("{}");
  auto pipe = NormalizationPipeline::create(cfg, ref.view, dist.view);
  REQUIRE(pipe.has_value());
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(ref.view, dist.view, r, d).has_value());
  const ovt_MetricPlanes& dp = d.planes();
  REQUIRE(dp.width[0] == 1920);
  REQUIRE(dp.height[0] == 1080);
  REQUIRE(dp.width[1] == 960);
  REQUIRE(dp.height[1] == 540);
  REQUIRE(dp.planes == 3);
  // The reference is untouched (pointer into the source picture).
  REQUIRE(r.planes().data[0] == ref.view.data[0]);
  // A smooth ramp survives the up-scale: the scaled dist is close to the reference.
  REQUIRE(psnr_y(r.planes(), dp) > 40.0);
  const nlohmann::json applied = pipe.value().applied();
  REQUIRE(applied["scale"]["kernel"] == "bicubic");
  REQUIRE(applied["dist"]["width"] == 1920);
  REQUIRE(applied["dist"]["height"] == 1080);
  // The graph is built once and reused for every frame.
  REQUIRE(pipe.value().zimg_graphs_built() == 1);
  NormalizedFrame r2;
  NormalizedFrame d2;
  REQUIRE(pipe.value().normalize_pair(ref.view, dist.view, r2, d2).has_value());
  REQUIRE(pipe.value().zimg_graphs_built() == 1);
  REQUIRE(std::memcmp(d.planes().data[0], d2.planes().data[0], size_t{1920} * 1080) == 0);  // deterministic
}

TEST_CASE("zimg: lanczos is recorded in the applied description", "[metrics][normalize][zimg][fast]") {
  const Pic ref = make_pic(64, 64, 8, 1, false, gradient_full);
  const Pic dist = make_pic(32, 32, 8, 1, false, gradient_full);
  const NormalizeConfig cfg = config_from(R"({"scale":{"kernel":"lanczos","lanczos_taps":4}})");
  auto pipe = NormalizationPipeline::create(cfg, ref.view, dist.view);
  REQUIRE(pipe.has_value());
  REQUIRE(pipe.value().applied()["scale"]["kernel"] == "lanczos");
  REQUIRE(pipe.value().applied()["colour"]["dither"] == "error_diffusion");
}

TEST_CASE("zimg: a full-range dist is converted to the limited reference range (WI-3.302 AT2)",
          "[metrics][normalize][zimg][fast]") {
  constexpr uint32_t kW = 256;
  constexpr uint32_t kH = 128;
  const Pic dist = make_pic(kW, kH, 8, 1, true, gradient_full);
  // The same content in limited range: y' = round(16 + y * 219 / 255).
  auto limited = [](double x, double y, uint8_t plane) -> uint32_t {
    if (plane != 0) {
      return 128;
    }
    const auto full = static_cast<double>(gradient_full(x, y, 0));
    return static_cast<uint32_t>(std::lround(16.0 + (full * 219.0 / 255.0)));
  };
  const Pic ref = make_pic(kW, kH, 8, 1, false, limited);

  NormalizedFrame r;

  NormalizedFrame d;
  auto pipe = NormalizationPipeline::create(config_from("{}"), ref.view, dist.view);
  REQUIRE(pipe.has_value());
  REQUIRE(pipe.value().normalize_pair(ref.view, dist.view, r, d).has_value());
  REQUIRE(pipe.value().applied()["dist"]["range"] == "limited");
  const double with_conversion = psnr_y(r.planes(), d.planes());
  REQUIRE(with_conversion >= 50.0);

  // Without the conversion (the raw dist samples against the reference) the PSNR is far lower.
  ovt_MetricPlanes raw{};
  raw.planes = 1;
  raw.bit_depth = 8;
  raw.sample_bytes = 1;
  raw.width[0] = kW;
  raw.height[0] = kH;
  raw.data[0] = dist.view.data[0];
  raw.stride_bytes[0] = static_cast<int32_t>(dist.view.stride[0]);
  REQUIRE(psnr_y(r.planes(), raw) < with_conversion - 10.0);
}

TEST_CASE("zimg: an 8-bit full-range dist against a 10-bit limited ref is shifted first, then converted at 10 bits",
          "[metrics][normalize][zimg][fast]") {
  constexpr uint32_t kW = 256;
  constexpr uint32_t kH = 128;
  const Pic dist = make_pic(kW, kH, 8, 1, true, gradient_full);
  auto limited10 = [](double x, double y, uint8_t plane) -> uint32_t {
    if (plane != 0) {
      return 512;
    }
    const double full10 = 4.0 * static_cast<double>(gradient_full(x, y, 0));
    return static_cast<uint32_t>(std::lround(64.0 + (full10 * 876.0 / 1020.0)));
  };
  const Pic ref = make_pic(kW, kH, 10, 1, false, limited10);
  auto pipe = NormalizationPipeline::create(config_from("{}"), ref.view, dist.view);
  REQUIRE(pipe.has_value());
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(ref.view, dist.view, r, d).has_value());
  REQUIRE(d.planes().bit_depth == 10);
  REQUIRE(pipe.value().applied()["dist"]["bit_depth_source"] == 8);
  REQUIRE(psnr_y(r.planes(), d.planes()) >= 50.0);
  // The 10-bit range conversion ran on the shifted samples: results are not confined to multiples of 4.
  bool off_grid = false;
  for (uint32_t x = 0; x < kW; ++x) {
    off_grid = off_grid || (at(d.planes(), 0, x, kH / 2) % 4 != 0);
  }
  REQUIRE(off_grid);
}

TEST_CASE("zimg: the reference is never converted unless a config key forces it", "[metrics][normalize][zimg][fast]") {
  const Pic ref = make_pic(64, 32, 8, 1, false, gradient_full);
  const Pic dist = make_pic(64, 32, 8, 1, true, gradient_full);
  {
    auto pipe = NormalizationPipeline::create(config_from("{}"), ref.view, dist.view);
    REQUIRE(pipe.has_value());
    NormalizedFrame r;
    NormalizedFrame d;
    REQUIRE(pipe.value().normalize_pair(ref.view, dist.view, r, d).has_value());
    REQUIRE(r.planes().data[0] == ref.view.data[0]);
    REQUIRE(d.planes().data[0] != dist.view.data[0]);
  }
  {  // range = full forces both streams to full range
    auto pipe = NormalizationPipeline::create(config_from(R"({"range":"full"})"), ref.view, dist.view);
    REQUIRE(pipe.has_value());
    NormalizedFrame r;
    NormalizedFrame d;
    REQUIRE(pipe.value().normalize_pair(ref.view, dist.view, r, d).has_value());
    REQUIRE(r.planes().data[0] != ref.view.data[0]);
    REQUIRE(d.planes().data[0] == dist.view.data[0]);
    REQUIRE(pipe.value().applied()["ref"]["range"] == "full");
  }
}

TEST_CASE("zimg: area scaling is the exact mean of each 2x2 block (WI-3.302 AT3)", "[metrics][normalize][zimg][fast]") {
  std::mt19937 rng(7);  // NOLINT(cert-msc32-c,cert-msc51-cpp): a fixed seed keeps the test deterministic
  // Integer inputs that are multiples of 4: the 2x2 mean is exact.
  auto noise = [&rng](double /*x*/, double /*y*/, uint8_t /*plane*/) -> uint32_t { return (rng() % 64U) * 4U; };
  const Pic dist = make_pic(64, 48, 8, 1, false, noise);
  const Pic ref = make_pic(32, 24, 8, 1, false, gradient_full);
  auto pipe = NormalizationPipeline::create(config_from(R"({"scale":{"kernel":"area"}})"), ref.view, dist.view);
  REQUIRE(pipe.has_value());
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(ref.view, dist.view, r, d).has_value());
  const ovt_MetricPlanes& dp = d.planes();
  auto px = [&dist](uint32_t plane, uint32_t x, uint32_t y) -> uint32_t {
    return dist.view.data.at(plane)[(static_cast<size_t>(y) * static_cast<size_t>(dist.view.stride.at(plane))) + x];
  };
  REQUIRE(dp.width[0] == 32);
  REQUIRE(dp.height[0] == 24);
  for (uint32_t p = 0; p < 3; ++p) {
    for (uint32_t y = 0; y < dp.height[p]; ++y) {
      for (uint32_t x = 0; x < dp.width[p]; ++x) {
        const uint32_t sum = px(p, 2 * x, 2 * y) + px(p, (2 * x) + 1, 2 * y) + px(p, 2 * x, (2 * y) + 1) +
                             px(p, (2 * x) + 1, (2 * y) + 1);
        REQUIRE(at(dp, p, x, y) == (sum + 2) / 4);
        if (sum % 4 == 0) {
          REQUIRE(at(dp, p, x, y) == sum / 4);
        }
      }
    }
  }
  REQUIRE(pipe.value().applied()["scale"]["kernel"] == "area");
  REQUIRE(pipe.value().zimg_graphs_built() == 0);  // nothing else to convert: no zimg graph
}

TEST_CASE("zimg: resample_area weights fractional coverage and keeps flat areas flat",
          "[metrics][normalize][zimg][fast]") {
  // 3 -> 2 columns, 1 row: output 0 covers [0, 1.5), output 1 covers [1.5, 3).
  const std::array<uint8_t, 3> src{30, 60, 90};
  std::array<uint8_t, 2> dst{};
  AreaPlane p;
  p.src = src.data();
  p.src_stride = 3;
  p.src_w = 3;
  p.src_h = 1;
  p.dst = dst.data();
  p.dst_stride = 2;
  p.dst_w = 2;
  p.dst_h = 1;
  p.sample_bytes = 1;
  REQUIRE(area_supported(3, 1, 2, 1));
  resample_area(p);
  REQUIRE(dst[0] == 40);  // (30 + 30) / 3 -> (30*1 + 60*0.5) / 1.5 = 40
  REQUIRE(dst[1] == 80);  // (60*0.5 + 90) / 1.5 = 80
  REQUIRE_FALSE(area_supported(2, 2, 3, 2));
  REQUIRE_FALSE(area_supported(2, 2, 0, 2));

  // 16-bit samples, flat area: the mean is the value itself.
  std::vector<uint16_t> flat(size_t{5} * 7, 1000);
  std::vector<uint16_t> out(size_t{2} * 3, 0);
  AreaPlane q;
  q.src = reinterpret_cast<const uint8_t*>(flat.data());
  q.src_stride = ptrdiff_t{5} * 2;
  q.src_w = 5;
  q.src_h = 7;
  q.dst = reinterpret_cast<uint8_t*>(out.data());
  q.dst_stride = ptrdiff_t{2} * 2;
  q.dst_w = 2;
  q.dst_h = 3;
  q.sample_bytes = 2;
  resample_area(q);
  for (uint16_t v : out) {
    REQUIRE(v == 1000);
  }
}

TEST_CASE("zimg: area requested for an upscale falls back to bicubic and says so", "[metrics][normalize][zimg][fast]") {
  const Pic ref = make_pic(64, 64, 8, 1, false, gradient_full);
  const Pic dist = make_pic(32, 32, 8, 1, false, gradient_full);
  auto pipe = NormalizationPipeline::create(config_from(R"({"scale":{"kernel":"area"}})"), ref.view, dist.view);
  REQUIRE(pipe.has_value());
  const nlohmann::json applied = pipe.value().applied();
  REQUIRE(applied["scale"]["kernel"] == "bicubic");
  REQUIRE(applied["scale"]["note"].get<std::string>().find("area requested") == 0);
  REQUIRE(pipe.value().notes().size() == 1);
  REQUIRE(pipe.value().notes()[0].code == "VQ-NORM-0002");
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(ref.view, dist.view, r, d).has_value());
  REQUIRE(d.planes().width[0] == 64);
}

TEST_CASE("zimg: chroma_upsample = always brings 4:2:0 and 4:2:2 to 4:4:4", "[metrics][normalize][zimg][fast]") {
  const Pic ref = make_pic(64, 32, 8, 2, false, gradient_full);
  const Pic dist = make_pic(64, 32, 8, 1, false, gradient_full);
  auto pipe =
      NormalizationPipeline::create(config_from(R"({"chroma_upsample":{"enabled":"always"}})"), ref.view, dist.view);
  REQUIRE(pipe.has_value());
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(ref.view, dist.view, r, d).has_value());
  for (uint32_t p = 0; p < 3; ++p) {
    REQUIRE(r.planes().width[p] == 64);
    REQUIRE(r.planes().height[p] == 32);
    REQUIRE(d.planes().width[p] == 64);
    REQUIRE(d.planes().height[p] == 32);
  }
  REQUIRE(pipe.value().applied()["ref"]["chroma_format"] == 3);
  REQUIRE(pipe.value().applied()["dist"]["chroma_format"] == 3);
  // Flat mid-grey chroma stays mid-grey.
  REQUIRE(at(d.planes(), 1, 10, 10) == 128);
}

TEST_CASE("zimg: an unspecified colour description is replaced by assume_unknown_as",
          "[metrics][normalize][zimg][fast]") {
  Pic ref = make_pic(32, 32, 8, 1, false, gradient_full);
  Pic dist = make_pic(32, 32, 8, 1, false, gradient_full);
  dist.view.color.matrix = 2;
  dist.view.color.primaries = 2;
  dist.view.color.transfer = 2;
  auto pipe = NormalizationPipeline::create(config_from("{}"), ref.view, dist.view);
  REQUIRE(pipe.has_value());
  REQUIRE(pipe.value().notes().size() == 1);
  REQUIRE(pipe.value().notes()[0].code == "VQ-NORM-0001");
  REQUIRE(pipe.value().applied()["dist"]["matrix"] == 1);
  REQUIRE(pipe.value().zimg_graphs_built() == 0);  // assumed BT.709 equals the reference: nothing to convert
}

TEST_CASE("zimg: a matrix, primaries or transfer mismatch is converted to the reference",
          "[metrics][normalize][zimg][fast]") {
  Pic ref =
      make_pic(32, 32, 10, 3, false, [](double x, double, uint8_t) { return 64U + static_cast<uint32_t>(800 * x); });
  Pic dist =
      make_pic(32, 32, 10, 3, false, [](double x, double, uint8_t) { return 64U + static_cast<uint32_t>(800 * x); });
  dist.view.color.matrix = 9;
  dist.view.color.primaries = 9;
  dist.view.color.transfer = 1;
  auto pipe = NormalizationPipeline::create(config_from("{}"), ref.view, dist.view);
  REQUIRE(pipe.has_value());
  REQUIRE(pipe.value().zimg_graphs_built() == 1);
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(ref.view, dist.view, r, d).has_value());
  REQUIRE(pipe.value().applied()["dist"]["matrix"] == 1);
  REQUIRE(pipe.value().applied()["dist"]["primaries"] == 1);
  REQUIRE(d.planes().bit_depth == 10);
}

TEST_CASE("zimg: the graph cache reuses a graph for the same conversion", "[metrics][normalize][zimg][fast]") {
  ZimgFormat a;
  a.width = 64;
  a.height = 64;
  ZimgFormat b = a;
  b.width = 128;
  b.height = 128;
  ZimgParams params;
  ZimgGraphCache cache;
  auto g1 = cache.get(a, b, params);
  auto g2 = cache.get(a, b, params);
  REQUIRE(g1.has_value());
  REQUIRE(g2.has_value());
  REQUIRE(g1.value() == g2.value());
  REQUIRE(cache.builds() == 1);
  ZimgParams other = params;
  other.filter = ResizeFilter::Lanczos;
  other.filter_a = 3;
  other.has_filter_params = true;
  REQUIRE(cache.get(a, b, other).has_value());
  REQUIRE(cache.size() == 2);
  REQUIRE(g1.value()->tmp_size() > 0);
  REQUIRE_FALSE(zimg_version_string().empty());
}

TEST_CASE("zimg: planes handed to zimg are 64-byte aligned whatever the input layout",
          "[metrics][normalize][zimg][align][fast]") {
  // An odd-sized 4:2:0 dist whose strides are no multiple of 64 and whose planes sit in plain vectors, scaled to a
  // larger reference with a range conversion: every stage buffer and the input planes need staging for zimg.
  auto gen = [](double x, double y, uint8_t plane) -> uint32_t {
    return plane == 0 ? 16U + static_cast<uint32_t>(200.0 * (0.5 * x + 0.5 * y)) : 128U;
  };
  const Pic ref = make_pic(644, 364, 8, 1, false, gen);
  const Pic dist = make_pic(322, 182, 8, 1, true, gradient_full);
  auto pipe = NormalizationPipeline::create(config_from("{}"), ref.view, dist.view);
  REQUIRE(pipe.has_value());
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(ref.view, dist.view, r, d).has_value());
  REQUIRE(d.planes().width[0] == 644);
  REQUIRE(psnr_y(r.planes(), d.planes()) >= 20.0);
}

TEST_CASE("zimg: a cropped dist view at an odd offset gives the same result as the same pixels in an aligned buffer",
          "[metrics][normalize][zimg][align][fast]") {
  const Pic ref = make_pic(64, 64, 8, 3, false, [](double x, double y, uint8_t plane) -> uint32_t {
    return plane == 0 ? 16U + static_cast<uint32_t>(200.0 * (0.5 * x + 0.5 * y)) : 128U;
  });
  Pic wide = make_pic(67, 64, 8, 3, true, gradient_full);
  wide.view.crop_left = 3;  // plane pointers move by 3 bytes: not 64-byte aligned
  const Pic plain = make_pic(64, 64, 8, 3, true, [](double x, double y, uint8_t plane) -> uint32_t {
    return gradient_full((3.0 + (x * 64.0)) / 67.0, y, plane);
  });
  NormalizedFrame r1;
  NormalizedFrame d1;
  NormalizedFrame r2;
  NormalizedFrame d2;
  auto p1 = NormalizationPipeline::create(config_from("{}"), ref.view, wide.view);
  auto p2 = NormalizationPipeline::create(config_from("{}"), ref.view, plain.view);
  REQUIRE(p1.has_value());
  REQUIRE(p2.has_value());
  REQUIRE(p1.value().normalize_pair(ref.view, wide.view, r1, d1).has_value());
  REQUIRE(p2.value().normalize_pair(ref.view, plain.view, r2, d2).has_value());
  for (uint32_t y = 0; y < 64; ++y) {
    for (uint32_t x = 0; x < 64; ++x) {
      REQUIRE(at(d1.planes(), 0, x, y) == at(d2.planes(), 0, x, y));
    }
  }
}

TEST_CASE("zimg: a spatial shift of 3 on 4:2:0 equals the same crop given as explicit rectangles",
          "[metrics][normalize][zimg][align][fast]") {
  // The shift becomes an odd luma origin (3) and a chroma origin of 1 in the distorted view (the common area is 60
  // wide: 64 - 3, trimmed to an even width), so zimg gets unaligned source pointers, and the full-range dist against a
  // limited reference forces a zimg conversion graph.
  const Pic ref = make_pic(64, 48, 8, 1, false, [](double x, double y, uint8_t plane) -> uint32_t {
    return plane == 0 ? 16U + static_cast<uint32_t>(200.0 * (0.5 * x + 0.5 * y)) : 128U;
  });
  const Pic dist = make_pic(64, 48, 8, 1, true, gradient_full);
  NormalizeConfig shifted = config_from("{}");
  shifted.shift_x = 3;
  NormalizeConfig explicit_crop = config_from("{}");
  explicit_crop.ref_crop = Rect{0, 0, 60, 48};
  explicit_crop.dist_crop = Rect{3, 0, 60, 48};
  auto p1 = NormalizationPipeline::create(shifted, ref.view, dist.view);
  auto p2 = NormalizationPipeline::create(explicit_crop, ref.view, dist.view);
  REQUIRE(p1.has_value());
  REQUIRE(p2.has_value());
  NormalizedFrame r1;
  NormalizedFrame d1;
  NormalizedFrame r2;
  NormalizedFrame d2;
  REQUIRE(p1.value().normalize_pair(ref.view, dist.view, r1, d1).has_value());
  REQUIRE(p2.value().normalize_pair(ref.view, dist.view, r2, d2).has_value());
  REQUIRE(d1.planes().width[0] == 60);
  REQUIRE(d1.planes().width[1] == d2.planes().width[1]);
  // Reference against distorted on the output, through the zimg graph (Reviewer D on #1342).
  for (uint8_t plane = 0; plane < 3; ++plane) {
    CHECK(r1.planes().width[plane] == d1.planes().width[plane]);
    CHECK(r1.planes().height[plane] == d1.planes().height[plane]);
  }
  CHECK(r1.planes().width[1] == 30);
  CHECK(r1.planes().height[1] == 24);
  for (uint8_t plane = 0; plane < 3; ++plane) {
    for (uint32_t y = 0; y < d1.planes().height[plane]; ++y) {
      for (uint32_t x = 0; x < d1.planes().width[plane]; ++x) {
        REQUIRE(at(d1.planes(), plane, x, y) == at(d2.planes(), plane, x, y));
        REQUIRE(at(r1.planes(), plane, x, y) == at(r2.planes(), plane, x, y));
      }
    }
  }
}

TEST_CASE("zimg: odd shifts and user crops whose origins differ in parity give equal planes (#1375)",
          "[metrics][normalize][zimg][align][fast]") {
  // A full-range dist against a limited reference forces a zimg conversion graph on the distorted side only, so the
  // reference planes come from the crop step and the distorted ones from the graph.
  const Pic ref = make_pic(64, 48, 8, 1, false, [](double x, double y, uint8_t plane) -> uint32_t {
    return plane == 0 ? 16U + static_cast<uint32_t>(200.0 * (0.5 * x + 0.5 * y)) : 128U;
  });
  const Pic dist = make_pic(64, 48, 8, 1, true, gradient_full);
  std::vector<NormalizeConfig> cfgs;
  for (const auto& [sx, sy] : std::vector<std::pair<int, int>>{{1, 0}, {0, 1}, {3, 3}, {-1, -3}}) {
    NormalizeConfig c = config_from("{}");
    c.shift_x = sx;
    c.shift_y = sy;
    cfgs.push_back(c);
  }
  NormalizeConfig crops = config_from("{}");
  crops.ref_crop = Rect{0, 0, 62, 46};
  crops.dist_crop = Rect{1, 1, 62, 46};
  cfgs.push_back(crops);
  for (size_t i = 0; i < cfgs.size(); ++i) {
    CAPTURE(i);
    auto p = NormalizationPipeline::create(cfgs[i], ref.view, dist.view);
    REQUIRE(p.has_value());
    NormalizedFrame r;
    NormalizedFrame d;
    REQUIRE(p.value().normalize_pair(ref.view, dist.view, r, d).has_value());
    for (uint8_t plane = 0; plane < 3; ++plane) {
      CHECK(r.planes().width[plane] == d.planes().width[plane]);
      CHECK(r.planes().height[plane] == d.planes().height[plane]);
      CHECK(d.planes().width[plane] == (plane == 0 ? d.planes().width[0] : (d.planes().width[0] + 1) / 2));
    }
  }
}

TEST_CASE("zimg: ZimgGraph::process refuses a misaligned plane", "[metrics][normalize][zimg][align][fast]") {
  ZimgFormat f;
  f.width = 64;
  f.height = 8;
  f.chroma_format = 0;
  f.bit_depth = 8;
  ZimgFormat g = f;
  g.full_range = true;
  auto graph = ZimgGraph::build(f, g, ZimgParams{});
  REQUIRE(graph.has_value());
  std::vector<uint8_t> a;
  std::vector<uint8_t> b;
  uint8_t* src = zimg_alloc(a, size_t{64} * 8);
  uint8_t* dst = zimg_alloc(b, size_t{64} * 8);
  ZimgScratch scratch;
  ConstPlanes sp;
  MutPlanes dp;
  sp.data.at(0) = src;
  sp.stride.at(0) = 64;
  dp.data.at(0) = dst;
  dp.stride.at(0) = 64;
  REQUIRE(graph.value()->process(sp, dp, scratch).has_value());
  sp.data.at(0) = src + 1;
  REQUIRE(graph.value()->process(sp, dp, scratch).status() == OVT_E_INVALID_ARG);
  sp.data.at(0) = src;
  dp.stride.at(0) = 65;
  REQUIRE(graph.value()->process(sp, dp, scratch).status() == OVT_E_INVALID_ARG);
}

TEST_CASE("zimg: GBR (matrix 0) planes are treated as G,B,R, not R,G,B", "[metrics][normalize][zimg][gbr][fast]") {
  // One flat colour with three clearly different channels: R=200, G=50, B=100 (full range). H.273 matrix 0 stores the
  // planes as G, B, R.
  auto gbr = [](double, double, uint8_t plane) -> uint32_t { return plane == 0 ? 50U : (plane == 1 ? 100U : 200U); };
  Pic dist = make_pic(64, 32, 8, 3, true, gbr);
  dist.view.color.matrix = 0;
  const Pic ref = make_pic(64, 32, 8, 3, false, [](double, double, uint8_t) -> uint32_t { return 128U; });
  auto pipe = NormalizationPipeline::create(config_from("{}"), ref.view, dist.view);
  REQUIRE(pipe.has_value());
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(ref.view, dist.view, r, d).has_value());
  REQUIRE(pipe.value().applied()["dist"]["matrix"] == 1);
  // BT.709 limited: Y = 16 + 219/255 * (0.2126 R + 0.7152 G + 0.0722 B), Cb/Cr from (B - Y) and (R - Y).
  const double yf = (0.2126 * 200.0 + 0.7152 * 50.0 + 0.0722 * 100.0);
  const double yv = 16.0 + (219.0 / 255.0) * yf;
  const double cb = 128.0 + (224.0 / 255.0) * ((100.0 - yf) / 1.8556);
  const double cr = 128.0 + (224.0 / 255.0) * ((200.0 - yf) / 1.5748);
  const ovt_MetricPlanes& m = d.planes();
  REQUIRE(static_cast<double>(at(m, 0, 10, 10)) == Catch::Approx(yv).margin(2.0));
  REQUIRE(static_cast<double>(at(m, 1, 10, 10)) == Catch::Approx(cb).margin(2.0));
  REQUIRE(static_cast<double>(at(m, 2, 10, 10)) == Catch::Approx(cr).margin(2.0));
}

TEST_CASE("zimg: a YUV dist converted to a GBR reference writes the planes as G,B,R",
          "[metrics][normalize][zimg][gbr][fast]") {
  // The reference is GBR and is kept as is; the dist is YUV and is brought to GBR: its planes come out G,B,R.
  auto gbr = [](double, double, uint8_t plane) -> uint32_t { return plane == 0 ? 50U : (plane == 1 ? 100U : 200U); };
  Pic ref = make_pic(64, 32, 8, 3, true, gbr);
  ref.view.color.matrix = 0;
  // The same colour as limited BT.709 YUV.
  const double yf = (0.2126 * 200.0 + 0.7152 * 50.0 + 0.0722 * 100.0);
  const auto yv = static_cast<uint32_t>(std::lround(16.0 + (219.0 / 255.0) * yf));
  const auto cb = static_cast<uint32_t>(std::lround(128.0 + (224.0 / 255.0) * ((100.0 - yf) / 1.8556)));
  const auto cr = static_cast<uint32_t>(std::lround(128.0 + (224.0 / 255.0) * ((200.0 - yf) / 1.5748)));
  Pic dist = make_pic(64, 32, 8, 3, false, [=](double, double, uint8_t plane) -> uint32_t {
    return plane == 0 ? yv : (plane == 1 ? cb : cr);
  });
  auto pipe = NormalizationPipeline::create(config_from("{}"), ref.view, dist.view);
  REQUIRE(pipe.has_value());
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(ref.view, dist.view, r, d).has_value());
  const ovt_MetricPlanes& m = d.planes();
  REQUIRE(static_cast<double>(at(m, 0, 10, 10)) == Catch::Approx(50.0).margin(3.0));
  REQUIRE(static_cast<double>(at(m, 1, 10, 10)) == Catch::Approx(100.0).margin(3.0));
  REQUIRE(static_cast<double>(at(m, 2, 10, 10)) == Catch::Approx(200.0).margin(3.0));
}
