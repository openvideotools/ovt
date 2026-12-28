// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the working-domain conversions (chapter 9 §9.2.5; WI-3.303 acceptance tests 1-5): the PQ, HLG and PU21
// anchors, ICtCp against tests/oracles/domain_ref.py, the display-model presets with the #1314 rulings, the
// Highway kernels against the scalar ones under every target. The pipeline's step 7 is tested with WI-3.303b.

#include <hwy/targets.h>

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
#include <numeric>
#include <string>
#include <vector>

#include "metrics/normalize/domain.h"
#include "metrics/normalize/normalization_config.h"

namespace {

using namespace ovt::metrics;
using Json = nlohmann::json;

// splitmix64 + the mapping of tests/oracles/domain_ref.py random_triples(): 10^(-3 + 7u) cd/m².
std::vector<double> random_nits(size_t count, uint64_t seed) {
  std::vector<double> out(count);
  uint64_t state = seed;
  for (double& v : out) {
    state += 0x9E3779B97F4A7C15ULL;
    uint64_t z = state;
    z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
    z ^= z >> 31U;
    v = std::pow(10.0, -3.0 + (7.0 * static_cast<double>(z >> 11U) * 0x1.0p-53));
  }
  return out;
}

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

bool close_rel(double a, double b, double rel, double abs_tol) {
  return std::abs(a - b) <= std::max(abs_tol, rel * std::abs(b));
}

// Restores Highway's own target selection when a test that pinned one ends.
struct TargetScope {
  TargetScope() = default;
  TargetScope(const TargetScope&) = delete;
  TargetScope& operator=(const TargetScope&) = delete;
  TargetScope(TargetScope&&) = delete;
  TargetScope& operator=(TargetScope&&) = delete;
  ~TargetScope() { hwy::SetSupportedTargetsForTest(0); }
};

}  // namespace

TEST_CASE("metrics_domain_pq_eotf: E' = 0.5081 is 100 cd/m^2 (WI-3.303 AT1)", "[metrics][domain][fast]") {
  const double l = pq_eotf(0.5081);
  CHECK(l >= 100.0 - 0.1);
  CHECK(l <= 100.0 + 0.1);
  CHECK(pq_eotf(0.0) == 0.0);
  CHECK(close_rel(pq_eotf(1.0), 10000.0, 1e-12, 0.0));
  for (const double nits : {0.001, 0.1, 1.0, 100.0, 1000.0, 10000.0}) {
    CHECK(close_rel(pq_eotf(pq_inverse_eotf(nits)), nits, 1e-9, 1e-12));
  }
}

TEST_CASE("metrics_domain_hlg_ootf: HLG 0.75 at Lw = 1000 is 203 cd/m^2 (WI-3.303 AT2)", "[metrics][domain][fast]") {
  double r = hlg_inverse_oetf(0.75);
  double g = r;
  double b = r;
  CHECK(hlg_gamma_for_peak(1000.0) == 1.2);
  hlg_ootf(r, g, b, 1000.0, 0.0, hlg_gamma_for_peak(1000.0));
  const double ly = (0.2627 * r) + (0.6780 * g) + (0.0593 * b);
  CHECK(close_rel(ly, 203.0, 0.01, 0.0));
  // The OOTF uses scene luminance Ys for all three channels: a pure red keeps R/G = 0.
  double rr = hlg_inverse_oetf(0.75);
  double gg = 0.0;
  double bb = 0.0;
  hlg_ootf(rr, gg, bb, 1000.0, 0.0, 1.2);
  CHECK(gg == 0.0);
  CHECK(close_rel(rr, 1000.0 * std::pow(0.2627 * hlg_inverse_oetf(0.75), 0.2) * hlg_inverse_oetf(0.75), 1e-12, 0.0));
}

