// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
#include "hevc_ctb_layout.hpp"

#include <algorithm>
#include <numeric>
#include <tuple>
#include <utility>

#include "rbsp_bits.hpp"

namespace ovt::ffmpeg {

namespace {

constexpr uint8_t kNalVclLast = 31;  // VCL NAL unit types are 0..31
constexpr uint8_t kNalIrapFirst = 16;
constexpr uint8_t kNalIrapLast = 23;
constexpr uint8_t kNalSps = 33;
constexpr uint8_t kNalPps = 34;
constexpr uint32_t kMaxSide = 16888;   // the plugin's largest picture side (H264Analysis::kMaxPictureSamples)
constexpr uint32_t kMaxTileCols = 20;  // MaxTileCols and MaxTileRows of the highest level (Table A.8)
constexpr uint32_t kMaxTileRows = 22;

// profile_tier_level(1, max_sub_layers_minus1) (§7.3.3): read and dropped.
void skip_profile_tier_level(Bits* b, uint32_t max_sub_layers_minus1) {
  b->u(8);   // general_profile_space, general_tier_flag, general_profile_idc
  b->u(32);  // general_profile_compatibility_flag[32]
  b->u(4);   // progressive, interlaced, non_packed_constraint, frame_only_constraint
  b->u(32);  // the 43 reserved / constraint bits and general_inbld_flag (44 bits)
  b->u(12);
  b->u(8);  // general_level_idc
  std::array<bool, 8> profile{};
  std::array<bool, 8> level{};
  for (uint32_t i = 0; i < max_sub_layers_minus1; ++i) {
    profile.at(i) = b->u(1) != 0;
    level.at(i) = b->u(1) != 0;
  }
  if (max_sub_layers_minus1 > 0) {
    for (uint32_t i = max_sub_layers_minus1; i < 8; ++i) {
      b->u(2);  // reserved_zero_2bits
    }
  }
  for (uint32_t i = 0; i < max_sub_layers_minus1; ++i) {
    if (profile.at(i)) {
      b->u(32);  // 88 bits of sub-layer profile
      b->u(32);
      b->u(24);
    }
    if (level.at(i)) {
      b->u(8);
    }
  }
}

// Column widths (or row heights) in CTBs of `n` tiles over `ctbs` CTBs (§6.5.1, equations 6-3 / 6-4).
std::vector<uint32_t> tile_sizes(bool uniform, uint32_t n, const std::vector<uint32_t>& explicit_sizes, uint32_t ctbs) {
  if (n == 0 || n > ctbs || (!uniform && explicit_sizes.size() + 1 != n)) {
    return {};  // more tiles than CTBs (6-3 would give empty ones), or a PPS read short
  }
  std::vector<uint32_t> out(n);
  if (uniform) {
    for (uint32_t i = 0; i < n; ++i) {
      out[i] = (((i + 1) * ctbs) / n) - ((i * ctbs) / n);
    }
    return out;
  }
  uint64_t used = 0;
  for (uint32_t i = 0; i + 1 < n; ++i) {
    out[i] = explicit_sizes[i];
    used += out[i];
  }
  if (used >= ctbs) {
    return {};  // the explicit sizes leave no room for the last tile: not a conforming PPS for this SPS
  }
  out[n - 1] = ctbs - static_cast<uint32_t>(used);
  return out;
}

// Morton (z-scan) key of a 4x4 cell offset inside a CTB of at most 64x64 (16x16 cells).
uint32_t z_key(uint32_t x4, uint32_t y4) {
  uint32_t k = 0;
  for (unsigned bit = 0; bit < 4; ++bit) {
    k |= ((x4 >> bit) & 1U) << (2 * bit);
    k |= ((y4 >> bit) & 1U) << ((2 * bit) + 1);
  }
  return k;
}

}  // namespace

uint32_t CtbLayout::rs_to_ts(uint32_t rs) const {
  const uint32_t w = ctbs_w();
  const uint32_t tb_x = rs % w;
  const uint32_t tb_y = rs / w;
  uint32_t tile_x = 0;
  uint32_t col_bd = 0;
  while (tile_x + 1 < col_w.size() && tb_x >= col_bd + col_w[tile_x]) {
    col_bd += col_w[tile_x++];
  }
  uint32_t tile_y = 0;
  uint32_t row_bd = 0;
  while (tile_y + 1 < row_h.size() && tb_y >= row_bd + row_h[tile_y]) {
    row_bd += row_h[tile_y++];
  }
  uint32_t ts = row_bd * w;  // every tile row above
  for (uint32_t i = 0; i < tile_x; ++i) {
    ts += row_h[tile_y] * col_w[i];
  }
  return ts + ((tb_y - row_bd) * col_w[tile_x]) + tb_x - col_bd;
}

void HevcLayoutTracker::parse_sps(std::span<const uint8_t> rbsp) {
  Bits b(rbsp);
  b.u(4);  // sps_video_parameter_set_id
  const uint32_t max_sub_layers_minus1 = b.u(3);
  b.u(1);  // sps_temporal_id_nesting_flag
  if (max_sub_layers_minus1 > 6) {
    return;
  }
  skip_profile_tier_level(&b, max_sub_layers_minus1);
  const uint32_t id = b.ue();
  if (b.ue() == 3) {  // chroma_format_idc
    b.u(1);           // separate_colour_plane_flag
  }
  Sps sps;
  sps.pic_w = b.ue();
  sps.pic_h = b.ue();
  if (b.u(1) != 0) {  // conformance_window_flag
    b.ue();
    b.ue();
    b.ue();
    b.ue();
  }
  b.ue();  // bit_depth_luma_minus8
  b.ue();  // bit_depth_chroma_minus8
  b.ue();  // log2_max_pic_order_cnt_lsb_minus4
  const bool ordering_info = b.u(1) != 0;
  for (uint32_t i = ordering_info ? 0 : max_sub_layers_minus1; i <= max_sub_layers_minus1 && !b.bad(); ++i) {
    b.ue();  // sps_max_dec_pic_buffering_minus1
    b.ue();  // sps_max_num_reorder_pics
    b.ue();  // sps_max_latency_increase_plus1
  }
  const uint32_t min_cb_minus3 = b.ue();
  const uint32_t diff = b.ue();
  const uint32_t log2_ctb = min_cb_minus3 + 3 + diff;
  if (b.bad() || id >= sps_.size() || min_cb_minus3 > 3 || diff > 3 || log2_ctb < 4 || log2_ctb > 6 || sps.pic_w == 0 ||
      sps.pic_h == 0 || sps.pic_w > kMaxSide || sps.pic_h > kMaxSide) {
    return;
  }
  sps.log2_ctb = static_cast<uint8_t>(log2_ctb);
  sps.valid = true;
  sps_.at(id) = sps;
}

void HevcLayoutTracker::parse_pps(std::span<const uint8_t> rbsp) {  // NOLINT(readability-function-cognitive-complexity)
  Bits b(rbsp);
  const uint32_t pps_id = b.ue();
  const uint32_t sps_id = b.ue();
  b.u(1);             // dependent_slice_segments_enabled_flag
  b.u(1);             // output_flag_present_flag
  b.u(3);             // num_extra_slice_header_bits
  b.u(1);             // sign_data_hiding_enabled_flag
  b.u(1);             // cabac_init_present_flag
  b.ue();             // num_ref_idx_l0_default_active_minus1
  b.ue();             // num_ref_idx_l1_default_active_minus1
  b.se();             // init_qp_minus26
  b.u(1);             // constrained_intra_pred_flag
  b.u(1);             // transform_skip_enabled_flag
  if (b.u(1) != 0) {  // cu_qp_delta_enabled_flag
    b.ue();           // diff_cu_qp_delta_depth
  }
  b.se();  // pps_cb_qp_offset
  b.se();  // pps_cr_qp_offset
  b.u(1);  // pps_slice_chroma_qp_offsets_present_flag
  b.u(1);  // weighted_pred_flag
  b.u(1);  // weighted_bipred_flag
  b.u(1);  // transquant_bypass_enabled_flag
  const bool tiles = b.u(1) != 0;
  b.u(1);  // entropy_coding_sync_enabled_flag
  Pps pps;
  if (tiles) {
    // Each ue() is range-checked before the +1: ue() can return 0xFFFFFFFF, which would wrap to 0.
    const uint32_t cols_minus1 = b.ue();
    const uint32_t rows_minus1 = b.ue();
    if (cols_minus1 >= kMaxTileCols || rows_minus1 >= kMaxTileRows) {
      return;  // more tiles than any level allows
    }
    pps.cols = cols_minus1 + 1;
    pps.rows = rows_minus1 + 1;
    pps.uniform = b.u(1) != 0;
    if (!pps.uniform) {
      for (uint32_t i = 0; i + 1 < pps.cols && !b.bad(); ++i) {
        const uint32_t w_minus1 = b.ue();
        if (w_minus1 >= kMaxSide) {
          return;  // wider than any picture the plugin decodes, in CTBs
        }
        pps.col_w.push_back(w_minus1 + 1);
      }
      for (uint32_t i = 0; i + 1 < pps.rows && !b.bad(); ++i) {
        const uint32_t h_minus1 = b.ue();
        if (h_minus1 >= kMaxSide) {
          return;
        }
        pps.row_h.push_back(h_minus1 + 1);
      }
    }
  }
  if (b.bad() || pps_id >= pps_.size() || sps_id >= sps_.size()) {
    return;
  }
  pps.sps_id = static_cast<uint8_t>(sps_id);
  pps.valid = true;
  pps_.at(pps_id) = std::move(pps);
}

void HevcLayoutTracker::parse_slice(std::span<const uint8_t> rbsp, uint8_t nal_type, Entry* entry) const {
  Bits b(rbsp);
  if (b.u(1) == 0) {  // first_slice_segment_in_pic_flag
    return;
  }
  if (nal_type >= kNalIrapFirst && nal_type <= kNalIrapLast) {
    b.u(1);  // no_output_of_prior_pics_flag
  }
  const uint32_t pps_id = b.ue();
  if (b.bad() || pps_id >= pps_.size() || !pps_.at(pps_id).valid) {
    return;
  }
  const Pps& pps = pps_.at(pps_id);
  const Sps& sps = sps_.at(pps.sps_id);
  if (!sps.valid) {
    return;
  }
  entry->sps = sps;
  entry->pps = pps;
  entry->decoded = true;
}

void HevcLayoutTracker::feed(std::span<const uint8_t> nal, int32_t decode_index_hint) {
  if (nal.size() < 2) {
    return;
  }
  const auto type = static_cast<uint8_t>((nal[0] >> 1U) & 0x3FU);
  const auto layer = static_cast<uint8_t>(((nal[0] & 1U) << 5U) | (nal[1] >> 3U));
  if (layer != 0) {
    return;  // the base layer only, as libavcodec decodes it
  }
  if (type == kNalSps) {
    parse_sps(rbsp_of(nal, 2));
  } else if (type == kNalPps) {
    parse_pps(rbsp_of(nal, 2));
  } else if (type <= kNalVclLast) {
    if (entries_.empty() || entries_.back().hint != decode_index_hint) {
      entries_.push_back(Entry{decode_index_hint, false, {}, {}});
      while (entries_.size() > kMaxAccessUnits) {
        entries_.pop_front();
      }
    }
    Entry& e = entries_.back();
    if (!e.decoded) {
      parse_slice(rbsp_of(nal, 2), type, &e);
    }
  }
}

void HevcLayoutTracker::feed_annexb(std::span<const uint8_t> bytes, int32_t decode_index_hint) {
  size_t start = 0;  // the first byte of the current NAL unit; 0 until a start code is seen
  bool in_nal = false;
  size_t i = 0;
  while (i + 3 <= bytes.size()) {
    if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 1) {
      if (in_nal) {
        size_t end = i;
        while (end > start && bytes[end - 1] == 0) {
          --end;  // trailing zero bytes and the leading zero of a four-byte start code
        }
        feed(bytes.subspan(start, end - start), decode_index_hint);
      }
      i += 3;
      start = i;
      in_nal = true;
    } else {
      ++i;
    }
  }
  if (in_nal && start < bytes.size()) {
    feed(bytes.subspan(start), decode_index_hint);
  }
}

