// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Test-visible internals of the ovt_Analysis handle (core/src/api/analysis_api.cpp). Module-internal: the analysis
// tests link the module objects and read the handle's PictureStore statistics to check the plane LRU of backbone
// §0.7 rule 3 directly (WI-2.523 AT1), instead of through allocator-dependent RSS alone. Not installed, not exported.

#ifndef OVT_SRC_API_ANALYSIS_INTERNAL_HPP
#define OVT_SRC_API_ANALYSIS_INTERNAL_HPP

#include <cstdint>
#include <vector>

#include "ovt/analysis.h"
#include "ovt/cxx/model/picture_store.hpp"

namespace ovt::api {

// The statistics of the PictureStore behind `analysis` (resident plane frames and bytes, evictions, …).
[[nodiscard]] ovt::model::PictureStore::Stats analysis_store_stats(const ovt_Analysis& analysis);

// WI-2.521d: what the verify handle (verify_api.cpp) needs of an ovt_Analysis without the handle's definition: the
// stream it is bound to (the "same ovt_Stream" rule of ovt_verify_open) and the plane LRU depth its maps mirror.
[[nodiscard]] ovt_Stream* analysis_stream(const ovt_Analysis& analysis) noexcept;
[[nodiscard]] uint32_t analysis_plane_lru_frames(const ovt_Analysis& analysis) noexcept;
// ovt_analysis_frame() with the FrameAnalysis in a std::vector instead of a caller-owned ovt_Buffer (no round trip
// through the C allocator inside the library); the same busy guard, job boundary and statuses.
[[nodiscard]] ovt_status analysis_frame_bytes(ovt_Analysis& analysis, int decode_index, uint32_t plane_stage_mask,
                                              ovt_Job* job, std::vector<uint8_t>& out) noexcept;

}  // namespace ovt::api

#endif  // OVT_SRC_API_ANALYSIS_INTERNAL_HPP
