// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Convex hull and encoding-ladder table (chapter 9 §9.8.5; WI-4.308). AT1 (the hull equals libaom's CalcBDRate.py on
// the convexhull_framework sample data) is a manual record, docs/acceptance/wi/WI-4.308.md (#2106); the brute-force
// comparison below is an extra check, not a replacement. AT2 is the ladder test.

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <nlohmann/json.hpp>
#include <random>
#include <string>
#include <vector>

#include "metrics/bd/convex_hull.h"

namespace {

namespace bd = ovt::metrics::bd;
using Catch::Approx;

bd::RdPoint pt(double kbps, double q, std::string label = {}) {
  return bd::RdPoint{kbps, q, std::move(label)};
}

// Three resolutions of a ladder; each curve rises with rate.
std::vector<bd::HullCurve> three_resolutions() {
  return {
      {"360p", {pt(150, 60, "a"), pt(300, 72, "b"), pt(600, 78, "c"), pt(1200, 80, "d")}},
      {"720p", {pt(400, 62, "e"), pt(800, 80, "f"), pt(1600, 90, "g"), pt(3200, 94, "h")}},
      {"1080p", {pt(1000, 70, "i"), pt(2000, 88, "j"), pt(4000, 96, "k"), pt(8000, 98, "l")}},
  };
}

// The x of the hull plane, for the oracle.
double plane_x(double kbps, bd::HullSpace s) {
  return s == bd::HullSpace::LogRate ? std::log10(kbps) : kbps;
}

// An oracle that shares no code with the monotone chain: a point is a hull vertex when no segment between two other
// points, one on each side in x, passes on or above it; then the list is cut at the best metric.
std::vector<std::pair<double, double>> brute_force(const std::vector<bd::RdPoint>& in, bd::HullSpace s) {
  std::vector<bd::RdPoint> best;  // one point per rate, the best metric
  for (const auto& p : in) {
    auto it =
        std::find_if(best.begin(), best.end(), [&](const bd::RdPoint& b) { return b.bitrate_kbps == p.bitrate_kbps; });
    if (it == best.end()) {
      best.push_back(p);
    } else if (p.quality > it->quality) {
      *it = p;
    }
  }
  std::sort(best.begin(), best.end(), [](const auto& a, const auto& b) { return a.bitrate_kbps < b.bitrate_kbps; });
  std::vector<std::pair<double, double>> out;
  for (size_t i = 0; i < best.size(); ++i) {
    bool vertex = true;
    const double px = plane_x(best[i].bitrate_kbps, s);
    for (size_t a = 0; a < i && vertex; ++a) {
      for (size_t b = i + 1; b < best.size() && vertex; ++b) {
        const double ax = plane_x(best[a].bitrate_kbps, s);
        const double bx = plane_x(best[b].bitrate_kbps, s);
        const double y = best[a].quality + ((best[b].quality - best[a].quality) * (px - ax) / (bx - ax));
        if (y >= best[i].quality) {
          vertex = false;
        }
      }
    }
    if (vertex) {
      out.emplace_back(best[i].bitrate_kbps, best[i].quality);
    }
  }
  size_t top = 0;
  for (size_t i = 1; i < out.size(); ++i) {
    if (out[i].second > out[top].second) {
      top = i;
    }
  }
  out.resize(top + 1);
  return out;
}

}  // namespace

TEST_CASE("hull: points keep their source curve and label, in increasing rate", "[metrics][hull][fast]") {
  const auto curves = three_resolutions();
  const auto hull = bd::compute_hull(curves, {});
  REQUIRE(hull.has_value());
  REQUIRE_FALSE(hull.value().empty());
  for (size_t i = 1; i < hull.value().size(); ++i) {
    CHECK(hull.value()[i].bitrate_kbps > hull.value()[i - 1].bitrate_kbps);
  }
  // 150/60 starts the hull; 98 at 8000 ends it; the 720p point g (1600, 90) is on it.
  CHECK(hull.value().front().curve == "360p");
  CHECK(hull.value().front().label == "a");
  CHECK(
      std::any_of(hull.value().begin(), hull.value().end(), [](const bd::HullPoint& p) { return p.curve == "720p"; }));
  CHECK(hull.value().back().curve == "1080p");
  CHECK(hull.value().back().label == "l");
}

