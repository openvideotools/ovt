// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// BD-rate and BD-metric (chapter 9 §9.8.4, FR-VQ-017; WI-3.313). The interpolators are in cubic.cpp, pchip.cpp and
// akima.cpp; this file sorts and checks the curves, applies the range policy, integrates in log10(rate) and
// parses the JSON form of ovt_metrics_bd.
//
// Reference: the FAU-LMS `bjontegaard` package (BSD-3-Clause), used as the oracle (tests/oracles/run_bjontegaard.py)
// and not as a source: the maths is written here from the definitions of §9.8.4.

#include "metrics/bd/bjontegaard.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <nlohmann/json.hpp>
#include <numeric>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "metrics/bd/curve.h"
#include "metrics/pool/pooling.h"

namespace ovt::metrics::bd {

namespace {

using nlohmann::json;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

std::string format_double(double v) {
  return std::to_string(v);
}

BdDiagnostic diag(std::string code, uint8_t severity, std::string message) {
  return BdDiagnostic{std::move(code), severity, std::move(message)};
}

// A curve with its points checked, sorted by bit rate and the quality sign flipped for lower-is-better metrics.
struct Prepared {
  std::vector<RdPoint> points;   // sorted by bit rate, the metric's own sign
  std::vector<double> rate_log;  // log10(kbps), increasing
  std::vector<double> quality;   // sign applied (higher is better)
  bool monotonic = true;
};

Result<Prepared> prepare(std::span<const RdPoint> in, std::string_view name, const BdOptions& options) {
  const size_t need = options.interpolator == Interpolator::Cubic ? 4 : 2;
  if (in.size() < need) {
    return Result<Prepared>::error(OVT_E_INVALID_ARG,
                                   "VQ-BD-0002: " + std::string(name) + ": " + std::to_string(in.size()) + " points; " +
                                       (need == 4 ? "cubic" : "the interpolator") + " needs " + std::to_string(need));
  }
  Prepared p;
  p.points.assign(in.begin(), in.end());
  for (const RdPoint& pt : p.points) {
    if (!std::isfinite(pt.bitrate_kbps) || !std::isfinite(pt.quality) || pt.bitrate_kbps <= 0.0) {
      return Result<Prepared>::error(OVT_E_INVALID_ARG,
                                     std::string(name) + ": bit rate must be finite and positive and quality finite");
    }
  }
  std::stable_sort(p.points.begin(), p.points.end(),
                   [](const RdPoint& a, const RdPoint& b) { return a.bitrate_kbps < b.bitrate_kbps; });
  const double sign = options.lower_is_better ? -1.0 : 1.0;
  for (size_t i = 0; i < p.points.size(); ++i) {
    if (i > 0 && p.points[i].bitrate_kbps == p.points[i - 1].bitrate_kbps) {
      return Result<Prepared>::error(
          OVT_E_INVALID_ARG, std::string(name) + ": duplicate bit rate " + format_double(p.points[i].bitrate_kbps));
    }
    p.rate_log.push_back(std::log10(p.points[i].bitrate_kbps));
    p.quality.push_back(sign * p.points[i].quality);
    if (i > 0 && p.quality[i] <= p.quality[i - 1]) {
      p.monotonic = false;
    }
  }
  return Result<Prepared>::ok(std::move(p));
}

// make_cubic / make_pchip / make_akima over x and y.
PiecewiseCubic build(Interpolator which, std::span<const double> x, std::span<const double> y) {
  switch (which) {
    case Interpolator::Cubic:
      return make_cubic(x, y);
    case Interpolator::Akima:
      return make_akima(x, y);
    case Interpolator::Pchip:
      break;
  }
  return make_pchip(x, y);
}

// (∫ test − ∫ anchor) / (hi − lo), the average difference of two curves over [lo, hi].
double average_difference(const PiecewiseCubic& anchor, const PiecewiseCubic& test, double lo, double hi) noexcept {
  return (test.integrate(lo, hi) - anchor.integrate(lo, hi)) / (hi - lo);
}

struct Axes {
  std::vector<double> x;
  std::vector<double> y;
};

// The rate integral's curve: log10(rate) as a function of quality, sorted by quality.
Result<Axes> rate_over_quality(const Prepared& p, std::string_view name) {
  std::vector<size_t> order(p.quality.size());
  std::iota(order.begin(), order.end(), size_t{0});
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return p.quality[a] < p.quality[b]; });
  Axes ax;
  for (const size_t i : order) {
    if (!ax.x.empty() && p.quality[i] == ax.x.back()) {
      return Result<Axes>::error(OVT_E_INVALID_ARG,
                                 std::string(name) + ": duplicate quality " + format_double(p.quality[i]));
    }
    ax.x.push_back(p.quality[i]);
    ax.y.push_back(p.rate_log[i]);
  }
  return Result<Axes>::ok(std::move(ax));
}

