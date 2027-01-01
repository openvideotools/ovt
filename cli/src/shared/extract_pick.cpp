// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "shared/extract_pick.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

namespace ovt::cli::cmd {

namespace {

constexpr std::uint8_t kAv1SequenceHeader = 1;  // OBU_SEQUENCE_HEADER

// The first id-like field of a parameter set's header tree (the rule of the analysis session and the playback
// host, analysis/session.cpp): vps / sps / pps ids of H.264 and H.265.
std::optional<std::uint64_t> header_ps_id(const fb::SyntaxNode* root) {
  static constexpr std::array<std::string_view, 5> kIdNames = {"vps_video_parameter_set_id", "seq_parameter_set_id",
                                                               "sps_seq_parameter_set_id", "pic_parameter_set_id",
                                                               "pps_pic_parameter_set_id"};
  std::vector<const fb::SyntaxNode*> stack;
  if (root != nullptr) {
    stack.push_back(root);
  }
  while (!stack.empty()) {
    const fb::SyntaxNode* node = stack.back();
    stack.pop_back();
    if (node->name() != nullptr &&
        std::find(kIdNames.begin(), kIdNames.end(), node->name()->string_view()) != kIdNames.end()) {
      return node->uvalue();
    }
    if (node->children() != nullptr) {
      for (std::uint32_t i = node->children()->size(); i > 0; --i) {
        stack.push_back(node->children()->Get(i - 1));
      }
    }
  }
  return std::nullopt;
}

// --raps: "every RAP picture with its parameter sets" (§12.2.7): the last parameter set of each (type, id) before
// the picture's first VCL unit (AV1: the last sequence header), as core/src/index/min_cvs.cpp does. A copy the
// picture carries itself therefore wins over one re-sent earlier and is written once, as one of the picture's own
// units; only copies before the picture's first unit are added here.
void add_parameter_sets_before(const fb::StreamIndex& idx, std::uint32_t first_unit, std::uint32_t first_vcl,
                               std::vector<char>& pick) {
  const auto* sets = idx.parameter_sets();
  if (sets == nullptr) {
    return;
  }
  const bool av1 = idx.codec() == fb::Codec::AV1;
  std::map<std::pair<std::uint8_t, std::int64_t>, std::uint32_t> last;
  for (const fb::Unit* u : *sets) {
    if (u->index() >= first_vcl || (av1 && u->type() != kAv1SequenceHeader)) {
      continue;
    }
    const auto id = av1 ? std::optional<std::uint64_t>{0} : header_ps_id(u->header());
    last[{u->type(), id ? static_cast<std::int64_t>(*id) : -1}] = u->index();
  }
  for (const auto& [key, unit] : last) {
    if (unit < first_unit) {
      pick[unit] = 1;
    }
  }
}

// True for a unit that carries picture data: an H.264 slice (types 1 to 5), an H.265 VCL NAL (types 0 to 31) or an
// AV1 frame, frame header or tile group OBU (same rule as core/src/index/min_cvs.cpp).
bool is_vcl_unit(fb::Codec codec, std::uint32_t type) {
  switch (codec) {
    case fb::Codec::H264:
      return type >= 1 && type <= 5;
    case fb::Codec::H265:
      return type <= 31;
    case fb::Codec::AV1:
      return type == 3 || type == 4 || type == 6;
    default:
      return false;
  }
}

}  // namespace

void pick_own_units(bool raps, const fb::StreamIndex& idx, const fb::FrameInfo& frame,
                    const std::set<std::uint32_t>& sei, std::vector<char>& pick) {
  if (frame.units() == nullptr) {
    return;
  }
  const auto n = static_cast<std::uint32_t>(pick.size());
  std::uint32_t first = n;
  std::uint32_t first_vcl = n;
  for (const std::uint32_t u : *frame.units()) {
    if (u < n && !sei.contains(u)) {
      pick[u] = 1;
    }
    first = std::min(first, u);
    if (u < n && is_vcl_unit(idx.codec(), idx.units()->Get(u)->type())) {
      first_vcl = std::min(first_vcl, u);
    }
  }
  if (raps && first < n) {
    add_parameter_sets_before(idx, first, first_vcl == n ? first : first_vcl, pick);
  }
}

}  // namespace ovt::cli::cmd
