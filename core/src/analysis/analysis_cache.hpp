// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// SessionFrameCache: the SessionCache seam of session.hpp implemented over the FrameCache adapter of chapter 7 §7.5.5
// (WI-2.152). One per ovt_Analysis: the key's source hash, plugin id/version and codec are fixed, only the decode
// index varies.

#ifndef OVT_SRC_ANALYSIS_ANALYSIS_CACHE_HPP
#define OVT_SRC_ANALYSIS_ANALYSIS_CACHE_HPP

#include <cstdint>
#include <optional>
#include <span>

#include "ovt/cxx/analysis/frame_cache.hpp"
#include "ovt/cxx/model/plane.hpp"
#include "ovt_model_generated.h"
#include "session.hpp"

namespace ovt::analysis {

class SessionFrameCache final : public SessionCache {
 public:
  /// @p cache is not owned and must outlive this object. @p base supplies every key field but the decode index.
  /// @p cache_planes is the "cache planes" setting of chapter 6 §6.6.3: when false, store() writes no planes and
  /// records every frame with stage mask 0.
  SessionFrameCache(FrameCache& cache, CacheKey base, bool cache_planes) noexcept;

  std::optional<CachedAnalysis> lookup(std::uint32_t decode_index) noexcept override;
  std::optional<ovt::model::PlaneView> lookup_plane(std::uint32_t decode_index, fb::PlaneStage stage,
                                                    std::uint8_t plane) noexcept override;
  void store(std::uint32_t decode_index, std::span<const std::uint8_t> frame_analysis, std::uint32_t stage_mask,
             std::span<const ovt::model::PlaneView> planes) noexcept override;

 private:
  [[nodiscard]] CacheKey key_of(std::uint32_t decode_index) const;

  FrameCache& cache_;
  CacheKey base_;
  bool cache_planes_;
};

}  // namespace ovt::analysis

#endif  // OVT_SRC_ANALYSIS_ANALYSIS_CACHE_HPP