TEST_CASE("hull: the chain matches an independent brute-force hull in both planes", "[metrics][hull][fast]") {
  std::seed_seq seed{2026, 12, 31};
  std::mt19937 rng(seed);
  for (const auto space : {bd::HullSpace::LogRate, bd::HullSpace::LinearRate}) {
    for (int round = 0; round < 40; ++round) {
      std::vector<bd::RdPoint> flat;
      bd::HullCurve curve{"c", {}};
      const int n = 3 + static_cast<int>(rng() % 20);
      flat.reserve(static_cast<size_t>(n));
      for (int i = 0; i < n; ++i) {
        // Rates on a coarse grid so that equal rates occur; qualities on a grid so that collinear points occur.
        flat.push_back(pt(100.0 * static_cast<double>(1 + (rng() % 30)), static_cast<double>(rng() % 50)));
      }
      curve.points = flat;
      const auto hull = bd::compute_hull(std::vector<bd::HullCurve>{curve}, bd::HullOptions{space, false});
      REQUIRE(hull.has_value());
      const auto expect = brute_force(flat, space);
      // The brute force keeps no collinear point only when it is strictly below a segment; both drop collinear ones.
      REQUIRE(hull.value().size() == expect.size());
      for (size_t i = 0; i < expect.size(); ++i) {
        CHECK(hull.value()[i].bitrate_kbps == expect[i].first);
        CHECK(hull.value()[i].quality == expect[i].second);
      }
    }
  }
}

TEST_CASE("hull: linear_rate and log_rate pick different points for the same data", "[metrics][hull][fast]") {
  // In log10(rate) the middle point (1000, 4) lies below the line from (10, 0) to (100000, 10), which is 5 there; in
  // linear rate the same line is about 0.1 at 1000, so the point is above it.
  const std::vector<bd::HullCurve> curves{{"c", {pt(10, 0), pt(1000, 4), pt(100000, 10)}}};
  const auto log_hull = bd::compute_hull(curves, bd::HullOptions{bd::HullSpace::LogRate, false});
  const auto lin_hull = bd::compute_hull(curves, bd::HullOptions{bd::HullSpace::LinearRate, false});
  REQUIRE(log_hull.has_value());
  REQUIRE(lin_hull.has_value());
  CHECK(log_hull.value().size() == 2);
  CHECK(lin_hull.value().size() == 3);
}

TEST_CASE("hull: equal rate keeps the higher metric, across curves too", "[metrics][hull][fast]") {
  const std::vector<bd::HullCurve> curves{{"A", {pt(500, 70, "lo"), pt(1000, 80)}},
                                          {"B", {pt(500, 75, "hi"), pt(2000, 90)}}};
  const auto hull = bd::compute_hull(curves, {});
  REQUIRE(hull.has_value());
  REQUIRE(hull.value().size() >= 2);
  CHECK(hull.value().front().curve == "B");
  CHECK(hull.value().front().label == "hi");
  CHECK(hull.value().front().quality == Approx(75));
}

TEST_CASE("hull: points where quality falls as rate rises end the hull", "[metrics][hull][fast]") {
  // (4000, 90) is the best; (8000, 85) costs more for less and is not a hull point (#2106).
  const std::vector<bd::HullCurve> curves{{"c", {pt(1000, 70), pt(2000, 85), pt(4000, 90), pt(8000, 85)}}};
  const auto hull = bd::compute_hull(curves, {});
  REQUIRE(hull.has_value());
  CHECK(hull.value().back().bitrate_kbps == Approx(4000));
  for (const auto& p : hull.value()) {
    CHECK(p.bitrate_kbps <= 4000);
  }
  const std::vector<double> targets{16000};
  const auto ladder = bd::build_ladder(hull.value(), targets, {});
  REQUIRE(ladder.has_value());
  REQUIRE(ladder.value()[0].point.has_value());
  CHECK(ladder.value()[0].point->quality == Approx(90));
}

TEST_CASE("hull: a lower-is-better metric gives the hull nearest zero", "[metrics][hull][fast]") {
  // A distance: smaller is better, so 8 at 4000 is the end of the hull and values keep their sign.
  const std::vector<bd::HullCurve> curves{{"c", {pt(1000, 30), pt(2000, 15), pt(4000, 8), pt(8000, 12)}}};
  const auto hull = bd::compute_hull(curves, bd::HullOptions{bd::HullSpace::LogRate, true});
  REQUIRE(hull.has_value());
  CHECK(hull.value().back().bitrate_kbps == Approx(4000));
  CHECK(hull.value().back().quality == Approx(8));
  const std::vector<double> targets{3000};
  const auto ladder = bd::build_ladder(hull.value(), targets, bd::HullOptions{bd::HullSpace::LogRate, true});
  REQUIRE(ladder.has_value());
  REQUIRE(ladder.value()[0].point.has_value());
  CHECK(ladder.value()[0].point->quality == Approx(15));
}

