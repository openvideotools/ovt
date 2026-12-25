// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The MetricsJobSpec JSON of ovt_metrics_job_create (chapter 12 §12.3.13) parsed into a JobSpec (chapter 9
// §9.2.3). WI-3.300 lands the strict shape check the C API skeleton needs; WI-3.312 extends it with the
// VQ-JOB-0001 / VQ-JOB-0002 diagnostics and the `group_by` key. One job scores one distorted stream
// (SPEC-ASSUMPTION(#1621) 3d: the CLI loops, WI-3.530); more than one `distorted` entry is OVT_E_UNSUPPORTED,
// which the diagnostics overload reports as a VQ-JOB-0001 diagnostic on `distorted`. Internal header of the
// metrics module (not installed).
//
// Accepted keys (any other key is OVT_E_INVALID_ARG, chapter 04 FR-API-010):
//   reference  string (optional)            distorted  string or [string] (exactly one entry for now)
//   metrics    [ "id" | {"id":..,"options":{}} ]   normalize  object (NormalizationConfig, validated by the job)
//   align      "auto" | integer | "none"    maps       boolean (accepted; maps arrive with WI-3.316)
//   subsample  integer >= 1                 max_frames integer >= 0 (0 = all)
//   ref_raw_format, dist_raw_format  string "WxH:pix_fmt[:fps]" (optional; headerless raw input, WI-3.322)
//   frames     "a-b" (display indices [a, b] on the reference, inclusive)   threads integer >= 0
//   group_by   ["type","tid","scene"] (any order, duplicates ignored; §9.8.3 pooled rows of MetricsReport.groups;
//              WI-3.312, SPEC-ASSUMPTION(#1621) 3a; the CLI splits its comma list)
// `align` N writes temporal.mode = "fixed", offset_frames = N into the normalisation object; "none" writes
// offset 0 (§9.3.1 step 8).

#ifndef OVT_SRC_METRICS_JOBSPEC_JSON_H
#define OVT_SRC_METRICS_JOBSPEC_JSON_H

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "metrics/host/metric_job.h"
#include "ovt/cxx/result.hpp"

namespace ovt::metrics {

// Parses `text`. The error message names the offending field ("JobSpec field metrics[1].id: ...").
[[nodiscard]] Result<JobSpec> parse_job_spec(std::string_view text);

// One §9.11.4 registry entry the parser raised: `code` is "VQ-JOB-0001" (`JobSpec field {path}: {reason}`) or
// "VQ-JOB-0002" (`unknown metric id {id}; available: {ids}`); `message` is the registry text without the code.
struct JobSpecDiagnostic {
  std::string code;
  std::string message;
};

// WI-3.312 step 1 (SPEC-ASSUMPTION(#1621) 3c: the Interface line's DiagnosticSink is this vector): parse_job_spec
// that also appends the diagnostic of a failure to `diagnostics`, and, when `available_ids` is not empty, rejects a
// metric id outside it with VQ-JOB-0002 naming the ids (the CLI passes the registry's ids to exit 2 before a job is
// created; ovt_metrics_job_create leaves the check to Probing). The returned Result carries the same status and
// message as the one-argument form, prefixed with the code for VQ-JOB-0002.
[[nodiscard]] Result<JobSpec> parse_job_spec(std::string_view text, std::vector<JobSpecDiagnostic>& diagnostics,
                                             std::span<const std::string> available_ids = {});

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_JOBSPEC_JSON_H
