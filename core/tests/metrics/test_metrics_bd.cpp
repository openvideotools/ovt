// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// BD-rate and BD-metric (chapter 9 §9.8.4; WI-3.313 acceptance tests 1 to 3): core/src/metrics/bd/ against the
// FAU-LMS `bjontegaard` package on core/tests/metrics/golden/bd/bd_cases.json (tests/oracles/run_bjontegaard.py),
// and the range, diagnostics and JSON behaviour of the library entry point.

#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <vector>

#include "metrics/bd/bjontegaard.h"
#include "metrics/bd/curve.h"

namespace {

namespace bd = ovt::metrics::bd;
using Catch::Approx;

const std::filesystem::path kGolden = std::filesystem::path(OVT_METRICS_GOLDEN_DIR) / "bd" / "bd_cases.json";

std::vector<bd::RdPoint> points(const nlohmann::json& arr) {
  std::vector<bd::RdPoint> out;
  for (const auto& p : arr) {
    out.push_back(bd::RdPoint{p.at(0).get<double>(), p.at(1).get<double>(), {}});
  }
  return out;
}

bd::Interpolator interpolator_of(const std::string& name) {
  if (name == "cubic") {
    return bd::Interpolator::Cubic;
  }
  return name == "akima" ? bd::Interpolator::Akima : bd::Interpolator::Pchip;
}

bool has_code(const bd::BdResult& r, const std::string& code) {
  return std::ranges::any_of(r.diagnostics, [&](const bd::BdDiagnostic& d) { return d.code == code; });
}

const std::vector<bd::RdPoint> kAnchor = {{100, 30, {}}, {200, 34, {}}, {400, 37, {}}, {800, 39, {}}};

}  // namespace

TEST_CASE("bd: every interpolator matches the FAU bjontegaard package within 1e-6 (WI-3.313 AT1)",
          "[metrics][bd][golden][fast]") {
  std::ifstream in(kGolden);
  REQUIRE(in.good());
  const nlohmann::json doc = nlohmann::json::parse(in);
  size_t checked = 0;
  for (const auto& c : doc.at("cases")) {
    const auto anchor = points(c.at("anchor"));
    const auto test = points(c.at("test"));
    for (const auto& [name, want] : c.at("methods").items()) {
      INFO(c.at("id").get<std::string>() << " " << name);
      bd::BdOptions opt;
      opt.interpolator = interpolator_of(name);
      const auto r = bd::compute_bd(anchor, test, opt);
      REQUIRE(r.has_value());
      CHECK(r.value().interpolator == opt.interpolator);
      CHECK(r.value().bd_rate_percent == Approx(want.at("bd_rate_percent").get<double>()).margin(1e-6).epsilon(0));
      CHECK(r.value().bd_quality == Approx(want.at("bd_quality").get<double>()).margin(1e-6).epsilon(0));
      ++checked;
    }
  }
  CHECK(checked >= 60);
}

TEST_CASE("bd: curves that do not overlap in quality give VQ-BD-0001 (WI-3.313 AT2)", "[metrics][bd][fast]") {
  const std::vector<bd::RdPoint> low = {{100, 20, {}}, {200, 24, {}}, {400, 27, {}}, {800, 29, {}}};
  const std::vector<bd::RdPoint> high = {{100, 40, {}}, {200, 44, {}}, {400, 47, {}}, {800, 49, {}}};
  for (const auto which : {bd::Interpolator::Cubic, bd::Interpolator::Pchip, bd::Interpolator::Akima}) {
    bd::BdOptions opt;
    opt.interpolator = which;
    const auto r = bd::compute_bd(low, high, opt);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.status() == OVT_E_INVALID_ARG);
    CHECK(r.message().starts_with("VQ-BD-0001"));
  }
  // Touching at one point is no overlap either.
  const std::vector<bd::RdPoint> touching = {{100, 39, {}}, {200, 41, {}}, {400, 43, {}}, {800, 45, {}}};
  CHECK_FALSE(bd::compute_bd(kAnchor, touching, {}).has_value());
}

