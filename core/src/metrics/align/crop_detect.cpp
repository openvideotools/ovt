// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Letterbox / pillarbox detection (chapter 9 §9.3.2; WI-3.305).

#include "metrics/align/crop_detect.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace ovt::metrics::align {
namespace {

// Exact integer statistics of one line of `n` samples: mean <= mean_limit and standard deviation <= sd_limit, tested as
// sum <= mean_limit·n and n·sumsq − sum² <= sd_limit²·n² (no floating point, so every platform agrees).
bool is_dark_flat(uint64_t sum, uint64_t sumsq, uint64_t n, uint64_t mean_limit, uint64_t sd_limit) noexcept {
  if (sum > mean_limit * n) {
    return false;
  }
  return n * sumsq - sum * sum <= sd_limit * sd_limit * n * n;
}

uint32_t sample_at(const LumaPlane& p, uint32_t x, uint32_t y) noexcept {
  const uint8_t* row = p.data + static_cast<ptrdiff_t>(y) * p.stride_bytes;
  if (p.sample_bytes == 1) {
    return row[x];
  }
  uint16_t v = 0;
  std::memcpy(&v, row + static_cast<size_t>(x) * 2U, sizeof v);
  return v;
}

}  // namespace

Result<Rect> detect_letterbox(std::span<const LumaPlane> frames, uint8_t bit_depth, uint8_t chroma_format) {
  if (bit_depth < 8 || bit_depth > 16 || chroma_format > 3) {
    return Result<Rect>::error(OVT_E_INVALID_ARG, "crop detection: bit depth outside 8..16 or chroma format above 3");
  }
  const uint32_t sub_w = (chroma_format == 1 || chroma_format == 2) ? 2U : 1U;
  const uint32_t sub_h = chroma_format == 1 ? 2U : 1U;
  if (frames.empty()) {
    return Result<Rect>::ok(Rect{});
  }
  const uint32_t w = frames[0].width;
  const uint32_t h = frames[0].height;
  const size_t used = std::min(frames.size(), kCropDetectFrames);
  for (size_t i = 0; i < used; ++i) {
    const LumaPlane& f = frames[i];
    if (f.data == nullptr || f.width != w || f.height != h || w == 0 || h == 0 ||
        (f.sample_bytes != 1 && f.sample_bytes != 2)) {
      return Result<Rect>::error(OVT_E_INVALID_ARG, "crop detection: invalid luma plane");
    }
  }
  // SPEC-ASSUMPTION(#1341): a line is letterbox only if it passes in every one of the first 16 frames.
  const uint64_t unit = uint64_t{1} << (bit_depth - 8);
  const uint64_t mean_limit = 18U * unit;  // 16·2^(b−8) + 2·2^(b−8)
  const uint64_t sd_limit = unit;
  std::vector<bool> row_box(h, true);
  std::vector<bool> col_box(w, true);
  std::vector<uint64_t> col_sum(w);
  std::vector<uint64_t> col_sq(w);
  for (size_t i = 0; i < used; ++i) {
    std::fill(col_sum.begin(), col_sum.end(), 0U);
    std::fill(col_sq.begin(), col_sq.end(), 0U);
    for (uint32_t y = 0; y < h; ++y) {
      uint64_t sum = 0;
      uint64_t sq = 0;
      for (uint32_t x = 0; x < w; ++x) {
        const uint64_t v = sample_at(frames[i], x, y);
        sum += v;
        sq += v * v;
        col_sum[x] += v;
        col_sq[x] += v * v;
      }
      if (!is_dark_flat(sum, sq, w, mean_limit, sd_limit)) {
        row_box[y] = false;
      }
    }
    for (uint32_t x = 0; x < w; ++x) {
      if (!is_dark_flat(col_sum[x], col_sq[x], h, mean_limit, sd_limit)) {
        col_box[x] = false;
      }
    }
  }
  auto run_from_start = [](const std::vector<bool>& v) {
    uint32_t n = 0;
    while (n < v.size() && v[n]) {
      ++n;
    }
    return n;
  };
  const uint32_t raw_top = run_from_start(row_box);
  const uint32_t raw_left = run_from_start(col_box);
  if (raw_top == h || raw_left == w) {  // letterbox throughout: nothing sensible to crop to
    return Result<Rect>::ok(Rect{0, 0, static_cast<int>(w), static_cast<int>(h)});
  }
  const uint32_t top = raw_top / sub_h * sub_h;
  const uint32_t left = raw_left / sub_w * sub_w;
  const std::vector<bool> rows_rev(row_box.rbegin(), row_box.rend());
  const std::vector<bool> cols_rev(col_box.rbegin(), col_box.rend());
  const uint32_t bottom = run_from_start(rows_rev) / sub_h * sub_h;
  const uint32_t right = run_from_start(cols_rev) / sub_w * sub_w;
  return Result<Rect>::ok(Rect{static_cast<int>(left), static_cast<int>(top), static_cast<int>(w - left - right),
                               static_cast<int>(h - top - bottom)});
}

}  // namespace ovt::metrics::align
