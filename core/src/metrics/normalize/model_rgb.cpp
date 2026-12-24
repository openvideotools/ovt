// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The model_rgb working domain (chapter 9 §9.2.5 (g), #1340; WI-3.303c steps 1, 3 and 4): R'G'B' as the 8-bit
// codes a learned model's reference pipeline feeds it, stored as float 0..255.
// - SDR, primaries 1: R'G'B' unchanged (FFmpeg format=rgb24 with the stream's matrix).
// - SDR, primaries 9: L = E'^2.4, BT.2020 → BT.709 (d), clip to [0, 1], E' = L^(1/2.4).
// - HDR (PQ or HLG): per channel on PQ-coded absolute light (HLG through the display model's OOTF), the BT.2390
//   EETF from [black_nits, peak_nits] to [0, 100] cd/m² (eetf.cpp), PQ decode, BT.2020 → BT.709, clip to
//   [0, 100], E' = (L/100)^(1/2.4) (inverse BT.1886 with Lw = 100, Lb = 0).
// All paths end in round_half_up(255·E'). Arithmetic is in double per sample.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "metrics/normalize/domain.h"

namespace ovt::metrics {

namespace {

constexpr double kSdrNits = 100.0;  // target white of the HDR path (§9.2.5 g)
constexpr double kGamma = 2.4;      // BT.1886 with Lb = 0

std::array<double, 3> mul(const Mat3& m, const std::array<double, 3>& v) noexcept {
  return {(m[0] * v[0]) + (m[1] * v[1]) + (m[2] * v[2]), (m[3] * v[0]) + (m[4] * v[1]) + (m[5] * v[2]),
          (m[6] * v[0]) + (m[7] * v[1]) + (m[8] * v[2])};
}

// Display-linear BT.709 light relative to white, [0, 1] after the clip, back to R'G'B'.
std::array<double, 3> encode_709(std::array<double, 3> rel) noexcept {
  for (double& c : rel) {
    c = std::pow(std::clamp(c, 0.0, 1.0), 1.0 / kGamma);
  }
  return rel;
}

std::array<double, 3> sdr_sample(const std::array<double, 3>& e, bool from_2020) noexcept {
  if (!from_2020) {
    return e;  // no transfer change (§9.2.5 g)
  }
  std::array<double, 3> lin = e;
  for (double& c : lin) {
    c = std::pow(c, kGamma);
  }
  return encode_709(mul(bt2020_to_bt709(), lin));
}

std::array<double, 3> hdr_sample(const std::array<double, 3>& e, Eotf eotf, bool from_2020, const DisplayModel& m,
                                 const Bt2390& eetf) noexcept {
  std::array<double, 3> pq = e;  // a PQ signal is already PQ-coded absolute light
  if (eotf == Eotf::Hlg) {
    double r = hlg_inverse_oetf(e[0]);
    double g = hlg_inverse_oetf(e[1]);
    double b = hlg_inverse_oetf(e[2]);
    hlg_ootf(r, g, b, m.peak_nits, m.black_nits, m.hlg_gamma);
    pq = {pq_inverse_eotf(r), pq_inverse_eotf(g), pq_inverse_eotf(b)};
  }
  std::array<double, 3> nits = pq;
  for (double& c : nits) {
    c = pq_eotf(bt2390_eetf(c, eetf));
  }
  if (from_2020) {
    nits = mul(bt2020_to_bt709(), nits);
  }
  for (double& c : nits) {
    c /= kSdrNits;  // the clip to [0, 100] cd/m² is the clip to [0, 1] in encode_709
  }
  return encode_709(nits);
}

// 255·E', rounded half up (§9.2.5 g) unless the caller wants the pre-rounding value.
float code(double e, bool round) noexcept {
  const double v = 255.0 * e;
  return static_cast<float>(round ? std::floor(v + 0.5) : v);
}

}  // namespace

void model_rgb_planes(std::array<float*, 3> rgb, size_t n, Eotf eotf, uint8_t primaries, const DisplayModel& m,
                      bool round) noexcept {
  const bool hdr = eotf == Eotf::Pq || eotf == Eotf::Hlg;
  const bool from_2020 = primaries == 9;
  const Bt2390 eetf = bt2390_params(m.black_nits, m.peak_nits, 0.0, kSdrNits);
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): three flat float planes of n samples.
  for (size_t i = 0; i < n; ++i) {
    const std::array<double, 3> e{static_cast<double>(rgb[0][i]), static_cast<double>(rgb[1][i]),
                                  static_cast<double>(rgb[2][i])};
    const std::array<double, 3> out = hdr ? hdr_sample(e, eotf, from_2020, m, eetf) : sdr_sample(e, from_2020);
    rgb[0][i] = code(out[0], round);
    rgb[1][i] = code(out[1], round);
    rgb[2][i] = code(out[2], round);
  }
  // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

}  // namespace ovt::metrics
