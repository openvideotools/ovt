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

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): strided luma rows; the caller owns the geometry.
uint32_t sample_at(const LumaPlane& p, uint32_t x, uint32_t y) noexcept {
  const uint8_t* row = p.data + static_cast<ptrdiff_t>(y) * p.stride_bytes;
  if (p.sample_bytes == 1) {
    return row[x];
  }
  uint16_t v = 0;
  std::memcpy(&v, row + static_cast<size_t>(x) * 2U, sizeof v);
  return v;
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

struct Limits {
  uint64_t mean = 0;
  uint64_t sd = 0;
};

// Clears the flag of every row and column of `frame` that is not dark and flat.
class LineScan {
 public:
  LineScan(uint32_t w, uint32_t h, Limits limits)
      : w_(w), h_(h), limits_(limits), row_box_(h, true), col_box_(w, true), col_sum_(w), col_sq_(w) {}

  void add(const LumaPlane& frame) {
    std::fill(col_sum_.begin(), col_sum_.end(), 0U);
    std::fill(col_sq_.begin(), col_sq_.end(), 0U);
    for (uint32_t y = 0; y < h_; ++y) {
      uint64_t sum = 0;
      uint64_t sq = 0;
      for (uint32_t x = 0; x < w_; ++x) {
        const uint64_t v = sample_at(frame, x, y);
        sum += v;
        sq += v * v;
        col_sum_[x] += v;
        col_sq_[x] += v * v;
      }
      row_box_[y] = row_box_[y] && is_dark_flat(sum, sq, w_, limits_.mean, limits_.sd);
    }
    for (uint32_t x = 0; x < w_; ++x) {
      col_box_[x] = col_box_[x] && is_dark_flat(col_sum_[x], col_sq_[x], h_, limits_.mean, limits_.sd);
    }
  }

  [[nodiscard]] const std::vector<bool>& rows() const noexcept { return row_box_; }
  [[nodiscard]] const std::vector<bool>& cols() const noexcept { return col_box_; }

 private:
  uint32_t w_, h_;
  Limits limits_;
  std::vector<bool> row_box_, col_box_;
  std::vector<uint64_t> col_sum_, col_sq_;
};

// Length of the run of `true` flags from the first (`from_end` false) or the last element.
uint32_t run_length(const std::vector<bool>& v, bool from_end) noexcept {
  uint32_t n = 0;
  while (n < v.size() && v[from_end ? v.size() - 1 - n : n]) {
    ++n;
  }
  return n;
}

bool valid_planes(std::span<const LumaPlane> frames) noexcept {
  return std::all_of(frames.begin(), frames.end(), [&](const LumaPlane& f) {
    return f.data != nullptr && f.width == frames[0].width && f.height == frames[0].height && f.width != 0 &&
           f.height != 0 && (f.sample_bytes == 1 || f.sample_bytes == 2);
  });
}

}  // namespace

Result<Rect> detect_letterbox(std::span<const LumaPlane> frames, uint8_t bit_depth, uint8_t chroma_format) {
  if (bit_depth < 8 || bit_depth > 16 || chroma_format > 3) {
    return Result<Rect>::error(OVT_E_INVALID_ARG, "crop detection: bit depth outside 8..16 or chroma format above 3");
  }
  if (frames.empty()) {
    return Result<Rect>::ok(Rect{});
  }
  frames = frames.first(std::min(frames.size(), kCropDetectFrames));
  if (!valid_planes(frames)) {
    return Result<Rect>::error(OVT_E_INVALID_ARG, "crop detection: invalid luma plane");
  }
  const uint32_t w = frames[0].width;
  const uint32_t h = frames[0].height;
  // SPEC-ASSUMPTION(#1341): a line is letterbox only if it passes in every one of the first 16 frames.
  const uint64_t unit = uint64_t{1} << (bit_depth - 8);
  LineScan scan(w, h, Limits{18U * unit, unit});  // mean limit 16·2^(b−8) + 2·2^(b−8), SD limit 2^(b−8)
  for (const LumaPlane& f : frames) {
    scan.add(f);
  }
  const uint32_t raw_top = run_length(scan.rows(), false);
  const uint32_t raw_left = run_length(scan.cols(), false);
  if (raw_top == h || raw_left == w) {  // letterbox throughout: nothing sensible to crop to
    return Result<Rect>::ok(Rect{0, 0, static_cast<int>(w), static_cast<int>(h)});
  }
  const uint32_t sub_w = (chroma_format == 1 || chroma_format == 2) ? 2U : 1U;
  const uint32_t sub_h = chroma_format == 1 ? 2U : 1U;
  const uint32_t top = raw_top / sub_h * sub_h;
  const uint32_t left = raw_left / sub_w * sub_w;
  const uint32_t bottom = run_length(scan.rows(), true) / sub_h * sub_h;
  const uint32_t right = run_length(scan.cols(), true) / sub_w * sub_w;
  return Result<Rect>::ok(Rect{static_cast<int>(left), static_cast<int>(top), static_cast<int>(w - left - right),
                               static_cast<int>(h - top - bottom)});
}

}  // namespace ovt::metrics::align