TEST_CASE(
    "bd: cubic with three points is OVT_E_INVALID_ARG VQ-BD-0002, with four it interpolates exactly (WI-3.313 AT3)",
    "[metrics][bd][fast]") {
  bd::BdOptions opt;
  opt.interpolator = bd::Interpolator::Cubic;
  const std::vector<bd::RdPoint> three(kAnchor.begin(), kAnchor.begin() + 3);
  const auto bad = bd::compute_bd(three, kAnchor, opt);
  REQUIRE_FALSE(bad.has_value());
  CHECK(bad.status() == OVT_E_INVALID_ARG);
  CHECK(bad.message().starts_with("VQ-BD-0002"));
  CHECK_FALSE(bd::compute_bd(kAnchor, three, opt).has_value());

  const std::array<double, 4> x = {30.0, 34.0, 37.0, 39.0};
  const std::array<double, 4> y = {2.0, 2.3, 2.6, 2.9};  // log10(kbps) of the anchor, deliberately not a polynomial
  const bd::PiecewiseCubic fit = bd::make_cubic(x, y);
  for (size_t i = 0; i < x.size(); ++i) {
    CHECK(fit.value(x.at(i)) == Approx(y.at(i)).margin(1e-12).epsilon(0));
  }
  // Both curves at four points compute.
  CHECK(bd::compute_bd(kAnchor, kAnchor, opt).has_value());
}

TEST_CASE("bd: a curve against itself is 0 for every interpolator and range", "[metrics][bd][fast]") {
  for (const auto which : {bd::Interpolator::Cubic, bd::Interpolator::Pchip, bd::Interpolator::Akima}) {
    for (const auto range : {bd::RangeMode::Overlap, bd::RangeMode::Anchor}) {
      bd::BdOptions opt;
      opt.interpolator = which;
      opt.range = range;
      const auto r = bd::compute_bd(kAnchor, kAnchor, opt);
      REQUIRE(r.has_value());
      CHECK(r.value().bd_rate_percent == Approx(0.0).margin(1e-9));
      CHECK(r.value().bd_quality == Approx(0.0).margin(1e-9));
      CHECK(r.value().overlap_fraction == Approx(1.0));
    }
  }
}

TEST_CASE("bd: a test curve at half the rate has BD-rate -50 % for the straight-line case", "[metrics][bd][fast]") {
  // quality = 10·log10(rate): halving the rate at equal quality is exactly -50 %.
  std::vector<bd::RdPoint> a;
  std::vector<bd::RdPoint> t;
  for (const double rate : {100.0, 200.0, 400.0, 800.0, 1600.0}) {
    a.push_back({rate, 10.0 * std::log10(rate), {}});
    t.push_back({rate / 2.0, 10.0 * std::log10(rate), {}});
  }
  for (const auto which : {bd::Interpolator::Cubic, bd::Interpolator::Pchip, bd::Interpolator::Akima}) {
    bd::BdOptions opt;
    opt.interpolator = which;
    const auto r = bd::compute_bd(a, t, opt);
    REQUIRE(r.has_value());
    CHECK(r.value().bd_rate_percent == Approx(-50.0).margin(1e-6));
    // At equal rate the test is 10·log10(2) dB better.
    CHECK(r.value().bd_quality == Approx(10.0 * std::log10(2.0)).margin(1e-6));
  }
}

TEST_CASE("bd: the input order of the points does not matter", "[metrics][bd][fast]") {
  const std::vector<bd::RdPoint> test = {{90, 30.2, {}}, {180, 34.3, {}}, {360, 37.4, {}}, {720, 39.3, {}}};
  const auto sorted = bd::compute_bd(kAnchor, test, {});
  std::vector<bd::RdPoint> shuffled(kAnchor.rbegin(), kAnchor.rend());
  std::vector<bd::RdPoint> test_shuffled = {test[2], test[0], test[3], test[1]};
  const auto r = bd::compute_bd(shuffled, test_shuffled, {});
  REQUIRE(sorted.has_value());
  REQUIRE(r.has_value());
  CHECK(r.value().bd_rate_percent == sorted.value().bd_rate_percent);
  CHECK(r.value().bd_quality == sorted.value().bd_quality);
  CHECK(r.value().anchor.front().bitrate_kbps == 100.0);
}

