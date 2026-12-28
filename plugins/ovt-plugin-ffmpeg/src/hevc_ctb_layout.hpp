// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The CTB layout of each H.265 access unit pushed to the ffmpeg_hevc plugin, and the CTU level of its block tree
// (#1810, chapter 06 §6.3.2 rule 1/3, V-008). libavcodec's side data names coding units only, so the plugin reads
// what the CTU level needs itself: CtbLog2SizeY and the picture size of the SPS (§7.3.2.2), the tile columns and rows
// of the PPS (§7.3.2.3.1) and slice_pic_parameter_set_id of the first slice segment of each access unit (§7.3.6.1).
// No other syntax element is interpreted. Pure: no libavcodec.
#ifndef OVT_PLUGIN_FFMPEG_HEVC_CTB_LAYOUT_HPP
#define OVT_PLUGIN_FFMPEG_HEVC_CTB_LAYOUT_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <vector>

#include "map_h264_sidedata.hpp"

namespace ovt::ffmpeg {

/// The CTB grid of one picture: CTB size, picture size and the tile scan (§6.5.1).
struct CtbLayout {
  bool known = false;
  uint8_t log2_ctb = 0;  // CtbLog2SizeY, 4..6
  uint32_t pic_w = 0;    // pic_width_in_luma_samples
  uint32_t pic_h = 0;
  std::vector<uint32_t> col_w;  // tile column widths in CTBs (one entry without tiles)
  std::vector<uint32_t> row_h;  // tile row heights in CTBs

  [[nodiscard]] uint32_t ctbs_w() const { return (pic_w + (1U << log2_ctb) - 1U) >> log2_ctb; }
  [[nodiscard]] uint32_t ctbs_h() const { return (pic_h + (1U << log2_ctb) - 1U) >> log2_ctb; }
  /// CtbAddrRsToTs[rs] (§6.5.1, equation 6-5).
  [[nodiscard]] uint32_t rs_to_ts(uint32_t rs) const;
};

class HevcLayoutTracker {
 public:
  /// Most access units remembered; the oldest go first.
  static constexpr size_t kMaxAccessUnits = 256;

  /// Reads one NAL unit (no start code, emulation prevention bytes kept) of the access unit @p decode_index_hint:
  /// SPS and PPS are remembered, the first slice segment of a hint is decoded. Anything malformed is ignored.
  void feed(std::span<const uint8_t> nal, int32_t decode_index_hint);

  /// Feeds every NAL unit of Annex B bytes (00 00 01 / 00 00 00 01 start codes) under @p decode_index_hint.
  void feed_annexb(std::span<const uint8_t> bytes, int32_t decode_index_hint);

  /// The layout of an access unit; `known` is false for a hint never seen, or without a decodable first slice segment
  /// whose PPS and SPS were seen.
  [[nodiscard]] CtbLayout layout(int32_t decode_index_hint) const;

 private:
  struct Sps {
    bool valid = false;
    uint8_t log2_ctb = 0;
    uint32_t pic_w = 0;
    uint32_t pic_h = 0;
  };
  struct Pps {
    bool valid = false;
    uint8_t sps_id = 0;
    bool uniform = true;
    uint32_t cols = 1;
    uint32_t rows = 1;
    std::vector<uint32_t> col_w;  // explicit widths of all columns but the last (uniform == false)
    std::vector<uint32_t> row_h;
  };
  struct Entry {
    int32_t hint = 0;
    bool decoded = false;  // the first slice segment was read
    Sps sps;               // copies: a later SPS / PPS with the same id does not change a pushed picture
    Pps pps;
  };
  void parse_sps(std::span<const uint8_t> rbsp);
  void parse_pps(std::span<const uint8_t> rbsp);
  void parse_slice(std::span<const uint8_t> rbsp, uint8_t nal_type, Entry* entry) const;

  std::array<Sps, 16> sps_{};
  std::array<Pps, 64> pps_{};
  std::deque<Entry> entries_;  // push order
};

/// The coding units of one CTU: its rect (the CTB clipped to the picture), CtbAddrInRs / CtbAddrInTs, and its CUs as
/// indices into SideData.mbs, in z-scan order.
struct CtuGroup {
  Box rect;
  uint32_t rs = 0;
  uint32_t ts = 0;
  std::vector<uint32_t> cus;
};

/// Groups the coding units of @p side (H.265, `block_id` = 1 + index into `mbs`) under the CTUs of @p layout, in tile
/// scan order, CUs in z-scan within their CTU (chapter 06 §6.3.2), and renumbers `block_id` and `mvs[].block_id` to the
/// pre-order ids of that tree (blocks[0] the root, then each CTU followed by its CUs); `mvs` is sorted again. A CU that
/// does not lie inside one CTB of the layout makes the layout unusable: then nothing changes and the result is empty.
std::vector<CtuGroup> group_ctus(const CtbLayout& layout, SideData* side);

}  // namespace ovt::ffmpeg

#endif  // OVT_PLUGIN_FFMPEG_HEVC_CTB_LAYOUT_HPP
