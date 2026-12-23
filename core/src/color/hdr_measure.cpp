// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_hdr_measure (chapter 12 §12.3.12, WI-3.532): the CPU light-level measurement of one decoded picture, the
// software twin of the GPU `VideoSurface::measure()` of chapter 10 §10.7 (FR-HDR-006). Per sample of the conformance
// window: code values → normalised Y'CbCr (H.273 quantisation, chroma repeated over its luma block as
// tests/oracles/normalize/nits_reference.py does) → R'G'B' (the H.273 matrix of the picture's colour description,
// clipped to [0, 1]) → linear light in cd/m² (PQ EOTF; HLG inverse OETF + BT.2100 OOTF at Lw = the mastering peak or
// 1000; an SDR EOTF scaled so that reference white = 203 nits, §10.7.1) → maxrgb = max(R, G, B), the CTA-861.3 basis.
// MaxCLL of the picture is the largest maxrgb, FALL the mean, min the smallest; the percentile and the 64-bin
// histogram come from a 65 536-bin histogram over log10(nits) in [−4, 4] (0.0001 to 10 000 nits), so both are exact
// counts and order independent (§0.7.5 determinism). Every quantity is computed over all samples of the crop (no
// subsampling, like the GPU reductions of §10.7.3).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <vector>

#include "api/last_error.hpp"
#include "ovt/color.h"
#include "ovt/decode.h"
#include "ovt/status.h"

namespace {

constexpr const char* kModule = "color";

// ---- transfer functions --------------------------------------------------------------------------------------------

constexpr double kPqM1 = 2610.0 / 16384.0;
constexpr double kPqM2 = 2523.0 / 4096.0 * 128.0;
constexpr double kPqC1 = 3424.0 / 4096.0;
constexpr double kPqC2 = 2413.0 / 4096.0 * 32.0;
constexpr double kPqC3 = 2392.0 / 4096.0 * 32.0;
constexpr double kPqPeakNits = 10000.0;
constexpr double kSdrWhiteNits = 203.0;       // §10.7.1: SDR reference white
constexpr double kHlgDefaultLwNits = 1000.0;  // §10.7.1: HLG Lw when the mastering peak is absent
constexpr double kHlgA = 0.17883277;
constexpr double kHlgB = 1.0 - 4.0 * kHlgA;
constexpr double kHlgC = 0.55991073;  // BT.2100 Table 5: 0.5 − a·ln(4a)

// SMPTE ST 2084 EOTF: signal in [0, 1] → cd/m².
double pq_eotf_nits(double e) {
  const double p = std::pow(e, 1.0 / kPqM2);
  return kPqPeakNits * std::pow(std::max(p - kPqC1, 0.0) / (kPqC2 - kPqC3 * p), 1.0 / kPqM1);
}

// BT.2100 Table 5 HLG inverse OETF: signal in [0, 1] → normalised scene light in [0, 1].
double hlg_inverse_oetf(double e) {
  return e <= 0.5 ? e * e / 3.0 : (std::exp((e - kHlgC) / kHlgA) + kHlgB) / 12.0;
}

// IEC 61966-2-1 sRGB EOTF.
double srgb_eotf(double e) {
  return e <= 0.04045 ? e / 12.92 : std::pow((e + 0.055) / 1.055, 2.4);
}

// The per-component part of the EOTF (everything but the HLG OOTF) as a table over the normalised signal, so that
// the per-sample loop interpolates instead of calling pow() three times per sample. 65 536 steps keep the
// interpolation error far below the 1 % acceptance band of FR-HDR-006 (chapter 14 §14.4.15).
class Eotf {
 public:
  static constexpr std::size_t kSteps = 65536;

  template <class Fn>
  explicit Eotf(const Fn& fn) : table_(kSteps + 1) {
    for (std::size_t i = 0; i <= kSteps; ++i) {
      table_[i] = static_cast<float>(fn(static_cast<double>(i) / static_cast<double>(kSteps)));
    }
  }