TEST_CASE("bd: akima with fewer than five points still runs as akima and adds the VQ-BD-0002 warning",
          "[metrics][bd][fast]") {
  bd::BdOptions pchip;
  pchip.interpolator = bd::Interpolator::Pchip;
  bd::BdOptions akima;
  akima.interpolator = bd::Interpolator::Akima;
  const std::vector<bd::RdPoint> test = {{90, 30.2, {}}, {180, 34.3, {}}, {360, 37.4, {}}, {720, 39.3, {}}};
  const auto p = bd::compute_bd(kAnchor, test, pchip);
  const auto a = bd::compute_bd(kAnchor, test, akima);
  REQUIRE(p.has_value());
  REQUIRE(a.has_value());
  CHECK(a.value().interpolator == bd::Interpolator::Akima);
  CHECK(has_code(a.value(), "VQ-BD-0002"));
  CHECK(a.value().bd_rate_percent != p.value().bd_rate_percent);
  CHECK_FALSE(has_code(p.value(), "VQ-BD-0002"));
  // Five points: no warning.
  const std::vector<bd::RdPoint> five = {{100, 30, {}}, {200, 34, {}}, {400, 37, {}}, {800, 39, {}}, {1600, 40.5, {}}};
  CHECK_FALSE(has_code(bd::compute_bd(five, five, akima).value(), "VQ-BD-0002"));
}

TEST_CASE("bd: curves with disjoint bit-rate ranges give NaN bd_quality and a VQ-BD-0001 error diagnostic",
          "[metrics][bd][fast]") {
  // Same qualities, bit rates 1000 times apart: the BD-rate is defined (+99900 %), the BD-metric is not.
  std::vector<bd::RdPoint> far;
  far.reserve(kAnchor.size());
  for (const auto& p : kAnchor) {
    far.push_back({p.bitrate_kbps * 1000.0, p.quality, {}});
  }
  const auto r = bd::compute_bd(kAnchor, far, {});
  REQUIRE(r.has_value());
  CHECK(r.value().bd_rate_percent == Approx(99900.0).margin(1e-3));
  CHECK(std::isnan(r.value().bd_quality));
  REQUIRE(has_code(r.value(), "VQ-BD-0001"));
  CHECK(r.value().diagnostics.back().severity == 2);
}

TEST_CASE("bd: the FAU README example (libx265 presets) gives the oracle's values for all three interpolators",
          "[metrics][bd][fast]") {
  // Rates are listed from high to low there. The README prints no results; these are the oracle's
  // (bjontegaard 1.3.0, tests/oracles/run_bjontegaard.py, also in bd_cases.json as fau_readme_example).
  const std::vector<bd::RdPoint> anchor = {
      {9487.76, 40.037, {}}, {4593.60, 38.615, {}}, {2486.44, 36.845, {}}, {1358.24, 34.851, {}}};
  const std::vector<bd::RdPoint> test = {
      {9787.80, 40.121, {}}, {4469.00, 38.651, {}}, {2451.52, 36.970, {}}, {1356.24, 34.987, {}}};
  // The README prints `BD-Rate: {:.4f} %` and `BD-PSNR: {:.4f} dB`; these are the oracle's values at that precision.
  // Interpolator value, BD-rate %, BD-PSNR dB.
  const std::array<std::array<double, 3>, 3> want = {
      {{0.0, -4.4205, 0.1204}, {1.0, -4.4175, 0.1197}, {2.0, -4.4252, 0.1194}}};
  for (const auto& w : want) {
    bd::BdOptions opt;
    opt.interpolator = static_cast<bd::Interpolator>(static_cast<int>(w[0]));
    const auto r = bd::compute_bd(anchor, test, opt);
    REQUIRE(r.has_value());
    INFO(static_cast<int>(w[0]));
    CHECK(r.value().bd_rate_percent == Approx(w[1]).margin(5e-5).epsilon(0));
    CHECK(r.value().bd_quality == Approx(w[2]).margin(5e-5).epsilon(0));
  }
}

TEST_CASE("bd: range policy anchor extrapolates the test curve and adds VQ-BD-0004", "[metrics][bd][fast]") {
  // The test curve covers 32..38 dB only; the anchor 30..39.
  const std::vector<bd::RdPoint> test = {{150, 32, {}}, {250, 34, {}}, {350, 36, {}}, {500, 38, {}}};
  bd::BdOptions overlap;
  bd::BdOptions anchor;
  anchor.range = bd::RangeMode::Anchor;
  const auto o = bd::compute_bd(kAnchor, test, overlap);
  const auto a = bd::compute_bd(kAnchor, test, anchor);
  REQUIRE(o.has_value());
  REQUIRE(a.has_value());
  CHECK(o.value().overlap_low == 32.0);
  CHECK(o.value().overlap_high == 38.0);
  CHECK(a.value().overlap_low == 30.0);
  CHECK(a.value().overlap_high == 39.0);
  CHECK(has_code(a.value(), "VQ-BD-0004"));
  CHECK_FALSE(has_code(o.value(), "VQ-BD-0004"));
  CHECK(a.value().bd_rate_percent != o.value().bd_rate_percent);
}

