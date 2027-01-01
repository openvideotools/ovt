// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The `run_id` of a metrics job (chapter 06 §6.7.1 `metrics/` entry, chapter 09 §9.9.4; WI-4.312, accepted
// spec-question #2144). Internal header of the metrics module.

#ifndef OVT_SRC_METRICS_HOST_RUN_ID_H
#define OVT_SRC_METRICS_HOST_RUN_ID_H

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "metrics/host/metric_job.h"

namespace ovt::metrics {

// The canonical document whose hash is the run_id: {"dist":[...],"engines":[...],"ref":...,"spec":{...}} with sorted
// keys and no whitespace. `dist` and `ref` are the lowercase hex of each §6.2.8 source_hash (`ref` is null for an
// empty `ref_hash`, a NoReference job); `engines` is sorted and de-duplicated; `spec` holds only what can change a
// score: ref_track, dist_track, ref_raw_format, dist_raw_format, metrics (id and options as given in `spec`, so the
// caller passes the options the kernel receives), normalization_json (the caller passes the resolved configuration,
// as it was before Aligning), subsample, frame_begin and frame_end. Paths, threads, map_dir and group_by are not in it.
[[nodiscard]] std::string run_id_document(const JobSpec& spec, std::span<const uint8_t> ref_hash,
                                          const std::vector<std::vector<uint8_t>>& dist_hashes,
                                          std::vector<std::string> engines);

// The first 16 lowercase hex digits of SHA-256 over run_id_document().
[[nodiscard]] std::string run_id(const JobSpec& spec, std::span<const uint8_t> ref_hash,
                                 const std::vector<std::vector<uint8_t>>& dist_hashes,
                                 std::vector<std::string> engines);

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_HOST_RUN_ID_H
