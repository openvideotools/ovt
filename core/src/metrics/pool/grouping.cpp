// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Frame-type, temporal-layer and scene grouping (chapter 9 §9.8.3; WI-3.311). See grouping.h.

#include "metrics/pool/grouping.h"

#include <algorithm>
#include <map>
#include <string>
#include <utility>

#include "metrics/pool/pooling.h"

namespace ovt::metrics::pool {

namespace {

using FramePtrs = std::vector<const ovt::fb::FrameScoreT*>;

std::unique_ptr<ovt::fb::PoolingGroupT> make_group(std::string key, uint32_t result_index, const FramePtrs& frames) {
  auto g = std::make_unique<ovt::fb::PoolingGroupT>();
  g->key = std::move(key);
  g->result_index = result_index;
  const PooledStats stats = pool_fixed(std::span<const ovt::fb::FrameScoreT* const>(frames));
  g->frame_count = stats.frames_used;
  store_fixed(stats, *g);
  return g;
}

const FrameTag* find_tag(std::span<const FrameTag> sorted, int32_t display_index) noexcept {
  const auto it = std::lower_bound(sorted.begin(), sorted.end(), display_index,
                                   [](const FrameTag& t, int32_t d) { return t.display_index < d; });
  return it != sorted.end() && it->display_index == display_index ? &*it : nullptr;
}

}  // namespace

std::vector<FrameTag> frame_tags(const ovt::fb::StreamIndex& index) {
  std::vector<FrameTag> tags;
  if (index.frames() == nullptr) {
    return tags;
  }
  tags.reserve(index.frames()->size());
  for (const ovt::fb::FrameInfo* f : *index.frames()) {
    if (f == nullptr || f->id() == nullptr || f->id()->display_index() < 0) {
      continue;
    }
    tags.push_back(FrameTag{f->id()->display_index(), f->type(), f->temporal_id()});
  }
  std::stable_sort(tags.begin(), tags.end(),
                   [](const FrameTag& a, const FrameTag& b) { return a.display_index < b.display_index; });
  return tags;
}

std::vector<std::unique_ptr<ovt::fb::PoolingGroupT>> pooling_groups(
    const ovt::fb::MetricsResultT& result, uint32_t result_index, std::span<const FrameTag> tags,
    std::span<const std::unique_ptr<ovt::fb::SceneSegmentT>> scenes, uint32_t group_by) {
  std::vector<FrameTag> sorted(tags.begin(), tags.end());
  std::stable_sort(sorted.begin(), sorted.end(),
                   [](const FrameTag& a, const FrameTag& b) { return a.display_index < b.display_index; });

  // (bit, value) -> frames: the map order is the row order (types in enum order, tids ascending, scenes by position).
  std::map<std::pair<uint32_t, uint32_t>, FramePtrs> buckets;
  for (const auto& fs : result.frames) {
    if (fs == nullptr || fs->frame == nullptr) {
      continue;
    }
    const int32_t d = fs->frame->display_index();
    if (const FrameTag* t = find_tag(sorted, d); t != nullptr) {
      if (t->type != ovt::fb::FrameType::Unknown) {
        buckets[{kGroupByType, static_cast<uint32_t>(t->type)}].push_back(fs.get());
      }
      buckets[{kGroupByTid, t->temporal_id}].push_back(fs.get());
    }
    // Scene segments are in reference display indices (§9.8.2), like FrameScore.ref_frame (#1394); `frame` is the
    // distorted picture and stands in only for a NoReference job, whose ref_frame is absent.
    const int32_t ref_d = fs->ref_frame != nullptr ? fs->ref_frame->display_index() : d;
    for (size_t s = 0; s < scenes.size(); ++s) {
      if (scenes[s] != nullptr && ref_d >= scenes[s]->first_display_index && ref_d <= scenes[s]->last_display_index) {
        buckets[{kGroupByScene, static_cast<uint32_t>(s)}].push_back(fs.get());
      }
    }
  }

  std::vector<std::unique_ptr<ovt::fb::PoolingGroupT>> out;
  for (const auto& [bucket, frames] : buckets) {
    const auto [bit, value] = bucket;
    if ((group_by & bit) == 0) {
      continue;
    }
    std::string key;
    if (bit == kGroupByType) {
      key = std::string("type:") + ovt::fb::EnumNameFrameType(static_cast<ovt::fb::FrameType>(value));
    } else if (bit == kGroupByTid) {
      key = "tid:" + std::to_string(value);
    } else {
      key = "scene:" + std::to_string(scenes[value]->index);
    }
    out.push_back(make_group(std::move(key), result_index, frames));
  }
  return out;
}

}  // namespace ovt::metrics::pool
