// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The few bits of H.26x RBSP reading the plugin does itself (h264_picture_structure.cpp, hevc_ctb_layout.cpp): the RBSP
// of a NAL unit and a bit reader that fails soft. Pure: no libavcodec.
#ifndef OVT_PLUGIN_FFMPEG_RBSP_BITS_HPP
#define OVT_PLUGIN_FFMPEG_RBSP_BITS_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ovt::ffmpeg {

/// An SPS with scaling lists, a PPS with explicit tile sizes and the start of a slice header all stay far below it.
inline constexpr size_t kMaxRbspBytes = 1024;

/// The RBSP of @p nal after its @p header_bytes-byte header (1 for H.264, 2 for H.265), emulation prevention bytes
/// (00 00 03) removed, at most kMaxRbspBytes.
inline std::vector<uint8_t> rbsp_of(std::span<const uint8_t> nal, size_t header_bytes = 1) {
  std::vector<uint8_t> out;
  out.reserve(std::min(nal.size(), kMaxRbspBytes));
  int zeros = 0;
  for (size_t i = header_bytes; i < nal.size() && out.size() < kMaxRbspBytes; ++i) {
    if (zeros >= 2 && nal[i] == 3) {
      zeros = 0;
      continue;
    }
    zeros = nal[i] == 0 ? zeros + 1 : 0;
    out.push_back(nal[i]);
  }
  return out;
}

/// A bit reader that fails soft: past the end it reads zeros and sets `bad`.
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

}  // namespace ovt::ffmpeg

#endif  // OVT_PLUGIN_FFMPEG_RBSP_BITS_HPP
