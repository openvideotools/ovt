// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-3.303c acceptance test 2: OVT's BT.2390 EETF (core/src/metrics/normalize/eetf.cpp, ITU-R BT.2390 §5.4.1) against
// libplacebo's CPU tone-mapping function pl_tone_map_sample(&pl_tone_map_bt2390). libplacebo is the oracle only:
// ovt_core does not link it (ADR-003), this test binary links both.
//
// libplacebo writes the knee as KS = (1 + knee_offset)·maxLum − knee_offset, so BT.2390's KS = 1.5·maxLum − 0.5 is
// knee_offset 0.5 (its default is 1.0). Its black-point adaptation differs from BT.2390's E2 + b·(1 − E2)^4, but
// both are the identity when the target black is 0, which is the case compared here (minLum = 0, source black 0).

#include <libplacebo/tone_mapping.h>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <initializer_list>

#include "metrics/normalize/domain.h"

TEST_CASE("render_eetf_oracle: BT.2390 EETF vs pl_tone_map_bt2390 for peaks 1000 and 4000 (WI-3.303c AT2)",
          "[render][metrics][fast]") {
  using namespace ovt::metrics;
  for (const double peak : {1000.0, 4000.0}) {
    INFO("source peak " << peak << " cd/m^2");
    const Bt2390 p = bt2390_params(0.0, peak, 0.0, 100.0);
    pl_tone_map_params params{};
    params.function = &pl_tone_map_bt2390;
    params.constants = {PL_TONE_MAP_CONSTANTS};
    params.constants.knee_offset = 0.5F;
    params.input_scaling = PL_HDR_PQ;
    params.output_scaling = PL_HDR_PQ;
    params.lut_size = 1;
    params.input_min = 0.0F;
    params.input_max = static_cast<float>(pq_inverse_eotf(peak));
    params.output_min = 0.0F;
    params.output_max = static_cast<float>(pq_inverse_eotf(100.0));
    double worst = 0.0;
    for (int i = 0; i < 1000; ++i) {  // 1000 PQ values across the source range
      const double e = static_cast<double>(params.input_max) * i / 999.0;
      const double ours = bt2390_eetf(e, p);
      const auto theirs = static_cast<double>(pl_tone_map_sample(static_cast<float>(e), &params));
      worst = std::max(worst, std::abs(ours - theirs));
    }
    INFO("max |delta| " << worst << " PQ");
    CHECK(worst <= 1e-4);
  }
}