  [[nodiscard]] float operator()(float e) const noexcept {
    const float pos = std::clamp(e, 0.0F, 1.0F) * static_cast<float>(kSteps);
    const auto i = static_cast<std::size_t>(pos);
    if (i >= kSteps) {
      return table_[kSteps];
    }
    const float t = pos - static_cast<float>(i);
    return table_[i] + (table_[i + 1] - table_[i]) * t;
  }

 private:
  std::vector<float> table_;
};

// ---- colour description → the conversion ----------------------------------------------------------------------------

struct Conversion {
  bool identity = false;  // matrix 0: the planes are G, B, R
  float kr = 0;
  float kb = 0;
  bool hlg = false;
  double hlg_lw = kHlgDefaultLwNits;
  double hlg_gamma = 1.2;
};

// H.273 Table 4: the matrix coefficients the measurement converts. Unspecified (2) follows the primaries (BT.2020 →
// BT.2020 NCL, BT.601 families → BT.601, else BT.709). Constant-luminance (10), chromaticity-derived (12, 13), ICtCp
// (14), Y'D'zD'x (11) and reserved codes are not converted: false.
bool luma_coefficients(const ovt_ColorDescription& c, Conversion& out) noexcept {
  uint8_t matrix = c.matrix;
  if (matrix == 2) {
    matrix = c.primaries == 9 ? 9 : (c.primaries == 5 || c.primaries == 6 ? 6 : 1);
  }
  switch (matrix) {
    case 0:
      out.identity = true;
      return true;
    case 1:
      out.kr = 0.2126F;
      out.kb = 0.0722F;
      return true;
    case 4:
      out.kr = 0.30F;
      out.kb = 0.11F;
      return true;
    case 5:
    case 6:
      out.kr = 0.299F;
      out.kb = 0.114F;
      return true;
    case 7:
      out.kr = 0.212F;
      out.kb = 0.087F;
      return true;
    case 9:
      out.kr = 0.2627F;
      out.kb = 0.0593F;
      return true;
    default:
      return false;
  }
}

// The per-component EOTF of the picture's transfer characteristics (H.273 Table 3), in cd/m² for PQ and SDR and in
// normalised scene light for HLG (the OOTF needs all three components and runs per sample).
Eotf make_eotf(const ovt_ColorDescription& c, Conversion& conv) {
  switch (c.transfer) {
    case 16:
      return Eotf(pq_eotf_nits);
    case 18:
      conv.hlg = true;
      conv.hlg_lw = c.mdcv_max_luminance > 0 ? c.mdcv_max_luminance / 10000.0 : kHlgDefaultLwNits;
      conv.hlg_gamma = 1.2 + 0.42 * std::log10(conv.hlg_lw / 1000.0);  // BT.2100 Table 5 note 5f
      return Eotf(hlg_inverse_oetf);
    case 13:
      return Eotf([](double e) { return kSdrWhiteNits * srgb_eotf(e); });
    case 4:
      return Eotf([](double e) { return kSdrWhiteNits * std::pow(e, 2.2); });
    case 5:
      return Eotf([](double e) { return kSdrWhiteNits * std::pow(e, 2.8); });
    case 8:
      return Eotf([](double e) { return kSdrWhiteNits * e; });
    default:
      // BT.709 / BT.601 / BT.2020 (1, 6, 14, 15) and every other SDR code: the BT.1886 EOTF with black at 0, the
      // display assumption of chapter 10 §10.3.3 for SDR sources.
      return Eotf([](double e) { return kSdrWhiteNits * std::pow(e, 2.4); });
  }
}

// ---- the sample loop ------------------------------------------------------------------------------------------------

// SPEC-ASSUMPTION(#1295): the 64 reported bins are equal in log scale over [0.0001, 10000) cd/m² (8 per decade);
// samples below the range count in bin 0 and samples at or above 10000 cd/m² in bin 63.
constexpr std::size_t kFineBins = 65536;  // over log10(nits) ∈ [−4, 4]
constexpr std::size_t kCoarseBins = 64;
constexpr std::size_t kFinePerCoarse = kFineBins / kCoarseBins;
constexpr double kLogMin = -4.0;  // 0.0001 nits
constexpr double kLogSpan = 8.0;  // to 10 000 nits

struct Accumulator {
  double sum = 0;
  float max = 0;
  float min = std::numeric_limits<float>::infinity();
  uint64_t above = 0;
  std::vector<uint32_t> fine = std::vector<uint32_t>(kFineBins, 0);

