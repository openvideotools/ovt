// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The FrameSource of a coded input (chapter 9 §9.2.3 Probing; WI-3.321): file → container → stream → StreamIndex →
// software playback decoder (ovt_decoder_open with prefer_hw = 0: hardware decoders are not bit-exact and MUST NOT
// feed metrics), and the factory the MetricJob opens its inputs with. Internal header of the metrics module.
// WI-3.322 owns frame_source.h and the raw source; this file adds the coded one.
//
// Access rule of the coded source: one thread at a time; picture(i) decodes forward from the last picture handed
// out, so indices should be non-decreasing. Asking for the last index again returns the same picture without
// decoding (resample_to_reference pairs one distorted frame with several reference frames); a smaller index, or one
// far ahead of the decoder, seeks to the random access point at or before it (ovt_decoder_seek).

#ifndef OVT_SRC_METRICS_HOST_CODED_FRAME_SOURCE_H
#define OVT_SRC_METRICS_HOST_CODED_FRAME_SOURCE_H

#include <memory>
#include <string>

#include "metrics/host/frame_source.h"
#include "ovt/cxx/result.hpp"
#include "ovt/decode.h"
#include "ovt/jobs.h"

namespace ovt::metrics {

// The PictureView of a decoded picture (planar Y, U, V; the conformance window as the crop_* fields).
// OVT_E_INVALID_ARG for a picture with no luma plane or an unsupported sample size.
[[nodiscard]] Result<PictureView> picture_view(const ovt_Picture& picture);

// Opens video track `track` (-1 = the first H.264/H.265/AV1 track, as ovt_stream_open) of `path` and builds its
// StreamIndex; `cancel` (nullable) cancels the index build. Errors are those of ovt_file_open, ovt_container_open,
// ovt_stream_open, ovt_stream_build_index and ovt_decoder_open, with the path in the message.
[[nodiscard]] Result<std::unique_ptr<FrameSource>> open_coded_frame_source(const std::string& path, int track,
                                                                           ovt_Job* cancel);

// The source a MetricJob reads one input through: the raw / Y4M source of WI-3.322 when looks_raw(path) (with
// `raw_format`, the JobSpec ref_raw_format / dist_raw_format string, empty = sidecar or heuristics), else the coded
// source. `track` applies to coded files only.
[[nodiscard]] Result<std::unique_ptr<FrameSource>> open_frame_source(const std::string& path, int track,
                                                                     const std::string& raw_format, ovt_Job* cancel);

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_HOST_CODED_FRAME_SOURCE_H
