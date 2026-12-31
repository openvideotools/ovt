// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Akima interpolator of the BD-rate maths (chapter 9 §9.8.4; WI-3.313), written from Akima, "A new method of
// interpolation and smooth curve fitting based on local procedures", J. ACM 17(4), 1970.
//
// Notation: knots 0 .. n−1, the slope of the segment between knots j and j+1 is s(j). Akima extends the slope
// sequence by two values on each side with the rule s(−1) = 2·s(0) − s(1), s(−2) = 2·s(−1) − s(0) and, at the
// right end (the last real segment is n−2), s(n−1) = 2·s(n−2) − s(n−3), s(n) = 2·s(n−1) − s(n−2). The derivative at
// knot i is the mean of the two slopes that meet there, s(i−1) and s(i), weighted by how much the *other* side differs:
//
//   a = |s(i+1) − s(i)|     (weight of s(i−1))
//   b = |s(i−1) − s(i−2)|   (weight of s(i))
//   d(i) = (a·s(i−1) + b·s(i)) / (a + b)
//
// When a + b vanishes (both neighbouring slope pairs are equal) the derivative is the plain mean of s(i−1) and
// s(i). "Vanishes" is taken as a + b ≤ 1e-9 times the largest a + b of the curve, so that rounding noise in
// collinear data does not pick a direction. The pieces are cubic Hermite with these derivatives. A curve of two
// points is the straight segment.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>
#include <vector>

#include "metrics/bd/curve.h"

namespace ovt::metrics::bd {

namespace {

// The slopes s(−2) .. s(n) of a curve with at least three knots, addressed by the segment number j ≥ −2.
class ExtendedSlopes {
 public:
  ExtendedSlopes(std::span<const double> x, std::span<const double> y) : s_(x.size() + 3, 0.0) {
    const size_t n = x.size();
    for (size_t j = 0; j + 1 < n; ++j) {
      s_[j + kLead] = (y[j + 1] - y[j]) / (x[j + 1] - x[j]);
    }
    s_[kLead - 1] = 2.0 * s_[kLead] - s_[kLead + 1];
    s_[kLead - 2] = 2.0 * s_[kLead - 1] - s_[kLead];
    const size_t last = n - 2 + kLead;  // the vector index of the last real segment, n − 2
    s_[last + 1] = 2.0 * s_[last] - s_[last - 1];
    s_[last + 2] = 2.0 * s_[last + 1] - s_[last];
  }

  // The slope of segment j, −2 ≤ j ≤ n (j is a signed segment number; the vector holds it at j + 2).
  [[nodiscard]] double at(std::ptrdiff_t j) const noexcept { return s_[static_cast<size_t>(j + 2)]; }

 private:
  static constexpr size_t kLead = 2;
  std::vector<double> s_;
};

}  // namespace

PiecewiseCubic make_akima(std::span<const double> x, std::span<const double> y) {
  const size_t n = x.size();
  if (n == 2) {
    const double slope = (y[1] - y[0]) / (x[1] - x[0]);
    const std::array<double, 2> d{slope, slope};
    return hermite_curve(x, y, d);
  }
  const ExtendedSlopes s(x, y);
  std::vector<double> weight_right(n);  // a: the weight of the slope on the left of the knot
  std::vector<double> weight_left(n);   // b: the weight of the slope on the right of the knot
  double largest = 0.0;
  for (size_t k = 0; k < n; ++k) {
    const auto i = static_cast<std::ptrdiff_t>(k);
    weight_right[k] = std::fabs(s.at(i + 1) - s.at(i));
    weight_left[k] = std::fabs(s.at(i - 1) - s.at(i - 2));
    largest = std::max(largest, weight_right[k] + weight_left[k]);
  }
  std::vector<double> d(n);
  for (size_t k = 0; k < n; ++k) {
    const auto i = static_cast<std::ptrdiff_t>(k);
    const double total = weight_right[k] + weight_left[k];
    d[k] = total > 1e-9 * largest ? (weight_right[k] * s.at(i - 1) + weight_left[k] * s.at(i)) / total
                                  : 0.5 * (s.at(i - 1) + s.at(i));
  }
  return hermite_curve(x, y, d);
}

}  // namespace ovt::metrics::bd
