// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The cubic interpolator of the BD-rate maths (chapter 9 §9.8.4; WI-3.313): the least-squares third-order polynomial
// of VCEG-M33 / JCTVC-L1100, which interpolates all four points exactly when there are four.
//
// The abscissae are centred and scaled to [−1, 1] before the normal equations are formed, so the fit is well
// conditioned for bit rates in the millions as well as quality values in the tens.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>
#include <utility>
#include <vector>

#include "metrics/bd/curve.h"

namespace ovt::metrics::bd {

namespace {

constexpr size_t kTerms = 4;

// Solves the 4×4 system `a`·c = `b` by Gaussian elimination with partial pivoting.
std::array<double, kTerms> solve4(std::array<std::array<double, kTerms>, kTerms> a,
                                  std::array<double, kTerms> b) noexcept {
  for (size_t col = 0; col < kTerms; ++col) {
    size_t pivot = col;
    for (size_t r = col + 1; r < kTerms; ++r) {
      if (std::fabs(a[r][col]) > std::fabs(a[pivot][col])) {
        pivot = r;
      }
    }
    std::swap(a[col], a[pivot]);
    std::swap(b[col], b[pivot]);
    for (size_t r = col + 1; r < kTerms; ++r) {
      const double f = a[r][col] / a[col][col];
      for (size_t k = col; k < kTerms; ++k) {
        a[r][k] -= f * a[col][k];
      }
      b[r] -= f * b[col];
    }
  }
  std::array<double, kTerms> c{};
  for (size_t i = kTerms; i-- > 0;) {
    double s = b[i];
    for (size_t k = i + 1; k < kTerms; ++k) {
      s -= a[i][k] * c[k];
    }
    c[i] = s / a[i][i];
  }
  return c;
}

}  // namespace

PiecewiseCubic make_cubic(std::span<const double> x, std::span<const double> y) {
  const double lo = x.front();
  const double hi = x.back();
  const double centre = 0.5 * (lo + hi);
  const double scale = 0.5 * (hi - lo);

  std::array<std::array<double, kTerms>, kTerms> ata{};
  std::array<double, kTerms> aty{};
  for (size_t i = 0; i < x.size(); ++i) {
    const double u = (x[i] - centre) / scale;
    std::array<double, 2 * kTerms - 1> pw{};
    pw[0] = 1.0;
    for (size_t k = 1; k < pw.size(); ++k) {
      pw[k] = pw[k - 1] * u;
    }
    for (size_t r = 0; r < kTerms; ++r) {
      for (size_t c = 0; c < kTerms; ++c) {
        ata[r][c] += pw[r + c];
      }
      aty[r] += pw[r] * y[i];
    }
  }
  std::array<double, kTerms> coef = solve4(ata, aty);
  // Back to the variable x − centre.
  double s = 1.0;
  for (size_t k = 0; k < kTerms; ++k) {
    coef[k] /= s;
    s *= scale;
  }
  return PiecewiseCubic({lo, hi}, {centre}, {coef});
}

}  // namespace ovt::metrics::bd