  void add(float nits, float threshold) noexcept {
    sum += static_cast<double>(nits);
    max = std::max(max, nits);
    min = std::min(min, nits);
    above += nits > threshold ? 1U : 0U;
    // log10 of a non-positive value is the lowest bin; the top is clamped at the last bin.
    std::size_t bin = 0;
    if (nits > 0.0F) {
      const double pos = (std::log10(static_cast<double>(nits)) - kLogMin) / kLogSpan * static_cast<double>(kFineBins);
      bin = pos <= 0.0 ? 0 : std::min(static_cast<std::size_t>(pos), kFineBins - 1);
    }
    ++fine[bin];
  }
};

// Upper edge of fine bin `bin`, in nits.
double fine_bin_upper_nits(std::size_t bin) noexcept {
  return std::pow(10.0, kLogMin + kLogSpan * static_cast<double>(bin + 1) / static_cast<double>(kFineBins));
}

template <class Sample>
Sample sample_at(const ovt_PlaneView& v, uint32_t x, uint32_t y) noexcept {
  Sample s;
  std::memcpy(&s,
              std::next(v.data, static_cast<std::ptrdiff_t>(static_cast<std::size_t>(y) * v.stride_bytes +
                                                            static_cast<std::size_t>(x) * sizeof(Sample))),
              sizeof(Sample));
  return s;
}

struct Geometry {
  uint32_t x0 = 0;
  uint32_t y0 = 0;
  uint32_t w = 0;
  uint32_t h = 0;
  unsigned shx = 0;  // chroma subsampling shifts
  unsigned shy = 0;
  bool mono = false;
};

template <class Sample>
void measure_samples(const ovt_Picture& pic, const Geometry& g, const Conversion& conv, const Eotf& eotf,
                     float threshold, Accumulator& acc) {
  const unsigned bd = pic.planes[0].bit_depth;
  const auto scale = static_cast<float>(1U << (bd - 8U));
  const auto top = static_cast<float>((1U << bd) - 1U);
  const bool full = pic.color.full_range != 0;
  const float y_off = full ? 0.0F : 16.0F * scale;
  const float y_div = full ? top : 219.0F * scale;
  const float c_off = full ? static_cast<float>(1U << (bd - 1U)) : 128.0F * scale;
  const float c_div = full ? top : 224.0F * scale;
  const float kr = conv.kr;
  const float kb = conv.kb;
  const float kg = 1.0F - kr - kb;
  const float cr_r = 2.0F * (1.0F - kr);
  const float cb_b = 2.0F * (1.0F - kb);
  const float cb_g = 2.0F * kb * (1.0F - kb) / kg;
  const float cr_g = 2.0F * kr * (1.0F - kr) / kg;
  const auto hlg_lw = static_cast<float>(conv.hlg_lw);
  const auto hlg_exp = static_cast<float>(conv.hlg_gamma - 1.0);

  for (uint32_t yy = 0; yy < g.h; ++yy) {
    const uint32_t y = g.y0 + yy;
    const uint32_t cy = y >> g.shy;
    for (uint32_t xx = 0; xx < g.w; ++xx) {
      const uint32_t x = g.x0 + xx;
      const auto p0 = static_cast<float>(sample_at<Sample>(pic.planes[0], x, y));
      float r = 0;
      float gg = 0;
      float b = 0;
      if (conv.identity) {
        // Matrix 0 (GBR): every plane is quantised like luma (H.273 Eq. 20-22), planes are G, B, R.
        gg = (p0 - y_off) / y_div;
        b = (static_cast<float>(sample_at<Sample>(pic.planes[1], x, y)) - y_off) / y_div;
        r = (static_cast<float>(sample_at<Sample>(pic.planes[2], x, y)) - y_off) / y_div;
      } else {
        const float luma = (p0 - y_off) / y_div;
        float cb = 0;
        float cr = 0;
        if (!g.mono) {
          const uint32_t cx = x >> g.shx;
          cb = (static_cast<float>(sample_at<Sample>(pic.planes[1], cx, cy)) - c_off) / c_div;
          cr = (static_cast<float>(sample_at<Sample>(pic.planes[2], cx, cy)) - c_off) / c_div;
        }
        r = luma + cr_r * cr;
        gg = luma - cb_g * cb - cr_g * cr;
        b = luma + cb_b * cb;
      }
      float lr = eotf(r);
      float lg = eotf(gg);
      float lb = eotf(b);
      if (conv.hlg) {
        // BT.2100 Table 5 OOTF: Y_s from the scene-light RGB with the BT.2020 coefficients, then
        // L = Lw · Y_s^(γ−1) · E per component.
        const float ys = 0.2627F * lr + 0.6780F * lg + 0.0593F * lb;
        const float gain = ys > 0.0F ? hlg_lw * std::pow(ys, hlg_exp) : 0.0F;
        lr *= gain;
        lg *= gain;
        lb *= gain;
      }
      acc.add(std::max(lr, std::max(lg, lb)), threshold);
    }
  }
}

// A readable luma plane: 8..16 bits in 1 or 2 bytes with a stride that covers the row. OVT_OK, OVT_E_INVALID_ARG or
// OVT_E_UNSUPPORTED (a bit depth or sample size the measurement does not read).
ovt_status check_luma(const ovt_PlaneView& y) noexcept {
  if (y.data == nullptr || y.width == 0 || y.height == 0) {
    return OVT_E_INVALID_ARG;
  }
  if (y.bit_depth < 8 || y.bit_depth > 16 || (y.sample_bytes != 1 && y.sample_bytes != 2) ||
      (y.sample_bytes == 1 && y.bit_depth != 8) || y.stride_bytes < y.width * y.sample_bytes) {
    return OVT_E_UNSUPPORTED;
  }
  return OVT_OK;
}

// A chroma plane large enough for the subsampling and quantised like luma (one quantisation per picture).
ovt_status check_chroma(const ovt_PlaneView& c, const ovt_PlaneView& y, const Geometry& g) noexcept {
  const uint32_t need_w = (y.width + (1U << g.shx) - 1U) >> g.shx;
  const uint32_t need_h = (y.height + (1U << g.shy) - 1U) >> g.shy;
  if (c.data == nullptr || c.width < need_w || c.height < need_h) {
    return OVT_E_INVALID_ARG;
  }
  if (c.sample_bytes != y.sample_bytes || c.bit_depth != y.bit_depth || c.stride_bytes < c.width * c.sample_bytes) {
    return OVT_E_UNSUPPORTED;
  }
  return OVT_OK;
}

// The conformance window (crop_w and crop_h > 0) or the whole plane.
ovt_status crop_of(const ovt_Picture& pic, Geometry& g) noexcept {
  const ovt_PlaneView& y = pic.planes[0];
  if (pic.crop_w <= 0 || pic.crop_h <= 0) {
    g.w = y.width;
    g.h = y.height;
    return OVT_OK;
  }
  if (pic.crop_x < 0 || pic.crop_y < 0 ||
      static_cast<uint64_t>(pic.crop_x) + static_cast<uint64_t>(pic.crop_w) > y.width ||
      static_cast<uint64_t>(pic.crop_y) + static_cast<uint64_t>(pic.crop_h) > y.height) {
    return OVT_E_INVALID_ARG;
  }
  g.x0 = static_cast<uint32_t>(pic.crop_x);
  g.y0 = static_cast<uint32_t>(pic.crop_y);
  g.w = static_cast<uint32_t>(pic.crop_w);
  g.h = static_cast<uint32_t>(pic.crop_h);
  return OVT_OK;
}

// Validates the picture against §12.3.9 and fills the crop geometry.
ovt_status geometry_of(const ovt_Picture& pic, Geometry& g) noexcept {
  if (pic.struct_size < sizeof(ovt_Picture) || pic.chroma_format > 3) {
    return OVT_E_INVALID_ARG;
  }
  const ovt_PlaneView& y = pic.planes[0];
  if (const ovt_status st = check_luma(y); st != OVT_OK) {
    return st;
  }
  g.mono = pic.chroma_format == 0;
  g.shx = pic.chroma_format == 1 || pic.chroma_format == 2 ? 1U : 0U;
  g.shy = pic.chroma_format == 1 ? 1U : 0U;
  if (!g.mono) {
    for (int p = 1; p < 3; ++p) {
      if (const ovt_status st = check_chroma(pic.planes[p], y, g); st != OVT_OK) {
        return st;
      }
    }
  }
  return crop_of(pic, g);
}

ovt_status measure(const ovt_Picture& pic, float threshold, ovt_HdrMeasurement& out) {
  Geometry g;
  if (const ovt_status st = geometry_of(pic, g); st != OVT_OK) {
    return st;
  }
  Conversion conv;
  if (!luma_coefficients(pic.color, conv)) {
    return OVT_E_UNSUPPORTED;
  }
  if (conv.identity && g.mono) {
    return OVT_E_INVALID_ARG;  // GBR needs three planes
  }
  const Eotf eotf = make_eotf(pic.color, conv);
  Accumulator acc;
  if (pic.planes[0].sample_bytes == 1) {
    measure_samples<uint8_t>(pic, g, conv, eotf, threshold, acc);
  } else {
    measure_samples<uint16_t>(pic, g, conv, eotf, threshold, acc);
  }
  const uint64_t n = static_cast<uint64_t>(g.w) * g.h;

  out.max_nits = acc.max;
  out.min_nits = acc.min;
  out.fall_nits = static_cast<float>(acc.sum / static_cast<double>(n));
  out.pct_above_threshold = static_cast<float>(100.0 * static_cast<double>(acc.above) / static_cast<double>(n));
  // SPEC-ASSUMPTION(#1295): p99 is the nearest-rank 99th percentile of per-pixel max(R,G,B) nits, read from the fine
  // log histogram as the upper edge of the smallest bin whose cumulative count reaches the rank, never above the
  // measured maximum (so a flat picture reports its own level).
  const auto rank = static_cast<uint64_t>(std::ceil(0.99 * static_cast<double>(n)));
  uint64_t cumulative = 0;
  std::size_t p99_bin = kFineBins - 1;
  for (std::size_t i = 0; i < kFineBins; ++i) {
    cumulative += acc.fine[i];
    if (cumulative >= rank) {
      p99_bin = i;
      break;
    }
  }
  out.p99_nits = std::min(acc.max, static_cast<float>(fine_bin_upper_nits(p99_bin)));
  for (std::size_t c = 0; c < kCoarseBins; ++c) {
    uint64_t count = 0;
    for (std::size_t i = 0; i < kFinePerCoarse; ++i) {
      count += acc.fine[c * kFinePerCoarse + i];
    }
    out.histogram[c] = static_cast<uint32_t>(std::min<uint64_t>(count, UINT32_MAX));
  }
  return OVT_OK;
}

}  // namespace

extern "C" {

OVT_API ovt_status ovt_hdr_measure(const ovt_Picture* picture, float threshold_nits, ovt_HdrMeasurement* out) noexcept {
  return ovt::api::guarded(kModule, [&]() -> ovt_status {
    // §12.3.1 rule 7: the caller's struct_size must cover the struct this library knows.
    if (picture == nullptr || out == nullptr || out->struct_size < sizeof(ovt_HdrMeasurement) ||
        std::isnan(threshold_nits) || threshold_nits < 0.0F) {
      return OVT_E_INVALID_ARG;
    }
    ovt_HdrMeasurement m{};
    m.struct_size = out->struct_size;
    const ovt_status st = measure(*picture, threshold_nits, m);
    if (st == OVT_OK) {
      // Only the fields this library knows are written; an appended field of a newer caller stays as it was.
      const uint32_t keep = out->struct_size;
      *out = m;
      out->struct_size = keep;
    }
    return st;
  });
}

}  // extern "C"
