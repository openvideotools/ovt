// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// FrameSource: the one interface through which the metrics host reads the pictures of a reference or distorted
// input (WI-3.322, chapter 09 §9.12; SPEC-ASSUMPTION(#1389)). Probing, Aligning and Scoring (WI-3.321) take a
// FrameSource and do not care whether the pictures come from a decoder (coded input, prefer_hw = 0) or from the
// raw / Y4M reader (container/raw_frames.h). WI-3.322 adds this header and the raw implementation; WI-3.321 adds
// the coded implementation and the factory that picks one. Internal header of the metrics module (not installed).

#ifndef OVT_SRC_METRICS_HOST_FRAME_SOURCE_H
#define OVT_SRC_METRICS_HOST_FRAME_SOURCE_H

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "metrics/normalize/pipeline.h"
#include "metrics/pool/grouping.h"
#include "ovt/color.h"
#include "ovt/cxx/model/frame_rate.hpp"
#include "ovt/cxx/result.hpp"

namespace ovt::metrics {

// How an input is stored: it picks the assumed-rate diagnostic (CNT-Y4M-0001 for Y4M, CNT-RAW-0004 for raw).
enum class InputKind : uint8_t { Coded, Y4m, Raw };

struct FrameSourceInfo {
  InputKind kind = InputKind::Coded;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t fps_num = static_cast<uint32_t>(ovt::model::kAssumedFrameRate.num);
  uint32_t fps_den = static_cast<uint32_t>(ovt::model::kAssumedFrameRate.den);
  bool rate_assumed = false;  // the input states no frame rate; fps_num/fps_den are the 25/1 default
  uint64_t frame_count = 0;   // pictures in display order; 0 = unknown (a coded source before it is indexed)
  uint8_t chroma_format = 1;
  uint8_t bit_depth = 8;
  bool colour_known = false;  // false: the input states no colour description (the pipeline applies VQ-NORM-0001)
};

// One picture. `view` points into storage kept alive by `owner`; it is valid while the SourcePicture is.
struct SourcePicture {
  PictureView view;
  std::shared_ptr<const void> owner;
  ovt_FrameId id{0, 0};          // raw and Y4M: decode_index == display_index
  uint64_t clamped_samples = 0;  // raw: samples above the coded bit depth that were clamped
  double pts_seconds = 0.0;      // raw and Y4M: index * fps_den / fps_num
};

class FrameSource {
 public:
  FrameSource() = default;
  FrameSource(const FrameSource&) = delete;
  FrameSource& operator=(const FrameSource&) = delete;
  FrameSource(FrameSource&&) = delete;
  FrameSource& operator=(FrameSource&&) = delete;
  virtual ~FrameSource() = default;

  [[nodiscard]] virtual const FrameSourceInfo& info() const noexcept = 0;

  // The picture with display index `index` (the file / presentation order). Never decodes ahead of what is asked;
  // a coded source may require non-decreasing indices after a seek, a raw source is random access. Errors:
  // OVT_E_INVALID_ARG past the end, OVT_E_CORRUPT for a cut-short frame, OVT_E_IO, OVT_E_CANCELLED.
  // Thread-safe for the raw source; WI-3.321 documents the coded source's rule.
  [[nodiscard]] virtual Result<SourcePicture> picture(uint64_t index) = 0;

  // The display-order presentation time of every picture (§9.3.4 plan_frame_pairs needs it before Scoring).
  [[nodiscard]] virtual Result<StreamTiming> timing() const = 0;

  // Display indices of the random access points, ascending (§9.3.1 step 7 realign_per_gop reads them from
  // StreamIndex.frames[].is_rap). Empty for a source without an index (raw and Y4M), so no GOP is re-aligned.
  [[nodiscard]] virtual std::vector<uint32_t> rap_display_indices() const { return {}; }

  // The frame type and temporal id of every shown picture, sorted by display index (pool::frame_tags of the
  // StreamIndex), for the §9.8.3 `--group-by type,tid` rows (WI-3.312). Empty for a source without an index
  // (raw and Y4M), so no type or tid row is produced.
  [[nodiscard]] virtual std::vector<pool::FrameTag> frame_tags() const { return {}; }
};

// The raw YUV / Y4M source. `raw_format` is the optional `WxH:pix_fmt[:fps]` string (JobSpec ref_raw_format /
// dist_raw_format); empty means the Y4M header, the §8.6.6 sidecar or the heuristics decide. Errors as
// RawFrames::open (container/raw_frames.h). The result opens `path` itself and keeps it open.
[[nodiscard]] Result<std::unique_ptr<FrameSource>> open_raw_frame_source(std::string_view path,
                                                                         std::string_view raw_format);

// True when `path` is a Y4M stream or a file the raw reader should handle (the extension .yuv / .raw / .y4m, or a
// Y4M signature). WI-3.321's factory calls it before trying the coded path.
[[nodiscard]] bool looks_raw(std::string_view path);

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_HOST_FRAME_SOURCE_H
