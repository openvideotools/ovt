// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the working-domain conversions (chapter 9 §9.2.5; WI-3.303 acceptance tests 1-5): the PQ, HLG and PU21
// anchors, ICtCp against tests/oracles/domain_ref.py, the display-model presets with the #1314 rulings, the
// Highway kernels against the scalar ones under every target, and step 7 of the pipeline (4:4:4 plan for RGB-like
// domains under chroma_upsample = auto).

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
#include <string>
#include <vector>

#include "metrics/normalize/domain.h"
#include "metrics/normalize/normalization_config.h"
#include "metrics/normalize/pipeline.h"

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
    // measured worst cases on x86_64: 2.2e-5 (AVX2/AVX3), 5.2e-5 (SSE4), inverse 1.4e-5, PU21 4.1e-5.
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

// A flat picture: every sample of plane p is v[p].
struct FlatPic {
  std::array<std::vector<uint16_t>, 3> buf;
  PictureView view;
};

FlatPic flat_pic(uint32_t w, uint32_t h, uint8_t cf, std::array<uint16_t, 3> v, uint8_t matrix, uint8_t primaries,
                 uint8_t transfer) {
  FlatPic p;
  p.view.width = w;
  p.view.height = h;
  p.view.chroma_format = cf;
  p.view.bit_depth = 10;
  p.view.sample_bytes = 2;
  p.view.color.struct_size = sizeof(ovt_ColorDescription);
  p.view.color.matrix = matrix;
  p.view.color.primaries = primaries;
  p.view.color.transfer = transfer;
  p.view.color.mdcv_max_luminance = 1000U * 10000U;
  for (uint8_t i = 0; i < p.view.planes(); ++i) {
    const uint32_t pw = (i == 0 || cf == 3) ? w : w / 2;
    const uint32_t ph = (i == 0 || cf != 1) ? h : h / 2;
    p.buf.at(i).assign(static_cast<size_t>(pw) * ph, v.at(i));
    p.view.data.at(i) = reinterpret_cast<const uint8_t*>(p.buf.at(i).data());
    p.view.stride.at(i) = static_cast<ptrdiff_t>(pw) * 2;
    p.view.plane_w.at(i) = pw;
    p.view.plane_h.at(i) = ph;
  }
  return p;
}

NormalizeConfig domain_config(const std::string& json, uint32_t domains) {
  auto resolved = resolve_normalization_config(json);
  REQUIRE(resolved.has_value());
  auto cfg = normalize_config_from_json(resolved.value());
  REQUIRE(cfg.has_value());
  cfg.value().domains = domains;
  return cfg.value();
}

double sample(const ovt_MetricPlanes& mp, uint8_t plane, uint32_t i) {
  float v = 0.0F;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-bounds-constant-array-index)
  std::memcpy(&v, mp.data[plane] + (static_cast<size_t>(i) * sizeof(float)), sizeof v);
  return static_cast<double>(v);
}

constexpr uint32_t kCode = 1U << OVT_METRIC_DOMAIN_CODE_VALUE;
constexpr uint32_t kLinear = 1U << OVT_METRIC_DOMAIN_LINEAR_LIGHT;
constexpr uint32_t kPu21 = 1U << OVT_METRIC_DOMAIN_PU21;
constexpr uint32_t kIctcp = 1U << OVT_METRIC_DOMAIN_ICTCP;

}  // namespace

