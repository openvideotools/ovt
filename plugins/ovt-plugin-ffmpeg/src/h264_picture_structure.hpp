// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The picture structure of each H.264 access unit pushed to the plugin (chapter 07 §7.6.3, WI-4.110). libavcodec
// returns one frame for a field pair and does not say whether it came from field pictures or an MBAFF frame, so the
// plugin reads what it needs itself: frame_mbs_only_flag / mb_adaptive_frame_field_flag of the SPS and field_pic_flag /
// bottom_field_flag / frame_num of the first slice header of each access unit (§7.3.2.1.1, §7.3.3). No other syntax
// element is interpreted. Pure: no libavcodec.
#ifndef OVT_PLUGIN_FFMPEG_H264_PICTURE_STRUCTURE_HPP
#define OVT_PLUGIN_FFMPEG_H264_PICTURE_STRUCTURE_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>

#include "map_h264_fields.hpp"

namespace ovt::ffmpeg {

/// What the first slice of an access unit says.
struct PictureInfo {
  bool known = false;
  PicStructure structure = PicStructure::Frame;
  uint32_t frame_num = 0;
  bool reference = false;  // nal_ref_idc != 0
};

class PictureStructureTracker {
 public:
  PictureStructureTracker() { pps_sps_.fill(-1); }

  /// Most access units remembered; the oldest go first.
  static constexpr size_t kMaxAccessUnits = 256;

  /// Reads one NAL unit (no start code, emulation prevention bytes kept) of the access unit @p decode_index_hint:
  /// SPS and PPS are remembered, the first slice (types 1 and 5) of a hint is decoded. Anything malformed is ignored.
  void feed(std::span<const uint8_t> nal, int32_t decode_index_hint);

  /// The first slice's information of an access unit; `known` is false for a hint never seen or without a decodable
  /// slice.
  [[nodiscard]] PictureInfo info(int32_t decode_index_hint) const;

  /// The access unit that completes the field pair started by field picture @p first: the one pushed right after it,
  /// when it is a field of the opposite parity with the same frame_num and the same reference status (H.264 3.29, as
  /// JM pairs). -1 when @p first is not a field, or nothing pairs with it.
  [[nodiscard]] int32_t second_field_of(int32_t first) const;

 private:
  struct Sps {
    bool valid = false;
    uint32_t log2_max_frame_num = 4;
    bool frame_mbs_only = true;
    bool mbaff = false;
    bool separate_colour_plane = false;
  };
  struct Entry {
    int32_t hint = 0;
    PictureInfo info;
  };
  void parse_sps(std::span<const uint8_t> rbsp);
  void parse_pps(std::span<const uint8_t> rbsp);
  void parse_slice(std::span<const uint8_t> rbsp, uint8_t nal_ref_idc, Entry* entry);

  std::array<Sps, 32> sps_{};
  std::array<int16_t, 256> pps_sps_{};  // PPS id -> SPS id, -1 unknown
  std::deque<Entry> entries_;           // push order
};

}  // namespace ovt::ffmpeg

#endif  // OVT_PLUGIN_FFMPEG_H264_PICTURE_STRUCTURE_HPP
