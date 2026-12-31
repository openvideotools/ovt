// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Upper convex hull of several rate-distortion curves and the encoding-ladder table (chapter 9 §9.8.5, WI-4.308).
// Internal header of the metrics module (not installed). WI-3.531 wires `hull` and `targets` into `ovt_metrics_bd`
// and `ovt bdrate`.

#ifndef OVT_SRC_METRICS_BD_CONVEX_HULL_H
#define OVT_SRC_METRICS_BD_CONVEX_HULL_H

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "metrics/bd/bjontegaard.h"
#include "ovt/cxx/result.hpp"

namespace ovt::metrics::bd {

// The plane the hull is built in: (log10 rate, metric) by default, (rate, metric) for the libaom convexhull_framework
// behaviour.
enum class HullSpace : uint8_t { LogRate = 0, LinearRate = 1 };

// One named RD curve, normally one resolution of a ladder. The points may come in any order.
struct HullCurve {
  std::string name;
  std::vector<RdPoint> points;
};

struct HullOptions {
  HullSpace space = HullSpace::LogRate;
  // The metric is lower-is-better (a distance): the hull is the one nearest to zero; values keep their own sign.
  bool lower_is_better = false;
};

// A hull point with the curve it came from.
struct HullPoint {
  std::string curve;
  std::string label;
  double bitrate_kbps = 0.0;
  double quality = 0.0;
};

// One ladder row. `point` is empty when no hull point has a rate at or below the target.
struct LadderRow {
  double target_kbps = 0.0;
  std::optional<HullPoint> point;
};

// The upper convex hull of all points of all curves, by increasing rate. Points where more rate gives a worse metric
// are cut off: the hull ends at the best metric (lowest rate on a tie). At equal rate the better metric wins.
// OVT_E_INVALID_ARG (the message names the curve and point) for a non-finite rate or metric or a rate <= 0, and for
// no point at all.
[[nodiscard]] Result<std::vector<HullPoint>> compute_hull(std::span<const HullCurve> curves,
                                                          const HullOptions& options);

// For each target (kbit/s, in the order given) the hull point with the best metric at a rate <= target.
// OVT_E_INVALID_ARG for a target that is not finite or <= 0.
[[nodiscard]] Result<std::vector<LadderRow>> build_ladder(std::span<const HullPoint> hull,
                                                          std::span<const double> targets_kbps,
                                                          const HullOptions& options);

// The ladder table as CSV (RFC 4180, `\r\n`; columns target_kbps,curve,label,bitrate_kbps,quality; the point columns
// are empty for a target no hull point reaches) and as JSON (`{"ladder":[{"target_kbps":..,"curve":..,"label":..,
// "bitrate_kbps":..,"quality":..}]}`; every row has the same keys, the four point fields null for such a target).
[[nodiscard]] std::string ladder_csv(std::span<const LadderRow> rows);
[[nodiscard]] std::string ladder_json(std::span<const LadderRow> rows);

}  // namespace ovt::metrics::bd

#endif  // OVT_SRC_METRICS_BD_CONVEX_HULL_H