TEST_CASE("metrics_domain_pipeline: chroma_upsample = auto brings RGB-like domains to 4:4:4",
          "[metrics][domain][fast]") {
  // 10-bit limited PQ BT.2020 grey at E' = 0.5 (Y = 502), 4:2:0.
  const FlatPic a = flat_pic(16, 8, 1, {502, 512, 512}, 9, 9, 16);
  const NormalizeConfig cfg = domain_config("{}", kCode | kLinear | kPu21 | kIctcp);
  auto pipe = NormalizationPipeline::create(cfg, a.view, a.view);
  REQUIRE(pipe.has_value());
  CHECK(pipe.value().display_model().preset == "pq_1000");
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(a.view, a.view, r, d).has_value());
  CHECK(r.planes().domain == OVT_METRIC_DOMAIN_CODE_VALUE);
  CHECK(r.planes().width[1] == 8);  // CodeValue keeps 4:2:0
  const double nits = pq_eotf(0.5);
  REQUIRE(pipe.value().normalize_pair(a.view, a.view, r, d, OVT_METRIC_DOMAIN_LINEAR_LIGHT).has_value());
  const ovt_MetricPlanes& lin = d.planes();
  CHECK(lin.domain == OVT_METRIC_DOMAIN_LINEAR_LIGHT);
  CHECK(lin.sample_format == OVT_METRIC_SAMPLE_FLOAT32);
  CHECK(lin.planes == 3);
  CHECK(lin.width[1] == 16);
  CHECK(lin.height[2] == 8);
  CHECK(lin.display_peak_nits == 1000.0);
  for (uint8_t p = 0; p < 3; ++p) {
    CHECK(close_rel(sample(lin, p, 77), nits, 1e-4, 0.0));
  }
  REQUIRE(pipe.value().normalize_pair(a.view, a.view, r, d, OVT_METRIC_DOMAIN_PU21).has_value());
  CHECK(close_rel(sample(d.planes(), 1, 3), pu21_encode(nits), 1e-4, 0.0));
  REQUIRE(pipe.value().normalize_pair(a.view, a.view, r, d, OVT_METRIC_DOMAIN_ICTCP).has_value());
  CHECK(close_rel(sample(d.planes(), 0, 5), ictcp_from_linear(nits, nits, nits)[0], 1e-4, 0.0));
  CHECK(std::abs(sample(d.planes(), 1, 5)) < 1e-4);
  CHECK(d.planes().color.matrix == 14);
}

TEST_CASE("metrics_domain_pipeline_rules: never, mismatch, unrequested domain, zimg matrices",
          "[metrics][domain][fast]") {
  const FlatPic a = flat_pic(16, 8, 1, {502, 512, 512}, 1, 1, 1);
  SECTION("never refuses an RGB-like domain on 4:2:0") {
    auto p = NormalizationPipeline::create(domain_config(R"({"chroma_upsample":{"enabled":"never"}})", kLinear), a.view,
                                           a.view);
    REQUIRE_FALSE(p.has_value());
    CHECK(p.status() == OVT_E_UNSUPPORTED);
  }
  SECTION("a subsampling mismatch is fine without CodeValue output, refused with it") {
    const FlatPic b = flat_pic(16, 8, 3, {502, 512, 512}, 1, 1, 1);
    CHECK(NormalizationPipeline::create(domain_config("{}", kLinear), a.view, b.view).has_value());
    auto p = NormalizationPipeline::create(domain_config("{}", kLinear | kCode), a.view, b.view);
    REQUIRE_FALSE(p.has_value());
    CHECK(p.message().rfind("VQ-NORM-0003", 0) == 0);
  }
  SECTION("a domain not requested at creation is refused") {
    auto p = NormalizationPipeline::create(domain_config("{}", kCode), a.view, a.view);
    REQUIRE(p.has_value());
    NormalizedFrame r;
    NormalizedFrame d;
    CHECK(p.value().normalize_pair(a.view, a.view, r, d, OVT_METRIC_DOMAIN_PU21).status() == OVT_E_INVALID_ARG);
  }
  SECTION("BT.601 (matrix 6) goes through zimg's float R'G'B'; grey stays grey") {
    const FlatPic m6 = flat_pic(16, 8, 1, {502, 512, 512}, 6, 1, 1);
    auto p = NormalizationPipeline::create(domain_config("{}", kLinear), m6.view, m6.view);
    REQUIRE(p.has_value());
    NormalizedFrame r;
    NormalizedFrame d;
    REQUIRE(p.value().normalize_pair(m6.view, m6.view, r, d, OVT_METRIC_DOMAIN_LINEAR_LIGHT).has_value());
    const double want = bt1886_eotf(0.5, 100.0, 0.1);
    for (uint8_t pl = 0; pl < 3; ++pl) {
      CHECK(close_rel(sample(d.planes(), pl, 20), want, 1e-3, 0.0));
    }
  }
  SECTION("an untagged transfer under auto raises VQ-HDR-0001 only for RGB-like domains") {
    const FlatPic u = flat_pic(16, 8, 1, {502, 512, 512}, 1, 1, 2);
    CHECK(NormalizationPipeline::create(domain_config("{}", kCode), u.view, u.view).has_value());
    auto p = NormalizationPipeline::create(domain_config("{}", kLinear), u.view, u.view);
    REQUIRE_FALSE(p.has_value());
    CHECK(p.message().rfind("VQ-HDR-0001", 0) == 0);
  }
  SECTION("HLG grey 0.75 in the pipeline is 203 cd/m^2 at the hlg_1000 preset") {
    // 10-bit limited E' = 0.75: Y = 64 + 876·0.75 = 721.
    const FlatPic h = flat_pic(16, 8, 1, {721, 512, 512}, 9, 9, 18);
    auto p = NormalizationPipeline::create(domain_config("{}", kLinear), h.view, h.view);
    REQUIRE(p.has_value());
    NormalizedFrame r;
    NormalizedFrame d;
    REQUIRE(p.value().normalize_pair(h.view, h.view, r, d, OVT_METRIC_DOMAIN_LINEAR_LIGHT).has_value());
    CHECK(close_rel(sample(d.planes(), 1, 0), 203.0, 0.01, 0.0));
  }
}

