// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// IndexSummary builder and standalone FrameInfo serialiser (chapter 12 §12.3.8, WI-1.125c). See index_summary.h.

#include "index/index_summary.h"

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "ovt/cxx/model/canonical.hpp"
#include "ovt/cxx/model/schema_id.hpp"

namespace ovt::index {

namespace {

// The canonical form of a finished buffer whose root is `root_table` (§0.7.5; WI-0.085). The object-API Pack()
// already builds the way canonicalize() does; running the canonical builder over it pins the bytes to one rule.
std::vector<uint8_t> canonical(const flatbuffers::FlatBufferBuilder& fbb, const char* root_table) {
  return model::canonicalize(std::span<const uint8_t>(fbb.GetBufferPointer(), fbb.GetSize()), model::SchemaId::Model,
                             root_table);
}

uint32_t clamp_u32(uint64_t v) noexcept {
  return static_cast<uint32_t>(std::min<uint64_t>(v, std::numeric_limits<uint32_t>::max()));
}

}  // namespace

std::vector<uint8_t> build_index_summary(const fb::StreamIndex& index) {
  constexpr size_t kTypes = static_cast<size_t>(fb::FrameType::MAX) + 1;
  std::array<uint64_t, kTypes> count{};
  std::array<uint64_t, kTypes> bytes{};
  uint32_t raps = 0;
  uint32_t hidden = 0;
  uint32_t gop_len_max = 0;
  uint32_t gop_len = 0;  // the open GOP's length; 0 before the first RAP
  bool in_gop = false;
  const uint32_t frames = index.frames() == nullptr ? 0 : index.frames()->size();
  for (uint32_t i = 0; i < frames; ++i) {
    const fb::FrameInfo& f = *index.frames()->Get(i);
    const auto type = static_cast<size_t>(f.type());
    if (type < kTypes) {
      ++count.at(type);
      bytes.at(type) += f.size_bytes();
    }
    if (!f.shown()) {
      ++hidden;
    }
    if (f.is_rap()) {
      ++raps;
      gop_len_max = std::max(gop_len_max, gop_len);
      gop_len = 0;
      in_gop = true;
    }
    if (in_gop) {
      ++gop_len;
    }
  }
  gop_len_max = std::max(gop_len_max, gop_len);

  std::vector<fb::FrameTypeStat> stats;
  for (size_t t = 0; t < kTypes; ++t) {
    if (count.at(t) != 0) {
      stats.emplace_back(static_cast<fb::FrameType>(t), clamp_u32(count.at(t)), clamp_u32(bytes.at(t) / count.at(t)));
    }
  }
  flatbuffers::FlatBufferBuilder fbb;
  const auto stats_off = fbb.CreateVectorOfStructs(stats);
  fb::IndexSummaryBuilder b(fbb);
  b.add_frames(frames);
  b.add_units(index.units() == nullptr ? 0 : index.units()->size());
  b.add_raps(raps);
  b.add_hidden_frames(hidden);
  b.add_gop_len_max(gop_len_max);
  b.add_stats(stats_off);
  fbb.Finish(b.Finish());
  return canonical(fbb, "ovt.fb.IndexSummary");
}

std::vector<uint8_t> frame_info_buffer(const fb::FrameInfo& frame) {
  fb::FrameInfoT object;
  frame.UnPackTo(&object);
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::FrameInfo::Pack(fbb, &object));
  return canonical(fbb, "ovt.fb.FrameInfo");
}

}  // namespace ovt::index
