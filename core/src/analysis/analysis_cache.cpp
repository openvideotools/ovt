// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// FrameCache (chapter 7 §7.5.5) and SessionFrameCache (WI-2.152): the in-memory LRUs of backbone §0.7.3 in front of
// the disk cache of chapter 6 §6.7, reached through Cache::open_entry() so that rules I1–I6 apply. Every failure of
// the disk layer is a miss or a logged no-op; the host never sees a cache error.

#include "analysis_cache.hpp"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ovt/cxx/analysis/frame_cache.hpp"
#include "ovt/cxx/cache/cache.hpp"
#include "ovt/cxx/cache/error.hpp"
#include "ovt/cxx/log.hpp"
#include "ovt/cxx/model/plane.hpp"
#include "ovt/cxx/model/units.hpp"
#include "ovt_model_generated.h"

namespace ovt::analysis {

namespace {

constexpr const char* kModule = "analysis";

// A verified FrameAnalysis whose frame.id.decode_index is `decode_index`, or nullptr.
const fb::FrameAnalysis* verified(std::span<const std::uint8_t> buffer, std::uint32_t decode_index) noexcept {
  flatbuffers::Verifier verifier(buffer.data(), buffer.size());
  if (!fb::VerifyFrameAnalysisBuffer(verifier)) {
    return nullptr;
  }
  const auto* fa = fb::GetFrameAnalysis(buffer.data());
  if (fa->frame() == nullptr || fa->frame()->id() == nullptr ||
      fa->frame()->id()->decode_index() != static_cast<std::int32_t>(decode_index)) {
    return nullptr;
  }
  return fa;
}

}  // namespace

struct FrameCache::Impl {
  struct Grid {
    std::string key;
    CacheHit hit;
  };
  struct PlaneFrame {
    std::string key;
    std::map<std::pair<std::uint8_t, std::uint8_t>, ovt::cache::PlaneData> planes;  // (stage, plane) → bytes
  };

  Impl(ovt::cache::Cache* c, Limits l) : cache(c), limits(l) {
    if (limits.grids == 0 || limits.plane_frames == 0) {
      throw std::invalid_argument("FrameCache: a budget of 0 frames");
    }
  }

  // "<hex>|<plugin id>|<plugin version>", the entry of a key; with "|<decode index>" appended, the frame.
  static std::string entry_key(const CacheKey& key) {
    return fmt::format("{}|{}|{}", ovt::cache::hex(key.source_hash), key.plugin_id, key.plugin_version);
  }
  static std::string frame_key(const CacheKey& key) { return fmt::format("{}|{}", entry_key(key), key.decode_index); }

  // The invalidating entry of the key's stream and plugin (§6.7.3), opened once; nullptr (and one warning) when the
  // cache cannot serve it. Caller holds mu.
  std::shared_ptr<ovt::cache::Entry> entry_for(const CacheKey& key) {
    if (cache == nullptr) {
      return nullptr;
    }
    const std::string ek = entry_key(key);
    if (auto it = entries.find(ek); it != entries.end()) {
      return it->second;
    }
    if (failed_entries.contains(ek)) {
      return nullptr;
    }
    try {
      auto entry =
          cache->open_entry(key.source_hash, key.codec, ovt::cache::SelectedPlugin{key.plugin_id, key.plugin_version});
      entries.emplace(ek, entry);
      return entry;
    } catch (const std::exception& e) {
      failed_entries.insert(ek);
      ovt::log::write(ovt::log::Level::Warn, kModule, "",
                      fmt::format("analysis cache entry {} unusable, caching off for this stream: {}",
                                  ovt::cache::hex(key.source_hash), e.what()));
      return nullptr;
    }
  }

  // The PlaneStage bits whose every PlaneRef of `fa` has a plane file in `entry` (a disk record's stage mask).
  static std::uint32_t disk_stage_mask(const ovt::cache::Entry& entry, const fb::FrameAnalysis& fa,
                                       std::uint32_t decode_index) {
    std::uint32_t present = 0;
    std::uint32_t missing = 0;
    if (fa.planes() != nullptr) {
      for (const fb::PlaneRef* p : *fa.planes()) {
        const auto bit = ovt::model::stage_bit(p->stage());  // 0 for a stage outside the enum: neither side
        if (entry.has_plane(decode_index, p->stage(), p->plane())) {
          present |= bit;
        } else {
          missing |= bit;
        }
      }
    }
    return present & ~missing;
  }

  // Memory LRU of FrameAnalysis buffers. Caller holds mu.
  void touch_grid(std::list<Grid>::iterator it) { grids.splice(grids.begin(), grids, it); }
  void put_grid(const std::string& key, CacheHit hit) {
    if (auto it = grid_index.find(key); it != grid_index.end()) {
      it->second->hit = std::move(hit);
      touch_grid(it->second);
      return;
    }
    grids.push_front(Grid{key, std::move(hit)});
    grid_index[key] = grids.begin();
    while (grids.size() > limits.grids) {
      grid_index.erase(grids.back().key);
      grids.pop_back();
    }
  }