TEST_CASE("metrics_domain_pu21_anchors: the asserts of section 9.2.5 (e) (WI-3.303 AT3)", "[metrics][domain][fast]") {
  CHECK(pu21_encode(0.005) >= -0.01);
  CHECK(pu21_encode(0.005) <= 0.01);
  CHECK(pu21_encode(100.0) >= 256.0);
  CHECK(pu21_encode(100.0) <= 257.0);
  CHECK(pu21_encode(10000.0) >= 595.0);
  CHECK(pu21_encode(10000.0) <= 596.0);
  CHECK(pu21_encode(0.0) == pu21_encode(0.005));  // clamped to the valid range, and V >= 0 (#1313)
  CHECK(pu21_encode(1e6) == pu21_encode(10000.0));
  CHECK(kPu21PsnrPeak == 256.0);
  const std::array<float, 3> in{0.005F, 100.0F, 10000.0F};
  std::array<float, 3> out{};
  pu21_plane(in.data(), out.data(), in.size());
  CHECK(close_rel(static_cast<double>(out[0]), pu21_encode(0.005), 0.0, 1e-3));
  CHECK(close_rel(static_cast<double>(out[1]), pu21_encode(100.0), 1e-5, 0.0));
  CHECK(close_rel(static_cast<double>(out[2]), pu21_encode(10000.0), 1e-5, 0.0));
}

TEST_CASE("metrics_domain_ictcp_oracle: 10 000 random triples vs domain_ref.py (WI-3.303 AT4)",
          "[metrics][domain][fast][golden]") {
  const Json g = read_gz(std::filesystem::path(OVT_METRICS_GOLDEN_DIR) / "ictcp_domain_ref.json.gz");
  const auto count = g.at("count").get<size_t>();
  REQUIRE(count == 10000);
  const std::vector<double> nits = random_nits(count * 3, g.at("seed").get<uint64_t>());
  std::array<std::vector<float>, 3> planes;
  for (size_t p = 0; p < 3; ++p) {
    planes.at(p).resize(count);
    for (size_t i = 0; i < count; ++i) {
      planes.at(p)[i] = static_cast<float>(nits[(3 * i) + p]);
    }
  }
  ictcp_planes({planes[0].data(), planes[1].data(), planes[2].data()}, count);
  double max_float = 0.0;
  double max_double = 0.0;
  for (size_t i = 0; i < count; ++i) {
    const Json& want = g.at("ictcp").at(i);
    const std::array<double, 3> d = ictcp_from_linear(nits[3 * i], nits[(3 * i) + 1], nits[(3 * i) + 2]);
    for (size_t p = 0; p < 3; ++p) {
      max_float = std::max(max_float, std::abs(static_cast<double>(planes.at(p)[i]) - want.at(p).get<double>()));
      max_double = std::max(max_double, std::abs(d.at(p) - want.at(p).get<double>()));
    }
  }
  CHECK(max_float <= 1e-4);
  CHECK(max_double <= 1e-8);
  // ΔE_ITP of identical colours is 0; one PQ code step in I alone is 720·ΔI.
  const std::array<double, 3> a = ictcp_from_linear(100.0, 100.0, 100.0);
  CHECK(delta_e_itp(a, a) == 0.0);
  CHECK(std::abs(delta_e_itp(a, {a[0] + 0.001, a[1], a[2]}) - 0.72) < 1e-9);
  CHECK(std::abs(a[1]) < 1e-6);  // an achromatic colour has Ct ≈ Cp ≈ 0
  CHECK(std::abs(a[2]) < 1e-6);
}

