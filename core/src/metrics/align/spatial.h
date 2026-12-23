// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Spatial alignment (chapter 9 §9.3.2; WI-3.305): a 25-candidate integer shift search on the luma MSE of up to 8
// frame pairs. Shift convention: (dx, dy) is the best shift when dist(x + dx, y + dy) matches ref(x, y), so a
// distorted picture that is the reference moved right by one sample reports shift_x == 1. The search reads plain
// luma planes, so the choice of the 8 best-correlated pairs and the decode stay with the caller.
// Internal header of the metrics module.

#ifndef OVT_SRC_METRICS_ALIGN_SPATIAL_H
#define OVT_SRC_METRICS_ALIGN_SPATIAL_H

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "metrics/align/temporal.h"
#include "metrics/host/metric_job.h"
#include "metrics/normalize/pipeline.h"
#include "ovt/cxx/result.hpp"

namespace ovt::metrics::align {

// One luma plane: `sample_bytes` is 1 (uint8) or 2 (native-endian uint16); the stride is in bytes.
struct LumaPlane {
  const uint8_t* data = nullptr;
  ptrdiff_t stride_bytes = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint8_t sample_bytes = 1;
};

[[nodiscard]] LumaPlane luma_of(const PictureView& picture) noexcept;

// The `spatial.*` keys of the resolved NormalizationConfig.
struct SpatialConfig {
  bool search = false;  // spatial.mode == "search"
  int max_shift_px = 2;
};

// Reads resolved["spatial"]. OVT_E_INVALID_ARG when it is missing or mistyped.
[[nodiscard]] Result<SpatialConfig> spatial_config_from_json(const nlohmann::json& resolved);

struct FramePair {
  LumaPlane ref;
  LumaPlane dist;
};

// Indices of the `count` highest scores, best first; equal scores keep the earlier index first.
[[nodiscard]] std::vector<uint32_t> select_best_pairs(std::span<const double> scores, size_t count = 8);

// Step 1 and 3. Searches every (dx, dy) with |dx|, |dy| <= max_shift_px over the same window of every pair (a border
// of max_shift_px + 2 samples is excluded, so each candidate sums the same number of samples) and keeps the lowest
// summed squared error; equal errors prefer the smaller |dx| + |dy|, so flat content reports (0,0). Sets
// report.shift_x/shift_y and appends VQ-ALIGN-0002 when the shift is not (0,0); with a subsampled `chroma_format`
// (1 = 4:2:0, 2 = 4:2:2) and a shift that is not a multiple of the subsampling, the message also says that chroma
// metric values are approximate (chroma follows to the nearest whole sample, §9.3.2). When search is off the report is
// left alone. A reference and distorted plane of different sizes or sample sizes, or a window smaller than 1x1, is
// OVT_E_INVALID_ARG.
[[nodiscard]] Result<void> align_spatial(const SpatialConfig& config, std::span<const FramePair> pairs,
                                         AlignmentReport& report, std::vector<AlignDiagnostic>& diagnostics,
                                         uint8_t chroma_format = 0);

// Writes report.shift_x/shift_y back as resolved["spatial"]["shift_x"/"shift_y"].
void write_back_shift(nlohmann::json& resolved, const AlignmentReport& report);

// Step 2: the windows the crop step uses for a shift, shrunk to the common area of a width x height picture:
// ref = (max(0,-dx), max(0,-dy), w - |dx|, h - |dy|), dist = (max(0,dx), max(0,dy), same size).
struct ShiftWindows {
  Rect ref;
  Rect dist;
};
[[nodiscard]] ShiftWindows shift_windows(uint32_t width, uint32_t height, int shift_x, int shift_y) noexcept;

}  // namespace ovt::metrics::align

#endif  // OVT_SRC_METRICS_ALIGN_SPATIAL_H
