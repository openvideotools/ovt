// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
#include "h264_picture_structure.hpp"

#include <algorithm>
#include <iterator>
#include <vector>

namespace ovt::ffmpeg {

namespace {

constexpr size_t kMaxRbspBytes =
    1024;  // an SPS with scaling lists stays far below it; a slice header needs a few bytes
constexpr uint8_t kNalSlice = 1;
constexpr uint8_t kNalIdrSlice = 5;
constexpr uint8_t kNalSps = 7;
constexpr uint8_t kNalPps = 8;

// The RBSP of @p nal after its one-byte header, emulation prevention bytes (00 00 03) removed, at most kMaxRbspBytes.
std::vector<uint8_t> rbsp_of(std::span<const uint8_t> nal) {
  std::vector<uint8_t> out;
  out.reserve(std::min(nal.size(), kMaxRbspBytes));
  int zeros = 0;
  for (size_t i = 1; i < nal.size() && out.size() < kMaxRbspBytes; ++i) {
    if (zeros >= 2 && nal[i] == 3) {
      zeros = 0;
      continue;
    }
    zeros = nal[i] == 0 ? zeros + 1 : 0;
    out.push_back(nal[i]);
  }
  return out;
}

// A bit reader that fails soft: past the end it reads zeros and sets `bad`.
class Bits {
 public:
  explicit Bits(std::span<const uint8_t> data) : data_(data) {}

  [[nodiscard]] bool bad() const { return bad_; }

  uint32_t u(unsigned n) {
    uint32_t v = 0;
    for (unsigned i = 0; i < n; ++i) {
      v = (v << 1U) | bit();
    }
    return v;
  }

  uint32_t ue() {
    unsigned zeros = 0;
    while (bit() == 0 && !bad_) {
      if (++zeros > 31) {
        bad_ = true;
        return 0;
      }
    }
    return zeros == 0 ? 0 : ((1U << zeros) - 1U) + u(zeros);
  }

  int32_t se() {
    const uint32_t k = ue();
    return (k & 1U) != 0 ? static_cast<int32_t>((k + 1U) / 2U) : -static_cast<int32_t>(k / 2U);
  }

 private:
  uint32_t bit() {
    if (pos_ >= data_.size() * 8) {
      bad_ = true;
      return 0;
    }
    const uint32_t b = (data_[pos_ / 8] >> (7U - (pos_ % 8))) & 1U;
    ++pos_;
    return b;
  }

