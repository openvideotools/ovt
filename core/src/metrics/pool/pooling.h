// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Pooled statistics of a metric's per-frame values (chapter 9 §9.8.1; WI-3.311 step 1 and step 4).
//
// Every statistic is computed per component (`FrameScore.values[k]`) over the frames given, with NaN values left
// out of that component. The six fixed statistics fill `MetricsResult.pooled_*` and `PoolingGroup.pooled_*`; the
// other `ovt.fb.PoolingMethod` values are produced on request as `PoolingResult`s.

#ifndef OVT_SRC_METRICS_POOL_POOLING_H
#define OVT_SRC_METRICS_POOL_POOLING_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "ovt_metrics_generated.h"

namespace ovt::metrics::pool {

// The six fixed statistics of §9.8.1, one entry per component.
struct PooledStats {
  std::vector<double> mean;
  std::vector<double> harmonic;
  std::vector<double> min;
  std::vector<double> p1;
  std::vector<double> p5;
  std::vector<double> std;
  // Frames whose values held no NaN in any component, and frames left out of at least one component.
  uint32_t frames_used = 0;
  uint32_t frames_excluded = 0;
};

// Arithmetic mean, summed in input order (libvmaf's `sum / pic_cnt`). NaN when `v` is empty.
[[nodiscard]] double mean(std::span<const double> v) noexcept;

// libvmaf's harmonic mean: n / Σ 1/(v_i + 1) − 1, accumulated in input order exactly as libvmaf's
// vmaf_feature_score_pooled(VMAF_POOL_METHOD_HARMONIC_MEAN) does, so the result is bit-identical to it.
[[nodiscard]] double harmonic_mean(std::span<const double> v) noexcept;

// The p-quantile (0 ≤ p ≤ 1) of `sorted` (ascending, no NaN) with linear interpolation between order statistics:
// h = (n − 1)·p, x[⌊h⌋] + (h − ⌊h⌋)·(x[⌊h⌋+1] − x[⌊h⌋]) (NumPy's default `linear` method). NaN when empty.
[[nodiscard]] double quantile_sorted(std::span<const double> sorted, double p) noexcept;

// Population standard deviation (divides by n, not n − 1), two-pass. NaN when `v` is empty.
[[nodiscard]] double population_std(std::span<const double> v) noexcept;

// One ovt.fb.PoolingMethod over the values of one component (NaN already removed). `percentile` is 0..100 and only
// read for Percentile. GeometricMean is NaN when a value is not positive. PerScene has no single-series meaning and
// gives NaN here; per-scene rows come from pooling_results() and the scene groups of grouping.h.
[[nodiscard]] double pool_one(std::span<const double> v, ovt::fb::PoolingMethod method, float percentile) noexcept;

// The six fixed statistics over `frames` (each FrameScore's `values`). The component count is the largest
// `values` length; a frame with fewer values counts as NaN for the missing components. A component whose values
// are all NaN (or that has no frames) pools to NaN in every statistic.
[[nodiscard]] PooledStats pool_fixed(std::span<const ovt::fb::FrameScoreT* const> frames);
[[nodiscard]] PooledStats pool_fixed(const std::vector<std::unique_ptr<ovt::fb::FrameScoreT>>& frames);

// Writes `stats` into the six `pooled_*` vectors of a MetricsResult or PoolingGroup.
template <typename Row>
void store_fixed(const PooledStats& stats, Row& row) {
  row.pooled_mean = stats.mean;
  row.pooled_harmonic = stats.harmonic;
  row.pooled_min = stats.min;
  row.pooled_p1 = stats.p1;
  row.pooled_p5 = stats.p5;
  row.pooled_std = stats.std;
}

// One requested additional pooling (`--pool <method>[:percentile]`, the GUI pooling combo).
struct PoolRequest {
  ovt::fb::PoolingMethod method = ovt::fb::PoolingMethod::Mean;
  float percentile = 0.0F;  // 0..100, Percentile only
};

// The PoolingResults of `requests` over `result.frames`, in request order. PerScene gives one PoolingResult per
// entry of `result.scenes` (scene_index set, `values` = arithmetic mean of the scene's frames); every other method
// gives one PoolingResult with scene_index −1.
[[nodiscard]] std::vector<std::unique_ptr<ovt::fb::PoolingResultT>> pooling_results(
    const ovt::fb::MetricsResultT& result, std::span<const PoolRequest> requests);

// Fills `result.pooled_*` from `result.frames` and appends pooling_results(result, requests) to `result.pooling`.
// Callers that want PerScene rows set `result.scenes` first.
void pool_result(ovt::fb::MetricsResultT& result, std::span<const PoolRequest> requests = {});

}  // namespace ovt::metrics::pool

#endif  // OVT_SRC_METRICS_POOL_POOLING_H
