// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The `area` box filter (chapter 9 §9.2.4; WI-3.302). Integer arithmetic only, so every platform gets the same bytes.

#include "metrics/normalize/resample_area.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ovt::metrics {

namespace {

// Coordinates are scaled so that one source sample spans [i*dst, (i+1)*dst) and one output sample spans
// [j*src, (j+1)*src); the overlap of the two is an integer, and the overlaps of one output sample sum to `src`.
uint64_t overlap(uint64_t i, uint64_t j, uint64_t src, uint64_t dst) noexcept {
  const uint64_t lo = std::max(i * dst, j * src);
  const uint64_t hi = std::min((i + 1) * dst, (j + 1) * src);
  return hi > lo ? hi - lo : 0;
}

uint32_t load(const uint8_t* row, uint32_t x, uint32_t bytes) noexcept {
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  if (bytes == 1) {
    return row[x];
  }
  return static_cast<uint32_t>(row[2ULL * x]) | (static_cast<uint32_t>(row[(2ULL * x) + 1]) << 8U);
  // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

void store(uint8_t* row, uint32_t x, uint32_t bytes, uint32_t v) noexcept {
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  if (bytes == 1) {
    row[x] = static_cast<uint8_t>(v);
    return;
  }
  row[2ULL * x] = static_cast<uint8_t>(v & 0xFFU);
  row[(2ULL * x) + 1] = static_cast<uint8_t>(v >> 8U);
  // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

}  // namespace

bool area_supported(uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h) noexcept {
  return dst_w > 0 && dst_h > 0 && dst_w <= src_w && dst_h <= src_h;
}

void resample_area(const AreaPlane& p) noexcept {
  const uint64_t sw = p.src_w;
  const uint64_t sh = p.src_h;
  const uint64_t dw = p.dst_w;
  const uint64_t dh = p.dst_h;
  const uint64_t total = sw * sh;  // the weights of one output sample sum to sw * sh
  if (total == 0 || dw == 0 || dh == 0) {
    return;
  }
  std::vector<uint64_t> hrow(p.dst_w);
  std::vector<uint64_t> acc(p.dst_w);
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  for (uint64_t k = 0; k < dh; ++k) {
    std::fill(acc.begin(), acc.end(), 0ULL);
    const uint64_t l0 = (k * sh) / dh;
    const uint64_t l1 = (((k + 1) * sh) + dh - 1) / dh;  // exclusive
    for (uint64_t l = l0; l < l1 && l < sh; ++l) {
      const uint64_t wy = overlap(l, k, sh, dh);
      if (wy == 0) {
        continue;
      }
      const uint8_t* srow = p.src + (static_cast<ptrdiff_t>(l) * p.src_stride);
      for (uint64_t j = 0; j < dw; ++j) {
        const uint64_t i0 = (j * sw) / dw;
        const uint64_t i1 = (((j + 1) * sw) + dw - 1) / dw;
        uint64_t s = 0;
        for (uint64_t i = i0; i < i1 && i < sw; ++i) {
          s += overlap(i, j, sw, dw) * load(srow, static_cast<uint32_t>(i), p.sample_bytes);
        }
        hrow[j] = s;
      }
      for (uint64_t j = 0; j < dw; ++j) {
        acc[j] += wy * hrow[j];
      }
    }
    uint8_t* drow = p.dst + (static_cast<ptrdiff_t>(k) * p.dst_stride);
    for (uint64_t j = 0; j < dw; ++j) {
      store(drow, static_cast<uint32_t>(j), p.sample_bytes, static_cast<uint32_t>((acc[j] + (total / 2)) / total));
    }
  }
  // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

}  // namespace ovt::metrics
