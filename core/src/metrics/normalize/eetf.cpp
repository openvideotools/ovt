// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The BT.2390 EETF of the model_rgb HDR path (chapter 9 §9.2.5 (g); WI-3.303c step 2).
// Source: Recommendation ITU-R BT.2390 (High dynamic range television for production and international programme
// exchange), §5.4.1 "EETF": a Hermite knee in PQ space with KS = 1.5·maxLum − 0.5 and the black-level lift
// E3 = E2 + b·(1 − E2)^4, b = minLum. Written from the published formula; libplacebo's pl_tone_map_bt2390 is only
// the test oracle (render/tests, ADR-003), with its knee_offset at 0.5, the value that gives the BT.2390 knee.

#include <algorithm>
#include <cmath>

#include "metrics/normalize/domain.h"

namespace ovt::metrics {

Bt2390 bt2390_params(double src_black, double src_peak, double dst_black, double dst_peak) noexcept {
  Bt2390 p;
  p.src_lo = pq_inverse_eotf(src_black);
  p.src_range = pq_inverse_eotf(src_peak) - p.src_lo;
  p.min_lum = (pq_inverse_eotf(dst_black) - p.src_lo) / p.src_range;
  p.max_lum = (pq_inverse_eotf(dst_peak) - p.src_lo) / p.src_range;
  p.ks = (1.5 * p.max_lum) - 0.5;
  return p;
}

double bt2390_eetf(double e, const Bt2390& p) noexcept {
  // E1: the source signal normalised to the mastering range; values outside it are clipped to it first, since the
  // spline is defined on [0, 1] only.
  const double e1 = std::clamp((e - p.src_lo) / p.src_range, 0.0, 1.0);
  double e2 = e1;
  if (e1 >= p.ks && p.ks < 1.0) {
    const double t = (e1 - p.ks) / (1.0 - p.ks);
    const double t2 = t * t;
    const double t3 = t2 * t;
    e2 = (((2.0 * t3) - (3.0 * t2) + 1.0) * p.ks) + ((t3 - (2.0 * t2) + t) * (1.0 - p.ks)) +
         (((-2.0 * t3) + (3.0 * t2)) * p.max_lum);
  }
  const double e3 = e2 + (p.min_lum * std::pow(1.0 - e2, 4.0));
  return (e3 * p.src_range) + p.src_lo;
}

}  // namespace ovt::metrics
