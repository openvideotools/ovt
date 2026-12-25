// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Planar picture output shared by `ovt dump` and ovt_picture_export_plane() (chapter 12 §12.2.6, §12.3.9; chapter 10
// §10.8; WI-1.507, WI-2.488b): the cropped / bit-depth-converted sample bytes of one picture (1 byte per sample up to
// 8 bits, else 2 bytes, little-endian as `ffmpeg -f framemd5` hashes them or big-endian for PGM) and the YUV4MPEG2
// stream header with the tags of FFmpeg's yuv4mpeg muxer. One builder for both paths, so that the Y4M the Studio
// exports is byte for byte the Y4M `ovt dump --container y4m` writes (#1238). Internal header (not installed); the
// CLI compiles y4m_header.cpp into itself, like picture_hash.cpp.

#ifndef OVT_IO_Y4M_HEADER_H
#define OVT_IO_Y4M_HEADER_H

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "ovt/decode.h"

namespace ovt::io {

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

// A rectangle of one plane, in that plane's samples.
struct PlaneRect {
  std::uint32_t x = 0;
  std::uint32_t y = 0;
  std::uint32_t w = 0;
  std::uint32_t h = 0;
};

// The part of plane `plane` that is written: the whole plane, or with `crop` the conformance window scaled by the
// chroma subsampling (sizes rounded up, as FFmpeg's AV_CEIL_RSHIFT does) and clamped to the plane.
[[nodiscard]] PlaneRect plane_rect(const ovt_Picture& pic, int plane, bool crop);

// Appends the samples of `rect` of one plane to `out` at `out_depth` bits: one byte each up to 8 bits, else two,
// little-endian (Y4M, raw YUV) or big-endian (`big_endian`, PGM). Promotion is a left shift, reduction a rounding
// right shift clipped to the new maximum (§12.2.6 --bitdepth). Unsigned 1- or 2-byte samples only.
void append_plane(const ovt_PlaneView& view, const PlaneRect& rect, unsigned out_depth, bool big_endian,
                  std::vector<std::uint8_t>& out);

// Appends the bytes of the selected planes of `pic` to `out` (little-endian) and returns the picture's output format.
PictureFormat append_planes(const ovt_Picture& pic, const PlaneSelection& sel, std::vector<std::uint8_t>& out);

struct Y4mParams {
  PictureFormat format;
  std::uint32_t fps_num = 25;  // §12.2.6: the rate of the first two pictures, else 25:1
  std::uint32_t fps_den = 1;
  bool full_range = false;
  std::uint8_t chroma_siting = 0;  // ovt_ColorDescription.chroma_siting; 0 = unknown (no XCSITING)
};

// "YUV4MPEG2 W.. H.. F.. Ip A0:0 C.. XCOLORRANGE=.. [XCSITING=..]\n".
[[nodiscard]] std::string y4m_header(const Y4mParams& p);
// The C tag: 420jpeg/422/444/mono at 8 bits, else 420p10, 422p12, 444p16, mono10 ...
[[nodiscard]] std::string y4m_colorspace(std::uint8_t chroma_format, std::uint8_t bit_depth);

inline constexpr std::string_view kY4mFrame = "FRAME\n";

}  // namespace ovt::io

#endif  // OVT_IO_Y4M_HEADER_H
