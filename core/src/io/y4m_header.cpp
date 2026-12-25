// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// See y4m_header.h. Moved from cli/src/output/y4m_writer.cpp (WI-1.507) by WI-2.488b, so that the Studio's plane
// export and `ovt dump` share one builder.

#include "io/y4m_header.h"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <span>

namespace ovt::io {

namespace {

std::uint32_t convert(std::uint32_t v, unsigned from, unsigned to) {
  if (to > from) {
    return v << (to - from);
  }
  if (to < from) {
    const unsigned s = from - to;
    return std::min((v + (1U << (s - 1U))) >> s, (1U << to) - 1U);
  }
  return v;
}

}  // namespace

PlaneRect plane_rect(const ovt_Picture& pic, int plane, bool crop) {
  const ovt_PlaneView& v = pic.planes[plane];
  if (!crop || pic.crop_w <= 0 || pic.crop_h <= 0) {
    return {0, 0, v.width, v.height};
  }
  const unsigned sx = plane > 0 && (pic.chroma_format == 1 || pic.chroma_format == 2) ? 1U : 0U;
  const unsigned sy = plane > 0 && pic.chroma_format == 1 ? 1U : 0U;
  PlaneRect r;
  r.x = std::min(static_cast<std::uint32_t>(std::max(pic.crop_x, 0)) >> sx, v.width);
  r.y = std::min(static_cast<std::uint32_t>(std::max(pic.crop_y, 0)) >> sy, v.height);
  r.w = std::min((static_cast<std::uint32_t>(pic.crop_w) + (1U << sx) - 1U) >> sx, v.width - r.x);
  r.h = std::min((static_cast<std::uint32_t>(pic.crop_h) + (1U << sy) - 1U) >> sy, v.height - r.y);
  return r;
}

void append_plane(const ovt_PlaneView& v, const PlaneRect& r, unsigned out_depth, bool big_endian,
                  std::vector<std::uint8_t>& out) {
  const unsigned in_depth = v.bit_depth;
  const bool wide_out = out_depth > 8;
  const std::size_t plane_size = static_cast<std::size_t>(v.stride_bytes) * v.height;
  const std::span<const std::uint8_t> bytes(v.data, plane_size);
  out.reserve(out.size() + static_cast<std::size_t>(r.w) * r.h * (wide_out ? 2 : 1));
  for (std::uint32_t y = r.y; y < r.y + r.h; ++y) {
    const std::span<const std::uint8_t> row = bytes.subspan(static_cast<std::size_t>(y) * v.stride_bytes);
    if (v.sample_bytes == 1 && in_depth == out_depth) {  // the common 8-bit case: copy the row
      const auto first = row.begin() + r.x;
      out.insert(out.end(), first, first + r.w);
      continue;
    }
    for (std::uint32_t x = r.x; x < r.x + r.w; ++x) {
      const std::size_t at = static_cast<std::size_t>(x) * v.sample_bytes;
      std::uint32_t s = row[at];
      if (v.sample_bytes == 2) {
        s |= static_cast<std::uint32_t>(row[at + 1]) << 8U;
      }
      s = convert(s, in_depth, out_depth);
      const auto lo = static_cast<std::uint8_t>(s & 0xFFU);
      const auto hi = static_cast<std::uint8_t>(s >> 8U);
      if (!wide_out) {
        out.push_back(lo);
      } else if (big_endian) {
        out.push_back(hi);
        out.push_back(lo);
      } else {
        out.push_back(lo);
        out.push_back(hi);
      }
    }
  }
}

PictureFormat append_planes(const ovt_Picture& pic, const PlaneSelection& sel, std::vector<std::uint8_t>& out) {
  PictureFormat f;
  f.chroma_format = pic.chroma_format;
  f.bit_depth = static_cast<std::uint8_t>(sel.bit_depth > 0 ? sel.bit_depth : pic.planes[0].bit_depth);
  const PlaneRect luma = plane_rect(pic, 0, sel.crop);
  f.width = luma.w;
  f.height = luma.h;
  const int count = pic.chroma_format == 0 ? 1 : 3;
  for (int p = 0; p < count; ++p) {
    if (sel.planes.at(static_cast<std::size_t>(p)) && pic.planes[p].data != nullptr) {
      append_plane(pic.planes[p], plane_rect(pic, p, sel.crop), f.bit_depth, false, out);
    }
  }
  return f;
}

std::string y4m_colorspace(std::uint8_t chroma_format, std::uint8_t bit_depth) {
  static constexpr std::array<const char*, 4> kEight = {"mono", "420jpeg", "422", "444"};
  static constexpr std::array<const char*, 4> kDeep = {"mono", "420p", "422p", "444p"};
  const std::size_t cf = std::min<std::size_t>(chroma_format, 3);
  return bit_depth <= 8 ? kEight.at(cf) : fmt::format("{}{}", kDeep.at(cf), bit_depth);
}

std::string y4m_header(const Y4mParams& p) {
  std::string h = fmt::format("YUV4MPEG2 W{} H{} F{}:{} Ip A0:0 C{} XCOLORRANGE={}", p.format.width, p.format.height,
                              p.fps_num, p.fps_den, y4m_colorspace(p.format.chroma_format, p.format.bit_depth),
                              p.full_range ? "FULL" : "LIMITED");
  static constexpr std::array<const char*, 4> kSiting = {"", "LEFT", "CENTER", "TOPLEFT"};
  if (p.chroma_siting > 0 && p.chroma_siting < kSiting.size()) {
    h += fmt::format(" XCSITING={}", kSiting.at(p.chroma_siting));
  }
  return h + "\n";
}

}  // namespace ovt::io