TEST_CASE("metrics_domain_display_model: presets and auto resolution (WI-3.303 AT5)", "[metrics][domain][fast]") {
  DisplayModelInput in;
  const auto resolve = [&]() {
    auto m = resolve_display_model(in, nullptr);
    REQUIRE(m.has_value());
    return m.value();
  };
  SECTION("AT5: transfer 16 with MDCV max 4000 nits resolves to pq_4000") {
    in.signalled_transfer = in.transfer = 16;
    in.mdcv_max_luminance = 4000U * 10000U;
    const DisplayModel m = resolve();
    CHECK(m.preset == "pq_4000");
    CHECK(m.peak_nits == 4000.0);
    CHECK(m.black_nits == 0.005);
  }
  SECTION("the other rows of the presets table") {
    in.signalled_transfer = in.transfer = 16;
    CHECK(resolve().preset == "pq_1000");  // MDCV absent
    in.mdcv_max_luminance = 1000U * 10000U;
    CHECK(resolve().preset == "pq_1000");
    in.mdcv_max_luminance = 4001U * 10000U;
    CHECK(resolve().preset == "pq_10000");
    in.signalled_transfer = in.transfer = 18;
    const DisplayModel hlg = resolve();
    CHECK(hlg.preset == "hlg_1000");
    CHECK(hlg.black_nits == 0.0);
    CHECK(hlg.hlg_gamma == 1.2);
    in.signalled_transfer = in.transfer = 1;
    const DisplayModel sdr = resolve();
    CHECK(sdr.preset == "bt1886_100");
    CHECK(sdr.peak_nits == 100.0);
    CHECK(sdr.black_nits == 0.1);
    in.signalled_transfer = in.transfer = 13;
    CHECK(resolve().preset == "bt1886_100");
  }
  SECTION("explicit values override every preset; gamma follows the resolved Lw (#1314)") {
    in.signalled_transfer = in.transfer = 18;
    in.config.preset = "hlg_1000";
    in.config.peak_nits = 2000.0;
    const DisplayModel m = resolve();
    CHECK(m.peak_nits == 2000.0);
    CHECK(std::abs(m.hlg_gamma - (1.2 + (0.42 * std::log10(2.0)))) < 1e-12);
    in.config.hlg_system_gamma = 1.1;
    CHECK(resolve().hlg_gamma == 1.1);
    in.config = {};
    in.config.preset = "custom";
    in.config.black_nits = 0.01;
    const DisplayModel c = resolve();
    CHECK(c.preset == "custom");
    CHECK(c.peak_nits == 1000.0);  // from hlg_1000, the preset auto resolves to
    CHECK(c.black_nits == 0.01);
  }
  SECTION("VQ-HDR-0001 for an untagged transfer under auto, unless the user supplied the fact (#1314)") {
    in.signalled_transfer = 2;
    in.transfer = 1;
    auto m = resolve_display_model(in, nullptr);
    REQUIRE_FALSE(m.has_value());
    CHECK(m.message().rfind("VQ-HDR-0001", 0) == 0);
    in.assumed_transfer_explicit = true;
    CHECK(resolve().preset == "bt1886_100");
    in.assumed_transfer_explicit = false;
    in.config.peak_nits = 300.0;
    CHECK(resolve().peak_nits == 300.0);
    in.config.peak_nits.reset();
    in.config.preset = "bt1886_100";
    CHECK(resolve().preset == "bt1886_100");
  }
  SECTION("VQ-HDR-0003 when a named preset's EOTF family differs from the stream's") {
    in.signalled_transfer = in.transfer = 1;
    in.config.preset = "pq_1000";
    std::vector<NormalizationNote> notes;
    auto m = resolve_display_model(in, &notes);
    REQUIRE(m.has_value());
    CHECK(m.value().peak_nits == 1000.0);
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].code == "VQ-HDR-0003");
    notes.clear();
    in.config.preset = "bt1886_100";
    REQUIRE(resolve_display_model(in, &notes).has_value());
    CHECK(notes.empty());
  }
  SECTION("config_sets_assumed_transfer reads the user's text, not the defaults") {
    CHECK_FALSE(config_sets_assumed_transfer("{}"));
    CHECK_FALSE(config_sets_assumed_transfer(R"({"colour":{"assume_unknown_as":{"primaries":9}}})"));
    CHECK(config_sets_assumed_transfer(R"({"colour":{"assume_unknown_as":{"transfer":16}}})"));
  }
  SECTION("the resolved model is echoed in the resolved config") {
    auto resolved = resolve_normalization_config("{}");
    REQUIRE(resolved.has_value());
    Json j = resolved.value();
    in.signalled_transfer = in.transfer = 16;
    write_resolved_display_model(j, resolve());
    CHECK(j["display_model"]["preset"] == "pq_1000");
    CHECK(j["display_model"]["peak_nits"] == 1000.0);
    CHECK(j["display_model"]["black_nits"] == 0.005);
    CHECK(j["display_model"].contains("hlg_system_gamma"));
  }
}