TEST_CASE("bd: non-monotonic quality is rejected unless allowed (VQ-BD-0003)", "[metrics][bd][fast]") {
  const std::vector<bd::RdPoint> bumpy = {{100, 30, {}}, {200, 34, {}}, {400, 33.5, {}}, {800, 39, {}}, {1600, 41, {}}};
  const auto bad = bd::compute_bd(bumpy, kAnchor, {});
  REQUIRE_FALSE(bad.has_value());
  CHECK(bad.status() == OVT_E_INVALID_ARG);
  CHECK(bad.message().starts_with("VQ-BD-0003"));
  bd::BdOptions opt;
  opt.allow_non_monotonic = true;
  const auto ok = bd::compute_bd(bumpy, kAnchor, opt);
  REQUIRE(ok.has_value());
  CHECK(has_code(ok.value(), "VQ-BD-0003"));
}

TEST_CASE("bd: lower-is-better metrics are negated and bd_quality keeps the metric's sign", "[metrics][bd][fast]") {
  // A distance that falls with the rate; the same curves as higher-is-better qualities of the negated values.
  std::vector<bd::RdPoint> a;
  std::vector<bd::RdPoint> t;
  std::vector<bd::RdPoint> na;
  std::vector<bd::RdPoint> nt;
  for (const bd::RdPoint& p : kAnchor) {
    a.push_back({p.bitrate_kbps, 50.0 - p.quality, {}});
    t.push_back({p.bitrate_kbps * 0.9, 50.0 - p.quality - 0.2, {}});
    na.push_back({p.bitrate_kbps, p.quality - 50.0, {}});
    nt.push_back({p.bitrate_kbps * 0.9, p.quality - 50.0 + 0.2, {}});
  }
  bd::BdOptions lower;
  lower.lower_is_better = true;
  const auto r = bd::compute_bd(a, t, lower);
  const auto n = bd::compute_bd(na, nt, {});
  REQUIRE(r.has_value());
  REQUIRE(n.has_value());
  CHECK(r.value().bd_rate_percent == Approx(n.value().bd_rate_percent).margin(1e-12));
  CHECK(r.value().bd_quality == Approx(-n.value().bd_quality).margin(1e-12));
  CHECK(r.value().bd_quality < 0.0);  // the distance of the test is lower at equal rate
}

TEST_CASE("bd: bad points are OVT_E_INVALID_ARG", "[metrics][bd][fast]") {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  CHECK_FALSE(bd::compute_bd(std::vector<bd::RdPoint>{{100, 30, {}}, {200, nan, {}}}, kAnchor, {}).has_value());
  CHECK_FALSE(bd::compute_bd(std::vector<bd::RdPoint>{{0, 30, {}}, {200, 34, {}}}, kAnchor, {}).has_value());
  CHECK_FALSE(bd::compute_bd(std::vector<bd::RdPoint>{{100, 30, {}}, {100, 34, {}}}, kAnchor, {}).has_value());
  CHECK_FALSE(bd::compute_bd(std::vector<bd::RdPoint>{{100, 30, {}}}, kAnchor, {}).has_value());
  CHECK_FALSE(bd::compute_bd(std::vector<bd::RdPoint>{{100, 30, {}}, {200, 30, {}}}, kAnchor, {}).has_value());
}

TEST_CASE("bd: the overlap warning VQ-BD-0005 follows overlap_min_fraction", "[metrics][bd][fast]") {
  const std::vector<bd::RdPoint> test = {{150, 36, {}}, {250, 38, {}}, {350, 40, {}}, {500, 42, {}}};
  bd::BdOptions opt;
  opt.overlap_min_fraction = 0.5;
  const auto r = bd::compute_bd(kAnchor, test, opt);
  REQUIRE(r.has_value());
  CHECK(r.value().overlap_fraction == Approx(3.0 / 12.0));
  CHECK(has_code(r.value(), "VQ-BD-0005"));
  CHECK_FALSE(has_code(bd::compute_bd(kAnchor, test, {}).value(), "VQ-BD-0005"));
}