std::string range_text(double lo, double hi) {
  return "[" + format_double(lo) + "," + format_double(hi) + "]";
}

}  // namespace

namespace {

// §9.8.4 step 1: Akima is run as Akima with fewer than five points too (its end slopes are extrapolated); the
// warning names the curve.
// SPEC-ASSUMPTION(#2030): ruled by Reviewer C (chapter 4 FR-VQ-017 wins over the PCHIP fallback of step 1).
void note_short_akima(const Prepared& curve, const char* name, BdResult& out) {
  if (curve.points.size() < 5) {
    out.diagnostics.push_back(diag("VQ-BD-0002", 1,
                                   std::string(name) + ": " + std::to_string(curve.points.size()) +
                                       " points; akima needs 5; using akima with extrapolated end slopes"));
  }
}

// VQ-BD-0003: the error, or with `allow_non_monotonic` a warning per curve.
Result<void> check_monotonic(const Prepared& a, const Prepared& t, const BdOptions& options, BdResult& out) {
  if (a.monotonic && t.monotonic) {
    return Result<void>::ok();
  }
  if (!options.allow_non_monotonic) {
    return Result<void>::error(OVT_E_INVALID_ARG, std::string("VQ-BD-0003: ") + (a.monotonic ? "test" : "anchor") +
                                                      ": quality is not monotonic in bitrate");
  }
  if (!a.monotonic) {
    out.diagnostics.push_back(diag("VQ-BD-0003", 1, "anchor: quality is not monotonic in bitrate"));
  }
  if (!t.monotonic) {
    out.diagnostics.push_back(diag("VQ-BD-0003", 1, "test: quality is not monotonic in bitrate"));
  }
  return Result<void>::ok();
}

// BD-rate: log10(rate) as a function of quality, averaged over the quality range of the policy (steps 3 and 5).
Result<void> bd_rate_part(const Prepared& a, const Prepared& t, const BdOptions& options, BdResult& out) {
  auto ra = rate_over_quality(a, "anchor");
  if (!ra) {
    return Result<void>::error(ra.status(), ra.message());
  }
  auto rt = rate_over_quality(t, "test");
  if (!rt) {
    return Result<void>::error(rt.status(), rt.message());
  }
  const double a_min = ra.value().x.front();
  const double a_max = ra.value().x.back();
  const double t_min = rt.value().x.front();
  const double t_max = rt.value().x.back();
  const double q_lo = std::max(a_min, t_min);
  const double q_hi = std::min(a_max, t_max);
  if (q_hi <= q_lo) {
    return Result<void>::error(OVT_E_INVALID_ARG, "VQ-BD-0001: RD curves do not overlap: anchor quality " +
                                                      range_text(a_min, a_max) + ", test " + range_text(t_min, t_max));
  }
  out.overlap_fraction = (q_hi - q_lo) / (std::max(a_max, t_max) - std::min(a_min, t_min));
  if (options.overlap_min_fraction > 0.0 && out.overlap_fraction < options.overlap_min_fraction) {
    out.diagnostics.push_back(diag("VQ-BD-0005", 1,
                                   "overlap fraction " + format_double(out.overlap_fraction) + " below " +
                                       format_double(options.overlap_min_fraction)));
  }
  double lo = q_lo;
  double hi = q_hi;
  if (options.range == RangeMode::Anchor) {
    lo = a_min;
    hi = a_max;
    out.diagnostics.push_back(
        diag("VQ-BD-0004", 1, "range_mode = anchor: test curve extrapolated over " + range_text(lo, hi)));
  }
  out.overlap_low = options.lower_is_better ? -hi : lo;
  out.overlap_high = options.lower_is_better ? -lo : hi;
  const PiecewiseCubic fa = build(out.interpolator, ra.value().x, ra.value().y);
  const PiecewiseCubic ft = build(out.interpolator, rt.value().x, rt.value().y);
  out.bd_rate_percent = (std::pow(10.0, average_difference(fa, ft, lo, hi)) - 1.0) * 100.0;
  return Result<void>::ok();
}

// BD-metric: quality as a function of log10(rate), averaged over the rate range of the policy (step 4).
void bd_quality_part(const Prepared& a, const Prepared& t, const BdOptions& options, BdResult& out) {
  double lo = std::max(a.rate_log.front(), t.rate_log.front());
  double hi = std::min(a.rate_log.back(), t.rate_log.back());
  if (options.range == RangeMode::Anchor) {
    lo = a.rate_log.front();
    hi = a.rate_log.back();
  }
  out.log_rate_low = lo;
  out.log_rate_high = hi;
  if (hi <= lo) {
    out.bd_quality = kNaN;
    out.diagnostics.push_back(diag("VQ-BD-0001", 2, "bit-rate ranges do not overlap: bd_quality not computed"));
    return;
  }
  const PiecewiseCubic ga = build(out.interpolator, a.rate_log, a.quality);
  const PiecewiseCubic gt = build(out.interpolator, t.rate_log, t.quality);
  const double delta = average_difference(ga, gt, lo, hi);
  out.bd_quality = options.lower_is_better ? -delta : delta;
}

}  // namespace