TEST_CASE("hull: degenerate inputs", "[metrics][hull][fast]") {
  SECTION("one point is the hull") {
    const auto hull = bd::compute_hull(std::vector<bd::HullCurve>{{"c", {pt(500, 70)}}}, {});
    REQUIRE(hull.has_value());
    CHECK(hull.value().size() == 1);
  }
  SECTION("collinear points keep only the ends, in linear rate") {
    const auto hull = bd::compute_hull(std::vector<bd::HullCurve>{{"c", {pt(100, 10), pt(200, 20), pt(300, 30)}}},
                                       bd::HullOptions{bd::HullSpace::LinearRate, false});
    REQUIRE(hull.has_value());
    REQUIRE(hull.value().size() == 2);
    CHECK(hull.value().front().bitrate_kbps == Approx(100));
    CHECK(hull.value().back().bitrate_kbps == Approx(300));
  }
  SECTION("no points is an error") {
    CHECK_FALSE(bd::compute_hull(std::vector<bd::HullCurve>{}, {}).has_value());
    CHECK_FALSE(bd::compute_hull(std::vector<bd::HullCurve>{{"c", {}}}, {}).has_value());
  }
}

TEST_CASE("hull: non-finite values and rates <= 0 are rejected, naming the curve and point", "[metrics][hull][fast]") {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double inf = std::numeric_limits<double>::infinity();
  const std::vector<std::vector<bd::RdPoint>> bad = {
      {pt(500, 70), pt(0, 80)},   {pt(500, 70), pt(-100, 80)}, {pt(500, 70), pt(nan, 80)},
      {pt(500, 70), pt(inf, 80)}, {pt(500, 70), pt(900, nan)}, {pt(500, 70), pt(900, -inf)},
  };
  for (const auto& points : bad) {
    const auto hull = bd::compute_hull(std::vector<bd::HullCurve>{{"curveX", points}}, {});
    REQUIRE_FALSE(hull.has_value());
    CHECK(hull.status() == OVT_E_INVALID_ARG);
    CHECK(hull.message().find("curveX") != std::string::npos);
    CHECK(hull.message().find("point 1") != std::string::npos);
  }
  const auto good = bd::compute_hull(std::vector<bd::HullCurve>{{"c", {pt(500, 70)}}}, {});
  REQUIRE(good.has_value());
  for (const double t : {0.0, -5.0, nan, inf}) {
    const std::vector<double> targets{t};
    CHECK_FALSE(bd::build_ladder(good.value(), targets, {}).has_value());
  }
}

TEST_CASE("ladder: the max-metric hull point with rate <= each target (WI-4.308 AT2)", "[metrics][hull][fast]") {
  const auto hull = bd::compute_hull(three_resolutions(), {});
  REQUIRE(hull.has_value());
  const std::vector<double> targets{500, 1000, 2000};
  const auto ladder = bd::build_ladder(hull.value(), targets, {});
  REQUIRE(ladder.has_value());
  REQUIRE(ladder.value().size() == 3);
  // The best hull point at or below each target, found by scanning every point of every curve and then checking that
  // it is a hull point.
  for (const auto& row : ladder.value()) {
    REQUIRE(row.point.has_value());
    CHECK(row.point->bitrate_kbps <= row.target_kbps);
    for (const auto& h : hull.value()) {
      if (h.bitrate_kbps <= row.target_kbps) {
        CHECK(h.quality <= row.point->quality);
      }
    }
  }
  // The hull in log10(rate), checked by hand, is a (150, 60), b (300, 72), g (1600, 90), k (4000, 96), l (8000, 98):
  // the 720p point f (800, 80) lies below the chord from b to g and the 1080p point j (2000, 88) below the chord from g
  // to k. So 500 and 1000 both give b, and 2000 gives g.
  REQUIRE(hull.value().size() == 5);
  CHECK(ladder.value()[0].point->curve == "360p");
  CHECK(ladder.value()[0].point->label == "b");
  CHECK(ladder.value()[1].point->curve == "360p");
  CHECK(ladder.value()[1].point->label == "b");
  CHECK(ladder.value()[2].point->curve == "720p");
  CHECK(ladder.value()[2].point->label == "g");
}

