// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// C++ twin of `tools/imgdiff.py --mode hdr-parity` (§14.4.15, WI-1.575): BT.2124 ΔE ITP mean, p99 (NumPy linear), max.

#ifndef OVT_RENDER_TESTS_DELTA_E_ITP_H
#define OVT_RENDER_TESTS_DELTA_E_ITP_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ovt::render::test {

// How 8-bit samples are decoded (16-bit samples are always ST 2084, BT.2020).
enum class SdrTransfer : uint8_t { Srgb, Bt1886 };

struct ItpStats {
  double mean = 0;
  double p99 = 0;
  double max = 0;
};

namespace itp_detail {

inline constexpr double kSdrWhiteNits = 203.0;
inline constexpr double kM1 = 2610.0 / 16384.0;
inline constexpr double kM2 = 2523.0 / 4096.0 * 128.0;
inline constexpr double kC1 = 3424.0 / 4096.0;
inline constexpr double kC2 = 2413.0 / 4096.0 * 32.0;
inline constexpr double kC3 = 2392.0 / 4096.0 * 32.0;

inline double pq_eotf(double v) {
  const double p = std::pow(std::clamp(v, 0.0, 1.0), 1.0 / kM2);
  return 10000.0 * std::pow(std::max(p - kC1, 0.0) / (kC2 - (kC3 * p)), 1.0 / kM1);
}

inline double pq_oetf(double nits) {
  const double y = std::pow(std::clamp(nits, 0.0, 10000.0) / 10000.0, kM1);
  return std::pow((kC1 + (kC2 * y)) / (1.0 + (kC3 * y)), kM2);
}

inline double srgb_eotf(double v) {
  return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

using Rgb = std::array<double, 3>;

// One pixel's samples (`channels` >= 3, extra channels ignored; 1 = grey) -> linear BT.2020 RGB in nits.
inline Rgb to_linear_nits(std::span<const uint16_t> px, int depth, SdrTransfer sdr) {
  const double top = depth == 16 ? 65535.0 : 255.0;
  Rgb v{};
  for (size_t c = 0; c < 3; ++c) {
    v[c] = static_cast<double>(px[px.size() == 1 ? 0 : c]) / top;
  }
  if (depth == 16) {
    return {pq_eotf(v[0]), pq_eotf(v[1]), pq_eotf(v[2])};
  }
  Rgb n{};
  for (size_t c = 0; c < 3; ++c) {
    n[c] = kSdrWhiteNits * (sdr == SdrTransfer::Srgb ? srgb_eotf(v[c]) : std::pow(v[c], 2.4));
  }
  // BT.709 -> BT.2020 primaries (the imgdiff.py matrix, BT.2087).
  return {(0.627404 * n[0]) + (0.329283 * n[1]) + (0.043313 * n[2]),
          (0.069097 * n[0]) + (0.919540 * n[1]) + (0.011362 * n[2]),
          (0.016391 * n[0]) + (0.088013 * n[1]) + (0.895595 * n[2])};
}

inline Rgb itp(const Rgb& nits) {
  const double l = ((1688.0 * nits[0]) + (2146.0 * nits[1]) + (262.0 * nits[2])) / 4096.0;
  const double m = ((683.0 * nits[0]) + (2951.0 * nits[1]) + (462.0 * nits[2])) / 4096.0;
  const double s = ((99.0 * nits[0]) + (309.0 * nits[1]) + (3688.0 * nits[2])) / 4096.0;
  const double lp = pq_oetf(std::max(l, 0.0));
  const double mp = pq_oetf(std::max(m, 0.0));
  const double sp = pq_oetf(std::max(s, 0.0));
  return {(0.5 * lp) + (0.5 * mp), ((6610.0 * lp) - (13613.0 * mp) + (7003.0 * sp)) / 4096.0,
          ((17933.0 * lp) - (17390.0 * mp) - (543.0 * sp)) / 4096.0};
}

}  // namespace itp_detail

// ΔE ITP (BT.2124) between two images of the same size, each given as interleaved samples with `channels_*`
// samples per pixel at `depth_*` bits (8 or 16).
inline ItpStats delta_e_itp(std::span<const uint16_t> a, size_t channels_a, int depth_a, SdrTransfer sdr_a,
                            std::span<const uint16_t> b, size_t channels_b, int depth_b, SdrTransfer sdr_b) {
  const size_t n = a.size() / channels_a;
  std::vector<double> de(n);
  double sum = 0;
  for (size_t i = 0; i < n; ++i) {
    const auto ia = itp_detail::itp(itp_detail::to_linear_nits(a.subspan(i * channels_a, channels_a), depth_a, sdr_a));
    const auto ib = itp_detail::itp(itp_detail::to_linear_nits(b.subspan(i * channels_b, channels_b), depth_b, sdr_b));
    const double di = ia[0] - ib[0];
    const double dt = 0.5 * (ia[1] - ib[1]);
    const double dp = ia[2] - ib[2];
    de[i] = 720.0 * std::sqrt((di * di) + (dt * dt) + (dp * dp));
    sum += de[i];
  }
  ItpStats s;
  if (n == 0) {
    return s;
  }
  s.mean = sum / static_cast<double>(n);
  std::ranges::sort(de);
  s.max = de.back();
  // numpy.percentile(..., 99.0), method "linear": rank (n - 1) * 0.99, interpolated between its neighbours.
  const double rank = 0.99 * static_cast<double>(n - 1);
  const auto lo = static_cast<size_t>(std::floor(rank));
  const size_t hi = std::min(lo + 1, n - 1);
  s.p99 = de[lo] + ((rank - static_cast<double>(lo)) * (de[hi] - de[lo]));
  return s;
}

}  // namespace ovt::render::test

#endif  // OVT_RENDER_TESTS_DELTA_E_ITP_H
