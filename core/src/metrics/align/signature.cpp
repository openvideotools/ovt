// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Frame signatures for temporal alignment (chapter 9 §9.3.1 step 2; WI-3.304).

#include "metrics/align/signature.h"

#include <algorithm>
#include <cstring>
#include <span>
#include <vector>

namespace ovt::metrics::align {
namespace {

// Cell of sample `x` in a row of `n` samples reduced to `cells`: floor(centre · cells / n) in integer arithmetic.
uint32_t cell_of(uint32_t x, uint32_t n, uint32_t cells) noexcept {
  return static_cast<uint32_t>((static_cast<uint64_t>(2) * x + 1) * cells / (static_cast<uint64_t>(2) * n));
}

uint32_t read_sample(std::span<const uint8_t> row, uint32_t x, uint8_t sample_bytes) noexcept {
  if (sample_bytes == 1) {
    return row[x];
  }
  uint16_t v = 0;
  std::memcpy(&v, row.subspan(static_cast<size_t>(x) * 2, sizeof v).data(), sizeof v);
  return v;
}

}  // namespace

Result<Signature> compute_signature(const uint8_t* luma, ptrdiff_t stride_bytes, uint32_t width, uint32_t height,
                                    uint8_t sample_bytes) {
  if (luma == nullptr || width == 0 || height == 0 || (sample_bytes != 1 && sample_bytes != 2)) {
    return Result<Signature>::error(OVT_E_INVALID_ARG, "signature: empty plane or unsupported sample size");
  }
  // The plane as a span: the last row needs only width samples, not a full stride.
  const size_t row_bytes = static_cast<size_t>(width) * sample_bytes;
  const std::span<const uint8_t> plane(luma,
                                       static_cast<size_t>(height - 1) * static_cast<size_t>(stride_bytes) + row_bytes);
  const auto row_of = [&](uint32_t y) {
    return plane.subspan(static_cast<size_t>(y) * static_cast<size_t>(stride_bytes), row_bytes);
  };
  std::vector<uint32_t> col_cell(width);
  for (uint32_t x = 0; x < width; ++x) {
    col_cell[x] = cell_of(x, width, kSignatureWidth);
  }
  std::array<uint64_t, kSignatureSize> sum{};
  std::array<uint64_t, kSignatureSize> count{};
  for (uint32_t y = 0; y < height; ++y) {
    const auto row = row_of(y);
    const size_t base = static_cast<size_t>(cell_of(y, height, kSignatureHeight)) * kSignatureWidth;
    for (uint32_t x = 0; x < width; ++x) {
      sum[base + col_cell[x]] += read_sample(row, x, sample_bytes);
      ++count[base + col_cell[x]];
    }
  }
  Signature sig{};
  double mean = 0.0;
  for (uint32_t cy = 0; cy < kSignatureHeight; ++cy) {
    for (uint32_t cx = 0; cx < kSignatureWidth; ++cx) {
      const size_t k = static_cast<size_t>(cy) * kSignatureWidth + cx;
      double v = 0.0;
      if (count[k] != 0) {
        v = static_cast<double>(sum[k]) / static_cast<double>(count[k]);
      } else {
        const uint32_t sx = std::min(width - 1, (2 * cx + 1) * width / (2 * kSignatureWidth));
        const uint32_t sy = std::min(height - 1, (2 * cy + 1) * height / (2 * kSignatureHeight));
        v = read_sample(row_of(sy), sx, sample_bytes);
      }
      sig[k] = static_cast<float>(v);
      mean += static_cast<double>(sig[k]);
    }
  }
  mean /= static_cast<double>(kSignatureSize);
  for (float& v : sig) {
    v = static_cast<float>(static_cast<double>(v) - mean);
  }
  return Result<Signature>::ok(sig);
}

Result<Signature> compute_signature(const PictureView& picture) {
  return compute_signature(picture.data[0], picture.stride[0], picture.plane_w[0], picture.plane_h[0],
                           picture.sample_bytes);
}

}  // namespace ovt::metrics::align
