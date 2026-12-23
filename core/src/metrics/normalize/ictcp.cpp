// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ICtCp, PQ variant (chapter 9 §9.2.5 (f); WI-3.303 step 4): ITU-R BT.2100-2 Table 7 (RGB → LMS → L'M'S' with the
// ST 2084 inverse EOTF → I, Ct, Cp), and ΔE_ITP of ITU-R BT.2124-0 Eq. 1. The matrices are the exact /4096 integers
// of BT.2100.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "metrics/normalize/domain.h"

namespace ovt::metrics {

namespace {

constexpr double k4096 = 4096.0;

std::array<double, 3> lms_from_rgb(double r, double g, double b) noexcept {
  r = std::max(r, 0.0);
  g = std::max(g, 0.0);
  b = std::max(b, 0.0);
  return {((1688.0 * r) + (2146.0 * g) + (262.0 * b)) / k4096,  //
          ((683.0 * r) + (2951.0 * g) + (462.0 * b)) / k4096,   //
          ((99.0 * r) + (309.0 * g) + (3688.0 * b)) / k4096};
}

std::array<double, 3> ictcp_from_lms_prime(double l, double m, double s) noexcept {
  return {((2048.0 * l) + (2048.0 * m)) / k4096,                  //
          ((6610.0 * l) - (13613.0 * m) + (7003.0 * s)) / k4096,  //
          ((17933.0 * l) - (17390.0 * m) - (543.0 * s)) / k4096};
}

}  // namespace

std::array<double, 3> ictcp_from_linear(double r, double g, double b) noexcept {
  const std::array<double, 3> lms = lms_from_rgb(r, g, b);
  return ictcp_from_lms_prime(pq_inverse_eotf(lms[0]), pq_inverse_eotf(lms[1]), pq_inverse_eotf(lms[2]));
}

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): three flat float planes of n samples.
void ictcp_planes(std::array<float*, 3> rgb, size_t n) noexcept {
  for (size_t i = 0; i < n; ++i) {
    const std::array<double, 3> lms =
        lms_from_rgb(static_cast<double>(rgb[0][i]), static_cast<double>(rgb[1][i]), static_cast<double>(rgb[2][i]));
    for (size_t p = 0; p < 3; ++p) {
      rgb.at(p)[i] = static_cast<float>(lms.at(p));
    }
  }
  for (float* plane : rgb) {
    pq_inverse_eotf_plane(plane, plane, n);
  }
  for (size_t i = 0; i < n; ++i) {
    const std::array<double, 3> v = ictcp_from_lms_prime(static_cast<double>(rgb[0][i]), static_cast<double>(rgb[1][i]),
                                                         static_cast<double>(rgb[2][i]));
    for (size_t p = 0; p < 3; ++p) {
      rgb.at(p)[i] = static_cast<float>(v.at(p));
    }
  }
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

double delta_e_itp(const std::array<double, 3>& a, const std::array<double, 3>& b) noexcept {
  const double di = a[0] - b[0];
  const double dt = 0.5 * (a[1] - b[1]);  // T = 0.5·Ct
  const double dp = a[2] - b[2];
  return 720.0 * std::sqrt((di * di) + (dt * dt) + (dp * dp));
}

}  // namespace ovt::metrics
