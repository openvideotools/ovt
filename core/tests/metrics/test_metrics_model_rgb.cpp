// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the model_rgb working domain (chapter 9 §9.2.5 (g), #1340; WI-3.303c acceptance tests 1, 3 and 4): an
// 8-bit BT.709 fixture through the normaliser against FFmpeg's rgb24, 10 000 PQ and 10 000 HLG triples against
// tests/oracles/domain_ref.py model_rgb, and the SDR BT.709 identity. Acceptance test 2 (the BT.2390 EETF against
// libplacebo) is render/tests/test_eetf_oracle.cpp, because ovt_core must not link libplacebo (ADR-003).

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <tuple>
#include <vector>

#include "metrics/normalize/domain.h"
#include "metrics/normalize/normalization_config.h"
#include "metrics/normalize/pipeline.h"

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

// splitmix64 units u = (z >> 11)·2^-53, as domain_ref.py's splitmix_units.
std::vector<double> splitmix_units(size_t count, uint64_t seed) {
  std::vector<double> out(count);
  uint64_t state = seed;
  for (double& v : out) {
    state += 0x9E3779B97F4A7C15ULL;
    uint64_t z = state;
    z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
    z ^= z >> 31U;
    v = static_cast<double>(z >> 11U) * 0x1.0p-53;
  }
  return out;
}

// Three planes of `n` samples of one bit depth, as a CodePlanes view.
struct Planes16 {
  std::array<std::vector<uint16_t>, 3> buf;
  CodePlanes view;
};

Planes16 planes16(size_t n, uint8_t matrix, bool full_range) {
  Planes16 p;
  for (size_t c = 0; c < 3; ++c) {
    p.buf.at(c).resize(n);
    p.view.data.at(c) = reinterpret_cast<const uint8_t*>(p.buf.at(c).data());
    p.view.stride.at(c) = static_cast<ptrdiff_t>(n * 2);
  }
  p.view.width = static_cast<uint32_t>(n);
  p.view.height = 1;
  p.view.bit_depth = 10;
  p.view.sample_bytes = 2;
  p.view.matrix = matrix;
  p.view.full_range = full_range;
  return p;
}

ovt_ColorDescription color(uint8_t primaries, uint8_t transfer, uint8_t matrix) {
  ovt_ColorDescription c{};
  c.struct_size = sizeof(ovt_ColorDescription);
  c.primaries = primaries;
  c.transfer = transfer;
  c.matrix = matrix;
  return c;
}

DisplayModel model_from(const Json& j) {
  DisplayModel m;
  m.preset = j.at("preset").get<std::string>();
  m.peak_nits = j.at("peak_nits").get<double>();
  m.black_nits = j.at("black_nits").get<double>();
  m.hlg_gamma = j.at("hlg_gamma").get<double>();
  return m;
}

double sample(const ovt_MetricPlanes& mp, uint8_t plane, size_t i) {
  float v = 0.0F;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-bounds-constant-array-index)
  std::memcpy(&v, mp.data[plane] + (i * sizeof(float)), sizeof v);
  return static_cast<double>(v);
}

constexpr uint32_t kModelRgb = 1U << OVT_METRIC_DOMAIN_MODEL_RGB;

}  // namespace

