// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of step 7 of the normalisation pipeline (chapter 9 §9.2.4; WI-3.303b acceptance tests 1-3): the 4:4:4 RGB
// plan of the RGB-like domains under chroma_upsample = auto and its `applied` record, zimg's float R'G'B' for a
// matrix-10 reference against tests/oracles/domain_ref.py, the display model echoed into the resolved
// NormalizationConfig, the chroma rules and the matrix-0 G,B,R plane order.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "metrics/normalize/domain.h"
#include "metrics/normalize/normalization_config.h"
#include "metrics/normalize/pipeline.h"

namespace {

using namespace ovt::metrics;
using Json = nlohmann::json;

bool close_rel(double a, double b, double rel, double abs_tol) {
  return std::abs(a - b) <= std::max(abs_tol, rel * std::abs(b));
}

}  // namespace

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

TEST_CASE("pipeline_domain AT1: chroma_upsample = auto brings RGB-like domains to 4:4:4 and records it",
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
  const Json applied = pipe.value().applied();
  REQUIRE(applied.contains("chroma_upsample"));
  CHECK(applied.at("chroma_upsample") == Json{{"applied", true}, {"dist_from", 1}, {"ref_from", 1}, {"to", 3}});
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

TEST_CASE("pipeline_domain rules: never, mismatch, unrequested domain, zimg matrices, model_rgb",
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
  SECTION("model_rgb (WI-3.303c): BT.709 grey Y' = 502 is code 128, tagged BT.709 for 100 cd/m^2") {
    auto p = NormalizationPipeline::create(domain_config("{}", 1U << OVT_METRIC_DOMAIN_MODEL_RGB), a.view, a.view);
    REQUIRE(p.has_value());
    NormalizedFrame r;
    NormalizedFrame d;
    REQUIRE(p.value().normalize_pair(a.view, a.view, r, d, OVT_METRIC_DOMAIN_MODEL_RGB).has_value());
    CHECK(d.planes().display_peak_nits == 100.0);
    for (uint8_t pl = 0; pl < 3; ++pl) {
      CHECK(sample(d.planes(), pl, 20) == 128.0);  // 255·(502 − 64)/876 = 127.5, rounded half up
    }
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

TEST_CASE("pipeline_domain gbr: matrix-0 G,B,R planes come out as R,G,B", "[metrics][domain][fast]") {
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

TEST_CASE("pipeline_domain AT2: a matrix-10 reference through pu21 matches domain_ref.py",
          "[metrics][domain][fast][golden]") {
  std::ifstream in(std::filesystem::path(OVT_METRICS_GOLDEN_DIR) / "pu21_cl_domain_ref.json");
  REQUIRE(in.good());
  const Json g = Json::parse(in);
  const auto& codes = g.at("codes");
  const auto& want = g.at("pu21");
  REQUIRE(codes.size() == want.size());
  // One pixel per code triple: a 4:4:4 10-bit limited BT.2020 constant-luminance picture with transfer 14.
  const auto n = static_cast<uint32_t>(codes.size());
  FlatPic pic = flat_pic(n, 2, 3, {0, 0, 0}, 10, 9, 14);
  for (uint32_t y = 0; y < 2; ++y) {
    for (uint32_t x = 0; x < n; ++x) {
      for (uint8_t p = 0; p < 3; ++p) {
        pic.buf.at(p).at((static_cast<size_t>(y) * n) + x) = codes.at(x).at(p).get<uint16_t>();
      }
    }
  }
  auto pipe = NormalizationPipeline::create(domain_config("{}", kPu21), pic.view, pic.view);
  REQUIRE(pipe.has_value());
  CHECK(pipe.value().display_model().preset == "bt1886_100");
  NormalizedFrame r;
  NormalizedFrame d;
  REQUIRE(pipe.value().normalize_pair(pic.view, pic.view, r, d, OVT_METRIC_DOMAIN_PU21).has_value());
  for (const NormalizedFrame* f : {&r, &d}) {
    const ovt_MetricPlanes& mp = f->planes();
    CHECK(mp.domain == OVT_METRIC_DOMAIN_PU21);
    CHECK(mp.color.transfer == 14);  // zimg kept the signalled transfer
    double worst = 0.0;
    for (uint32_t x = 0; x < n; ++x) {
      for (uint8_t p = 0; p < 3; ++p) {
        const double ref = want.at(x).at(p).get<double>();
        const double got = sample(mp, p, n + x);  // second row
        worst = std::max(worst, std::abs(got - ref) / std::max(std::abs(ref), 1.0));
      }
    }
    INFO("worst relative PU21 error " << worst);
    CHECK(worst <= 1e-4);
  }
}

TEST_CASE("pipeline_domain AT3: hlg_1000 at peak 2000 echoes gamma 1.326 into the normalization",
          "[metrics][domain][fast]") {
  const FlatPic h = flat_pic(16, 8, 1, {721, 512, 512}, 9, 9, 18);
  auto resolved = resolve_normalization_config(R"({"display_model":{"preset":"hlg_1000","peak_nits":2000}})");
  REQUIRE(resolved.has_value());
  auto cfg = normalize_config_from_json(resolved.value());
  REQUIRE(cfg.has_value());
  cfg.value().domains = kLinear;
  auto pipe = NormalizationPipeline::create(cfg.value(), h.view, h.view);
  REQUIRE(pipe.has_value());
  Json normalization = resolved.value();
  pipe.value().echo_display_model(normalization);
  const Json& dm = normalization.at("display_model");
  CHECK(dm.at("preset") == "hlg_1000");
  CHECK(dm.at("peak_nits").get<double>() == 2000.0);
  CHECK(std::abs(dm.at("hlg_system_gamma").get<double>() - 1.326) < 5e-4);  // 1.2 + 0.42·log10(2)
  SECTION("CodeValue-only jobs leave display_model as resolved") {
    auto code = NormalizationPipeline::create(domain_config("{}", kCode), h.view, h.view);
    REQUIRE(code.has_value());
    Json plain = resolve_normalization_config("{}").value();
    const Json before = plain;
    code.value().echo_display_model(plain);
    CHECK(plain == before);
  }
}