TEST_CASE("metrics_domain_hwy: the Highway PQ and PU21 kernels match the scalar ones on every target",
          "[metrics][domain][fast]") {
  // 1001 samples: not a multiple of any lane count, so the padded tail runs too.
  std::vector<float> e(1001);
  std::vector<float> nits(e.size());
  for (size_t i = 0; i < e.size(); ++i) {
    e[i] = static_cast<float>(i) / 1000.0F;
    nits[i] = static_cast<float>(std::pow(10.0, -3.0 + (7.0 * static_cast<double>(i) / 1000.0)));
  }
  std::vector<float> want(e.size());
  std::vector<float> got(e.size());
  // Worst relative error of `got` against `want`, values below `floor` compared absolutely.
  const auto worst = [&](double floor) {
    double w = 0.0;
    for (size_t i = 0; i < want.size(); ++i) {
      const auto ref = static_cast<double>(want[i]);
      w = std::max(w, std::abs(static_cast<double>(got[i]) - ref) / std::max(std::abs(ref), floor));
    }
    return w;
  };
  const TargetScope scope;
  for (const int64_t target : hwy::SupportedAndGeneratedTargets()) {
    hwy::SetSupportedTargetsForTest(target);
    INFO("target " << hwy::TargetName(target));
    // Float32 is the working precision (§9.2.5). The PQ EOTF loses most near E' = 1, where c2 − c3·p cancels;
    // measured worst cases on x86_64: 2.3e-5 with FMA (AVX2/AVX3, arm64) and 5.9e-5 without (SSE4, EMU128), because the
    // log2/exp2 polynomials of PowFast (#1737) and the denominator use fused multiply-adds when the target has them
    // (the old hwy::Log/Exp kernel measured 5.2e-5 on SSE4); inverse 1.4e-5, PU21 4.1e-5.
    pq_eotf_plane_scalar(e.data(), want.data(), e.size());
    pq_eotf_plane(e.data(), got.data(), e.size());
    const double eotf = worst(1e-3);
    CAPTURE(eotf);
    CHECK(eotf <= 1e-4);
    pq_inverse_eotf_plane_scalar(nits.data(), want.data(), nits.size());
    pq_inverse_eotf_plane(nits.data(), got.data(), nits.size());
    const double inverse = worst(1e-3);
    CAPTURE(inverse);
    CHECK(inverse <= 2e-5);
    pu21_plane_scalar(nits.data(), want.data(), nits.size());
    pu21_plane(nits.data(), got.data(), nits.size());
    const double pu = worst(1.0);
    CAPTURE(pu);
    CHECK(pu <= 1e-4);  // relative, absolute below V = 1 where p7·(x^p5 − p6) cancels
  }
}

