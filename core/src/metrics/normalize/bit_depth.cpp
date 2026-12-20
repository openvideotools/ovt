// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Normalisation step 4, bit depth (chapter 9 §9.2.4; WI-3.301): the target depths for `promote_lower` and `fixed`,
// and the scalar reference of the plane converter (the Highway version is bit_depth_hwy.cpp).
//
// Per sample: v = min(v, src_peak); a depth increase is v << k, a decrease is (v + 2^(k-1)) >> k; the result is
// clamped to dst_peak. Both implementations compute exactly this, so promoting 8-bit to 10-bit gives v * 4.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>

#include "metrics/normalize/pipeline.h"

namespace ovt::metrics {

Result<BitDepthTargets> resolve_bit_depth(BitDepthRule rule, uint8_t fixed_depth, uint8_t ref_depth,
                                          uint8_t dist_depth) {
  const auto valid = [](uint8_t d) { return d >= 8 && d <= 16; };
  if (!valid(ref_depth) || !valid(dist_depth)) {
    return Result<BitDepthTargets>::error(OVT_E_INVALID_ARG, "bit_depth: source depth outside 8..16");
  }
  if (rule == BitDepthRule::Fixed) {
    if (fixed_depth != 8 && fixed_depth != 10 && fixed_depth != 12 && fixed_depth != 16) {
      return Result<BitDepthTargets>::error(
          OVT_E_INVALID_ARG, "bit_depth.fixed_depth must be 8, 10, 12 or 16, got " + std::to_string(fixed_depth));
    }
    return Result<BitDepthTargets>::ok({fixed_depth, fixed_depth});
  }
  const uint8_t target = std::max(ref_depth, dist_depth);
  return Result<BitDepthTargets>::ok({target, target});
}

namespace {

uint32_t load_u16(const uint8_t* p) noexcept {
  uint16_t v = 0;
  std::memcpy(&v, p, sizeof v);  // little-endian samples
  return v;
}

void store_u16(uint8_t* p, uint32_t v) noexcept {
  const auto w = static_cast<uint16_t>(v);
  std::memcpy(p, &w, sizeof w);
}

}  // namespace

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): strided picture rows; the caller owns the geometry.
void convert_bit_depth_scalar(const PlaneConvert& c) noexcept {
  const uint32_t src_peak = (uint32_t{1} << c.src_depth) - 1;
  const uint32_t dst_peak = (uint32_t{1} << c.dst_depth) - 1;
  const bool up = c.dst_depth >= c.src_depth;
  const uint32_t k = up ? uint32_t{c.dst_depth} - c.src_depth : uint32_t{c.src_depth} - c.dst_depth;
  const uint32_t half = (!up && k > 0) ? (uint32_t{1} << (k - 1)) : 0;
  for (uint32_t y = 0; y < c.height; ++y) {
    const uint8_t* s = c.src + (static_cast<ptrdiff_t>(y) * c.src_stride);
    uint8_t* d = c.dst + (static_cast<ptrdiff_t>(y) * c.dst_stride);
    for (uint32_t x = 0; x < c.width; ++x) {
      uint32_t v = c.src_bytes == 1 ? s[x] : load_u16(s + (size_t{2} * x));
      v = std::min(v, src_peak);
      v = up ? (v << k) : ((v + half) >> k);
      v = std::min(v, dst_peak);
      if (c.dst_bytes == 1) {
        d[x] = static_cast<uint8_t>(v);
      } else {
        store_u16(d + (size_t{2} * x), v);
      }
    }
  }
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

void convert_bit_depth(const PlaneConvert& c, bool use_simd) noexcept {
  if (use_simd) {
    convert_bit_depth_hwy(c);
  } else {
    convert_bit_depth_scalar(c);
  }
}

}  // namespace ovt::metrics
