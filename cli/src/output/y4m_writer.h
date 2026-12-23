// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Planar picture output of `ovt dump` (chapter 12 §12.2.6, WI-1.507): the cropped / bit-depth-converted sample bytes
// of one picture (Y, U, V, 1 byte per sample up to 8 bits, else 2 bytes little-endian, as `ffmpeg -f framemd5` hashes
// them) and the YUV4MPEG2 stream header with the tags of FFmpeg's yuv4mpeg muxer.

#ifndef OVT_CLI_OUTPUT_Y4M_WRITER_H
#define OVT_CLI_OUTPUT_Y4M_WRITER_H

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "ovt/decode.h"

namespace ovt::cli {

// The shape of one written picture.
struct PictureFormat {
  std::uint32_t width = 0;  // luma samples
  std::uint32_t height = 0;
  std::uint8_t chroma_format = 1;  // 0 = 4:0:0, 1 = 4:2:0, 2 = 4:2:2, 3 = 4:4:4
  std::uint8_t bit_depth = 8;      // output depth of every plane

  friend bool operator==(const PictureFormat&, const PictureFormat&) = default;
};

struct PlaneSelection {
  bool crop = true;                              // apply crop_x/y/w/h (§12.2.6 --crop)
  int bit_depth = 0;                             // 0 = native (the luma depth); else 8..16
  std::array<bool, 3> planes{true, true, true};  // --plane
};

// Appends the bytes of the selected planes of `pic` to `out` and returns the picture's output format. Promotion is a
// left shift, reduction a rounding right shift clipped to the new maximum (§12.2.6 --bitdepth).
PictureFormat append_planes(const ovt_Picture& pic, const PlaneSelection& sel, std::vector<std::uint8_t>& out);

struct Y4mParams {
  PictureFormat format;
  std::uint32_t fps_num = 25;
  std::uint32_t fps_den = 1;
  bool full_range = false;
  std::uint8_t chroma_siting = 0;  // ovt_ColorDescription.chroma_siting; 0 = unknown (no XCSITING)
};

// "YUV4MPEG2 W.. H.. F.. Ip A0:0 C.. XCOLORRANGE=.. [XCSITING=..]\n".
[[nodiscard]] std::string y4m_header(const Y4mParams& p);
// The C tag: 420jpeg/422/444/mono at 8 bits, else 420p10, 422p12, 444p16, mono10 ...
[[nodiscard]] std::string y4m_colorspace(std::uint8_t chroma_format, std::uint8_t bit_depth);

inline constexpr std::string_view kY4mFrame = "FRAME\n";

}  // namespace ovt::cli

#endif  // OVT_CLI_OUTPUT_Y4M_WRITER_H