TEST_CASE("metrics_domain_code_to_rgb: H.273 range and matrix equations", "[metrics][domain][fast]") {
  // 10-bit limited BT.2020: Y = 64 + 876·0.5, Cb = 512, Cr = 512 + 896·0.25.
  const std::array<uint16_t, 3> s{502, 512, 736};
  CodePlanes in;
  for (size_t p = 0; p < 3; ++p) {
    in.data.at(p) = reinterpret_cast<const uint8_t*>(&s.at(p));
    in.stride.at(p) = 2;
  }
  in.width = in.height = 1;
  in.bit_depth = 10;
  in.sample_bytes = 2;
  in.matrix = 9;
  std::array<float, 3> rgb{};
  code_to_rgb_prime(in, {rgb.data(), &rgb[1], &rgb[2]});
  const double kr = 0.2627;
  const double kb = 0.0593;
  const double kg = 1.0 - kr - kb;
  CHECK(std::abs(static_cast<double>(rgb[0]) - (0.5 + (2.0 * (1.0 - kr) * 0.25))) < 1e-6);
  CHECK(std::abs(static_cast<double>(rgb[1]) - (0.5 - (2.0 * kr * (1.0 - kr) / kg * 0.25))) < 1e-6);
  CHECK(std::abs(static_cast<double>(rgb[2]) - 0.5) < 1e-6);
  // Full range 8-bit: the achromatic code 128 maps exactly to 0, and the clamp keeps R' in [0, 1].
  const std::array<uint8_t, 3> f{255, 128, 255};
  CodePlanes full;
  for (size_t p = 0; p < 3; ++p) {
    full.data.at(p) = &f.at(p);
    full.stride.at(p) = 1;
  }
  full.width = full.height = 1;
  full.full_range = true;
  code_to_rgb_prime(full, {rgb.data(), &rgb[1], &rgb[2]});
  CHECK(rgb[0] == 1.0F);
  CHECK(rgb[2] == 1.0F);
  CHECK(rgb[1] < 1.0F);
}

namespace {

// The scalar arithmetic of the old code_to_rgb_prime loop (H.273 §8.3 range equations, Eq. 38-40), one sample at a
// time.
void ycc_scalar_reference(const std::array<std::vector<uint8_t>, 3>& planes, size_t stride_bytes, uint8_t bytes,
                          uint8_t bit_depth, bool full_range, uint8_t matrix, uint32_t w, uint32_t h,
                          std::array<std::vector<float>, 3>& out) {
  const auto s = static_cast<double>(1U << (bit_depth - 8U));
  const auto peak = static_cast<double>((1U << bit_depth) - 1U);
  const double y_off = full_range ? 0.0 : 16.0 * s;
  const double y_scale = full_range ? peak : 219.0 * s;
  const double c_off = full_range ? static_cast<double>(1U << (bit_depth - 1U)) : 128.0 * s;
  const double c_scale = full_range ? peak : 224.0 * s;
  const double kr = matrix == 9 ? 0.2627 : 0.2126;
  const double kb = matrix == 9 ? 0.0593 : 0.0722;
  const double kg = 1.0 - kr - kb;
  const double cr_r = 2.0 * (1.0 - kr);
  const double cb_g = 2.0 * kb * (1.0 - kb) / kg;
  const double cr_g = 2.0 * kr * (1.0 - kr) / kg;
  const double cb_b = 2.0 * (1.0 - kb);
  const auto at = [&](size_t p, size_t row, size_t x) {
    const uint8_t* q = planes.at(p).data() + (row * stride_bytes) + (x * bytes);
    return bytes == 1 ? static_cast<double>(q[0]) : static_cast<double>(q[0] | (q[1] << 8));
  };
  for (auto& o : out) {
    o.assign(static_cast<size_t>(w) * h, 0.0F);
  }
  for (size_t row = 0; row < h; ++row) {
    for (size_t x = 0; x < w; ++x) {
      const double y0 = std::clamp((at(0, row, x) - y_off) / y_scale, 0.0, 1.0);
      const double u = std::clamp((at(1, row, x) - c_off) / c_scale, -0.5, 0.5);
      const double v = std::clamp((at(2, row, x) - c_off) / c_scale, -0.5, 0.5);
      const size_t i = (row * w) + x;
      out[0][i] = static_cast<float>(std::clamp(y0 + (cr_r * v), 0.0, 1.0));
      out[1][i] = static_cast<float>(std::clamp(y0 - (cb_g * u) - (cr_g * v), 0.0, 1.0));
      out[2][i] = static_cast<float>(std::clamp(y0 + (cb_b * u), 0.0, 1.0));
    }
  }
}

// A picture of random codes (all values of the depth, so clamping is exercised) with padded rows.
struct RandomYcc {
  std::array<std::vector<uint8_t>, 3> planes;
  size_t stride_bytes = 0;
  CodePlanes view;
};

RandomYcc make_random_ycc(uint32_t w, uint32_t h, uint8_t bit_depth, bool full_range, uint8_t matrix, uint32_t seed) {
  RandomYcc r;
  const uint8_t bytes = bit_depth > 8 ? 2 : 1;
  r.stride_bytes = (static_cast<size_t>(w) * bytes) + 22;  // padding that is not a multiple of any lane count
  uint32_t state = seed;
  for (auto& pl : r.planes) {
    pl.assign(r.stride_bytes * h, 0);
    for (auto& b : pl) {
      state = (state * 1664525U) + 1013904223U;
      b = static_cast<uint8_t>(state >> 24U);
    }
    if (bytes == 2) {  // keep the sample inside the depth, but leave some above the legal range for the clamp
      for (size_t i = 1; i < pl.size(); i += 2) {
        pl[i] = static_cast<uint8_t>(pl[i] & ((1U << (bit_depth - 8U)) - 1U));
      }
    }
  }
  for (size_t p = 0; p < 3; ++p) {
    r.view.data.at(p) = r.planes.at(p).data();
    r.view.stride.at(p) = static_cast<ptrdiff_t>(r.stride_bytes);
  }
  r.view.width = w;
  r.view.height = h;
  r.view.planes = 3;
  r.view.bit_depth = bit_depth;
  r.view.sample_bytes = bytes;
  r.view.matrix = matrix;
  r.view.full_range = full_range;
  return r;
}

}  // namespace

