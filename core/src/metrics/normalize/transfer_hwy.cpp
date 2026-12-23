// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Google Highway versions of the PQ EOTF, its inverse and the PU21 encoding (chapter 9 §9.2.5 (c), (e); WI-3.303
// step 6), compiled once per target and selected at run time with HWY_DYNAMIC_DISPATCH. pow(x, y) is
// Exp(y·Log(x)) from hwy/contrib/math on float lanes, so the result agrees with the double-precision scalar kernels
// (transfer.cpp, pu21.cpp) within float32 precision (worst 1e-4 relative for the PQ EOTF near E' = 1, where c2 − c3·p
// cancels), not bit for bit. A partial last vector goes through a padded buffer, so every sample takes the same
// arithmetic whatever the lane count.

// clang-format off
#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "metrics/normalize/transfer_hwy.cpp"
#include <hwy/foreach_target.h>  // IWYU pragma: keep
#include <hwy/highway.h>
#include <hwy/contrib/math/math-inl.h>
// clang-format on

#include <algorithm>
#include <array>
#include <cstddef>

#include "metrics/normalize/domain.h"

HWY_BEFORE_NAMESPACE();
namespace ovt::metrics::HWY_NAMESPACE {

namespace hn = hwy::HWY_NAMESPACE;
using DF = hn::ScalableTag<float>;
using VF = hn::Vec<DF>;

// x^y for x > 0; 0 where x <= 0.
HWY_INLINE VF Pow(DF d, VF x, VF y) {
  const auto pos = hn::Gt(x, hn::Zero(d));
  const auto safe = hn::IfThenElse(pos, x, hn::Set(d, 1.0F));
  return hn::IfThenElseZero(pos, hn::Exp(d, hn::Mul(y, hn::Log(d, safe))));
}

// Applies `f` to n samples; the tail is processed in a zero-padded buffer.
template <class F>
HWY_INLINE void Apply(const float* in, float* out, size_t n, F f) {
  const DF d;
  const size_t lanes = hn::Lanes(d);
  size_t i = 0;
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): flat float planes of n samples.
  for (; i + lanes <= n; i += lanes) {
    hn::StoreU(f(d, hn::LoadU(d, in + i)), d, out + i);
  }
  if (i < n) {
    std::array<float, 64> buf{};  // 64 floats = the widest Highway vector (2048-bit SVE)
    const size_t rest = n - i;
    std::copy(in + i, in + n, buf.begin());
    hn::StoreU(f(d, hn::LoadU(d, buf.data())), d, buf.data());
    std::copy(buf.begin(), buf.begin() + static_cast<ptrdiff_t>(rest), out + i);
  }
  // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

// ST 2084 constants (see transfer.cpp).
constexpr float kM1 = 2610.0F / 16384.0F;
constexpr float kM2 = 2523.0F / 4096.0F * 128.0F;
constexpr float kC1 = 3424.0F / 4096.0F;
constexpr float kC2 = 2413.0F / 4096.0F * 32.0F;
constexpr float kC3 = 2392.0F / 4096.0F * 32.0F;

void PqEotf(const float* in, float* out, size_t n) {
  Apply(in, out, n, [](DF d, VF e) {
    e = hn::Min(hn::Max(e, hn::Zero(d)), hn::Set(d, 1.0F));
    const VF p = Pow(d, e, hn::Set(d, 1.0F / kM2));
    const VF num = hn::Max(hn::Sub(p, hn::Set(d, kC1)), hn::Zero(d));
    const VF den = hn::NegMulAdd(hn::Set(d, kC3), p, hn::Set(d, kC2));
    return hn::Mul(hn::Set(d, 10000.0F), Pow(d, hn::Div(num, den), hn::Set(d, 1.0F / kM1)));
  });
}

void PqInverseEotf(const float* in, float* out, size_t n) {
  Apply(in, out, n, [](DF d, VF l) {
    const VF y = Pow(d, hn::Mul(hn::Max(l, hn::Zero(d)), hn::Set(d, 1.0F / 10000.0F)), hn::Set(d, kM1));
    const VF num = hn::MulAdd(hn::Set(d, kC2), y, hn::Set(d, kC1));
    const VF den = hn::MulAdd(hn::Set(d, kC3), y, hn::Set(d, 1.0F));
    return Pow(d, hn::Div(num, den), hn::Set(d, kM2));
  });
}

// PU21 banding_glare coefficients (Mantiuk & Azimi, PCS 2021; see pu21.cpp).
void Pu21(const float* in, float* out, size_t n) {
  Apply(in, out, n, [](DF d, VF y) {
    y = hn::Min(hn::Max(y, hn::Set(d, 0.005F)), hn::Set(d, 10000.0F));
    const VF yp = Pow(d, y, hn::Set(d, 0.9062562627F));
    const VF num = hn::MulAdd(hn::Set(d, 0.3734658629F), yp, hn::Set(d, 0.353487901F));
    const VF den = hn::MulAdd(hn::Set(d, 8.277049286e-05F), yp, hn::Set(d, 1.0F));
    const VF v = hn::Sub(Pow(d, hn::Div(num, den), hn::Set(d, 0.09150303166F)), hn::Set(d, 0.9099517204F));
    return hn::Max(hn::Mul(hn::Set(d, 596.3148142F), v), hn::Zero(d));
  });
}

}  // namespace ovt::metrics::HWY_NAMESPACE
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace ovt::metrics {

HWY_EXPORT(PqEotf);
HWY_EXPORT(PqInverseEotf);
HWY_EXPORT(Pu21);

void pq_eotf_plane(const float* in, float* out, size_t n) noexcept {
  HWY_DYNAMIC_DISPATCH(PqEotf)(in, out, n);
}

void pq_inverse_eotf_plane(const float* in, float* out, size_t n) noexcept {
  HWY_DYNAMIC_DISPATCH(PqInverseEotf)(in, out, n);
}

void pu21_plane(const float* in, float* out, size_t n) noexcept {
  HWY_DYNAMIC_DISPATCH(Pu21)(in, out, n);
}

}  // namespace ovt::metrics
#endif  // HWY_ONCE