Result<BdResult> compute_bd(std::span<const RdPoint> anchor, std::span<const RdPoint> test, const BdOptions& options) {
  BdResult out;
  out.range = options.range;
  out.interpolator = options.interpolator;

  auto pa = prepare(anchor, "anchor", options);
  if (!pa) {
    return Result<BdResult>::error(pa.status(), pa.message());
  }
  auto pt = prepare(test, "test", options);
  if (!pt) {
    return Result<BdResult>::error(pt.status(), pt.message());
  }
  Prepared& a = pa.value();
  Prepared& t = pt.value();
  if (options.interpolator == Interpolator::Akima) {
    note_short_akima(a, "anchor", out);
    note_short_akima(t, "test", out);
  }
  if (auto mono = check_monotonic(a, t, options, out); !mono) {
    return Result<BdResult>::error(mono.status(), mono.message());
  }
  if (auto rate = bd_rate_part(a, t, options, out); !rate) {
    return Result<BdResult>::error(rate.status(), rate.message());
  }
  bd_quality_part(a, t, options, out);
  out.anchor = std::move(a.points);
  out.test = std::move(t.points);
  return Result<BdResult>::ok(std::move(out));
}

namespace {

Result<std::vector<RdPoint>> parse_points(const json& curve, size_t index) {
  const std::string where = "curve " + std::to_string(index);
  const auto it = curve.find("points");
  if (it == curve.end() || !it->is_array()) {
    return Result<std::vector<RdPoint>>::error(OVT_E_INVALID_ARG, where + R"(: "points" must be an array)");
  }
  std::vector<RdPoint> pts;
  for (const json& p : *it) {
    if (!p.is_object()) {
      return Result<std::vector<RdPoint>>::error(OVT_E_INVALID_ARG, where + ": a point must be an object");
    }
    RdPoint pt;
    const auto kbps = p.contains("kbps") ? p.find("kbps") : p.find("bitrate_kbps");
    const auto q = p.contains("q") ? p.find("q") : p.find("quality");
    if (kbps == p.end() || q == p.end() || !kbps->is_number() || !q->is_number()) {
      return Result<std::vector<RdPoint>>::error(OVT_E_INVALID_ARG,
                                                 where + R"(: a point needs numeric "kbps" and "q")");
    }
    pt.bitrate_kbps = kbps->get<double>();
    pt.quality = q->get<double>();
    if (const auto label = p.find("label"); label != p.end() && label->is_string()) {
      pt.label = label->get<std::string>();
    }
    pts.push_back(std::move(pt));
  }
  return Result<std::vector<RdPoint>>::ok(std::move(pts));
}

Result<BdOptions> parse_options(std::string_view text) {
  BdOptions o;
  if (text.empty()) {
    return Result<BdOptions>::ok(o);
  }
  json doc;
  try {
    doc = json::parse(text);
  } catch (const json::exception& e) {
    return Result<BdOptions>::error(OVT_E_INVALID_ARG, std::string("options_json: ") + e.what());
  }
  if (!doc.is_object()) {
    return Result<BdOptions>::error(OVT_E_INVALID_ARG, "options_json must be an object");
  }
  try {
    if (const auto it = doc.find("interpolator"); it != doc.end()) {
      const std::string v = it->get<std::string>();
      if (v == "cubic") {
        o.interpolator = Interpolator::Cubic;
      } else if (v == "pchip") {
        o.interpolator = Interpolator::Pchip;
      } else if (v == "akima") {
        o.interpolator = Interpolator::Akima;
      } else {
        return Result<BdOptions>::error(OVT_E_INVALID_ARG, "options_json: unknown interpolator '" + v + "'");
      }
    }
    if (const auto it = doc.find("range"); it != doc.end()) {
      const std::string v = it->get<std::string>();
      if (v == "overlap") {
        o.range = RangeMode::Overlap;
      } else if (v == "anchor") {
        o.range = RangeMode::Anchor;
      } else {
        return Result<BdOptions>::error(OVT_E_INVALID_ARG, "options_json: unknown range '" + v + "'");
      }
    }
    if (const auto it = doc.find("allow_non_monotonic"); it != doc.end()) {
      o.allow_non_monotonic = it->get<bool>();
    }
    if (const auto it = doc.find("overlap_min_fraction"); it != doc.end()) {
      o.overlap_min_fraction = it->get<double>();
    }
    if (const auto it = doc.find("lower_is_better"); it != doc.end()) {
      o.lower_is_better = it->get<bool>();
    }
  } catch (const json::exception& e) {
    return Result<BdOptions>::error(OVT_E_INVALID_ARG, std::string("options_json: ") + e.what());
  }
  return Result<BdOptions>::ok(o);
}

}  // namespace