TEST_CASE("metrics_domain_code_to_rgb_hwy: the vector Y'CbCr path equals the scalar arithmetic bit for bit",
          "[metrics][domain][fast]") {
  const TargetScope scope;
  for (const int64_t target : hwy::SupportedAndGeneratedTargets()) {
    hwy::SetSupportedTargetsForTest(target);
    INFO("target " << hwy::TargetName(target));
    for (const uint8_t depth : {uint8_t{8}, uint8_t{10}, uint8_t{12}}) {
      for (const bool full : {false, true}) {
        for (const uint8_t matrix : {uint8_t{1}, uint8_t{9}}) {
          // 83 is prime, so it is no multiple of any lane count (2 to 64 doubles) and every row ends in the tail.
          const uint32_t w = 83;
          const uint32_t h = 7;
          INFO("depth " << int{depth} << " full " << full << " matrix " << int{matrix});
          const RandomYcc pic = make_random_ycc(w, h, depth, full, matrix, 1234U + depth);
          std::array<std::vector<float>, 3> want;
          ycc_scalar_reference(pic.planes, pic.stride_bytes, pic.view.sample_bytes, depth, full, matrix, w, h, want);
          std::array<std::vector<float>, 3> got;
          for (auto& g : got) {
            g.assign(static_cast<size_t>(w) * h, -1.0F);
          }
          code_to_rgb_prime(pic.view, {got[0].data(), got[1].data(), got[2].data()});
          for (size_t p = 0; p < 3; ++p) {
            CHECK(got.at(p) == want.at(p));  // every float equal, bit for bit
          }
        }
      }
    }
  }
}