TEST_CASE("bd: compute_bd_json runs every test curve against the first", "[metrics][bd][fast]") {
  const std::string curves = R"([
    {"name":"anchor","points":[{"kbps":100,"q":30},{"kbps":200,"q":34},{"kbps":400,"q":37},{"kbps":800,"q":39}]},
    {"name":"t1","points":[{"kbps":90,"q":30},{"kbps":180,"q":34},{"kbps":360,"q":37},{"kbps":720,"q":39,"label":"crf=20"}]},
    {"name":"t2","points":[{"kbps":110,"q":30},{"kbps":220,"q":34},{"kbps":440,"q":37},{"kbps":880,"q":39}]}])";
  const auto r = bd::compute_bd_json(curves, R"({"interpolator":"cubic","range":"overlap"})");
  REQUIRE(r.has_value());
  REQUIRE(r.value().results.size() == 2);
  CHECK(r.value().names == std::vector<std::string>{"anchor", "t1", "t2"});
  CHECK(r.value().results[0].bd_rate_percent == Approx(-10.0).margin(1e-6));
  CHECK(r.value().results[1].bd_rate_percent == Approx(10.0).margin(1e-6));
  CHECK(r.value().results[0].interpolator == bd::Interpolator::Cubic);
  CHECK(r.value().results[0].test.back().label == "crf=20");

  // The default interpolator is pchip.
  const auto d = bd::compute_bd_json(curves, "");
  REQUIRE(d.has_value());
  CHECK(d.value().results[0].interpolator == bd::Interpolator::Pchip);
}

TEST_CASE("bd: compute_bd_json rejects malformed input with OVT_E_INVALID_ARG", "[metrics][bd][fast]") {
  const std::string one = R"([{"name":"a","points":[]}])";
  CHECK(bd::compute_bd_json(one, "").status() == OVT_E_INVALID_ARG);
  CHECK(bd::compute_bd_json("not json", "").status() == OVT_E_INVALID_ARG);
  CHECK(bd::compute_bd_json("{}", "").status() == OVT_E_INVALID_ARG);
  const std::string two = R"([{"name":"a","points":[{"kbps":1,"q":1},{"kbps":2,"q":2}]},
                              {"name":"b","points":[{"kbps":1,"q":1},{"kbps":2}]}])";
  CHECK(bd::compute_bd_json(two, "").status() == OVT_E_INVALID_ARG);
  const std::string ok = R"([{"name":"a","points":[{"kbps":1,"q":1},{"kbps":2,"q":2}]},
                             {"name":"b","points":[{"kbps":1,"q":1},{"kbps":2,"q":2}]}])";
  CHECK(bd::compute_bd_json(ok, R"({"interpolator":"spline"})").status() == OVT_E_INVALID_ARG);
  CHECK(bd::compute_bd_json(ok, R"({"range":"all"})").status() == OVT_E_INVALID_ARG);
  CHECK(bd::compute_bd_json(ok, R"({"interpolator":3})").status() == OVT_E_INVALID_ARG);
  CHECK(bd::compute_bd_json(ok, "[]").status() == OVT_E_INVALID_ARG);
  CHECK(bd::compute_bd_json(ok, "{}").has_value());
  // A failing pair names the curve.
  const std::string far = R"([{"name":"a","points":[{"kbps":1,"q":1},{"kbps":2,"q":2}]},
                              {"name":"far","points":[{"kbps":1,"q":5},{"kbps":2,"q":6}]}])";
  const auto r = bd::compute_bd_json(far, "");
  REQUIRE_FALSE(r.has_value());
  CHECK(r.message().find("far vs a: VQ-BD-0001") != std::string::npos);
}

TEST_CASE("bd: rate and pooled quality of a run", "[metrics][bd][fast]") {
  CHECK(bd::bitrate_kbps(1'250'000, 10.0) == Approx(1000.0));
  CHECK(std::isnan(bd::bitrate_kbps(1000, 0.0)));
  const std::array<double, 4> scores = {30.0, std::numeric_limits<double>::quiet_NaN(), 40.0, 50.0};
  CHECK(bd::pooled_quality(scores, "mean").value() == Approx(40.0));
  CHECK(bd::pooled_quality(scores, "harmonic").value() < 40.0);
  CHECK(bd::pooled_quality(scores, "median").status() == OVT_E_INVALID_ARG);
  CHECK(bd::pooled_quality(std::array<double, 1>{std::numeric_limits<double>::quiet_NaN()}, "mean").status() ==
        OVT_E_INVALID_ARG);
}
