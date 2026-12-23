// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// PU21 perceptually uniform encoding, banding_glare variant (chapter 9 §9.2.5 (e); WI-3.303 step 3).
// Source: R. Mantiuk and M. Azimi, "PU21: A novel perceptually uniform encoding for adapting existing quality metrics
// for HDR", Picture Coding Symposium 2021.

#include <algorithm>
#include <cmath>
#include <cstddef>

#include "metrics/normalize/domain.h"

namespace ovt::metrics {

namespace {

// The seven banding_glare coefficients and the curve are the published ones (Mantiuk & Azimi, PCS 2021), taken as
// data, not code. Re-verified (#1313) against the reference implementation gfxdisp/pu21 at commit
// 78340c0c4c20908c6bdcf0931dfde763c53a24ad, matlab/pu21_encoder.m (encode(): the outer max(·, 0) and the
// [0.005, 10000] clamp) and matlab/pu21_metric.m (PSNR peak 256). That reference is BSD-3-Clause,
// Copyright (c) 2021, Graphics and Displays group - University of Cambridge; no file of it is part of OVT.
constexpr double kP1 = 0.353487901;
constexpr double kP2 = 0.3734658629;
constexpr double kP3 = 8.277049286e-05;
constexpr double kP4 = 0.9062562627;
constexpr double kP5 = 0.09150303166;
constexpr double kP6 = 0.9099517204;
constexpr double kP7 = 596.3148142;
constexpr double kMinNits = 0.005;
constexpr double kMaxNits = 10000.0;

}  // namespace

double pu21_encode(double nits) noexcept {
  const double yc = std::clamp(nits, kMinNits, kMaxNits);
  const double yp = std::pow(yc, kP4);
  const double v = kP7 * (std::pow((kP1 + (kP2 * yp)) / (1.0 + (kP3 * yp)), kP5) - kP6);
  // SPEC-ASSUMPTION(#1313): the reference encoder clamps V at 0; §9.2.5 (e) omits the max.
  return std::max(v, 0.0);
}

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): flat float planes of n samples.
void pu21_plane_scalar(const float* in, float* out, size_t n) noexcept {
  for (size_t i = 0; i < n; ++i) {
    out[i] = static_cast<float>(pu21_encode(static_cast<double>(in[i])));
  }
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

}  // namespace ovt::metrics
