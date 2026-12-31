// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// BD-rate and BD-metric (Bjøntegaard delta) between two rate-distortion curves (chapter 9 §9.8.4, FR-VQ-017;
// WI-3.313). Internal header of the metrics module (not installed). The C entry points `ovt_metrics_bd` and
// `ovt_bdrate` (WI-3.531) and `ovt bdrate` wrap `compute_bd` and `compute_bd_json`.
//
// SPEC-ASSUMPTION(#2030): ovt_metrics_bd is not declared here; WI-3.531 declares and exports it over these functions
// (ruled by Reviewer C).
//
// The result mirrors ovt.fb.BdRateResult (chapter 06 §6.5) without the FlatBuffers dependency: the wrappers
// copy the fields and the diagnostics into the table.

#ifndef OVT_SRC_METRICS_BD_BJONTEGAARD_H
#define OVT_SRC_METRICS_BD_BJONTEGAARD_H

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ovt/cxx/result.hpp"

namespace ovt::metrics::bd {

// ovt.fb.Interpolator, same values.
enum class Interpolator : uint8_t { Cubic = 0, Pchip = 1, Akima = 2 };
// BdRateResult.range_mode: "overlap" (JCT-VC/JVET/AOM) or "anchor" (non-standard).
enum class RangeMode : uint8_t { Overlap = 0, Anchor = 1 };

// One rate-distortion point (ovt.fb.RdPoint): `bitrate_kbps` > 0, `quality` the pooled metric value.
struct RdPoint {
  double bitrate_kbps = 0.0;
  double quality = 0.0;
  std::string label;
};

struct BdOptions {
  Interpolator interpolator = Interpolator::Pchip;
  RangeMode range = RangeMode::Overlap;
  // Accept a quality that is not strictly increasing with the bit rate (warning VQ-BD-0003); the rate integral then
  // runs over the points sorted by quality.
  bool allow_non_monotonic = false;
  // A warning (VQ-BD-0005) when the quality overlap is a smaller fraction of the union than this; 0 = off.
  double overlap_min_fraction = 0.0;
  // The metric is lower-is-better (a distance): the quality is negated before the computation and `bd_quality` is
  // reported in the metric's own sign.
  bool lower_is_better = false;
};

// The diagnostics of §9.11.4 as the wrappers copy them into ovt.fb.Diagnostic.
struct BdDiagnostic {
  std::string code;      // "VQ-BD-0002"
  uint8_t severity = 1;  // ovt.fb.Severity: 0 Info, 1 Warning, 2 Error
  std::string message;
};

struct BdResult {
  // Negative: the test curve needs that percentage fewer bits at equal quality.
  double bd_rate_percent = 0.0;
  // The average quality difference (test − anchor) at equal bit rate, in the metric's unit; NaN when the bit-rate
  // ranges of the two curves do not overlap (then a VQ-BD-0001 Error diagnostic is added; the call still succeeds).
  double bd_quality = 0.0;
  // The integration interval of the bit-rate integral, on the quality axis; the `overlap` range policy gives the
  // quality overlap, `anchor` the anchor's quality span.
  double overlap_low = 0.0;
  double overlap_high = 0.0;
  // The integration interval of the quality integral, on the log10(kbps) axis.
  double log_rate_low = 0.0;
  double log_rate_high = 0.0;
  // (overlap_high − overlap_low) of the quality overlap over the span of the union of both curves' qualities.
  double overlap_fraction = 0.0;
  // The interpolator that ran (as asked; a short Akima curve only adds the VQ-BD-0002 warning).
  Interpolator interpolator = Interpolator::Pchip;
  RangeMode range = RangeMode::Overlap;
  std::vector<BdDiagnostic> diagnostics;
  // Both curves as they were integrated: sorted by bit rate, quality in the metric's own sign.
  std::vector<RdPoint> anchor;
  std::vector<RdPoint> test;
};

// BD-rate and BD-metric of `test` against `anchor`. Errors (all OVT_E_INVALID_ARG; the message starts with the
// registry code where there is one): VQ-BD-0001 the quality ranges do not overlap, VQ-BD-0002 fewer than 4 points
// for `cubic` (fewer than 2 for any interpolator), a non-finite value, a bit rate ≤ 0, a duplicate bit rate or a
// duplicate quality, and a quality that is not increasing with the bit rate unless `allow_non_monotonic`.
[[nodiscard]] Result<BdResult> compute_bd(std::span<const RdPoint> anchor, std::span<const RdPoint> test,
                                          const BdOptions& options);

// The JSON form of `ovt_metrics_bd` (chapter 12 §12.3.13) for one anchor/test pair. `curves_json` is
// `[{"name": "...", "points": [{"kbps": 1000, "q": 35.1, "label": "crf=28"}, ...]}, ...]`: the anchor first, then the
// tests; `options_json` is `{"interpolator": "cubic"|"pchip"|"akima", "range": "overlap"|"anchor",
// "allow_non_monotonic": bool, "overlap_min_fraction": number, "lower_is_better": bool}` (all optional; `hull` and
// `targets` belong to §9.8.5 and are ignored here). Returns one BdResult per test curve in input order, with the
// curve names in `names` (anchor first). OVT_E_INVALID_ARG for malformed JSON, fewer than two curves, or any error
// of `compute_bd` (the message names the failing curve).
struct BdBatch {
  std::vector<std::string> names;  // anchor first
  std::vector<BdResult> results;   // one per test curve
};
[[nodiscard]] Result<BdBatch> compute_bd_json(std::string_view curves_json, std::string_view options_json);

// The rate of a coded file for an RD point: size_bytes·8 / duration, in kbit/s (chapter 9 §9.8.4 step 5).
// NaN when the duration is not positive.
[[nodiscard]] double bitrate_kbps(uint64_t size_bytes, double duration_seconds) noexcept;

// Pools per-frame scores into the RD point's quality: "mean" (arithmetic) or "harmonic" (libvmaf's harmonic mean),
// NaN values left out. OVT_E_INVALID_ARG for another pooling name or when no finite value remains.
[[nodiscard]] Result<double> pooled_quality(std::span<const double> frame_scores, std::string_view pooling);

}  // namespace ovt::metrics::bd

#endif  // OVT_SRC_METRICS_BD_BJONTEGAARD_H
