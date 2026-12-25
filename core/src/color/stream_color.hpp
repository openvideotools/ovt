// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_stream_color (chapter 12 §12.3.8, WI-1.240a): one ovt_ColorDescription per stream (FR-HDR-001). The bitstream
// side comes from the stream's own StreamIndex: the parameter sets, SEI and metadata OBUs of the first random access
// points, read through the bitstream probe core (color/bitstream_probe.hpp) within the §8.4.6 bounds. The container
// side is the HdrMetadata summary of the track (ISOBMFF, §8.4.6). merge_color (§7.6.3) combines them with the
// bitstream description as `decoded`: a specified bitstream code wins and the container fills unspecified ones. A
// conflict is logged once per stream at Warning, module `index`, prefixed `ovt_stream_color:`. Internal to libovt-core.

#ifndef OVT_COLOR_STREAM_COLOR_HPP
#define OVT_COLOR_STREAM_COLOR_HPP

#include <cstdint>

#include "ovt/color.h"
#include "ovt/status.h"

struct ovt_Stream;

namespace ovt::color {

/// The §8.4.6 probe bounds (WI-1.223b HdrProbeOptions defaults): the units of at most `max_sync_frames` random access
/// frames, and at most `max_bytes` unit bytes read.
struct StreamColorBounds {
  uint32_t max_sync_frames = 8;
  uint64_t max_bytes = uint64_t{16} << 20U;
};

/// The merged description of `stream`, whose index is built. Rules of the result (WI-1.240 ruling, #1356): an
/// unspecified primaries / transfer / matrix is H.273 code 2; chroma_siting 0 is unknown; a missing MDCV or CLL group
/// is all zero; struct_size is 44. OVT_E_UNSUPPORTED for a codec without a unit map. Throws io::IoError when the file
/// fails.
[[nodiscard]] ovt_status stream_color(ovt_Stream& stream, ovt_ColorDescription& out,
                                      const StreamColorBounds& bounds = {});

}  // namespace ovt::color

#endif  // OVT_COLOR_STREAM_COLOR_HPP
