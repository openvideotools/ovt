// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Scene segmentation (chapter 9 §9.8.2; WI-3.311 step 2): an own implementation of FFmpeg's `scdet` filter
// (libavfilter/vf_scdet.c, FFmpeg 7.1) that reproduces its per-frame `lavfi.scd.mafd` / `lavfi.scd.score` values
// and its cut decisions, plus the `"scene.source":"vmaf_motion"` alternative and the SceneSegment builder.

#ifndef OVT_SRC_METRICS_POOL_SCENE_CUT_H
#define OVT_SRC_METRICS_POOL_SCENE_CUT_H

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "ovt/abi/metric_v1.h"
#include "ovt_metrics_generated.h"

namespace ovt::metrics::pool {

inline constexpr double kSceneThreshold = 10.0;        // scdet's `threshold` default; option "scene.threshold"
inline constexpr double kMotionSceneThreshold = 15.0;  // "scene.threshold_motion" for "scene.source":"vmaf_motion"
inline constexpr std::string_view kSceneMethodScdet = "ffmpeg-scdet";

// What scdet attaches to one frame.
struct SceneFrame {
  double mafd = 0.0;   // `lavfi.scd.mafd`: the mean absolute frame difference after this frame (scdet's prev_mafd)
  double score = 0.0;  // `lavfi.scd.score`
  bool cut = false;    // score >= threshold
};

// Feed the decoded frames of one stream in display order at full resolution. The planes p summed are those scdet
// sums: the luma plane of YUV (and 4:0:0) frames, all three planes of RGB frames (colour description set with
// MatrixCoefficients 0):
//   sad_t   = Σ_p Σ |P_t,p − P_t−1,p|,   count = Σ_p W_p·H_p
//   mafd_t  = sad_t · 100 / count / 2^bit_depth,   diff_t = |mafd_t − mafd_t−1|
//   score_t = clip(min(mafd_t, diff_t), 0, 100) rounded to float (scdet uses av_clipf), cut when ≥ threshold.
// The first frame, and a frame whose plane count, bit depth or plane sizes differ from its predecessor, scores 0
// and leaves mafd_t−1 unchanged; either becomes the predecessor of the next frame. Not thread-safe.
class SceneCutDetector {
 public:
  explicit SceneCutDetector(double threshold = kSceneThreshold) noexcept;

  // OVT_E_INVALID_ARG (and `out` untouched) unless `frame` holds 1 or 3 non-empty code-value planes of unsigned
  // 8..16-bit samples (1 byte per sample at 8 bits, 2 little-endian bytes above).
  [[nodiscard]] ovt_status push(const ovt_MetricPlanes& frame, SceneFrame& out);

  // Forgets the previous frame and mafd (a new stream).
  void reset() noexcept;

  [[nodiscard]] double threshold() const noexcept { return threshold_; }

 private:
  struct Plane {
    std::vector<uint8_t> samples;  // tightly packed rows
    uint32_t width = 0;
    uint32_t height = 0;
  };
  double threshold_;
  double prev_mafd_ = 0.0;
  bool have_prev_ = false;
  uint8_t planes_ = 0;
  uint8_t bit_depth_ = 0;
  uint8_t sample_bytes_ = 0;
  std::array<Plane, 3> prev_{};
};

// Cuts of the "vmaf_motion" source: the indices t ≥ 1 with integer_motion2[t] ≥ threshold.
[[nodiscard]] std::vector<uint32_t> cuts_from_motion(std::span<const double> motion2,
                                                     double threshold = kMotionSceneThreshold);

// The SceneSegments of frames [first_display_index, last_display_index] cut before each display index of `cuts`
// (ascending; entries outside (first, last] are ignored). `scores[i]` is the detector score at `cuts[i]` and
// becomes that segment's boundary_score (0 for the first segment). Segments are numbered from 0.
[[nodiscard]] std::vector<std::unique_ptr<ovt::fb::SceneSegmentT>> scene_segments(
    std::span<const int32_t> cuts, std::span<const double> scores, int32_t first_display_index,
    int32_t last_display_index, std::string_view method = kSceneMethodScdet);

}  // namespace ovt::metrics::pool

#endif  // OVT_SRC_METRICS_POOL_SCENE_CUT_H
