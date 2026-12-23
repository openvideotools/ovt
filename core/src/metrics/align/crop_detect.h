// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Letterbox / pillarbox detection (chapter 9 §9.3.2 "Crop detection"; WI-3.305). Internal header of the metrics
// module.

#ifndef OVT_SRC_METRICS_ALIGN_CROP_DETECT_H
#define OVT_SRC_METRICS_ALIGN_CROP_DETECT_H

#include <cstddef>
#include <cstdint>
#include <span>

#include "metrics/align/spatial.h"
#include "metrics/host/metric_job.h"
#include "ovt/cxx/result.hpp"

namespace ovt::metrics::align {

inline constexpr size_t kCropDetectFrames = 16;

// The window left after removing the largest letterbox border on each side, computed on the first 16 planes of
// `frames`. A row (column) is letterbox when, in every one of those frames, its mean luma is <= 18·2^(b−8) and its
// standard deviation is <= 2^(b−8); a border is the run of letterbox rows (columns) from that edge, rounded down to a
// multiple of the chroma subsampling on its axis (`chroma_format`: 0 = 4:0:0, 1 = 4:2:0, 2 = 4:2:2, 3 = 4:4:4), so the
// proposed crop keeps chroma whole. Frames must share one size. A picture that is letterbox throughout, or with no
// frame, yields the full frame (no crop proposed). OVT_E_INVALID_ARG for a null plane, mixed sizes a bit depth
// outside 8..16 or a chroma format above 3.
[[nodiscard]] Result<Rect> detect_letterbox(std::span<const LumaPlane> frames, uint8_t bit_depth,
                                            uint8_t chroma_format = 3);

}  // namespace ovt::metrics::align

#endif  // OVT_SRC_METRICS_ALIGN_CROP_DETECT_H