TEST_CASE("metrics_domain_banding: convert_to_domain in bands of rows equals one pass at an odd height",
          "[metrics][domain][fast]") {
  const TargetScope scope;
  const uint32_t w = 61;
  const uint32_t h = 33;  // two full bands of 16 rows and a band of one
  const RandomYcc pic = make_random_ycc(w, h, 10, false, 9, 99U);
  ovt_ColorDescription color{};
  color.struct_size = sizeof(ovt_ColorDescription);
  color.primaries = 9;
  color.transfer = 16;  // PQ
  color.matrix = 9;
  for (const int64_t target : hwy::SupportedAndGeneratedTargets()) {
    hwy::SetSupportedTargetsForTest(target);
    INFO("target " << hwy::TargetName(target));
    const size_t n = static_cast<size_t>(w) * h;
    std::array<std::vector<float>, 3> whole;
    for (auto& p : whole) {
      p.assign(n, 0.0F);
    }
    code_to_rgb_prime(pic.view, {whole[0].data(), whole[1].data(), whole[2].data()});
    for (auto& p : whole) {
      pq_eotf_plane(p.data(), p.data(), n);
    }
    std::array<std::vector<float>, 3> banded;
    REQUIRE(convert_to_domain(pic.view, color, OVT_METRIC_DOMAIN_LINEAR_LIGHT, DisplayModel{}, banded).has_value());
    for (size_t p = 0; p < 3; ++p) {
      CHECK(banded.at(p) == whole.at(p));
    }
  }
}

namespace {

// The inputs of the EOTF kernels: 1001 evenly spaced samples (no multiple of any lane count, so the padded tail runs)
// with the knees of the curves (0.04045 and 0.5) and the end points, then every 8-, 10- and 12-bit code at limited and
// full range as the pipeline maps a luma code to R' = G' = B' (code_to_rgb_prime: (c - offset) / scale, clamped to
// [0, 1], as float).
std::vector<float> eotf_inputs() {
  std::vector<float> e;
  for (size_t i = 0; i <= 1000; ++i) {
    e.push_back(static_cast<float>(i) / 1000.0F);
  }
  const std::array<float, 6> knees{0.0F, 0.04045F, 0.5F, 1.0F, 0.5000001F, 0.04044F};
  std::copy(knees.begin(), knees.end(), e.begin());
  for (const uint32_t depth : {8U, 10U, 12U}) {
    const auto s = static_cast<double>(1U << (depth - 8U));
    const auto peak = static_cast<double>((1U << depth) - 1U);
    for (const bool full : {false, true}) {
      for (uint32_t c = 0; c <= (1U << depth) - 1U; ++c) {
        const double v = full ? static_cast<double>(c) / peak : (static_cast<double>(c) - (16.0 * s)) / (219.0 * s);
        e.push_back(static_cast<float>(std::clamp(v, 0.0, 1.0)));
      }
    }
  }
  return e;
}

// Position of a float on the line of all floats (monotonic in the value), so that the difference of two positions is
// the number of float steps between them.
int64_t float_position(float v) {
  int32_t bits = 0;
  std::memcpy(&bits, &v, sizeof bits);
  return bits >= 0 ? int64_t{bits} : -(int64_t{bits} & 0x7FFFFFFF);
}

// Largest number of float steps between `got` and the float nearest to the double `want` over the samples.
int64_t eotf_ulps(const std::vector<float>& got, const std::vector<double>& want) {
  int64_t w = 0;
  for (size_t i = 0; i < got.size(); ++i) {
    w = std::max(w, std::abs(float_position(got[i]) - float_position(static_cast<float>(want[i]))));
  }
  return w;
}

// True for the Highway targets with two double lanes or fewer, where the HLG kernel runs the scalar kernels itself
// (transfer_hwy.cpp HlgEotf: five transcendental calls per sample gain nothing from two lanes) and so equals them
// exactly. Targets this list does not know keep the one-step bound.
bool hlg_runs_scalar(int64_t target) {
  int64_t two_lane = HWY_SSE2 | HWY_SSSE3 | HWY_SSE4 | HWY_NEON | HWY_NEON_WITHOUT_AES | HWY_EMU128;
#ifdef HWY_NEON_BF16
  two_lane |= HWY_NEON_BF16;
#endif
#ifdef HWY_SVE2_128
  two_lane |= HWY_SVE2_128;
#endif
  return (target & two_lane) != 0;
}

}  // namespace

