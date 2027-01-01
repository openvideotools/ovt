// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Upper convex hull of several RD curves and the encoding-ladder table (chapter 9 §9.8.5, WI-4.308).
//
// The hull is Andrew's monotone chain (A. M. Andrew, "Another efficient algorithm for convex hulls in two
// dimensions", Information Processing Letters 9(5), 1979), upper chain only: the points are sorted by x, and a point
// is dropped from the chain while it lies on or below the line from its predecessor to the new point. It is written
// from that published description. libaom's convexhull_framework `CalcBDRate.py` is only the oracle of the golden
// comparison (docs/acceptance/wi/WI-4.308.md) and was not read to write this.
//
// Chapter 9 §9.8.5 (accepted spec-question #2106): the hull ends at the best metric (points with a worse metric at a
// higher rate are not hull points), and a non-finite value or a rate <= 0 is OVT_E_INVALID_ARG.

#include "metrics/bd/convex_hull.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace ovt::metrics::bd {

namespace {

struct Pt {
  double x = 0.0;     // the hull plane's abscissa
  double y = 0.0;     // the metric, sign flipped for lower-is-better
  size_t source = 0;  // index into the flat list of HullPoints
};

std::string number(double v) {
  return std::to_string(v);
}

// The cross product of (b - a) and (c - a): > 0 for a left turn, < 0 for a right turn.
double cross(const Pt& a, const Pt& b, const Pt& c) {
  return ((b.x - a.x) * (c.y - a.y)) - ((b.y - a.y) * (c.x - a.x));
}

std::string csv_field(const std::string& s) {
  if (s.find_first_of(",\"\r\n") == std::string::npos) {
    return s;
  }
  std::string out = "\"";
  for (const char c : s) {
    if (c == '"') {
      out += '"';
    }
    out += c;
  }
  out += '"';
  return out;
}

std::string fixed6(double v) {
  std::string out(48, '\0');
  const int n = std::snprintf(out.data(), out.size(), "%.6f", v);
  out.resize(n > 0 ? static_cast<size_t>(n) : 0);
  return out;
}

}  // namespace

namespace {

// Every point of every curve, checked.
Result<std::vector<HullPoint>> collect_points(std::span<const HullCurve> curves) {
  std::vector<HullPoint> all;
  for (const auto& curve : curves) {
    for (size_t i = 0; i < curve.points.size(); ++i) {
      const RdPoint& p = curve.points[i];
      if (!std::isfinite(p.bitrate_kbps) || !std::isfinite(p.quality) || p.bitrate_kbps <= 0.0) {
        return Result<std::vector<HullPoint>>::error(
            OVT_E_INVALID_ARG, "curve '" + curve.name + "' point " + std::to_string(i) + ": bit rate " +
                                   number(p.bitrate_kbps) + " and quality " + number(p.quality) +
                                   " must be finite and the bit rate greater than 0");
      }
      all.push_back(HullPoint{curve.name, p.label, p.bitrate_kbps, p.quality});
    }
  }
  if (all.empty()) {
    return Result<std::vector<HullPoint>>::error(OVT_E_INVALID_ARG, "no RD points");
  }
  return Result<std::vector<HullPoint>>::ok(std::move(all));
}

}  // namespace

Result<std::vector<HullPoint>> compute_hull(std::span<const HullCurve> curves, const HullOptions& options) {
  const double sign = options.lower_is_better ? -1.0 : 1.0;
  auto collected = collect_points(curves);
  if (!collected.has_value()) {
    return collected;
  }
  const std::vector<HullPoint>& all = collected.value();

  std::vector<Pt> pts;
  pts.reserve(all.size());
  for (size_t i = 0; i < all.size(); ++i) {
    const double x = options.space == HullSpace::LogRate ? std::log10(all[i].bitrate_kbps) : all[i].bitrate_kbps;
    pts.push_back(Pt{x, sign * all[i].quality, i});
  }
  // By rate, the better metric first at equal rate; the stable sort keeps the input order for identical points.
  std::stable_sort(pts.begin(), pts.end(), [&](const Pt& a, const Pt& b) {
    const double ra = all[a.source].bitrate_kbps;
    const double rb = all[b.source].bitrate_kbps;
    return ra != rb ? ra < rb : a.y > b.y;
  });
  // One point per rate: the first of each run is the best one.
  std::vector<Pt> unique;
  for (const Pt& p : pts) {
    if (unique.empty() || all[unique.back().source].bitrate_kbps != all[p.source].bitrate_kbps) {
      unique.push_back(p);
    }
  }

  std::vector<Pt> chain;
  for (const Pt& p : unique) {
    while (chain.size() >= 2 && cross(chain[chain.size() - 2], chain.back(), p) >= 0.0) {
      chain.pop_back();
    }
    chain.push_back(p);
  }
  // End the hull at the best metric, the lowest rate on a tie.
  size_t best = 0;
  for (size_t i = 1; i < chain.size(); ++i) {
    if (chain[i].y > chain[best].y) {
      best = i;
    }
  }
  chain.resize(best + 1);

  std::vector<HullPoint> hull;
  hull.reserve(chain.size());
  for (const Pt& p : chain) {
    hull.push_back(all[p.source]);
  }
  return Result<std::vector<HullPoint>>::ok(std::move(hull));
}

Result<std::vector<LadderRow>> build_ladder(std::span<const HullPoint> hull, std::span<const double> targets_kbps,
                                            const HullOptions& options) {
  const double sign = options.lower_is_better ? -1.0 : 1.0;
  std::vector<LadderRow> rows;
  rows.reserve(targets_kbps.size());
  for (const double target : targets_kbps) {
    if (!std::isfinite(target) || target <= 0.0) {
      return Result<std::vector<LadderRow>>::error(OVT_E_INVALID_ARG,
                                                   "ladder target " + number(target) + " must be finite and > 0");
    }
    LadderRow row;
    row.target_kbps = target;
    for (const HullPoint& p : hull) {
      if (p.bitrate_kbps > target) {
        continue;
      }
      // Better metric wins; at an equal metric the lower rate.
      if (!row.point || sign * p.quality > sign * row.point->quality) {
        row.point = p;
      }
    }
    rows.push_back(std::move(row));
  }
  return Result<std::vector<LadderRow>>::ok(std::move(rows));
}

std::string ladder_csv(std::span<const LadderRow> rows) {
  std::string out = "target_kbps,curve,label,bitrate_kbps,quality\r\n";
  for (const LadderRow& r : rows) {
    out += fixed6(r.target_kbps);
    out += ',';
    if (r.point) {
      out += csv_field(r.point->curve) + ',' + csv_field(r.point->label) + ',' + fixed6(r.point->bitrate_kbps) + ',' +
             fixed6(r.point->quality);
    } else {
      out += ",,,";
    }
    out += "\r\n";
  }
  return out;
}

std::string ladder_json(std::span<const LadderRow> rows) {
  nlohmann::json arr = nlohmann::json::array();
  for (const LadderRow& r : rows) {
    nlohmann::json row = {{"target_kbps", r.target_kbps}};
    if (r.point) {
      row["curve"] = r.point->curve;
      row["label"] = r.point->label;
      row["bitrate_kbps"] = r.point->bitrate_kbps;
      row["quality"] = r.point->quality;
    } else {
      row["curve"] = nullptr;
      row["label"] = nullptr;
      row["bitrate_kbps"] = nullptr;
      row["quality"] = nullptr;
    }
    arr.push_back(std::move(row));
  }
  return nlohmann::json{{"ladder", std::move(arr)}}.dump();
}

}  // namespace ovt::metrics::bd
