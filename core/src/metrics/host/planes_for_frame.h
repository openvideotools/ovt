// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The result of MetricJob::planes_for_frame() (chapter 9 §9.10 item 5; WI-3.316b): the normalised planes of one
// scored pair in one working domain, with the pictures they may point into. The C API (ovt_metrics_job_planes)
// copies the planes into one caller-owned buffer; the tests compare them with what the scoring loop produced.

#ifndef OVT_SRC_METRICS_HOST_PLANES_FOR_FRAME_H
#define OVT_SRC_METRICS_HOST_PLANES_FOR_FRAME_H

#include <cstdint>

#include "metrics/host/frame_source.h"
#include "metrics/normalize/pipeline.h"

namespace ovt::metrics {

// Move-only, like NormalizedFrame. `ref` is the normalised reference when `has_ref`; for a job without a reference
// it holds the distorted picture normalised as its own reference (what the loop feeds a full-reference kernel there,
// score_loop.cpp read_pair) and the C API reports no reference planes.
struct FramePlanes {
  SourcePicture ref_picture, dist_picture;  // keep the source memory the planes may point into alive
  NormalizedFrame ref, dist;
  bool has_ref = false;
  uint8_t domain = 0;  // OVT_METRIC_DOMAIN_*
  uint32_t ref_display_index = 0, dist_display_index = 0;
};

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_HOST_PLANES_FOR_FRAME_H
