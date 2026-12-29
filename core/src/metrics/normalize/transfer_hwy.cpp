// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Google Highway versions of the PQ EOTF, its inverse and the PU21 encoding (chapter 9 §9.2.5 (c), (e); WI-3.303
// step 6), compiled once per target and selected at run time with HWY_DYNAMIC_DISPATCH. pow(x, y) is
// Exp(y·Log(x)) from hwy/contrib/math on float lanes, so the result agrees with the double-precision scalar kernels
// (transfer.cpp, pu21.cpp) within float32 precision (worst 1e-4 relative for the PQ EOTF near E' = 1, where c2 − c3·p
// cancels), not bit for bit. A partial last vector goes through a padded buffer, so every sample takes the same
// arithmetic whatever the lane count.
//
// The HLG, BT.1886 and sRGB EOTFs (#1767) are different: they run on double lanes with the scalar kernels' own
// formulas (hwy::Exp/Log on doubles, about 1 ulp), and round to float once, so they equal the scalar double
// kernels except for the rare sample whose double result lies within 1e-9 of a float rounding boundary, where the
// result differs by one float ulp.

// clang-format off
#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "metrics/normalize/transfer_hwy.cpp"
#include <hwy/foreach_target.h>  // IWYU pragma: keep
#include <hwy/highway.h>
#include <hwy/contrib/math/math-inl.h>
// clang-format on

#include <algorithm>
#include <array>
#include <cmath>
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

// log2(x) for normal x > 0: x = 2^e · m with m ∈ [√½, √2), ln m = 2·atanh(s) with s = (m − 1) / (m + 1) summed to s^9
// (truncation below 1e-9), so the result carries float32 rounding only (#1737).
HWY_INLINE VF Log2Fast(DF d, VF x) {
  const hn::RebindToSigned<DF> di;
  const auto bits = hn::BitCast(di, x);
  const auto adj = hn::Sub(bits, hn::Set(di, 0x3F3504F3));
  const VF e = hn::ConvertTo(d, hn::ShiftRight<23>(adj));
  const VF m = hn::BitCast(d, hn::Add(hn::And(adj, hn::Set(di, 0x007FFFFF)), hn::Set(di, 0x3F3504F3)));
  const VF f = hn::Sub(m, hn::Set(d, 1.0F));
  const VF s = hn::Div(f, hn::Add(hn::Set(d, 2.0F), f));
  const VF s2 = hn::Mul(s, s);
  VF q = hn::MulAdd(hn::Set(d, 1.0F / 9.0F), s2, hn::Set(d, 1.0F / 7.0F));
  q = hn::MulAdd(q, s2, hn::Set(d, 0.2F));
  q = hn::MulAdd(q, s2, hn::Set(d, 1.0F / 3.0F));
  q = hn::MulAdd(q, s2, hn::Set(d, 1.0F));
  return hn::MulAdd(hn::Mul(hn::Add(s, s), q), hn::Set(d, 1.44269504F), e);
}

// 2^x for x ∈ [−126, 127): 2^round(x) · P(x − round(x)) with the degree-6 polynomial of 2^f on [−½, ½].
HWY_INLINE VF Exp2Fast(DF d, VF x) {
  const hn::RebindToSigned<DF> di;
  const VF xi = hn::Round(x);
  const VF f = hn::Sub(x, xi);
  VF p = hn::Set(d, 1.5353111e-4F);
  p = hn::MulAdd(p, f, hn::Set(d, 1.3333558e-3F));
  p = hn::MulAdd(p, f, hn::Set(d, 9.6181291e-3F));
  p = hn::MulAdd(p, f, hn::Set(d, 5.5504109e-2F));
  p = hn::MulAdd(p, f, hn::Set(d, 2.4022651e-1F));
  p = hn::MulAdd(p, f, hn::Set(d, 6.9314718e-1F));
  p = hn::MulAdd(p, f, hn::Set(d, 1.0F));
  const VF scale = hn::BitCast(d, hn::ShiftLeft<23>(hn::Add(hn::ConvertTo(di, xi), hn::Set(di, 127))));
  return hn::Mul(p, scale);
}

