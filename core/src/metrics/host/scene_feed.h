// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Scene detection of a metrics job (chapter 9 §9.8.2; WI-3.321b): the scdet detector of WI-3.311 (pool/scene_cut.h)
// run once per job on the reference (the distorted stream for a no-reference job), on every frame from the first to
// the last paired display index of that stream, so that a range or subsample does not change the cuts.
// Internal header of the metrics module.

#ifndef OVT_SRC_METRICS_HOST_SCENE_FEED_H
#define OVT_SRC_METRICS_HOST_SCENE_FEED_H

#include <cstdint>
#include <memory>
#include <vector>

#include "metrics/normalize/pipeline.h"
#include "metrics/pool/scene_cut.h"
#include "ovt/cxx/result.hpp"
#include "ovt_metrics_generated.h"

namespace ovt::metrics {

class FrameSource;

class SceneFeed {
 public:
  // `src` is the stream the scenes are detected on; it outlives the feed. `honour_container_crop` is the
  // NormalizationConfig's crop.honour_container_crop: the detector reads the picture as the decoder shows it.
  // A chunk of a parallel job (§9.2.3) feeds from `warmup_from` (the detector needs two frames of history: a cut
  // score depends on the previous frame's mafd) and reports only the cuts at or after `keep_from`.
  SceneFeed(FrameSource& src, bool honour_container_crop, double threshold = pool::kSceneThreshold,
            int64_t warmup_from = -1, uint32_t keep_from = 0);

  // Feeds every frame up to and including display index `index` that has not been fed yet; `view` is the picture
  // at `index` (the caller has it decoded already), the frames before it are read from the source. An index at or
  // before the last fed one does nothing. The first call starts the detection at `index`.
  [[nodiscard]] Result<void> advance_to(uint32_t index, const PictureView& view);

  // The SceneSegments over the fed frames (empty when nothing was fed).
  [[nodiscard]] std::vector<std::unique_ptr<ovt::fb::SceneSegmentT>> segments() const;

  // The SceneSegments of consecutive chunk feeds, in chunk order, as one feed over all their kept frames would give.
  [[nodiscard]] static std::vector<std::unique_ptr<ovt::fb::SceneSegmentT>> segments(
      const std::vector<const SceneFeed*>& chunks);

 private:
  Result<void> push(uint32_t index, const PictureView& view);

  FrameSource& src_;
  bool honour_;
  int64_t warmup_from_;
  uint32_t keep_from_;
  pool::SceneCutDetector detector_;
  int64_t first_ = -1;
  int64_t last_ = -1;
  std::vector<int32_t> cuts_;
  std::vector<double> scores_;
};

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_HOST_SCENE_FEED_H
