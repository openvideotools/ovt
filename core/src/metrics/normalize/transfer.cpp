// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Transfer functions of the working-domain step (chapter 9 §9.2.5 (c); WI-3.303 step 1): the PQ EOTF and its
// inverse (SMPTE ST 2084 / ITU-R BT.2100-2 Table 4), the HLG inverse OETF and OOTF (BT.2100-2 Table 5), BT.1886
// (ITU-R BT.1886 Annex 1) and sRGB (IEC 61966-2-1). Constants are the exact rationals of the standards.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "metrics/normalize/domain.h"

namespace ovt::metrics {

namespace {

// ST 2084 constants.
constexpr double kM1 = 2610.0 / 16384.0;
constexpr double kM2 = 2523.0 / 4096.0 * 128.0;
constexpr double kC1 = 3424.0 / 4096.0;
constexpr double kC2 = 2413.0 / 4096.0 * 32.0;
constexpr double kC3 = 2392.0 / 4096.0 * 32.0;
constexpr double kPqPeak = 10000.0;

// BT.2100 HLG constants.
constexpr double kHlgA = 0.17883277;
constexpr double kHlgB = 0.28466892;  // 1 − 4a
constexpr double kHlgC = 0.55991073;  // 0.5 − a·ln(4a)

}  // namespace

std::optional<Eotf> eotf_for_transfer(uint8_t transfer) noexcept {
  switch (transfer) {
    case 16:
      return Eotf::Pq;
    case 18:
      return Eotf::Hlg;
    case 13:
      return Eotf::Srgb;
    case 1:
    case 6:
    case 14:
    case 15:
      return Eotf::Bt1886;
    default:
      return std::nullopt;
  }
}

double pq_eotf(double e) noexcept {
  const double p = std::pow(std::clamp(e, 0.0, 1.0), 1.0 / kM2);
  const double num = std::max(p - kC1, 0.0);
  return kPqPeak * std::pow(num / (kC2 - (kC3 * p)), 1.0 / kM1);
}

double pq_inverse_eotf(double nits) noexcept {
  const double y = std::pow(std::max(nits, 0.0) / kPqPeak, kM1);
  return std::pow((kC1 + (kC2 * y)) / (1.0 + (kC3 * y)), kM2);
}

double hlg_inverse_oetf(double e) noexcept {
  e = std::clamp(e, 0.0, 1.0);
  if (e <= 0.5) {
    return e * e / 3.0;
  }
  return (std::exp((e - kHlgC) / kHlgA) + kHlgB) / 12.0;
}

double hlg_gamma_for_peak(double lw) noexcept {
  return 1.2 + (0.42 * std::log10(lw / 1000.0));
}

void hlg_ootf(double& r, double& g, double& b, double lw, double lb, double gamma) noexcept {
  // Ys uses the BT.2020 luminance weights (BT.2100 Table 5); it is scene luminance, before the OOTF.
  const double ys = (0.2627 * r) + (0.6780 * g) + (0.0593 * b);
  const double alpha = lw - lb;
  const double k = ys > 0.0 ? alpha * std::pow(ys, gamma - 1.0) : 0.0;
  r = (k * r) + lb;
  g = (k * g) + lb;
  b = (k * b) + lb;
}

double bt1886_eotf(double e, double lw, double lb) noexcept {
  constexpr double kGamma = 2.4;
  const double wr = std::pow(lw, 1.0 / kGamma);
  const double br = std::pow(lb, 1.0 / kGamma);
  const double a = std::pow(wr - br, kGamma);
  const double b = br / (wr - br);
  return a * std::pow(std::max(e + b, 0.0), kGamma);
}

double srgb_eotf(double e, double lw) noexcept {
  e = std::clamp(e, 0.0, 1.0);
  const double v = e <= 0.04045 ? e / 12.92 : std::pow((e + 0.055) / 1.055, 2.4);
  return lw * v;
}

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): flat float planes of n samples.
void pq_eotf_plane_scalar(const float* in, float* out, size_t n) noexcept {
  for (size_t i = 0; i < n; ++i) {
    out[i] = static_cast<float>(pq_eotf(static_cast<double>(in[i])));
  }
}

void pq_inverse_eotf_plane_scalar(const float* in, float* out, size_t n) noexcept {
  for (size_t i = 0; i < n; ++i) {
    out[i] = static_cast<float>(pq_inverse_eotf(static_cast<double>(in[i])));
  }
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

}  // namespace ovt::metrics