  std::span<const uint8_t> data_;
  size_t pos_ = 0;
  bool bad_ = false;
};

// scaling_list() (§7.3.2.1.1.1): read and dropped.
void skip_scaling_list(Bits* b, int size) {
  int last = 8;
  int next = 8;
  for (int j = 0; j < size && !b->bad(); ++j) {
    if (next != 0) {
      next = (last + b->se() + 256) % 256;
    }
    last = next == 0 ? last : next;
  }
}

bool high_profile(uint32_t profile_idc) {
  switch (profile_idc) {
    case 100:
    case 110:
    case 122:
    case 244:
    case 44:
    case 83:
    case 86:
    case 118:
    case 128:
    case 138:
    case 139:
    case 134:
    case 135:
      return true;
    default:
      return false;
  }
}

}  // namespace

void PictureStructureTracker::parse_sps(
    std::span<const uint8_t> rbsp) {  // NOLINT(readability-function-cognitive-complexity)
  Bits b(rbsp);
  const uint32_t profile = b.u(8);
  b.u(16);  // constraint flags, level_idc
  const uint32_t id = b.ue();
  Sps sps;
  uint32_t chroma_format_idc = 1;
  if (high_profile(profile)) {
    chroma_format_idc = b.ue();
    if (chroma_format_idc == 3) {
      sps.separate_colour_plane = b.u(1) != 0;
    }
    b.ue();             // bit_depth_luma_minus8
    b.ue();             // bit_depth_chroma_minus8
    b.u(1);             // qpprime_y_zero_transform_bypass_flag
    if (b.u(1) != 0) {  // seq_scaling_matrix_present_flag
      const int lists = chroma_format_idc != 3 ? 8 : 12;
      for (int i = 0; i < lists && !b.bad(); ++i) {
        if (b.u(1) != 0) {
          skip_scaling_list(&b, i < 6 ? 16 : 64);
        }
      }
    }
  }
  sps.log2_max_frame_num = b.ue() + 4;
  const uint32_t poc_type = b.ue();
  if (poc_type == 0) {
    b.ue();  // log2_max_pic_order_cnt_lsb_minus4
  } else if (poc_type == 1) {
    b.u(1);
    b.se();
    b.se();
    const uint32_t n = b.ue();
    for (uint32_t i = 0; i < n && i < 256 && !b.bad(); ++i) {
      b.se();
    }
  }
  b.ue();  // max_num_ref_frames
  b.u(1);  // gaps_in_frame_num_value_allowed_flag
  b.ue();  // pic_width_in_mbs_minus1
  b.ue();  // pic_height_in_map_units_minus1
  sps.frame_mbs_only = b.u(1) != 0;
  if (!sps.frame_mbs_only) {
    sps.mbaff = b.u(1) != 0;
  }
  if (b.bad() || id >= sps_.size() || sps.log2_max_frame_num > 16) {
    return;
  }
  sps.valid = true;
  sps_.at(id) = sps;
}

void PictureStructureTracker::parse_pps(std::span<const uint8_t> rbsp) {
  Bits b(rbsp);
  const uint32_t pps_id = b.ue();
  const uint32_t sps_id = b.ue();
  if (!b.bad() && pps_id < pps_sps_.size() && sps_id < sps_.size()) {
    pps_sps_.at(pps_id) = static_cast<int16_t>(sps_id);
  }
}

void PictureStructureTracker::parse_slice(std::span<const uint8_t> rbsp, uint8_t nal_ref_idc, Entry* entry) {
  Bits b(rbsp);
  b.ue();  // first_mb_in_slice
  b.ue();  // slice_type
  const uint32_t pps_id = b.ue();
  if (b.bad() || pps_id >= pps_sps_.size() || pps_sps_.at(pps_id) < 0) {
    return;
  }
  const Sps& sps = sps_.at(static_cast<size_t>(pps_sps_.at(pps_id)));
  if (!sps.valid) {
    return;
  }
  if (sps.separate_colour_plane) {
    b.u(2);  // colour_plane_id
  }
  PictureInfo info;
  info.frame_num = b.u(sps.log2_max_frame_num);
  info.reference = nal_ref_idc != 0;
  info.structure = sps.mbaff ? PicStructure::Mbaff : PicStructure::Frame;
  if (!sps.frame_mbs_only && b.u(1) != 0) {  // field_pic_flag
    info.structure = b.u(1) != 0 ? PicStructure::BottomField : PicStructure::TopField;
  }
  if (b.bad()) {
    return;
  }
  info.known = true;
  entry->info = info;
}

void PictureStructureTracker::feed(std::span<const uint8_t> nal, int32_t decode_index_hint) {
  if (nal.empty()) {
    return;
  }
  const uint8_t type = nal[0] & 0x1FU;
  if (type == kNalSps) {
    parse_sps(rbsp_of(nal));
  } else if (type == kNalPps) {
    parse_pps(rbsp_of(nal));
  } else if (type == kNalSlice || type == kNalIdrSlice) {
    if (entries_.empty() || entries_.back().hint != decode_index_hint) {
      entries_.push_back(Entry{decode_index_hint, {}});
      while (entries_.size() > kMaxAccessUnits) {
        entries_.pop_front();
      }
    }
    Entry& e = entries_.back();
    if (!e.info.known) {  // the first decodable slice of the access unit
      parse_slice(rbsp_of(nal), static_cast<uint8_t>((nal[0] >> 5U) & 3U), &e);
    }
  }
}

PictureInfo PictureStructureTracker::info(int32_t decode_index_hint) const {
  const auto it = std::find_if(entries_.rbegin(), entries_.rend(),
                               [decode_index_hint](const Entry& e) { return e.hint == decode_index_hint; });
  return it != entries_.rend() ? it->info : PictureInfo{};
}

int32_t PictureStructureTracker::second_field_of(int32_t first) const {
  const auto it = std::find_if(entries_.begin(), entries_.end(), [first](const Entry& e) { return e.hint == first; });
  if (it == entries_.end() || !is_field(it->info.structure) || !it->info.known || std::next(it) == entries_.end()) {
    return -1;
  }
  const PictureInfo& a = it->info;
  const Entry& next = *std::next(it);
  const PictureInfo& b = next.info;
  const bool opposite =
      b.structure == (a.structure == PicStructure::TopField ? PicStructure::BottomField : PicStructure::TopField);
  return b.known && opposite && b.frame_num == a.frame_num && b.reference == a.reference ? next.hint : -1;
}

}  // namespace ovt::ffmpeg
