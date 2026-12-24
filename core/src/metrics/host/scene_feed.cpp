// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Scene detection of a metrics job (see scene_feed.h).

#include "metrics/host/scene_feed.h"

#include <algorithm>
#include <optional>

#include "metrics/host/frame_source.h"
#include "ovt/abi/metric_v1.h"

namespace ovt::metrics {
namespace {

// The code-value planes of a picture, as scdet reads them (full resolution, no conversion).
ovt_MetricPlanes planes_of(const PictureView& v) {
  ovt_MetricPlanes p{};
  p.struct_size = sizeof(p);
  p.planes = v.planes();
  for (uint8_t i = 0; i < p.planes; ++i) {
    p.data[i] = v.data.at(i);
    p.stride_bytes[i] = static_cast<int32_t>(v.stride.at(i));
    p.width[i] = v.plane_w.at(i);
    p.height[i] = v.plane_h.at(i);
  }
  p.bit_depth = v.bit_depth;
  p.sample_bytes = v.sample_bytes;
  p.sample_format = OVT_METRIC_SAMPLE_UINT;
  p.domain = OVT_METRIC_DOMAIN_CODE_VALUE;
  p.color = v.color;
  return p;
}

}  // namespace

SceneFeed::SceneFeed(FrameSource& src, bool honour_container_crop, double threshold, int64_t warmup_from,
                     uint32_t keep_from)
    : src_(src),
      honour_(honour_container_crop),
      warmup_from_(warmup_from),
      keep_from_(keep_from),
      detector_(threshold) {}

Result<void> SceneFeed::push(uint32_t index, const PictureView& view) {
  Result<PictureView> cropped = crop_picture(view, honour_, std::nullopt);
  if (!cropped) {
    return Result<void>::error(cropped.status(), "scene detection: " + cropped.message());
  }
  pool::SceneFrame out;
  if (const ovt_status st = detector_.push(planes_of(cropped.value()), out); st != OVT_OK) {
    return Result<void>::error(st, "scene detection: frame " + std::to_string(index) + " has no code-value planes");
  }
  if (out.cut && index >= keep_from_) {
    cuts_.push_back(static_cast<int32_t>(index));
    scores_.push_back(out.score);
  }
  last_ = index;
  return Result<void>::ok();
}

Result<void> SceneFeed::advance_to(uint32_t index, const PictureView& view) {
  if (first_ < 0) {
    if (warmup_from_ < 0 || warmup_from_ >= static_cast<int64_t>(index)) {
      first_ = index;
      return push(index, view);
    }
    first_ = warmup_from_;
    last_ = warmup_from_ - 1;
  }
  if (static_cast<int64_t>(index) <= last_) {
    return Result<void>::ok();
  }
  // A range gap or a subsample: the frames in between still count for the detector (§9.8.2 runs on the stream).
  for (auto i = static_cast<uint32_t>(last_ + 1); i < index; ++i) {
    Result<SourcePicture> pic = src_.picture(i);
    if (!pic) {
      return Result<void>::error(pic.status(), "scene detection: " + pic.message());
    }
    if (const Result<void> r = push(i, pic.value().view); !r) {
      return r;
    }
  }
  return push(index, view);
}

std::vector<std::unique_ptr<ovt::fb::SceneSegmentT>> SceneFeed::segments(const std::vector<const SceneFeed*>& chunks) {
  std::vector<int32_t> cuts;
  std::vector<double> scores;
  int64_t first = -1;
  int64_t last = -1;
  for (const SceneFeed* f : chunks) {
    if (f->first_ < 0) {
      continue;
    }
    if (first < 0) {
      first = std::max<int64_t>(f->first_, f->keep_from_);
    }
    last = f->last_;
    cuts.insert(cuts.end(), f->cuts_.begin(), f->cuts_.end());
    scores.insert(scores.end(), f->scores_.begin(), f->scores_.end());
  }
  if (first < 0) {
    return {};
  }
  return pool::scene_segments(cuts, scores, static_cast<int32_t>(first), static_cast<int32_t>(last));
}

std::vector<std::unique_ptr<ovt::fb::SceneSegmentT>> SceneFeed::segments() const {
  if (first_ < 0) {
    return {};
  }
  return pool::scene_segments(cuts_, scores_, static_cast<int32_t>(first_), static_cast<int32_t>(last_));
}

}  // namespace ovt::metrics
