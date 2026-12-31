// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Akima interpolator of the BD-rate maths (chapter 9 §9.8.4; WI-3.313), after Akima, "A new method of
// interpolation and smooth curve fitting based on local procedures", J. ACM 17(4), 1970.
//
// With the slopes m_i of the segments, two extra slopes are appended on each side by linear extension
// (m_{−1} = 2m_0 − m_1, m_{−2} = 2m_{−1} − m_0, and likewise on the right). The derivative at knot i is the weighted
// mean of the neighbouring slopes m_{i−1} and m_i with weights |m_{i+1} − m_i| (for m_{i−1}) and |m_{i−1} − m_{i−2}|
// (for m_i); where both weights are (nearly) zero the plain mean is used. This reproduces the `akima` method of the
// FAU-LMS `bjontegaard` package (SciPy's Akima1DInterpolator), including its 1e-9 relative cut-off for "both weights
// are zero".

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <vector>

#include "metrics/bd/curve.h"

namespace ovt::metrics::bd {

PiecewiseCubic make_akima(std::span<const double> x, std::span<const double> y) {
  const size_t n = x.size();
  if (n == 2) {
    const double slope = (y[1] - y[0]) / (x[1] - x[0]);
    const std::array<double, 2> d{slope, slope};
    return hermite_curve(x, y, d);
  }
  // m[2 .. n] are the n − 1 segment slopes; m[0], m[1], m[n + 1], m[n + 2] the extension.
  std::vector<double> m(n + 3, 0.0);
  for (size_t k = 0; k + 1 < n; ++k) {
    m[k + 2] = (y[k + 1] - y[k]) / (x[k + 1] - x[k]);
  }
  m[1] = 2.0 * m[2] - m[3];
  m[0] = 2.0 * m[1] - m[2];
  m[n + 1] = 2.0 * m[n] - m[n - 1];
  m[n + 2] = 2.0 * m[n + 1] - m[n];

  std::vector<double> dm(n + 2);
  for (size_t j = 0; j < dm.size(); ++j) {
    dm[j] = std::fabs(m[j + 1] - m[j]);
  }
  std::vector<double> f12(n);
  double f12_max = 0.0;
  for (size_t i = 0; i < n; ++i) {
    f12[i] = dm[i + 2] + dm[i];
    f12_max = std::max(f12_max, f12[i]);
  }
  std::vector<double> d(n);
  for (size_t i = 0; i < n; ++i) {
    d[i] = 0.5 * (m[i + 3] + m[i]);
    if (f12[i] > 1e-9 * f12_max) {
      d[i] = m[i + 1] + (dm[i] / f12[i]) * (m[i + 2] - m[i + 1]);
    }
  }
  return hermite_curve(x, y, d);
}

}  // namespace ovt::metrics::bd
