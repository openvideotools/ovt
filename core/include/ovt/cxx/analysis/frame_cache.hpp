// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt::analysis::FrameCache: the adapter through which the analysis host talks to the disk cache (chapter 7 §7.5.5,
// WI-2.152). It keys FrameAnalysis buffers and plane blobs by (source hash, plugin id, plugin version, decode
// index), keeps the in-memory LRUs of backbone §0.7.3 (64 FrameAnalysis buffers, planes of 4 frames; 16 and 2 on
// Android) in front of ovt::cache::Cache, and turns every cache failure into a miss (lookups) or a logged no-op
// (stores), so the host never sees a cache error.
// C++ helper header (D22): semi-public, no ABI promise, never included from a C header.

#ifndef OVT_CXX_ANALYSIS_FRAME_CACHE_HPP
#define OVT_CXX_ANALYSIS_FRAME_CACHE_HPP

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ovt/cxx/model/plane.hpp"
#include "ovt_model_generated.h"

namespace ovt::cache {
class Cache;
}  // namespace ovt::cache

namespace ovt::analysis {

/// The key of one cached FrameAnalysis (§7.5.5). `plugin_version` is part of the key so that a plugin upgrade
/// re-analyses; the schema major is checked by the cache itself (chapter 6 §6.7.3 I3); `source_hash` changes with
/// the file.
struct CacheKey {
  std::array<std::uint8_t, 32> source_hash{};  ///< StreamIndex.source_hash (chapter 6 §6.2.8)
  std::string plugin_id;                       ///< ovt_AnalysisCaps.id
  std::string plugin_version;                  ///< ovt_AnalysisCaps.version
  std::uint32_t decode_index = 0;
  // SPEC-ASSUMPTION(#899): §7.5.5 lists no codec in the key, but Cache::open_entry() needs the stream's codec to
  // apply rule I4 to an index.fb already in the entry, so the key carries it; it does not take part in the lookup.
  fb::Codec codec = fb::Codec::Unknown;
};

/// What FrameCache::lookup() returns (§7.5.5).
struct CacheHit {
  std::vector<std::uint8_t> frame_analysis;  ///< verified FrameAnalysis buffer ("OVTA"), not size-prefixed
  /// PlaneStage bits (1 << ovt.fb.PlaneStage) whose planes are also cached for this frame: the mask the frame was
  /// stored with while the record is in memory, the stages whose every PlaneRef has a plane file when it is read
  /// back from disk. 0 for an intermediate frame.
  std::uint32_t stage_mask = 0;
};

class FrameCache {
 public:
  /// The in-memory LRU budgets of backbone §0.7.3 / chapter 6 §6.6.3.
  struct Limits {
#if defined(__ANDROID__)
    std::uint32_t grids = 16;        ///< FrameAnalysis buffers kept in memory
    std::uint32_t plane_frames = 2;  ///< frames whose planes read back from disk are kept in memory
#else
    std::uint32_t grids = 64;
    std::uint32_t plane_frames = 4;
#endif
  };

  /// Counters for tests and `ovt cache` reporting.
  struct Stats {
    std::uint32_t resident_grids = 0;         ///< FrameAnalysis buffers in memory (≤ Limits::grids)
    std::uint32_t resident_plane_frames = 0;  ///< frames with planes in memory (≤ Limits::plane_frames)
    std::uint64_t memory_hits = 0;            ///< lookup() answered from memory
    std::uint64_t disk_hits = 0;              ///< lookup() answered from the disk cache
    std::uint64_t misses = 0;                 ///< lookup() answered with std::nullopt
    std::uint64_t store_failures = 0;         ///< store() calls whose disk write failed (logged, not thrown)
  };

  /// @p cache is not owned and must outlive the FrameCache; nullptr = caching disabled (`--no-cache`): lookups
  /// miss, stores are no-ops. Throws std::invalid_argument when a budget in @p limits is 0.
  explicit FrameCache(ovt::cache::Cache* cache);
  FrameCache(ovt::cache::Cache* cache, Limits limits);
  ~FrameCache();
  FrameCache(const FrameCache&) = delete;
  FrameCache& operator=(const FrameCache&) = delete;
  FrameCache(FrameCache&&) = delete;
  FrameCache& operator=(FrameCache&&) = delete;

  /// The FrameAnalysis of @p key: from memory, else from the disk cache through Cache::open_entry(), which applies
  /// chapter 6 §6.7.3 I5 (a record of another plugin or a corrupt file is deleted and missed). Any failure,
  /// including an unusable cache root, is a miss. A disk hit becomes the most recently used memory record.
  [[nodiscard]] std::optional<CacheHit> lookup(const CacheKey& key) const;

  /// One plane of the frame @p key (I6 applies; any failure is a miss). The view points at memory owned by this
  /// FrameCache's plane LRU: it stays valid until the next lookup_plane() or store() call, or until destruction.
  /// Callers copy it (the Session puts it into the stream's PictureStore) before calling again.
  [[nodiscard]] std::optional<ovt::model::PlaneView> lookup_plane(const CacheKey& key, std::uint8_t stage,
                                                                  std::uint8_t plane) const;

  /// Records @p frame_analysis (a finished FrameAnalysis buffer whose frame.id.decode_index equals
  /// key.decode_index) in memory and in the disk cache (frames/<idx>.fa.zst, atomic per file). @p planes are
  /// written to planes/ only when @p stage_mask is not 0 (§7.5.5: plane blobs of intermediate frames are never
  /// stored) and only those whose PlaneView::stage bit is in @p stage_mask; each PlaneView carries its stage and
  /// plane. I/O and validation errors are logged at warn level and counted, never thrown.
  void store(const CacheKey& key, std::span<const std::uint8_t> frame_analysis, std::uint32_t stage_mask,
             std::span<const ovt::model::PlaneView> planes = {});

  /// Whether a disk cache is attached (false for the nullptr constructor).
  [[nodiscard]] bool enabled() const noexcept;
  [[nodiscard]] Stats stats() const;

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
};

}  // namespace ovt::analysis

#endif  // OVT_CXX_ANALYSIS_FRAME_CACHE_HPP