TEST_CASE("metrics_model_rgb AT1: an 8-bit BT.709 limited fixture is within 1 of FFmpeg rgb24",
          "[metrics][domain][fast][golden]") {
  const Json g = read_gz(std::filesystem::path(OVT_METRICS_GOLDEN_DIR) / "model_rgb_bt709_rgb24_ffmpeg.json.gz");
  const auto w = g.at("width").get<uint32_t>();
  const auto h = g.at("height").get<uint32_t>();
  const auto& want = g.at("rgb24");
  const size_t n = static_cast<size_t>(w) * h;
  REQUIRE(want.size() == n * 3);
  // domain_ref.py rgb24_fixture: Y' = 16 + 37·i mod 220, Cb = 16 + 101·i mod 225, Cr = 16 + 59·i mod 225.
  std::array<std::vector<uint8_t>, 3> buf;
  for (auto& b : buf) {
    b.resize(n);
  }
  for (size_t i = 0; i < n; ++i) {
    buf[0][i] = static_cast<uint8_t>(16 + ((37 * i) % 220));
    buf[1][i] = static_cast<uint8_t>(16 + ((101 * i) % 225));
    buf[2][i] = static_cast<uint8_t>(16 + ((59 * i) % 225));
  }
  PictureView pic;
  pic.width = w;
  pic.height = h;
  pic.chroma_format = 3;
  pic.bit_depth = 8;
  pic.sample_bytes = 1;
  pic.color = color(1, 1, 1);
  for (uint8_t p = 0; p < 3; ++p) {
    pic.data.at(p) = buf.at(p).data();
    pic.stride.at(p) = static_cast<ptrdiff_t>(w);
    pic.plane_w.at(p) = w;
    pic.plane_h.at(p) = h;
  }
  auto resolved = resolve_normalization_config("{}");
  REQUIRE(resolved.has_value());
  auto cfg = normalize_config_from_json(resolved.value());
  REQUIRE(cfg.has_value());
  cfg.value().domains = kModelRgb;
  auto pipe = NormalizationPipeline::create(cfg.value(), pic, pic);
  REQUIRE(pipe.has_value());
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(pic, pic, r, d, OVT_METRIC_DOMAIN_MODEL_RGB).has_value());
  const ovt_MetricPlanes& mp = d.planes();
  CHECK(mp.domain == OVT_METRIC_DOMAIN_MODEL_RGB);
  CHECK(mp.sample_format == OVT_METRIC_SAMPLE_FLOAT32);
  CHECK(mp.color.primaries == 1);
  CHECK(mp.color.transfer == 1);
  CHECK(mp.color.full_range == 1);
  CHECK(mp.display_peak_nits == 100.0);
  int worst = 0;
  size_t off_by_one = 0;
  bool integral = true;
  for (size_t i = 0; i < n; ++i) {
    for (uint8_t p = 0; p < 3; ++p) {
      const double v = sample(mp, p, i);
      integral = integral && v == std::floor(v) && v >= 0.0 && v <= 255.0;
      const int diff = std::abs(static_cast<int>(v) - want.at((3 * i) + p).get<int>());
      worst = std::max(worst, diff);
      off_by_one += diff == 1 ? 1 : 0;
    }
  }
  INFO(g.at("ffmpeg_version").get<std::string>() << ": " << off_by_one << " of " << (3 * n) << " codes differ by 1");
  CHECK(integral);
  CHECK(worst <= 1);
}

TEST_CASE("metrics_model_rgb AT3: 10 000 PQ and 10 000 HLG triples match domain_ref.py model_rgb",
          "[metrics][domain][fast][golden]") {
  const Json g = read_gz(std::filesystem::path(OVT_METRICS_GOLDEN_DIR) / "model_rgb_domain_ref.json.gz");
  const auto count = g.at("count").get<size_t>();
  REQUIRE(count == 10000);
  const std::vector<double> u = splitmix_units(count * 3, g.at("seed").get<uint64_t>());
  // 10-bit limited BT.2020 NCL Y'CbCr: Y' = 64 + ⌊877·u⌋, Cb and Cr = 64 + ⌊897·u⌋.
  Planes16 in = planes16(count, 9, false);
  for (size_t i = 0; i < count; ++i) {
    for (size_t c = 0; c < 3; ++c) {
      const double span = c == 0 ? 877.0 : 897.0;
      in.buf.at(c)[i] = static_cast<uint16_t>(64.0 + std::floor(u[(3 * i) + c] * span));
    }
  }
  for (const auto& [name, transfer, eotf] :
       {std::tuple{"pq", uint8_t{16}, Eotf::Pq}, {"hlg", uint8_t{18}, Eotf::Hlg}}) {
    INFO(name);
    const DisplayModel m = model_from(g.at(std::string(name) + "_model"));
    const Json& want = g.at(name);
    // Before rounding: the kernel on R'G'B' with round = false.
    std::array<std::vector<float>, 3> pre;
    for (auto& v : pre) {
      v.resize(count);
    }
    code_to_rgb_prime(in.view, {pre[0].data(), pre[1].data(), pre[2].data()});
    model_rgb_planes({pre[0].data(), pre[1].data(), pre[2].data()}, count, eotf, 9, m, false);
    // Rounded: the whole conversion.
    std::array<std::vector<float>, 3> out;
    REQUIRE(convert_to_domain(in.view, color(9, transfer, 9), OVT_METRIC_DOMAIN_MODEL_RGB, m, out).has_value());
    double worst = 0.0;
    size_t ties = 0;
    size_t code_mismatch = 0;
    for (size_t i = 0; i < count; ++i) {
      for (size_t c = 0; c < 3; ++c) {
        const double ref = want.at(i).at(c).get<double>();
        worst = std::max(worst, std::abs(static_cast<double>(pre.at(c)[i]) - ref));
        const double frac = ref - std::floor(ref);
        if (std::abs(frac - 0.5) <= 1e-3) {
          ++ties;  // a .5 tie within the pre-rounding tolerance may round either way
          continue;
        }
        code_mismatch += static_cast<double>(out.at(c)[i]) == std::floor(ref + 0.5) ? 0U : 1U;
      }
    }
    INFO("worst pre-rounding error " << worst << ", " << ties << " ties skipped");
    CHECK(worst <= 1e-3);
    CHECK(code_mismatch == 0);
  }
}

