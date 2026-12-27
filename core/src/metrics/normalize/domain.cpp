// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The working-domain step on one picture (chapter 9 §9.2.4 step 7, §9.2.5 (a)-(f); WI-3.303): 4:4:4 code values →
// R'G'B' → absolute linear light through the EOTF of the stream's transfer and the display model → LinearLight, PU21
// or ICtCp float planes.

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "metrics/normalize/domain.h"

namespace ovt::metrics {

namespace {

void apply_matrix(const Mat3& m, std::array<float*, 3> rgb, size_t n) noexcept {
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): three flat float planes of n samples.
  for (size_t i = 0; i < n; ++i) {
    const auto r = static_cast<double>(rgb[0][i]);
    const auto g = static_cast<double>(rgb[1][i]);
    const auto b = static_cast<double>(rgb[2][i]);
    for (size_t p = 0; p < 3; ++p) {
      rgb[p][i] = static_cast<float>((m[3 * p] * r) + (m[(3 * p) + 1] * g) + (m[(3 * p) + 2] * b));
    }
  }
  // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

// (c): R'G'B' → absolute R, G, B in cd/m² in place.
void apply_eotf(Eotf eotf, const DisplayModel& m, std::array<float*, 3> rgb, size_t n) noexcept {
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): three flat float planes of n samples.
  if (eotf == Eotf::Pq) {
    for (float* plane : rgb) {
      pq_eotf_plane(plane, plane, n);
    }
  } else if (eotf == Eotf::Hlg) {
    for (size_t i = 0; i < n; ++i) {
      double r = hlg_inverse_oetf(static_cast<double>(rgb[0][i]));
      double g = hlg_inverse_oetf(static_cast<double>(rgb[1][i]));
      double b = hlg_inverse_oetf(static_cast<double>(rgb[2][i]));
      hlg_ootf(r, g, b, m.peak_nits, m.black_nits, m.hlg_gamma);
      rgb[0][i] = static_cast<float>(r);
      rgb[1][i] = static_cast<float>(g);
      rgb[2][i] = static_cast<float>(b);
    }
  } else {
    for (float* plane : rgb) {
      for (size_t i = 0; i < n; ++i) {
        plane[i] = static_cast<float>(eotf == Eotf::Srgb
                                          ? srgb_eotf(static_cast<double>(plane[i]), m.peak_nits)
                                          : bt1886_eotf(static_cast<double>(plane[i]), m.peak_nits, m.black_nits));
      }
    }
  }
  if (m.clip_to_peak) {
    const auto peak = static_cast<float>(m.peak_nits);
    for (float* plane : rgb) {
      std::transform(plane, plane + n, plane, [peak](float v) { return std::min(v, peak); });
    }
  }
  // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

}  // namespace

Result<void> convert_to_domain(const CodePlanes& in, const ovt_ColorDescription& color, uint8_t domain,
                               const DisplayModel& model, std::array<std::vector<float>, 3>& out) {
  using R = Result<void>;
  if (domain == OVT_METRIC_DOMAIN_CODE_VALUE || domain > OVT_METRIC_DOMAIN_MODEL_RGB) {
    return R::error(OVT_E_INVALID_ARG, "convert_to_domain: not an RGB-like domain");
  }
  if (!in.float_rgb && in.planes == 3 && !own_ycbcr_matrix(in.matrix)) {
    return R::error(OVT_E_UNSUPPORTED, "working domain: matrix " + std::to_string(in.matrix) + " needs zimg first");
  }
  const std::optional<Eotf> eotf = eotf_for_transfer(color.transfer);
  if (!eotf.has_value()) {
    return R::error(OVT_E_UNSUPPORTED,
                    "working domain: transfer " + std::to_string(color.transfer) + " needs zimg first");
  }
  const bool to_2020 = domain == OVT_METRIC_DOMAIN_ICTCP && color.primaries == 1;
  if (domain != OVT_METRIC_DOMAIN_LINEAR_LIGHT && color.primaries != 1 && color.primaries != 9) {
    return R::error(OVT_E_UNSUPPORTED,
                    "working domain: primaries " + std::to_string(color.primaries) + " need zimg first");
  }
  const size_t n = static_cast<size_t>(in.width) * in.height;
  std::array<float*, 3> rgb{};
  for (size_t p = 0; p < 3; ++p) {
    out.at(p).resize(n);
    rgb.at(p) = out.at(p).data();
  }
  if (domain == OVT_METRIC_DOMAIN_MODEL_RGB) {  // (g): its own transfer handling, from R'G'B'
    code_to_rgb_prime(in, rgb);
    model_rgb_planes(rgb, n, *eotf, color.primaries, model);
    return R::ok();
  }
  // R'G'B' and the EOTF are per-sample, so they run in bands of rows: the R'G'B' planes of a band stay in the cache
  // between the two steps (#1737). The result is the same as two passes over the whole picture.
  constexpr uint32_t kBandRows = 16;
  for (uint32_t row = 0; row < in.height; row += kBandRows) {
    const uint32_t rows = std::min(kBandRows, in.height - row);
    CodePlanes band = in;
    band.height = rows;
    const size_t offset = static_cast<size_t>(row) * in.width;
    for (size_t p = 0; p < 3; ++p) {
      if (in.data.at(p) != nullptr) {
        band.data.at(p) = in.data.at(p) + (static_cast<ptrdiff_t>(row) * in.stride.at(p));
      }
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): a band of rows of three flat float planes.
    code_to_rgb_prime(band, {rgb[0] + offset, rgb[1] + offset, rgb[2] + offset});
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): the same band.
    apply_eotf(*eotf, model, {rgb[0] + offset, rgb[1] + offset, rgb[2] + offset}, static_cast<size_t>(rows) * in.width);
  }
  if (to_2020) {  // (d): gamut conversion in linear light
    apply_matrix(bt709_to_bt2020(), rgb, n);
  }
  if (domain == OVT_METRIC_DOMAIN_LINEAR_LIGHT) {
    return R::ok();  // negative values after a gamut conversion are kept (none here: the reference primaries stay)
  }
  if (domain == OVT_METRIC_DOMAIN_PU21) {
    for (float* plane : rgb) {
      pu21_plane(plane, plane, n);  // clamps to [0.005, 10000] cd/m², so negatives are clamped too
    }
    return R::ok();
  }
  ictcp_planes(rgb, n);  // clamps R, G, B to >= 0
  return R::ok();
}

}  // namespace ovt::metrics