TEST_CASE("metrics_domain_eotf_hwy: the BT.1886 and sRGB kernels equal the scalar double ones to one float step",
          "[metrics][domain][fast]") {
  const std::vector<float> e = eotf_inputs();
  const TargetScope scope;
  for (const int64_t target : hwy::SupportedAndGeneratedTargets()) {
    hwy::SetSupportedTargetsForTest(target);
    INFO("target " << hwy::TargetName(target));
    for (const auto& [lw, lb] : {std::pair{100.0, 0.1}, std::pair{203.0, 0.0}, std::pair{1000.0, 0.005}}) {
      std::vector<float> got(e.size());
      std::vector<double> want(e.size());
      bt1886_eotf_plane(e.data(), got.data(), e.size(), lw, lb);
      for (size_t i = 0; i < e.size(); ++i) {
        want.at(i) = bt1886_eotf(static_cast<double>(e.at(i)), lw, lb);
      }
      const int64_t bt1886 = eotf_ulps(got, want);
      CAPTURE(lw, lb, bt1886);
      CHECK(bt1886 <= 1);
      srgb_eotf_plane(e.data(), got.data(), e.size(), lw);
      for (size_t i = 0; i < e.size(); ++i) {
        want.at(i) = srgb_eotf(static_cast<double>(e.at(i)), lw);
      }
      const int64_t srgb = eotf_ulps(got, want);
      CAPTURE(srgb);
      CHECK(srgb <= 1);
    }
  }
}

TEST_CASE("metrics_domain_eotf_hwy: the HLG kernel equals the scalar double one to one float step",
          "[metrics][domain][fast]") {
  const std::vector<float> e = eotf_inputs();
  const TargetScope scope;
  for (const int64_t target : hwy::SupportedAndGeneratedTargets()) {
    hwy::SetSupportedTargetsForTest(target);
    INFO("target " << hwy::TargetName(target));
    for (const auto& [lw, lb] : {std::pair{1000.0, 0.0}, std::pair{600.0, 0.05}, std::pair{4000.0, 0.0}}) {
      const double gamma = hlg_gamma_for_peak(lw);
      const std::array<size_t, 3> strides{1, 11, 13};  // three different permutations of the inputs per plane
      for (const size_t stride : strides) {
        REQUIRE(std::gcd(stride, e.size()) == 1);  // a permutation of the inputs, so every sample reaches every plane
      }
      std::array<std::vector<float>, 3> in;
      for (size_t c = 0; c < 3; ++c) {
        for (size_t i = 0; i < e.size(); ++i) {
          in.at(c).push_back(e[(i * strides.at(c)) % e.size()]);
        }
      }
      auto got = in;
      hlg_eotf_planes(got[0].data(), got[1].data(), got[2].data(), e.size(), lw, lb, gamma);
      std::array<std::vector<double>, 3> want;
      for (size_t i = 0; i < e.size(); ++i) {
        double r = hlg_inverse_oetf(static_cast<double>(in[0][i]));
        double g = hlg_inverse_oetf(static_cast<double>(in[1][i]));
        double b = hlg_inverse_oetf(static_cast<double>(in[2][i]));
        hlg_ootf(r, g, b, lw, lb, gamma);
        want[0].push_back(r);
        want[1].push_back(g);
        want[2].push_back(b);
      }
      for (size_t c = 0; c < 3; ++c) {
        const int64_t hlg = eotf_ulps(got.at(c), want.at(c));
        CAPTURE(lw, lb, c, hlg);
        CHECK(hlg <= (hlg_runs_scalar(target) ? 0 : 1));
      }
    }
  }
}
