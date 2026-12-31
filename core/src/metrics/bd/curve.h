// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The piecewise cubic that the three BD-rate interpolators build (chapter 9 §9.8.4; WI-3.313). Internal header of
// the metrics module (not installed).
//
// A curve is a list of pieces. Piece i is the polynomial c[0] + c[1]·u + c[2]·u² + c[3]·u³ in u = x − origin[i] and
// covers [breaks[i], breaks[i+1]]. Outside [breaks.front(), breaks.back()] the end pieces continue (the
// extrapolation that the `anchor` range policy needs). The least-squares cubic is one piece, so all three
// interpolators share the evaluation and the analytic integral.

#ifndef OVT_SRC_METRICS_BD_CURVE_H
#define OVT_SRC_METRICS_BD_CURVE_H

#include <array>
#include <span>
#include <vector>

namespace ovt::metrics::bd {

class PiecewiseCubic {
 public:
  // `breaks` has one more entry than `coef` and `origin`; all three are non-empty and `breaks` is increasing.
  PiecewiseCubic(std::vector<double> breaks, std::vector<double> origin, std::vector<std::array<double, 4>> coef);

  // The value at `x`; outside the breaks the nearest end piece continues.
  [[nodiscard]] double value(double x) const noexcept;
  // The exact integral from `a` to `b` (a > b gives the negative of the integral from `b` to `a`).
  [[nodiscard]] double integrate(double a, double b) const noexcept;

  [[nodiscard]] double front() const noexcept { return breaks_.front(); }
  [[nodiscard]] double back() const noexcept { return breaks_.back(); }

 private:
  [[nodiscard]] size_t piece_of(double x) const noexcept;
  [[nodiscard]] double antiderivative(size_t piece, double x) const noexcept;

  std::vector<double> breaks_;
  std::vector<double> origin_;
  std::vector<std::array<double, 4>> coef_;
};

// One piece from Hermite data on [x0, x1]: values y0, y1 and derivatives d0, d1.
[[nodiscard]] std::array<double, 4> hermite_piece(double x0, double x1, double y0, double y1, double d0,
                                                  double d1) noexcept;

// Piecewise cubic Hermite through (x, y) with the given derivatives at the knots. `x` is strictly increasing,
// `x.size() == y.size() == d.size() >= 2`.
[[nodiscard]] PiecewiseCubic hermite_curve(std::span<const double> x, std::span<const double> y,
                                           std::span<const double> d);

// The three interpolators. `x` is strictly increasing and x.size() == y.size().
// cubic: least-squares cubic polynomial, at least 4 points, exact for 4 (VCEG-M33).
[[nodiscard]] PiecewiseCubic make_cubic(std::span<const double> x, std::span<const double> y);
// pchip: monotone piecewise cubic Hermite (Fritsch-Carlson / Moler end rule), at least 2 points; two points are the
// straight line.
[[nodiscard]] PiecewiseCubic make_pchip(std::span<const double> x, std::span<const double> y);
// akima: Akima (1970) spline, at least 2 points; two points are the straight line, three or four use the
// end-slope extension of the original paper like any other length.
[[nodiscard]] PiecewiseCubic make_akima(std::span<const double> x, std::span<const double> y);

}  // namespace ovt::metrics::bd

#endif  // OVT_SRC_METRICS_BD_CURVE_H