Result<BdBatch> compute_bd_json(std::string_view curves_json, std::string_view options_json) {
  auto options = parse_options(options_json);
  if (!options) {
    return Result<BdBatch>::error(options.status(), options.message());
  }
  json doc;
  try {
    doc = json::parse(curves_json);
  } catch (const json::exception& e) {
    return Result<BdBatch>::error(OVT_E_INVALID_ARG, std::string("curves_json: ") + e.what());
  }
  if (!doc.is_array() || doc.size() < 2) {
    return Result<BdBatch>::error(OVT_E_INVALID_ARG, "curves_json must be an array of at least two curves");
  }
  std::vector<std::vector<RdPoint>> curves;
  BdBatch batch;
  for (size_t i = 0; i < doc.size(); ++i) {
    const json& c = doc[i];
    if (!c.is_object()) {
      return Result<BdBatch>::error(OVT_E_INVALID_ARG, "curve " + std::to_string(i) + " must be an object");
    }
    const auto name = c.find("name");
    batch.names.push_back(name != c.end() && name->is_string() ? name->get<std::string>()
                                                               : "curve" + std::to_string(i));
    auto pts = parse_points(c, i);
    if (!pts) {
      return Result<BdBatch>::error(pts.status(), pts.message());
    }
    curves.push_back(std::move(pts).value());
  }
  for (size_t i = 1; i < curves.size(); ++i) {
    auto r = compute_bd(curves[0], curves[i], options.value());
    if (!r) {
      return Result<BdBatch>::error(r.status(), batch.names[i] + " vs " + batch.names[0] + ": " + r.message());
    }
    batch.results.push_back(std::move(r).value());
  }
  return Result<BdBatch>::ok(std::move(batch));
}

double bitrate_kbps(uint64_t size_bytes, double duration_seconds) noexcept {
  if (!(duration_seconds > 0.0)) {
    return kNaN;
  }
  return static_cast<double>(size_bytes) * 8.0 / duration_seconds / 1000.0;
}

Result<double> pooled_quality(std::span<const double> frame_scores, std::string_view pooling) {
  std::vector<double> v;
  for (const double s : frame_scores) {
    if (std::isfinite(s)) {
      v.push_back(s);
    }
  }
  if (v.empty()) {
    return Result<double>::error(OVT_E_INVALID_ARG, "no finite frame score to pool");
  }
  if (pooling == "mean") {
    return Result<double>::ok(pool::mean(v));
  }
  if (pooling == "harmonic") {
    return Result<double>::ok(pool::harmonic_mean(v));
  }
  return Result<double>::error(OVT_E_INVALID_ARG, "unknown pooling '" + std::string(pooling) + "' (mean|harmonic)");
}

}  // namespace ovt::metrics::bd