  // Memory LRU of planes read back from disk, grouped per frame. Caller holds mu.
  PlaneFrame& plane_frame(const std::string& key) {
    if (auto it = plane_index.find(key); it != plane_index.end()) {
      plane_frames.splice(plane_frames.begin(), plane_frames, it->second);
      return *it->second;
    }
    plane_frames.push_front(PlaneFrame{key, {}});
    plane_index[key] = plane_frames.begin();
    while (plane_frames.size() > limits.plane_frames) {
      plane_index.erase(plane_frames.back().key);
      plane_frames.pop_back();
    }
    return plane_frames.front();
  }

  ovt::cache::Cache* cache;
  Limits limits;
  mutable std::mutex mu;
  std::map<std::string, std::shared_ptr<ovt::cache::Entry>> entries;
  std::set<std::string> failed_entries;
  std::list<Grid> grids;  // most recently used first
  std::map<std::string, std::list<Grid>::iterator> grid_index;
  std::list<PlaneFrame> plane_frames;  // most recently used first
  std::map<std::string, std::list<PlaneFrame>::iterator> plane_index;
  Stats stats;
};

FrameCache::FrameCache(ovt::cache::Cache* cache) : FrameCache(cache, Limits{}) {}

FrameCache::FrameCache(ovt::cache::Cache* cache, Limits limits) : impl_(std::make_unique<Impl>(cache, limits)) {}

FrameCache::~FrameCache() = default;

bool FrameCache::enabled() const noexcept {
  return impl_->cache != nullptr;
}

FrameCache::Stats FrameCache::stats() const {
  const std::lock_guard<std::mutex> lock(impl_->mu);
  Stats s = impl_->stats;
  s.resident_grids = static_cast<std::uint32_t>(impl_->grids.size());
  s.resident_plane_frames = static_cast<std::uint32_t>(impl_->plane_frames.size());
  return s;
}

std::optional<CacheHit> FrameCache::lookup(const CacheKey& key) const {
  const std::lock_guard<std::mutex> lock(impl_->mu);
  if (impl_->cache == nullptr) {
    ++impl_->stats.misses;
    return std::nullopt;
  }
  const std::string fk = Impl::frame_key(key);
  if (auto it = impl_->grid_index.find(fk); it != impl_->grid_index.end()) {
    impl_->touch_grid(it->second);
    ++impl_->stats.memory_hits;
    return it->second->hit;
  }
  try {
    const auto entry = impl_->entry_for(key);
    if (entry == nullptr) {
      ++impl_->stats.misses;
      return std::nullopt;
    }
    auto bytes = entry->get_frame(key.decode_index);  // I5: a bad or foreign record is deleted and missed
    if (!bytes) {
      ++impl_->stats.misses;
      return std::nullopt;
    }
    const fb::FrameAnalysis* fa = verified(*bytes, key.decode_index);
    // Entries are shared per source hash, and the plugin that Cache::open_entry() compares against is the one of the
    // last open: two plugins on one stream (A/B) would otherwise see each other's records.
    if (fa != nullptr && (fa->plugin_id() == nullptr || fa->plugin_version() == nullptr ||
                          fa->plugin_id()->string_view() != key.plugin_id ||
                          fa->plugin_version()->string_view() != key.plugin_version)) {
      fa = nullptr;
    }
    if (fa == nullptr) {
      ++impl_->stats.misses;
      return std::nullopt;
    }
    CacheHit hit{std::move(*bytes), Impl::disk_stage_mask(*entry, *fa, key.decode_index)};
    impl_->put_grid(fk, hit);
    ++impl_->stats.disk_hits;
    return hit;
  } catch (const std::exception& e) {
    ovt::log::write(ovt::log::Level::Warn, kModule, "",
                    fmt::format("analysis cache lookup of frame {} failed: {}", key.decode_index, e.what()));
    ++impl_->stats.misses;
    return std::nullopt;
  }
}

std::optional<ovt::model::PlaneView> FrameCache::lookup_plane(const CacheKey& key, std::uint8_t stage,
                                                              std::uint8_t plane) const {
  const std::lock_guard<std::mutex> lock(impl_->mu);
  if (impl_->cache == nullptr || ovt::model::stage_token(static_cast<fb::PlaneStage>(stage)).empty()) {
    return std::nullopt;
  }
  const std::string fk = Impl::frame_key(key);
  const auto slot = std::make_pair(stage, plane);
  if (auto it = impl_->plane_index.find(fk); it != impl_->plane_index.end()) {
    if (auto p = it->second->planes.find(slot); p != it->second->planes.end()) {
      impl_->plane_frame(fk);  // touch
      return p->second.view;
    }
  }
  try {
    const auto entry = impl_->entry_for(key);
    if (entry == nullptr) {
      return std::nullopt;
    }
    auto data = entry->get_plane(key.decode_index, static_cast<fb::PlaneStage>(stage), plane);  // I6
    if (!data) {
      return std::nullopt;
    }
    Impl::PlaneFrame& frame = impl_->plane_frame(fk);
    auto& stored = frame.planes[slot];
    stored = std::move(*data);
    stored.view.data = stored.bytes.data();  // the view follows the moved bytes
    return stored.view;
  } catch (const std::exception& e) {
    ovt::log::write(ovt::log::Level::Warn, kModule, "",
                    fmt::format("analysis cache plane lookup of frame {} failed: {}", key.decode_index, e.what()));
    return std::nullopt;
  }
}

void FrameCache::store(const CacheKey& key, std::span<const std::uint8_t> frame_analysis, std::uint32_t stage_mask,
                       std::span<const ovt::model::PlaneView> planes) {
  const std::lock_guard<std::mutex> lock(impl_->mu);
  if (impl_->cache == nullptr) {
    return;
  }
  if (verified(frame_analysis, key.decode_index) == nullptr) {
    ++impl_->stats.store_failures;
    ovt::log::write(
        ovt::log::Level::Warn, kModule, "",
        fmt::format("analysis cache: frame {} not stored: buffer is not its FrameAnalysis", key.decode_index));
    return;
  }
  const std::string fk = Impl::frame_key(key);
  impl_->put_grid(fk, CacheHit{{frame_analysis.begin(), frame_analysis.end()}, stage_mask});
  try {
    const auto entry = impl_->entry_for(key);
    if (entry == nullptr) {
      ++impl_->stats.store_failures;
      return;
    }
    entry->put_frame(key.decode_index, frame_analysis);  // zstd-compressed, atomic per file (§6.7.2)
    if (stage_mask != 0) {                               // §7.5.5: plane blobs of intermediate frames are never stored
      for (const ovt::model::PlaneView& view : planes) {
        const auto stage = static_cast<fb::PlaneStage>(view.stage);
        if ((ovt::model::stage_bit(stage) & stage_mask) != 0) {  // 0 for a stage outside the enum
          entry->put_plane(key.decode_index, stage, view.plane, view);
        }
      }
    }
  } catch (const std::exception& e) {
    ++impl_->stats.store_failures;
    ovt::log::write(ovt::log::Level::Warn, kModule, "",
                    fmt::format("analysis cache: frame {} not written: {}", key.decode_index, e.what()));
  }
}

// ---- SessionFrameCache ------------------------------------------------------------------------------------------

SessionFrameCache::SessionFrameCache(FrameCache& cache, CacheKey base, bool cache_planes) noexcept
    : cache_(cache), base_(std::move(base)), cache_planes_(cache_planes) {}

CacheKey SessionFrameCache::key_of(std::uint32_t decode_index) const {
  CacheKey key = base_;
  key.decode_index = decode_index;
  return key;
}

std::optional<CachedAnalysis> SessionFrameCache::lookup(std::uint32_t decode_index) noexcept {
  try {
    auto hit = cache_.lookup(key_of(decode_index));
    if (!hit) {
      return std::nullopt;
    }
    return CachedAnalysis{std::move(hit->frame_analysis), hit->stage_mask};
  } catch (...) {
    return std::nullopt;  // std::bad_alloc: a miss
  }
}

std::optional<ovt::model::PlaneView> SessionFrameCache::lookup_plane(std::uint32_t decode_index, fb::PlaneStage stage,
                                                                     std::uint8_t plane) noexcept {
  try {
    return cache_.lookup_plane(key_of(decode_index), static_cast<std::uint8_t>(stage), plane);
  } catch (...) {
    return std::nullopt;
  }
}

void SessionFrameCache::store(std::uint32_t decode_index, std::span<const std::uint8_t> frame_analysis,
                              std::uint32_t stage_mask, std::span<const ovt::model::PlaneView> planes) noexcept {
  try {
    // "cache planes" off: the record is stored as plane-less (stage mask 0) in memory and on disk alike, so a later
    // lookup never claims planes that were not written.
    cache_.store(key_of(decode_index), frame_analysis, cache_planes_ ? stage_mask : 0U,
                 cache_planes_ ? planes : std::span<const ovt::model::PlaneView>{});
  } catch (...) {
    // std::bad_alloc while copying: the frame is simply not cached
  }
}

}  // namespace ovt::analysis

// TEMPORARY proof of the clang-tidy PR path (#1411); reverted before merge.
namespace ovt::analysis {
[[maybe_unused]] static int tidy_proof_cache() {
  int uninitialised;
  uninitialised = 1;
  return uninitialised;
}
}  // namespace ovt::analysis
