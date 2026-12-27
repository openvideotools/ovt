// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Google Highway version of the Y'CbCr → R'G'B' row loop of code_to_rgb_prime (chapter 9 §9.2.5 (a), (b); #1737),
// compiled once per target and selected at run time with HWY_DYNAMIC_DISPATCH. The arithmetic is the scalar loop's:
// double precision lanes, the same range equations and the same clamps, then one demotion to float, so the output
// is the scalar loop's (matrices.cpp, code_to_rgb_prime) for every input sample. The last partial vector of a row
// goes through the same arithmetic one sample at a time.

// clang-format off
#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "metrics/normalize/matrices_hwy.cpp"
#include <hwy/foreach_target.h>  // IWYU pragma: keep
#include <hwy/highway.h>
// clang-format on

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "metrics/normalize/domain.h"

HWY_BEFORE_NAMESPACE();
namespace ovt::metrics::HWY_NAMESPACE {

namespace hn = hwy::HWY_NAMESPACE;

// Lanes of 8-bit or 16-bit (little-endian) samples starting at byte pointer p, as double.
template <class DD>
HWY_INLINE hn::VFromD<DD> LoadSamples(DD dd, const uint8_t* p, uint8_t bytes) {
  const hn::Rebind<int32_t, DD> di32;
  if (bytes == 1) {
    const hn::Rebind<uint8_t, DD> d8;
    return hn::PromoteTo(dd, hn::PromoteTo(di32, hn::LoadU(d8, p)));
  }
  const hn::Rebind<uint16_t, DD> d16;
  const hn::Repartition<uint8_t, decltype(d16)> d16_bytes;
  return hn::PromoteTo(dd, hn::PromoteTo(di32, hn::BitCast(d16, hn::LoadU(d16_bytes, p))));
}

// One sample of the scalar loop, for the tail of a row.
HWY_INLINE double SampleAt(const uint8_t* p, size_t x, uint8_t bytes) {
  if (bytes == 1) {
    return static_cast<double>(p[x]);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  }
  uint16_t v = 0;
  std::memcpy(&v, p + (2 * x), sizeof v);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  return static_cast<double>(v);
}

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): vector loads and stores over picture rows.
void YccRow(const uint8_t* y, const uint8_t* cb, const uint8_t* cr, uint8_t bytes, float* r, float* g, float* b,
            size_t w, const YccParams& k) {
  const hn::ScalableTag<double> dd;
  const hn::Rebind<float, decltype(dd)> df;
  const size_t lanes = hn::Lanes(dd);
  const auto zero = hn::Zero(dd);
  const auto one = hn::Set(dd, 1.0);
  const auto half = hn::Set(dd, 0.5);
  const auto neg_half = hn::Set(dd, -0.5);
  const auto y_off = hn::Set(dd, k.y_off);
  const auto y_scale = hn::Set(dd, k.y_scale);
  const auto c_off = hn::Set(dd, k.c_off);
  const auto c_scale = hn::Set(dd, k.c_scale);
  const auto cr_r = hn::Set(dd, k.cr_r);
  const auto cb_g = hn::Set(dd, k.cb_g);
  const auto cr_g = hn::Set(dd, k.cr_g);
  const auto cb_b = hn::Set(dd, k.cb_b);
  const size_t step = bytes;  // bytes per sample
  size_t x = 0;
  for (; x + lanes <= w; x += lanes) {
    const auto y0 =
        hn::Min(hn::Max(hn::Div(hn::Sub(LoadSamples(dd, y + (x * step), bytes), y_off), y_scale), zero), one);
    const auto u =
        hn::Min(hn::Max(hn::Div(hn::Sub(LoadSamples(dd, cb + (x * step), bytes), c_off), c_scale), neg_half), half);
    const auto v =
        hn::Min(hn::Max(hn::Div(hn::Sub(LoadSamples(dd, cr + (x * step), bytes), c_off), c_scale), neg_half), half);
    const auto rr = hn::Add(y0, hn::Mul(cr_r, v));
    const auto gg = hn::Sub(hn::Sub(y0, hn::Mul(cb_g, u)), hn::Mul(cr_g, v));
    const auto bb = hn::Add(y0, hn::Mul(cb_b, u));
    hn::StoreU(hn::DemoteTo(df, hn::Min(hn::Max(rr, zero), one)), df, r + x);
    hn::StoreU(hn::DemoteTo(df, hn::Min(hn::Max(gg, zero), one)), df, g + x);
    hn::StoreU(hn::DemoteTo(df, hn::Min(hn::Max(bb, zero), one)), df, b + x);
  }
  for (; x < w; ++x) {
    const double y0 = std::clamp((SampleAt(y, x, bytes) - k.y_off) / k.y_scale, 0.0, 1.0);
    const double u = std::clamp((SampleAt(cb, x, bytes) - k.c_off) / k.c_scale, -0.5, 0.5);
    const double v = std::clamp((SampleAt(cr, x, bytes) - k.c_off) / k.c_scale, -0.5, 0.5);
    r[x] = static_cast<float>(std::clamp(y0 + (k.cr_r * v), 0.0, 1.0));
    g[x] = static_cast<float>(std::clamp(y0 - (k.cb_g * u) - (k.cr_g * v), 0.0, 1.0));
    b[x] = static_cast<float>(std::clamp(y0 + (k.cb_b * u), 0.0, 1.0));
  }
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

}  // namespace ovt::metrics::HWY_NAMESPACE
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace ovt::metrics {

HWY_EXPORT(YccRow);

void ycc_row_hwy(const uint8_t* y, const uint8_t* cb, const uint8_t* cr, uint8_t sample_bytes, float* r, float* g,
                 float* b, size_t width, const YccParams& params) noexcept {
  HWY_DYNAMIC_DISPATCH(YccRow)(y, cb, cr, sample_bytes, r, g, b, width, params);
}

}  // namespace ovt::metrics
#endif  // HWY_ONCE
