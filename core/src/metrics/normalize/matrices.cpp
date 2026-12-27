// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Code value → normalised signal (chapter 9 §9.2.5 (a), ITU-T H.273 §8.3 range equations), Y'CbCr → R'G'B'
// (§9.2.5 (b), H.273 Eq. 38-40, Kr/Kb of H.273 Table 4) and the D65 primaries matrices of §9.2.5 (d) (BT.709-6 and
// BT.2020-2 primaries; WI-3.303 step 2).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "metrics/normalize/domain.h"

namespace ovt::metrics {

const Mat3& bt709_to_bt2020() noexcept {
  static constexpr Mat3 m{0.6274040, 0.3292820, 0.0433136,  //
                          0.0690970, 0.9195400, 0.0113612,  //
                          0.0163916, 0.0880132, 0.8955950};
  return m;
}

// Full double precision (SMPTE RP 177 from the xy chromaticities, as tests/oracles/domain_ref.py derives it): the
// model_rgb gamut path cancels saturated BT.2020 colours to near 0 before E' = L^(1/2.4), where 7-digit coefficients
// move 255·E' by up to 2e-3 (WI-3.303c acceptance test 3).
const Mat3& bt2020_to_bt709() noexcept {
  static constexpr Mat3 m{1.6604910021084338,   -0.5876411387885495, -0.07284986331988479,  //
                          -0.12455047452159049, 1.13289989712596,    -0.00834942260436949,  //
                          -0.01815076335490523, -0.1005788980080074, 1.1187296613629125};
  return m;
}

const Mat3& bt709_to_xyz() noexcept {
  static constexpr Mat3 m{0.4123908, 0.3575843, 0.1804808,  //
                          0.2126390, 0.7151687, 0.0721923,  //
                          0.0193308, 0.1191948, 0.9505322};
  return m;
}

const Mat3& bt2020_to_xyz() noexcept {
  static constexpr Mat3 m{0.6369580, 0.1446169, 0.1688810,  //
                          0.2627002, 0.6779981, 0.0593017,  //
                          0.0000000, 0.0280727, 1.0609851};
  return m;
}

bool own_ycbcr_matrix(uint8_t matrix) noexcept {
  return matrix == 0 || matrix == 1 || matrix == 9;
}

namespace {

// The sample at column x of a row of 1- or 2-byte (little-endian) samples.
uint32_t sample_at(const uint8_t* row, uint32_t x, uint8_t bytes) noexcept {
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): x < row width.
  if (bytes == 1) {
    return row[x];
  }
  uint16_t v = 0;
  std::memcpy(&v, row + (2 * static_cast<size_t>(x)), sizeof v);
  return v;
  // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

// (a): offset and scale of a luma-type (Y', or G'B'R' for matrix 0) and a chroma-type component.
struct RangeMap {
  double y_off, y_scale, c_off, c_scale;
};

RangeMap range_map(uint8_t bit_depth, bool full_range) noexcept {
  const auto s = static_cast<double>(uint32_t{1} << (bit_depth - 8U));
  if (full_range) {
    const auto peak = static_cast<double>((uint32_t{1} << bit_depth) - 1U);
    return {0.0, peak, static_cast<double>(uint32_t{1} << (bit_depth - 1U)), peak};
  }
  return {16.0 * s, 219.0 * s, 128.0 * s, 224.0 * s};
}

// zimg's float R'G'B' output (no code values, so no range map), stored like any matrix-0 picture as G, B, R (H.273).
// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-bounds-constant-array-index):
// plane pointers of the C ABI layout, p < 3.
void float_rgb_prime(const CodePlanes& in, std::array<float*, 3> rgb) noexcept {
  for (uint32_t y = 0; y < in.height; ++y) {
    const size_t base = static_cast<size_t>(y) * in.width;
    for (size_t p = 0; p < 3; ++p) {
      const size_t src = (p + 2) % 3;  // R is plane 2, G plane 0, B plane 1
      const uint8_t* row = in.data[src] + (static_cast<ptrdiff_t>(y) * in.stride[src]);
      for (uint32_t x = 0; x < in.width; ++x) {
        float v = 0.0F;
        std::memcpy(&v, row + (4 * static_cast<size_t>(x)), sizeof v);
        rgb[p][base + x] = std::clamp(v, 0.0F, 1.0F);
      }
    }
  }
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-bounds-constant-array-index)

}  // namespace

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-bounds-constant-array-index):
// plane pointers of the C ABI layout, p < 3.
void code_to_rgb_prime(const CodePlanes& in, std::array<float*, 3> rgb) noexcept {
  if (in.float_rgb) {
    float_rgb_prime(in, rgb);
    return;
  }
  const RangeMap rm = range_map(in.bit_depth, in.full_range);
  double kr = 0.2126;  // BT.709 (matrix 1)
  double kb = 0.0722;
  if (in.matrix == 9) {  // BT.2020 non-constant luminance
    kr = 0.2627;
    kb = 0.0593;
  }
  const double kg = 1.0 - kr - kb;
  const double cr_r = 2.0 * (1.0 - kr);
  const double cb_g = 2.0 * kb * (1.0 - kb) / kg;
  const double cr_g = 2.0 * kr * (1.0 - kr) / kg;
  const double cb_b = 2.0 * (1.0 - kb);
  const auto luma = [&](uint32_t c) { return std::clamp((c - rm.y_off) / rm.y_scale, 0.0, 1.0); };
  const auto chroma = [&](uint32_t c) { return std::clamp((c - rm.c_off) / rm.c_scale, -0.5, 0.5); };
  const auto unit = [](double v) { return static_cast<float>(std::clamp(v, 0.0, 1.0)); };
  // Three-plane Y'CbCr of 8 or 16 bit samples: the Highway row kernel (matrices_hwy.cpp) does the same arithmetic on
  // double lanes. Everything else (G'B'R', luma only, other sample widths) takes the scalar loop below (#1737).
  if (in.planes == 3 && in.matrix != 0 && (in.sample_bytes == 1 || in.sample_bytes == 2)) {
    const YccParams k{rm.y_off, rm.y_scale, rm.c_off, rm.c_scale, cr_r, cb_g, cr_g, cb_b};
    for (uint32_t y = 0; y < in.height; ++y) {
      const size_t base = static_cast<size_t>(y) * in.width;
      ycc_row_hwy(in.data[0] + (static_cast<ptrdiff_t>(y) * in.stride[0]),
                  in.data[1] + (static_cast<ptrdiff_t>(y) * in.stride[1]),
                  in.data[2] + (static_cast<ptrdiff_t>(y) * in.stride[2]), static_cast<uint8_t>(in.sample_bytes),
                  rgb[0] + base, rgb[1] + base, rgb[2] + base, in.width, k);
    }
    return;
  }
  for (uint32_t y = 0; y < in.height; ++y) {
    const uint8_t* row0 = in.data[0] + (static_cast<ptrdiff_t>(y) * in.stride[0]);
    const uint8_t* row1 = in.planes == 3 ? in.data[1] + (static_cast<ptrdiff_t>(y) * in.stride[1]) : nullptr;
    const uint8_t* row2 = in.planes == 3 ? in.data[2] + (static_cast<ptrdiff_t>(y) * in.stride[2]) : nullptr;
    const size_t base = static_cast<size_t>(y) * in.width;
    for (uint32_t x = 0; x < in.width; ++x) {
      const double y0 = luma(sample_at(row0, x, in.sample_bytes));
      double r = y0;
      double g = y0;
      double b = y0;
      if (in.planes == 3 && in.matrix == 0) {  // G'B'R': Y = G, Cb = B, Cr = R, all luma-type (H.273 §8.3)
        b = luma(sample_at(row1, x, in.sample_bytes));
        r = luma(sample_at(row2, x, in.sample_bytes));
      } else if (in.planes == 3) {
        const double cb = chroma(sample_at(row1, x, in.sample_bytes));
        const double cr = chroma(sample_at(row2, x, in.sample_bytes));
        r = y0 + (cr_r * cr);
        g = y0 - (cb_g * cb) - (cr_g * cr);
        b = y0 + (cb_b * cb);
      }
      rgb[0][base + x] = unit(r);
      rgb[1][base + x] = unit(g);
      rgb[2][base + x] = unit(b);
    }
  }
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-bounds-constant-array-index)

}  // namespace ovt::metrics
