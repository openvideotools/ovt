// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Temporal alignment (chapter 9 §9.3.1 steps 1 to 8; WI-3.304): NCC search over frame offsets on 32×18 luma
// signatures, confidence and status, optional drift search and per-GOP re-alignment, write-back of the offset.
// Sign convention D9: ref_index = dist_index + offset_frames.
//
// The search reads signatures through SignatureSource callbacks, so the probe decode (software decoder, luma only,
// step 1) stays with the caller and a fixed alignment decodes nothing. Internal header of the metrics module.

#ifndef OVT_SRC_METRICS_ALIGN_TEMPORAL_H
#define OVT_SRC_METRICS_ALIGN_TEMPORAL_H

#include <cstdint>
#include <functional>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "metrics/align/signature.h"
#include "metrics/host/metric_job.h"
#include "ovt/cxx/result.hpp"

namespace ovt::metrics::align {

// The `temporal.*` keys of the resolved NormalizationConfig.
struct TemporalConfig {
  bool fixed = false;  // temporal.mode == "fixed": offset_frames is the answer, nothing is decoded
  int offset_frames = 0;
  int search_frames = 30;  // K
  int probe_frames = 60;   // P
  bool drift_search = false;
  double min_confidence = 0.05;
  bool realign_per_gop = false;
};

// Reads resolved["temporal"]. OVT_E_INVALID_ARG when it is missing or mistyped.
[[nodiscard]] Result<TemporalConfig> temporal_config_from_json(const nlohmann::json& resolved);

// The signatures of one stream, in display order. `get(i)` is called at most once per index below `count`.
struct SignatureSource {
  uint32_t count = 0;
  std::function<Result<Signature>(uint32_t)> get;
};

struct TemporalInputs {
  SignatureSource ref;
  SignatureSource dist;
  std::vector<uint32_t> ref_rap_display_indices;  // ascending; StreamIndex.frames[].is_rap (realign_per_gop only)
};

// Steps 1 to 8. Fills report.{status, offset_frames, drift_per_1000, confidence, best_score, second_score,
// segments, ref_frames, dist_frames}; other members are left alone. In fixed mode the sources are not touched.
// A failing source ends the call with that status and leaves `report` unchanged.
[[nodiscard]] Result<void> align_temporal(const TemporalConfig& config, const TemporalInputs& inputs,
                                          AlignmentReport& report);

// Writes report.offset_frames back as resolved["temporal"]["offset_frames"] (§9.3.1 step 6).
void write_back_offset(nlohmann::json& resolved, const AlignmentReport& report);

}  // namespace ovt::metrics::align

#endif  // OVT_SRC_METRICS_ALIGN_TEMPORAL_H
