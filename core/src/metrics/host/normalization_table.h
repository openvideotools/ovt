// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// MetricsResult.normalization_config (chapter 06 §6.5, chapter 9 §9.2.3 "Fields the job fills"; WI-3.321d): the
// structured form of the `normalization` JSON. Both MUST describe the same configuration, so the table is read from the
// resolved JSON with `applied`, the one MetricsResult.normalization carries. SPEC-ASSUMPTION(#1435): the field mapping.

#ifndef OVT_SRC_METRICS_HOST_NORMALIZATION_TABLE_H
#define OVT_SRC_METRICS_HOST_NORMALIZATION_TABLE_H

#include <nlohmann/json_fwd.hpp>

#include <memory>
#include <string>

#include "metrics/normalize/pipeline.h"
#include "ovt_metrics_generated.h"

namespace ovt::metrics {

struct NormalizationTableInput {
  const nlohmann::json* resolved = nullptr;         // the resolved NormalizationConfig with `applied` (if scored)
  const NormalizationPipeline* pipeline = nullptr;  // null when nothing was scored
  ovt::fb::WorkingDomain domain = ovt::fb::WorkingDomain::CodeValue;  // the metric's descriptor domain
  std::string options_json = "{}";                                    // the metric's options as passed to create()
  bool has_reference = true;
  int frame_begin = 0;  // JobSpec.frames: [frame_begin, frame_end) on the reference; frame_end < 0 = to the end
  int frame_end = -1;
  int subsample = 1;
};

// nullptr when the table cannot state the configuration (SPEC-ASSUMPTION(#1435): scale.kernel "area", or
// bit_depth.rule "fixed" below 16 bits); MetricsResult.normalization is then the only description.
[[nodiscard]] std::unique_ptr<ovt::fb::NormalizationConfigT> normalization_table(const NormalizationTableInput& in);

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_HOST_NORMALIZATION_TABLE_H
