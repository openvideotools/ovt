// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The IndexSummary of a built StreamIndex and the standalone FrameInfo buffer behind ovt_stream_index_summary()
// and ovt_stream_frame_info() (chapter 12 §12.3.8, WI-1.125c). Module-internal, not installed.
//
// SPEC-ASSUMPTION(#1361): the IndexSummary table (frames, units, raps, hidden_frames, gop_len_max, stats in
// FrameType order) and the "byte-identical to index.frames[i] serialised alone with the canonical builder" rule for
// frame_info come from the #1361 ruling; the chapter 6 and §12.3.8 text follows in the spec pass.

#ifndef OVT_INDEX_INDEX_SUMMARY_H
#define OVT_INDEX_INDEX_SUMMARY_H

#include <cstdint>
#include <vector>

#include "ovt_model_generated.h"

namespace ovt::index {

/// The IndexSummary of `index` (a verified StreamIndex, partial or complete) as a finished, not size-prefixed,
/// canonical (§0.7.5) FlatBuffer with root ovt.fb.IndexSummary. `gop_len_max` is the longest RAP-to-RAP span in
/// decode order, as `ovt index --summary` counts GOPs: frames before the first RAP belong to no GOP, the last GOP
/// runs to the end of the index; 0 when the index has no RAP. `stats` holds one FrameTypeStat per FrameType that
/// occurs, in enum order, with avg_bytes = floor(Σ size_bytes / count) clamped to uint32. Deterministic.
[[nodiscard]] std::vector<uint8_t> build_index_summary(const fb::StreamIndex& index);

/// `frame` serialised alone: a finished, not size-prefixed, canonical FlatBuffer with root ovt.fb.FrameInfo and
/// no file identifier (the ref_state nested buffer is copied as stored). Byte-identical for equal frames.
[[nodiscard]] std::vector<uint8_t> frame_info_buffer(const fb::FrameInfo& frame);

}  // namespace ovt::index

#endif  // OVT_INDEX_INDEX_SUMMARY_H