TEST_CASE("ladder: a target below the lowest rate is an empty row", "[metrics][hull][fast]") {
  const auto hull = bd::compute_hull(three_resolutions(), {});
  REQUIRE(hull.has_value());
  const std::vector<double> targets{100, 150};
  const auto ladder = bd::build_ladder(hull.value(), targets, {});
  REQUIRE(ladder.has_value());
  CHECK_FALSE(ladder.value()[0].point.has_value());
  REQUIRE(ladder.value()[1].point.has_value());
  CHECK(ladder.value()[1].point->label == "a");
}

TEST_CASE("ladder: CSV and JSON tables", "[metrics][hull][fast]") {
  const auto hull = bd::compute_hull(std::vector<bd::HullCurve>{{"a,b", {pt(500, 70, "x\"y"), pt(1000, 80)}}}, {});
  REQUIRE(hull.has_value());
  const std::vector<double> targets{400, 600};
  const auto ladder = bd::build_ladder(hull.value(), targets, {});
  REQUIRE(ladder.has_value());
  const std::string csv = bd::ladder_csv(ladder.value());
  CHECK(csv ==
        "target_kbps,curve,label,bitrate_kbps,quality\r\n"
        "400.000000,,,,\r\n"
        "600.000000,\"a,b\",\"x\"\"y\",500.000000,70.000000\r\n");
  const auto json = nlohmann::json::parse(bd::ladder_json(ladder.value()));
  REQUIRE(json.at("ladder").size() == 2);
  for (const auto& row : json["ladder"]) {
    CHECK(row.size() == 5);
    CHECK_FALSE(row.contains("point"));
  }
  for (const char* key : {"curve", "label", "bitrate_kbps", "quality"}) {
    CHECK(json["ladder"][0].at(key).is_null());
  }
  CHECK(json["ladder"][0].at("target_kbps").get<double>() == Approx(400));
  CHECK(json["ladder"][1].at("curve") == "a,b");
  CHECK(json["ladder"][1].at("bitrate_kbps").get<double>() == Approx(500));
}

// WI-4.308 acceptance test 1, run by hand (docs/acceptance/wi/WI-4.308.md): the hull in linear_rate mode of the libaom
// convexhull_framework sample data equals the hull that its CalcBDRate.py computes. The reference file is
//   {"space": "linear_rate", "curves": [{"name": "...", "points": [[kbps, quality], ...]}, ...],
//    "hull": [[kbps, quality], ...]}
// with the hull in increasing rate, written by the script's own code (patches/wi-4.308/run.md).
//   OVT_HULL_REF_JSON=ref.json ovt_tests_metrics "[manual][hull]"
TEST_CASE("hull: linear_rate equals the CalcBDRate.py hull of the libaom sample data", "[.][manual][metrics][hull]") {
  const char* const ref_env = std::getenv("OVT_HULL_REF_JSON");  // NOLINT(concurrency-mt-unsafe)
  if (ref_env == nullptr) {
    SKIP("set OVT_HULL_REF_JSON");
  }
  std::ifstream in{std::filesystem::path(ref_env)};
  REQUIRE(in);
  const auto ref = nlohmann::json::parse(in);
  std::vector<bd::HullCurve> curves;
  for (const auto& c : ref.at("curves")) {
    bd::HullCurve curve{c.at("name").get<std::string>(), {}};
    for (const auto& p : c.at("points")) {
      curve.points.push_back(pt(p.at(0).get<double>(), p.at(1).get<double>()));
    }
    curves.push_back(std::move(curve));
  }
  const auto hull = bd::compute_hull(curves, bd::HullOptions{bd::HullSpace::LinearRate, false});
  REQUIRE(hull.has_value());
  const auto& want = ref.at("hull");
  (void)std::printf("OVT hull %zu points, reference %zu points\n", hull.value().size(), want.size());
  REQUIRE(hull.value().size() == want.size());
  for (size_t i = 0; i < want.size(); ++i) {
    CHECK(hull.value()[i].bitrate_kbps == Approx(want[i].at(0).get<double>()).epsilon(1e-9));
    CHECK(hull.value()[i].quality == Approx(want[i].at(1).get<double>()).epsilon(1e-9));
  }
}
