// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The piecewise cubic evaluation and the PCHIP interpolator of the BD-rate maths (chapter 9 §9.8.4; WI-3.313).
//
// Derivative rule (Fritsch-Butland weighted harmonic mean, with the one-sided three-point end estimate of Moler,
// "Numerical Computing with MATLAB" §3.6): with slopes m_k = (y[k+1] − y[k]) / h_k, an inner knot gets d_k = 0 when
// m_{k−1} and m_k differ in sign or either is zero, else 1/d_k = (w1/m_{k−1} + w2/m_k) / (w1 + w2) with
// w1 = 2h_k + h_{k−1} and w2 = h_k + 2h_{k−1}. An end knot gets d = ((2h0 + h1)·m0 − h0·m1) / (h0 + h1), set to 0
// when its sign differs from m0, and to 3·m0 when m0 and m1 differ in sign and |d| > 3|m0|. This is the rule of the
// JCT-VC/JVET BD-rate sheet and of the FAU-LMS `bjontegaard` package's `pchip` method.

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <utility>
#include <vector>

#include "metrics/bd/curve.h"

namespace ovt::metrics::bd {

PiecewiseCubic::PiecewiseCubic(std::vector<double> breaks, std::vector<double> origin,
                               std::vector<std::array<double, 4>> coef)
    : breaks_(std::move(breaks)), origin_(std::move(origin)), coef_(std::move(coef)) {}

size_t PiecewiseCubic::piece_of(double x) const noexcept {
  // The last break not above x, clamped to the pieces that exist.
  const auto it = std::upper_bound(breaks_.begin(), breaks_.end(), x);
  const size_t idx = it == breaks_.begin() ? 0 : static_cast<size_t>(it - breaks_.begin()) - 1;
  return std::min(idx, coef_.size() - 1);
}

double PiecewiseCubic::value(double x) const noexcept {
  const size_t i = piece_of(x);
  const double u = x - origin_[i];
  const auto& c = coef_[i];
  return ((c[3] * u + c[2]) * u + c[1]) * u + c[0];
}

double PiecewiseCubic::antiderivative(size_t piece, double x) const noexcept {
  const double u = x - origin_[piece];
  const auto& c = coef_[piece];
  return (((c[3] / 4.0 * u + c[2] / 3.0) * u + c[1] / 2.0) * u + c[0]) * u;
}

double PiecewiseCubic::integrate(double a, double b) const noexcept {
  const bool reversed = a > b;
  if (reversed) {
    std::swap(a, b);
  }
  const size_t first = piece_of(a);
  const size_t last = piece_of(b);
  double sum = 0.0;
  for (size_t i = first; i <= last; ++i) {
    // The end pieces extend past the outer breaks; the inner boundaries are the breaks themselves.
    const double lo = i == first ? a : breaks_[i];
    const double hi = i == last ? b : breaks_[i + 1];
    sum += antiderivative(i, hi) - antiderivative(i, lo);
  }
  return reversed ? -sum : sum;
}

std::array<double, 4> hermite_piece(double x0, double x1, double y0, double y1, double d0, double d1) noexcept {
  const double h = x1 - x0;
  const double slope = (y1 - y0) / h;
  return {y0, d0, (3.0 * slope - 2.0 * d0 - d1) / h, (d0 + d1 - 2.0 * slope) / (h * h)};
}

PiecewiseCubic hermite_curve(std::span<const double> x, std::span<const double> y, std::span<const double> d) {
  const size_t pieces = x.size() - 1;
  std::vector<double> breaks(x.begin(), x.end());
  std::vector<double> origin(x.begin(), x.begin() + static_cast<std::ptrdiff_t>(pieces));
  std::vector<std::array<double, 4>> coef;
  coef.reserve(pieces);
  for (size_t i = 0; i < pieces; ++i) {
    coef.push_back(hermite_piece(x[i], x[i + 1], y[i], y[i + 1], d[i], d[i + 1]));
  }
  return {std::move(breaks), std::move(origin), std::move(coef)};
}

namespace {

int sign_of(double v) noexcept {
  return static_cast<int>(v > 0.0) - static_cast<int>(v < 0.0);
}

// The one-sided three-point end derivative with the shape-preserving limits (see the file comment).
double pchip_edge(double h0, double h1, double m0, double m1) noexcept {
  double d = ((2.0 * h0 + h1) * m0 - h0 * m1) / (h0 + h1);
  if (sign_of(d) != sign_of(m0)) {
    d = 0.0;
  } else if (sign_of(m0) != sign_of(m1) && std::fabs(d) > 3.0 * std::fabs(m0)) {
    d = 3.0 * m0;
  }
  return d;
}

}  // namespace

PiecewiseCubic make_pchip(std::span<const double> x, std::span<const double> y) {
  const size_t n = x.size();
  std::vector<double> h(n - 1);
  std::vector<double> m(n - 1);
  for (size_t k = 0; k + 1 < n; ++k) {
    h[k] = x[k + 1] - x[k];
    m[k] = (y[k + 1] - y[k]) / h[k];
  }
  std::vector<double> d(n, 0.0);
  if (n == 2) {
    d[0] = m[0];
    d[1] = m[0];
  } else {
    for (size_t k = 1; k + 1 < n; ++k) {
      if (sign_of(m[k - 1]) != sign_of(m[k]) || m[k - 1] == 0.0 || m[k] == 0.0) {
        d[k] = 0.0;
        continue;
      }
      const double w1 = 2.0 * h[k] + h[k - 1];
      const double w2 = h[k] + 2.0 * h[k - 1];
      d[k] = (w1 + w2) / (w1 / m[k - 1] + w2 / m[k]);
    }
    d[0] = pchip_edge(h[0], h[1], m[0], m[1]);
    d[n - 1] = pchip_edge(h[n - 2], h[n - 3], m[n - 2], m[n - 3]);
  }
  return hermite_curve(x, y, d);
}

}  // namespace ovt::metrics::bd
