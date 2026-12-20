// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Google Highway version of the bit-depth plane converter (chapter 9 §9.2.4; WI-3.301), compiled once per target
// and selected at run time with HWY_DYNAMIC_DISPATCH. Every sample is an integer operation on uint16 lanes, so the
// result is bit-identical to convert_bit_depth_scalar() (bit_depth.cpp) whatever the lane count. A rounding add of
// a 16-bit sample saturates instead of wrapping; the clamp to the destination peak that follows makes the result
// the same as the scalar's 32-bit arithmetic.

// clang-format off
#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "metrics/normalize/bit_depth_hwy.cpp"
#include <hwy/foreach_target.h>  // IWYU pragma: keep
#include <hwy/highway.h>
// clang-format on

#include <algorithm>
#include <cstdint>

#include "metrics/normalize/pipeline.h"

HWY_BEFORE_NAMESPACE();
namespace ovt::metrics::HWY_NAMESPACE {

namespace hn = hwy::HWY_NAMESPACE;

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): vector loads over strided picture rows.
void ConvertPlane(const PlaneConvert& c) {
  const hn::ScalableTag<uint16_t> d16;
  const hn::Repartition<uint8_t, decltype(d16)> d8x2;  // the same bytes as one uint16 vector
  const hn::Rebind<uint8_t, decltype(d16)> d8;         // one uint8 per lane
  const size_t n = hn::Lanes(d16);

  const auto src_peak = static_cast<uint16_t>((uint32_t{1} << c.src_depth) - 1);
  const auto dst_peak = static_cast<uint16_t>((uint32_t{1} << c.dst_depth) - 1);
  const bool up = c.dst_depth >= c.src_depth;
  const int k = up ? c.dst_depth - c.src_depth : c.src_depth - c.dst_depth;
  const auto half = static_cast<uint16_t>((!up && k > 0) ? (1U << (k - 1)) : 0U);
  const auto vsrc_peak = hn::Set(d16, src_peak);
  const auto vdst_peak = hn::Set(d16, dst_peak);
  const auto vhalf = hn::Set(d16, half);

  const auto one = [&](const hn::Vec<decltype(d16)> raw) {
    auto v = hn::Min(raw, vsrc_peak);
    v = up ? hn::ShiftLeftSame(v, k) : hn::ShiftRightSame(hn::SaturatedAdd(v, vhalf), k);
    return hn::Min(v, vdst_peak);
  };

  for (uint32_t y = 0; y < c.height; ++y) {
    const uint8_t* s = c.src + (static_cast<ptrdiff_t>(y) * c.src_stride);
    uint8_t* d = c.dst + (static_cast<ptrdiff_t>(y) * c.dst_stride);
    size_t x = 0;
    for (; x + n <= c.width; x += n) {
      const auto raw =
          c.src_bytes == 1 ? hn::PromoteTo(d16, hn::LoadU(d8, s + x)) : hn::BitCast(d16, hn::LoadU(d8x2, s + (2 * x)));
      const auto v = one(raw);
      if (c.dst_bytes == 1) {
        hn::StoreU(hn::DemoteTo(d8, v), d8, d + x);
      } else {
        hn::StoreU(hn::BitCast(d8x2, v), d8x2, d + (2 * x));
      }
    }
    if (x < c.width) {  // tail shorter than one vector: the same arithmetic on a partial vector
      const size_t rem = c.width - x;
      const auto raw = c.src_bytes == 1 ? hn::PromoteTo(d16, hn::LoadN(d8, s + x, rem))
                                        : hn::BitCast(d16, hn::LoadN(d8x2, s + (2 * x), 2 * rem));
      const auto v = one(raw);
      if (c.dst_bytes == 1) {
        hn::StoreN(hn::DemoteTo(d8, v), d8, d + x, rem);
      } else {
        hn::StoreN(hn::BitCast(d8x2, v), d8x2, d + (2 * x), 2 * rem);
      }
    }
  }
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

}  // namespace ovt::metrics::HWY_NAMESPACE
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace ovt::metrics {

HWY_EXPORT(ConvertPlane);

void convert_bit_depth_hwy(const PlaneConvert& c) noexcept {
  HWY_DYNAMIC_DISPATCH(ConvertPlane)(c);
}

}  // namespace ovt::metrics
#endif  // HWY_ONCE