// x^y for x > 0 and results above 2^-125; 0 where x <= 0 or the result would be below that.
HWY_INLINE VF PowFast(DF d, VF x, VF y) {
  const auto pos = hn::Gt(x, hn::Zero(d));
  const VF safe = hn::Max(x, hn::Set(d, 1.17549435e-38F));
  const VF t = hn::Mul(y, Log2Fast(d, safe));
  const auto ok = hn::And(pos, hn::Ge(t, hn::Set(d, -125.0F)));
  return hn::IfThenElseZero(ok, Exp2Fast(d, hn::Min(hn::Max(t, hn::Set(d, -125.0F)), hn::Set(d, 126.0F))));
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

// ---- double-lane EOTFs (#1767) ----------------------------------------------------------------------------------

using DD = hn::ScalableTag<double>;
using VD = hn::Vec<DD>;
using DFh = hn::Rebind<float, DD>;  // the floats of one double vector

// HLG constants of BT.2100 Table 5 (as transfer.cpp).
constexpr double kHlgA = 0.17883277;
constexpr double kHlgB = 0.28466892;
constexpr double kHlgC = 0.55991073;

// x^y for x > 0; 0 where x <= 0 (hwy::Log/Exp on doubles).
HWY_INLINE VD PowD(DD d, VD x, VD y) {
  const auto pos = hn::Gt(x, hn::Zero(d));
  const VD safe = hn::IfThenElse(pos, x, hn::Set(d, 1.0));
  return hn::IfThenElseZero(pos, hn::Exp(d, hn::Mul(y, hn::Log(d, safe))));
}

HWY_INLINE VD LoadD(DD d, const float* p) {
  return hn::PromoteTo(d, hn::LoadU(DFh(), p));
}

HWY_INLINE void StoreD(VD v, float* p) {
  hn::StoreU(hn::DemoteTo(DFh(), v), DFh(), p);
}

// Applies `f` (a double vector from a double vector) to n float samples; the tail goes through a padded buffer.
template <class F>
HWY_INLINE void ApplyD(const float* in, float* out, size_t n, F f) {
  const DD d;
  const size_t lanes = hn::Lanes(d);
  size_t i = 0;
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): flat float planes of n samples.
  for (; i + lanes <= n; i += lanes) {
    StoreD(f(d, LoadD(d, in + i)), out + i);
  }
  if (i < n) {
    std::array<float, 64> buf{};
    const size_t rest = n - i;
    std::copy(in + i, in + n, buf.begin());
    StoreD(f(d, LoadD(d, buf.data())), buf.data());
    std::copy(buf.begin(), buf.begin() + static_cast<ptrdiff_t>(rest), out + i);
  }
  // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

// bt1886_eotf(): a·max(e + b, 0)^2.4 with a and b from the caller (computed once with the scalar's expressions).
void Bt1886Eotf(const float* in, float* out, size_t n, double a, double b) {
  ApplyD(in, out, n, [a, b](DD d, VD e) {
    const VD x = hn::Max(hn::Add(e, hn::Set(d, b)), hn::Zero(d));
    return hn::Mul(hn::Set(d, a), PowD(d, x, hn::Set(d, 2.4)));
  });
}

// srgb_eotf(): lw · (e <= 0.04045 ? e / 12.92 : ((e + 0.055) / 1.055)^2.4), e clamped to [0, 1].
void SrgbEotf(const float* in, float* out, size_t n, double lw) {
  ApplyD(in, out, n, [lw](DD d, VD e) {
    e = hn::Min(hn::Max(e, hn::Zero(d)), hn::Set(d, 1.0));
    const VD lo = hn::Div(e, hn::Set(d, 12.92));
    const VD hi = PowD(d, hn::Div(hn::Add(e, hn::Set(d, 0.055)), hn::Set(d, 1.055)), hn::Set(d, 2.4));
    return hn::Mul(hn::Set(d, lw), hn::IfThenElse(hn::Le(e, hn::Set(d, 0.04045)), lo, hi));
  });
}

// hlg_inverse_oetf() of one vector.
HWY_INLINE VD HlgInverseOetf(DD d, VD e) {
  e = hn::Min(hn::Max(e, hn::Zero(d)), hn::Set(d, 1.0));
  const VD lo = hn::Div(hn::Mul(e, e), hn::Set(d, 3.0));
  const VD hi =
      hn::Div(hn::Add(hn::Exp(d, hn::Div(hn::Sub(e, hn::Set(d, kHlgC)), hn::Set(d, kHlgA))), hn::Set(d, kHlgB)),
              hn::Set(d, 12.0));
  return hn::IfThenElse(hn::Le(e, hn::Set(d, 0.5)), lo, hi);
}

// hlg_inverse_oetf() then hlg_ootf() on three planes in place. The HLG curve costs five transcendental calls per sample
// (an exp per plane and a log and an exp for Ys^(γ−1)), the same count as the scalar kernels, so with only two double
// lanes (NEON, SSE4) the vector code is no faster than libm and measured slower (Mac mini M4: 14.9 → 10.5 pairs/s,
// SSE4: 67.6 → 73.7 ms per picture). Such targets run the scalar kernels themselves; four lanes or more (AVX2, AVX3,
// SVE) gain 2x or more.
void HlgEotf(float* r, float* g, float* b, size_t n, double lw, double lb, double gamma) {
  const DD d;
  const size_t lanes = hn::Lanes(d);
  if (lanes < 4) {
    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): three flat float planes of n samples.
    for (size_t i = 0; i < n; ++i) {
      double rr = hlg_inverse_oetf(static_cast<double>(r[i]));
      double gg = hlg_inverse_oetf(static_cast<double>(g[i]));
      double bb = hlg_inverse_oetf(static_cast<double>(b[i]));
      hlg_ootf(rr, gg, bb, lw, lb, gamma);
      r[i] = static_cast<float>(rr);
      g[i] = static_cast<float>(gg);
      b[i] = static_cast<float>(bb);
    }
    // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    return;
  }
  const auto one = [&](VD vr, VD vg, VD vb, VD& orr, VD& og, VD& ob) {
    vr = HlgInverseOetf(d, vr);
    vg = HlgInverseOetf(d, vg);
    vb = HlgInverseOetf(d, vb);
    const VD ys = hn::Add(hn::Add(hn::Mul(hn::Set(d, 0.2627), vr), hn::Mul(hn::Set(d, 0.6780), vg)),
                          hn::Mul(hn::Set(d, 0.0593), vb));
    const VD k =
        hn::IfThenElseZero(hn::Gt(ys, hn::Zero(d)), hn::Mul(hn::Set(d, lw - lb), PowD(d, ys, hn::Set(d, gamma - 1.0))));
    const VD beta = hn::Set(d, lb);
    orr = hn::Add(hn::Mul(k, vr), beta);
    og = hn::Add(hn::Mul(k, vg), beta);
    ob = hn::Add(hn::Mul(k, vb), beta);
  };
  size_t i = 0;
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): three flat float planes of n samples.
  for (; i + lanes <= n; i += lanes) {
    VD orr;
    VD og;
    VD ob;
    one(LoadD(d, r + i), LoadD(d, g + i), LoadD(d, b + i), orr, og, ob);
    StoreD(orr, r + i);
    StoreD(og, g + i);
    StoreD(ob, b + i);
  }
  if (i < n) {
    std::array<float, 64> br{};
    std::array<float, 64> bg{};
    std::array<float, 64> bb{};
    const size_t rest = n - i;
    std::copy(r + i, r + n, br.begin());
    std::copy(g + i, g + n, bg.begin());
    std::copy(b + i, b + n, bb.begin());
    VD orr;
    VD og;
    VD ob;
    one(LoadD(d, br.data()), LoadD(d, bg.data()), LoadD(d, bb.data()), orr, og, ob);
    StoreD(orr, br.data());
    StoreD(og, bg.data());
    StoreD(ob, bb.data());
    std::copy(br.begin(), br.begin() + static_cast<ptrdiff_t>(rest), r + i);
    std::copy(bg.begin(), bg.begin() + static_cast<ptrdiff_t>(rest), g + i);
    std::copy(bb.begin(), bb.begin() + static_cast<ptrdiff_t>(rest), b + i);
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
    const VF p = PowFast(d, e, hn::Set(d, 1.0F / kM2));
    const VF num = hn::Max(hn::Sub(p, hn::Set(d, kC1)), hn::Zero(d));
    const VF den = hn::NegMulAdd(hn::Set(d, kC3), p, hn::Set(d, kC2));
    return hn::Mul(hn::Set(d, 10000.0F), PowFast(d, hn::Div(num, den), hn::Set(d, 1.0F / kM1)));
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
HWY_EXPORT(Bt1886Eotf);
HWY_EXPORT(SrgbEotf);
HWY_EXPORT(HlgEotf);

void pq_eotf_plane(const float* in, float* out, size_t n) noexcept {
  HWY_DYNAMIC_DISPATCH(PqEotf)(in, out, n);
}

void pq_inverse_eotf_plane(const float* in, float* out, size_t n) noexcept {
  HWY_DYNAMIC_DISPATCH(PqInverseEotf)(in, out, n);
}

void pu21_plane(const float* in, float* out, size_t n) noexcept {
  HWY_DYNAMIC_DISPATCH(Pu21)(in, out, n);
}

void bt1886_eotf_plane(const float* in, float* out, size_t n, double lw, double lb) noexcept {
  // a and b exactly as bt1886_eotf() (transfer.cpp) forms them.
  constexpr double kGamma = 2.4;
  const double wr = std::pow(lw, 1.0 / kGamma);
  const double br = std::pow(lb, 1.0 / kGamma);
  HWY_DYNAMIC_DISPATCH(Bt1886Eotf)(in, out, n, std::pow(wr - br, kGamma), br / (wr - br));
}

void srgb_eotf_plane(const float* in, float* out, size_t n, double lw) noexcept {
  HWY_DYNAMIC_DISPATCH(SrgbEotf)(in, out, n, lw);
}

void hlg_eotf_planes(float* r, float* g, float* b, size_t n, double lw, double lb, double gamma) noexcept {
  HWY_DYNAMIC_DISPATCH(HlgEotf)(r, g, b, n, lw, lb, gamma);
}

}  // namespace ovt::metrics
#endif  // HWY_ONCE
