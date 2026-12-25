// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Aligning state of a metrics job (chapter 9 §9.2.3, §9.3; WI-3.321b) on two opened FrameSources: crop
// detection (§9.3.2 "Crop detection"), the temporal search with drift and per-GOP re-alignment (§9.3.1, WI-3.304),
// the spatial search (§9.3.2, WI-3.305), and the index pairing that drift and segments need (§9.3.3).
// Internal header of the metrics module.

#ifndef OVT_SRC_METRICS_HOST_ALIGN_INPUTS_H
#define OVT_SRC_METRICS_HOST_ALIGN_INPUTS_H

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "metrics/align/temporal.h"
#include "metrics/host/metric_job.h"
#include "ovt/cxx/result.hpp"

namespace ovt::metrics {

class FrameSource;

// Runs §9.3 on `ref` and `dist` in this order: crop detection (when crop.auto_detect), the temporal search (unless
// temporal.mode is fixed), the spatial search (when spatial.mode is "search"). Fills `report` (status, offset,
// drift, segments, confidence, shift, detected crops) and writes the results back into `resolved`
// (temporal.offset_frames, spatial.shift_x/shift_y, and crop.ref/crop.dist when crop.auto_apply). Diagnostics go to
// `diagnostics`. `cancelled` is polled before every decoded picture; when it returns true the call ends with
// OVT_E_CANCELLED.
[[nodiscard]] Result<void> align_inputs(FrameSource& ref, FrameSource& dist, nlohmann::json& resolved,
                                        AlignmentReport& report, std::vector<align::AlignDiagnostic>& diagnostics,
                                        const std::function<bool()>& cancelled);

// §9.3.3 pairing by display index when the alignment found a drift or per-GOP segments (plan_frame_pairs pairs one
// global offset only). Reference frame r pairs with distorted frame i = r - offset(r) (offset(r) = the last segment
// starting at or before r, or the global offset), scaled back by the drift: i = round((r - offset(r)) / (1 + d/1000)).
// Pairs are one-to-one and ascending in r: a distorted frame already used, or outside [0, dist_frames), leaves r
// unpaired. Fills the report's frame counts.
[[nodiscard]] std::vector<std::pair<uint32_t, uint32_t>> pair_by_segments(uint32_t ref_frames, uint32_t dist_frames,
                                                                          AlignmentReport& report);

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_HOST_ALIGN_INPUTS_H