TEST_CASE("metrics_model_rgb AT4: SDR BT.709 R'G'B' is the identity before rounding", "[metrics][domain][fast]") {
  SECTION("the kernel: 255·E' unchanged for every SDR transfer") {
    const std::vector<double> u = splitmix_units(3000, 0x0D0A1306);
    for (const Eotf eotf : {Eotf::Bt1886, Eotf::Srgb}) {
      std::array<std::vector<float>, 3> rgb;
      for (size_t c = 0; c < 3; ++c) {
        rgb.at(c).resize(1000);
        for (size_t i = 0; i < 1000; ++i) {
          rgb.at(c)[i] = static_cast<float>(u[(3 * i) + c]);
        }
      }
      model_rgb_planes({rgb[0].data(), rgb[1].data(), rgb[2].data()}, 1000, eotf, 1, DisplayModel{}, false);
      for (size_t c = 0; c < 3; ++c) {
        for (size_t i = 0; i < 1000; ++i) {
          const auto e = static_cast<float>(u[(3 * i) + c]);
          REQUIRE(rgb.at(c)[i] == static_cast<float>(255.0 * static_cast<double>(e)));
        }
      }
    }
  }
  SECTION("the conversion: every 8-bit full-range R'G'B' code comes back unchanged") {
    std::array<std::vector<uint8_t>, 3> buf;
    for (size_t c = 0; c < 3; ++c) {
      buf.at(c).resize(256);
      for (size_t i = 0; i < 256; ++i) {
        buf.at(c)[i] = static_cast<uint8_t>((i + (c * 85)) % 256);
      }
    }
    CodePlanes in;
    for (size_t c = 0; c < 3; ++c) {
      in.data.at(c) = buf.at(c).data();
      in.stride.at(c) = 256;
    }
    in.width = 256;
    in.height = 1;
    in.matrix = 0;
    in.full_range = true;
    std::array<std::vector<float>, 3> out;
    REQUIRE(convert_to_domain(in, color(1, 1, 0), OVT_METRIC_DOMAIN_MODEL_RGB, DisplayModel{}, out).has_value());
    // Matrix-0 planes are G, B, R (H.273); the domain planes are R, G, B.
    for (size_t i = 0; i < 256; ++i) {
      CHECK(out[0][i] == static_cast<float>(buf[2][i]));
      CHECK(out[1][i] == static_cast<float>(buf[0][i]));
      CHECK(out[2][i] == static_cast<float>(buf[1][i]));
    }
  }
  SECTION("SDR BT.2020 primaries go through the gamut path; grey stays grey") {
    std::array<std::vector<float>, 3> rgb{std::vector<float>{0.6F, 1.0F}, std::vector<float>{0.6F, 1.0F},
                                          std::vector<float>{0.6F, 1.0F}};
    model_rgb_planes({rgb[0].data(), rgb[1].data(), rgb[2].data()}, 2, Eotf::Bt1886, 9, DisplayModel{}, true);
    for (size_t c = 0; c < 3; ++c) {
      CHECK(rgb.at(c)[0] == 153.0F);  // 255·0.6 = 153
      CHECK(rgb.at(c)[1] == 255.0F);
    }
  }
}

TEST_CASE("metrics_model_rgb eetf: BT.2390 maps the source range onto the target", "[metrics][domain][fast]") {
  const Bt2390 p = bt2390_params(0.0, 1000.0, 0.0, 100.0);
  CHECK(std::abs(p.ks - ((1.5 * p.max_lum) - 0.5)) < 1e-15);
  CHECK(p.src_lo == pq_inverse_eotf(0.0));  // PQ(0) is 7.3e-7, not 0
  CHECK(std::abs(bt2390_eetf(p.src_lo, p) - p.src_lo) < 1e-15);
  CHECK(std::abs(pq_eotf(bt2390_eetf(pq_inverse_eotf(1000.0), p)) - 100.0) < 1e-6);           // peak to target peak
  CHECK(bt2390_eetf(pq_inverse_eotf(5000.0), p) == bt2390_eetf(pq_inverse_eotf(1000.0), p));  // clipped input
  const double below_knee = 0.5 * p.ks;
  CHECK(std::abs(bt2390_eetf(below_knee, p) - below_knee) < 1e-15);  // identity below KS without a black lift
  // A darker target black maps the source black onto it; a brighter one lifts it.
  const Bt2390 q = bt2390_params(0.005, 1000.0, 0.0, 100.0);
  CHECK(std::abs(bt2390_eetf(pq_inverse_eotf(0.005), q) - pq_inverse_eotf(0.0)) < 1e-12);
  const Bt2390 lift = bt2390_params(0.0, 1000.0, 0.1, 100.0);
  CHECK(std::abs(pq_eotf(bt2390_eetf(lift.src_lo, lift)) - 0.1) < 1e-9);
  double prev = -1.0;
  for (int i = 0; i <= 1000; ++i) {  // monotonic
    const double v = bt2390_eetf(i / 1000.0, q);
    REQUIRE(v >= prev);
    prev = v;
  }
}
