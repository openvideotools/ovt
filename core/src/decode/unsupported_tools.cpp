// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// #1538: DEC-PLAY-0004, the coding tools libavcodec does not decode (unsupported_tools.hpp).

#include "decode/unsupported_tools.hpp"

#include <fmt/format.h>

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "ovt/cxx/bitreader.hpp"
#include "ovt/cxx/rbsp.hpp"
#include "syntax/common/parameter_set.h"
#include "syntax/common/syntax_node_buffer.h"

namespace ovt::decode {
namespace {

constexpr uint8_t kNonIdrSlice = 1;
constexpr uint8_t kIdrSlice = 5;
constexpr uint8_t kPps = 8;
constexpr std::size_t kMaxPpsId = 255;    // §7.4.2.2: pic_parameter_set_id in 0..255
constexpr std::size_t kSlicePrefix = 32;  // NAL header + first_mb_in_slice, slice_type, pic_parameter_set_id

std::vector<uint8_t> read_span(const ovt::fb::Unit& unit, const ovt::io::RandomAccessFile& file, std::size_t cap) {
  const auto* span = unit.file_span();
  if (span == nullptr || span->length() == 0) {
    return {};
  }
  std::vector<uint8_t> bytes(std::min<std::size_t>(span->length(), cap));
  bytes.resize(file.read(span->offset(), bytes.size(), bytes.data()));
  return bytes;
}

// Depth-first, in document order.
const ovt::syntax::SyntaxNodeData* find_node(const ovt::syntax::SyntaxNodeData* first, std::string_view name) {
  std::vector<const ovt::syntax::SyntaxNodeData*> pending{first};
  while (!pending.empty()) {
    const auto* n = pending.back();
    pending.pop_back();
    if (n == nullptr) {
      continue;
    }
    if (n->name == name) {
      return n;
    }
    pending.push_back(n->next_sibling);
    pending.push_back(n->first_child);
  }
  return nullptr;
}

struct PpsGroups {
  uint32_t id = 0;
  bool slice_groups = false;
};

// OVT's own PPS parser (§7.3.2.2, core/src/syntax/h264/pps.cpp). Both fields come before anything that needs the
// SPS, so no ParameterSetContext is needed.
std::optional<PpsGroups> pps_groups(const ovt::fb::Unit& unit, const ovt::io::RandomAccessFile& file) {
  const std::vector<uint8_t> bytes = read_span(unit, file, SIZE_MAX);
  const ovt::syntax::ParameterSetResult r = ovt::syntax::parse_parameter_set(ovt::fb::Codec::H264, bytes);
  const auto* root = r.tree.root();
  const auto* id = root != nullptr ? find_node(root->first_child, "pic_parameter_set_id") : nullptr;
  const auto* groups = root != nullptr ? find_node(root->first_child, "num_slice_groups_minus1") : nullptr;
  if (id == nullptr || groups == nullptr || id->uvalue > kMaxPpsId) {
    return std::nullopt;
  }
  return PpsGroups{static_cast<uint32_t>(id->uvalue), groups->uvalue > 0};
}

// §7.3.3: first_mb_in_slice, slice_type and pic_parameter_set_id open every slice header.
std::optional<uint32_t> slice_pps_id(const ovt::fb::Unit& unit, const ovt::io::RandomAccessFile& file) {
  const ovt::Rbsp rbsp = ovt::rbsp_from_nal(read_span(unit, file, kSlicePrefix));
  if (rbsp.rbsp.size() < 2) {
    return std::nullopt;
  }
  try {
    ovt::BitReader br(std::span<const uint8_t>(rbsp.rbsp).subspan(1));
    (void)br.ue();
    (void)br.ue();
    return br.ue();
  } catch (const ovt::ParseError&) {
    return std::nullopt;
  }
}

std::string_view fmo(const ovt::fb::StreamIndex& index, const ovt::io::RandomAccessFile& file) {
  const auto* sets = index.parameter_sets();
  const auto* units = index.units();
  if (sets == nullptr || units == nullptr) {
    return {};
  }
  bool any = false;
  for (const auto* set : *sets) {
    if (set->type() == kPps) {
      const auto p = pps_groups(*set, file);
      any = any || (p && p->slice_groups);
    }
  }
  if (!any) {
    return {};
  }
  // The PPS a slice refers to is the last one with its id before it (§7.4.1.2.1), so walk in stream order.
  std::bitset<kMaxPpsId + 1> groups;
  for (const auto* unit : *units) {
    if (unit->type() == kPps) {
      if (const auto p = pps_groups(*unit, file)) {
        groups.set(p->id, p->slice_groups);
      }
    } else if ((unit->type() == kNonIdrSlice || unit->type() == kIdrSlice) && groups.any()) {
      if (const auto id = slice_pps_id(*unit, file); id && *id <= kMaxPpsId && groups.test(*id)) {
        return kToolFmo;
      }
    }
  }
  return {};
}

}  // namespace

std::string_view unsupported_tool(const ovt::fb::StreamIndex& index, const ovt::io::RandomAccessFile& file) noexcept {
  try {
    return index.codec() == ovt::fb::Codec::H264 ? fmo(index, file) : std::string_view{};
  } catch (...) {  // IoError, bad_alloc: the decoder reports what it meets
    return {};
  }
}

std::string unsupported_tool_message(std::string_view tool) {
  return fmt::format("the stream uses {}, which the playback decoder does not support", tool);
}

}  // namespace ovt::decode
