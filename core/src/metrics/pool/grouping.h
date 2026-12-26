// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Pooled rows per frame type, temporal layer and scene (chapter 9 §9.8.2–§9.8.3; WI-3.311 step 3): the
// `MetricsReport.groups[]` entries (`PoolingGroup`, chapter 06 §6.5) that `ovt metrics --group-by type,tid,scene`
// selects. The exporters of WI-3.312 call pooling_groups() once per MetricsResult.

#ifndef OVT_SRC_METRICS_POOL_GROUPING_H
#define OVT_SRC_METRICS_POOL_GROUPING_H

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "ovt_metrics_generated.h"
#include "ovt_model_generated.h"

namespace ovt::metrics::pool {

// `--group-by` selection bits (JobSpec.group_by, parsed by jobspec_json.cpp, WI-3.312; the CLI splits its comma list).
inline constexpr uint32_t kGroupByType = 1U;   // "type:<FrameType>"  (type:I, type:P, type:B, type:Key, ...)
inline constexpr uint32_t kGroupByTid = 2U;    // "tid:<temporal_id>"
inline constexpr uint32_t kGroupByScene = 4U;  // "scene:<SceneSegment.index>"

// What grouping needs from the StreamIndex of the distorted stream for one shown frame.
struct FrameTag {
  int32_t display_index = -1;
  ovt::fb::FrameType type = ovt::fb::FrameType::Unknown;
  uint8_t temporal_id = 0;
};

// The tags of every shown frame of `index` (FrameInfo.id.display_index ≥ 0), sorted by display index.
[[nodiscard]] std::vector<FrameTag> frame_tags(const ovt::fb::StreamIndex& index);

// The PoolingGroups of `result` (whose position in MetricsReport.results is `result_index`) for the bits of
// `group_by`, in this order: frame types in ovt.fb.FrameType order, temporal ids ascending, then scenes in
// `scenes` order. A FrameScore is matched to its tag by `frame.display_index` (the distorted picture) and to its
// scene by `ref_frame.display_index` (the segments are in reference display indices, §9.8.2; `frame` stands in
// when ref_frame is absent, #1394); frames without a tag, tags of type Unknown, and groups with no matching
// FrameScore produce no row. Each row carries the six pooled vectors of pooling.h over its frames and
// `frame_count` = the frames without NaN in any component.
[[nodiscard]] std::vector<std::unique_ptr<ovt::fb::PoolingGroupT>> pooling_groups(
    const ovt::fb::MetricsResultT& result, uint32_t result_index, std::span<const FrameTag> tags,
    std::span<const std::unique_ptr<ovt::fb::SceneSegmentT>> scenes, uint32_t group_by);

}  // namespace ovt::metrics::pool

#endif  // OVT_SRC_METRICS_POOL_GROUPING_H