CtbLayout HevcLayoutTracker::layout(int32_t decode_index_hint) const {
  const auto it = std::find_if(entries_.rbegin(), entries_.rend(),
                               [decode_index_hint](const Entry& e) { return e.hint == decode_index_hint; });
  if (it == entries_.rend() || !it->decoded) {
    return {};
  }
  CtbLayout l;
  l.log2_ctb = it->sps.log2_ctb;
  l.pic_w = it->sps.pic_w;
  l.pic_h = it->sps.pic_h;
  l.col_w = tile_sizes(it->pps.uniform, it->pps.cols, it->pps.col_w, l.ctbs_w());
  l.row_h = tile_sizes(it->pps.uniform, it->pps.rows, it->pps.row_h, l.ctbs_h());
  l.known = !l.col_w.empty() && !l.row_h.empty();
  return l;
}

std::vector<CtuGroup> group_ctus(const CtbLayout& layout, SideData* side) {
  if (!layout.known || side->mbs.empty()) {
    return {};
  }
  const uint32_t log2 = layout.log2_ctb;
  const uint32_t ctbs_w = layout.ctbs_w();
  const auto size = static_cast<int32_t>(1U << log2);
  // CTB of each CU, keyed by CtbAddrInTs; a CU outside its CTB or the CTB grid makes the layout unusable.
  std::vector<std::tuple<uint32_t, uint32_t, uint32_t>> order;  // (ts, z-scan key, cu index)
  order.reserve(side->mbs.size());
  for (uint32_t i = 0; i < side->mbs.size(); ++i) {
    const Box& r = side->mbs[i].rect;
    const auto cx = static_cast<uint32_t>(r.x) >> log2;
    const auto cy = static_cast<uint32_t>(r.y) >> log2;
    const int32_t x0 = static_cast<int32_t>(cx) * size;
    const int32_t y0 = static_cast<int32_t>(cy) * size;
    if (cx >= ctbs_w || cy >= layout.ctbs_h() || r.x + r.w > x0 + size || r.y + r.h > y0 + size) {
      return {};
    }
    const uint32_t rs = (cy * ctbs_w) + cx;
    order.emplace_back(layout.rs_to_ts(rs),
                       z_key(static_cast<uint32_t>(r.x - x0) / 4, static_cast<uint32_t>(r.y - y0) / 4), i);
  }
  std::sort(order.begin(), order.end());
  std::vector<CtuGroup> groups;
  std::vector<uint32_t> new_id(side->mbs.size() + 1, 0);  // old block id (1 + CU index) -> new id
  uint32_t next = 1;
  for (const auto& [ts, key, cu] : order) {
    if (groups.empty() || groups.back().ts != ts) {
      const Box& r = side->mbs[cu].rect;
      CtuGroup g;
      g.ts = ts;
      g.rs = ((static_cast<uint32_t>(r.y) >> log2) * ctbs_w) + (static_cast<uint32_t>(r.x) >> log2);
      g.rect.x = static_cast<int32_t>(g.rs % ctbs_w) * size;
      g.rect.y = static_cast<int32_t>(g.rs / ctbs_w) * size;
      g.rect.w = std::min(size, static_cast<int32_t>(layout.pic_w) - g.rect.x);
      g.rect.h = std::min(size, static_cast<int32_t>(layout.pic_h) - g.rect.y);
      groups.push_back(std::move(g));
      ++next;  // the CTU's own id
    }
    groups.back().cus.push_back(cu);
    new_id[cu + 1] = next++;
  }
  for (uint32_t& id : side->block_id) {
    id = new_id[id];  // 0 (no CU) stays 0
  }
  for (MbMotion& m : side->mvs) {
    m.block_id = new_id[m.block_id];
  }
  std::stable_sort(side->mvs.begin(), side->mvs.end(), [](const MbMotion& a, const MbMotion& b) {
    return std::tie(a.block_id, a.list, a.rect.y, a.rect.x) < std::tie(b.block_id, b.list, b.rect.y, b.rect.x);
  });
  return groups;
}

}  // namespace ovt::ffmpeg
