// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// MetricJob::planes_for_frame (chapter 9 §9.10 item 5, §9.2.4; WI-3.316b): the GUI's A/B/diff view asks for the
// normalised planes of one scored pair, and the job re-runs the normaliser for that pair alone, from the
// configuration the run resolved after Aligning (offset, shift, applied crops; cfg_). A NormalizationPipeline is
// created for the call from the pair's own pictures: every picture of a stream has the geometry of its first, so the
// plan is the run's (score_loop.cpp ensure_pipeline), and a domain no metric of the job needed is added to the
// requested set, which changes nothing for the domains the run used (the pipeline plans per domain).

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "metrics/host/frame_source.h"
#include "metrics/host/metric_job.h"
#include "metrics/host/planes_for_frame.h"
#include "metrics/normalize/pipeline.h"
#include "ovt/abi/metric_v1.h"
#include "ovt/cxx/result.hpp"
#include "ovt/status.h"

namespace ovt::metrics {

Result<FramePlanes> MetricJob::planes_for_frame(uint32_t display_index, uint8_t domain) {
  using R = Result<FramePlanes>;
  if (state_ != JobState::Done) {
    return R::error(OVT_E_INVALID_ARG, "planes_for_frame: the job is not Done");
  }
  if (domain > OVT_METRIC_DOMAIN_MODEL_RGB) {
    return R::error(OVT_E_INVALID_ARG, "planes_for_frame: unknown working domain " + std::to_string(domain));
  }
  if (!cfg_) {
    return R::error(OVT_E_INVALID_ARG, "planes_for_frame: the job scored no metric");
  }
  const auto pair = std::find_if(pairs_.begin(), pairs_.end(), [display_index](const std::pair<uint32_t, uint32_t>& p) {
    return p.first == display_index;
  });
  if (pair == pairs_.end()) {
    return R::error(OVT_E_INVALID_ARG,
                    "planes_for_frame: display index " + std::to_string(display_index) + " is not a scored pair");
  }
  // The run keeps its sources; a job that released them (or a chunked run, whose workers opened their own) opens
  // them again.
  if (!dist_ || (spec_.ref_path && !ref_)) {
    auto opened = open_chunk_sources(nullptr);
    if (!opened) {
      return R::error(opened.status(), opened.message());
    }
    ref_ = std::move(opened.value().first);
    dist_ = std::move(opened.value().second);
  }
  FramePlanes out;
  out.has_ref = ref_ != nullptr;
  out.domain = domain;
  out.ref_display_index = pair->first;
  out.dist_display_index = pair->second;
  Result<SourcePicture> dist = dist_->picture(pair->second);
  if (!dist) {
    return R::error(dist.status(), "distorted input: " + dist.message());
  }
  out.dist_picture = std::move(dist.value());
  if (out.has_ref) {
    Result<SourcePicture> ref = ref_->picture(pair->first);
    if (!ref) {
      return R::error(ref.status(), "reference input: " + ref.message());
    }
    out.ref_picture = std::move(ref.value());
  } else {
    out.ref_picture = out.dist_picture;  // as score_loop.cpp read_pair pairs a distorted frame with itself
  }
  NormalizeConfig cfg = *cfg_;
  cfg.domains |= 1U << domain;
  Result<NormalizationPipeline> pipeline =
      NormalizationPipeline::create(cfg, out.ref_picture.view, out.dist_picture.view);
  if (!pipeline) {
    return R::error(pipeline.status(), pipeline.message());
  }
  if (const Result<void> n =
          pipeline.value().normalize_pair(out.ref_picture.view, out.dist_picture.view, out.ref, out.dist, domain);
      !n) {
    return R::error(n.status(), n.message());
  }
  return R::ok(std::move(out));
}

}  // namespace ovt::metrics