TEST_CASE("metrics_domain_pipeline_gbr: matrix-0 G,B,R planes come out as R,G,B", "[metrics][domain][fast]") {
  // 10-bit limited E' = 0.25 / 0.5 / 0.75 is 283 / 502 / 721 (64 + 876·E').
  const double lo = bt1886_eotf(0.25, 100.0, 0.1);
  const double mid = bt1886_eotf(0.5, 100.0, 0.1);
  const double hi = bt1886_eotf(0.75, 100.0, 0.1);
  NormalizedFrame r;
  NormalizedFrame d;
  SECTION("a 4:4:4 matrix-0 picture stores G, B, R (H.273)") {
    const FlatPic g = flat_pic(16, 8, 3, {283, 502, 721}, 0, 1, 1);  // G' = 0.25, B' = 0.5, R' = 0.75
    auto p = NormalizationPipeline::create(domain_config("{}", kLinear), g.view, g.view);
    REQUIRE(p.has_value());
    REQUIRE(p.value().normalize_pair(g.view, g.view, r, d, OVT_METRIC_DOMAIN_LINEAR_LIGHT).has_value());
    CHECK(close_rel(sample(d.planes(), 0, 9), hi, 1e-4, 0.0));
    CHECK(close_rel(sample(d.planes(), 1, 9), lo, 1e-4, 0.0));
    CHECK(close_rel(sample(d.planes(), 2, 9), mid, 1e-4, 0.0));
  }
  SECTION("zimg's float R'G'B' (matrix 6) is stored G, B, R and read back as R, G, B") {
    // BT.601: Y' = 0.5, Cb = +100/896, Cr = -80/896 → R' = Y' + 1.402·Cr, G' = Y' − 0.344136·Cb − 0.714136·Cr,
    // B' = Y' + 1.772·Cb (Kr = 0.299, Kb = 0.114).
    const FlatPic m6 = flat_pic(16, 8, 3, {502, 612, 432}, 6, 1, 1);
    const double cb = 100.0 / 896.0;
    const double cr = -80.0 / 896.0;
    const double rp = 0.5 + (1.402 * cr);
    const double gp = 0.5 - (0.344136 * cb) - (0.714136 * cr);
    const double bp = 0.5 + (1.772 * cb);
    auto p = NormalizationPipeline::create(domain_config("{}", kLinear), m6.view, m6.view);
    REQUIRE(p.has_value());
    REQUIRE(p.value().normalize_pair(m6.view, m6.view, r, d, OVT_METRIC_DOMAIN_LINEAR_LIGHT).has_value());
    CHECK(close_rel(sample(d.planes(), 0, 9), bt1886_eotf(rp, 100.0, 0.1), 1e-3, 0.0));
    CHECK(close_rel(sample(d.planes(), 1, 9), bt1886_eotf(gp, 100.0, 0.1), 1e-3, 0.0));
    CHECK(close_rel(sample(d.planes(), 2, 9), bt1886_eotf(bp, 100.0, 0.1), 1e-3, 0.0));
  }
}
