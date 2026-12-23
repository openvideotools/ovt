// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-3.532: ovt_hdr_measure (chapter 12 §12.3.12) measured on synthetic pictures. The expected values are the PQ,
// HLG and SDR transfer functions of chapter 10 §10.7 evaluated in float64 here (the same method as
// tests/oracles/normalize/nits_reference.py: BT.2020 NCL matrix, limited or full range, chroma repeated), with the
// ±1 % tolerance of acceptance test 1.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

#include "ovt/color.h"
#include "ovt/decode.h"
#include "ovt/status.h"

namespace {

using Catch::Approx;

// A planar picture owning its sample memory; 16-bit samples unless bit_depth == 8.
struct Pic {
  std::vector<std::vector<uint8_t>> planes;
  ovt_Picture p{};

  Pic(uint32_t w, uint32_t h, uint8_t chroma_format, uint8_t bit_depth, uint8_t transfer, uint8_t matrix,
      uint8_t full_range) {
    p.struct_size = sizeof(ovt_Picture);
    p.chroma_format = chroma_format;
    p.color.struct_size = sizeof(ovt_ColorDescription);
    p.color.primaries = matrix == 1 ? 1 : 9;
    p.color.transfer = transfer;
    p.color.matrix = matrix;
    p.color.full_range = full_range;
    p.color.chroma_format = chroma_format;
    p.color.bit_depth = bit_depth;
    const uint8_t bytes = bit_depth == 8 ? 1 : 2;
    const unsigned shx = (chroma_format == 1 || chroma_format == 2) ? 1U : 0U;
    const unsigned shy = chroma_format == 1 ? 1U : 0U;
    const std::size_t nplanes = chroma_format == 0 ? 1 : 3;
    planes.resize(3);
    for (std::size_t i = 0; i < nplanes; ++i) {
      ovt_PlaneView& v = p.planes[i];
      v.struct_size = sizeof(ovt_PlaneView);
      v.width = i == 0 ? w : (w + (1U << shx) - 1U) >> shx;
      v.height = i == 0 ? h : (h + (1U << shy) - 1U) >> shy;
      v.stride_bytes = v.width * bytes + 6U;  // a padded stride, so that the stride is honoured
      v.bit_depth = bit_depth;
      v.sample_bytes = bytes;
      v.plane = static_cast<uint8_t>(i);
      planes[i].assign(static_cast<std::size_t>(v.stride_bytes) * v.height, 0);
      v.data = planes[i].data();
    }
  }

  void set(std::size_t plane, uint32_t x, uint32_t y, uint32_t code) {
    const ovt_PlaneView& v = p.planes[plane];
    uint8_t* at = planes[plane].data() + static_cast<std::size_t>(y) * v.stride_bytes +
                  static_cast<std::size_t>(x) * v.sample_bytes;
    if (v.sample_bytes == 1) {
      *at = static_cast<uint8_t>(code);
    } else {
      const auto s = static_cast<uint16_t>(code);
      std::memcpy(at, &s, 2);
    }
  }

  // Y, Cb, Cr codes for every sample (chroma planes get the code at their own resolution).
  void fill(uint32_t y, uint32_t cb, uint32_t cr) {
    for (std::size_t i = 0; i < 3; ++i) {
      if (p.planes[i].data == nullptr) {
        continue;
      }
      const uint32_t code = i == 0 ? y : (i == 1 ? cb : cr);
      for (uint32_t r = 0; r < p.planes[i].height; ++r) {
        for (uint32_t c = 0; c < p.planes[i].width; ++c) {
          set(i, c, r, code);
        }
      }
    }
  }

  // Neutral grey codes: Cb = Cr = mid-grey, so that R = G = B.
  void fill_grey(uint32_t y) { fill(y, 1U << (p.color.bit_depth - 1), 1U << (p.color.bit_depth - 1)); }
};

ovt_HdrMeasurement measure(const Pic& pic, float threshold, ovt_status expect = OVT_OK) {
  ovt_HdrMeasurement m{};
  m.struct_size = sizeof(ovt_HdrMeasurement);
  const ovt_status st = ovt_hdr_measure(&pic.p, threshold, &m);
  REQUIRE(st == expect);
  return m;
}

// ---- float64 reference (§10.7) --------------------------------------------------------------------

double pq_eotf(double e) {
  constexpr double m1 = 2610.0 / 16384.0;
  constexpr double m2 = 2523.0 / 4096.0 * 128.0;
  constexpr double c1 = 3424.0 / 4096.0;
  constexpr double c2 = 2413.0 / 4096.0 * 32.0;
  constexpr double c3 = 2392.0 / 4096.0 * 32.0;
  e = std::clamp(e, 0.0, 1.0);
  const double p = std::pow(e, 1.0 / m2);
  return 10000.0 * std::pow(std::max(p - c1, 0.0) / (c2 - c3 * p), 1.0 / m1);
}

double hlg_inverse_oetf(double e) {
  constexpr double a = 0.17883277;
  constexpr double b = 1.0 - 4.0 * a;
  constexpr double c = 0.55991073;
  e = std::clamp(e, 0.0, 1.0);
  return e <= 0.5 ? e * e / 3.0 : (std::exp((e - c) / a) + b) / 12.0;
}

// Linear light of a neutral grey code under the given transfer (R = G = B, so maxrgb = the component).
double grey_nits(uint32_t code, uint8_t bit_depth, uint8_t transfer, bool full_range) {
  const auto scale = static_cast<double>(1U << (bit_depth - 8));
  double e = 0.0;
  if (full_range) {
    e = static_cast<double>(code) / ((1U << bit_depth) - 1);
  } else {
    e = (static_cast<double>(code) - 16.0 * scale) / (219.0 * scale);
  }
  e = std::clamp(e, 0.0, 1.0);
  switch (transfer) {
    case 16:
      return pq_eotf(e);
    case 18: {
      const double s = hlg_inverse_oetf(e);  // scene light, R = G = B = s so Ys = s
      const double gamma = 1.2;              // Lw = 1000
      return 1000.0 * std::pow(s, gamma - 1.0) * s;
    }
    case 13: {
      const double lin = e <= 0.04045 ? e / 12.92 : std::pow((e + 0.055) / 1.055, 2.4);
      return 203.0 * lin;
    }
    case 8:
      return 203.0 * e;
    default:
      return 203.0 * std::pow(e, 2.4);
  }
}

}  // namespace

TEST_CASE("ovt_hdr_measure: a flat 10-bit full-range PQ picture at code 769 measures about 1000 cd/m² (AT1)",
          "[color][hdr][fast]") {
  Pic pic(64, 48, 1, 10, 16, 9, 1);
  pic.fill_grey(769);
  const ovt_HdrMeasurement m = measure(pic, 1000.0F);
  const double ref = grey_nits(769, 10, 16, true);
  INFO("reference " << ref);
  CHECK(std::fabs(ref - 1000.0) / 1000.0 < 0.01);  // the AT1 anchor itself
  CHECK(m.max_nits == Approx(ref).epsilon(0.01));
  CHECK(m.fall_nits == Approx(ref).epsilon(0.01));
  CHECK(m.p99_nits == Approx(ref).epsilon(0.01));
  CHECK(m.min_nits == Approx(ref).epsilon(0.01));
  CHECK(m.max_nits == m.min_nits);  // one code, one value
  std::uint64_t sum = 0;
  int nonzero = 0;
  for (const uint32_t b : m.histogram) {
    sum += b;
    nonzero += b != 0 ? 1 : 0;
  }
  CHECK(sum == std::uint64_t{64} * 48);
  CHECK(nonzero == 1);
}

TEST_CASE("ovt_hdr_measure: limited-range PQ codes 723 and 940 are 1000 and 10000 cd/m²", "[color][hdr][fast]") {
  Pic pic(16, 16, 1, 10, 16, 9, 0);
  pic.fill_grey(723);
  CHECK(measure(pic, 0.0F).max_nits == Approx(grey_nits(723, 10, 16, false)).epsilon(0.01));
  CHECK(std::fabs(grey_nits(723, 10, 16, false) - 1000.0) < 10.0);
  pic.fill_grey(940);
  CHECK(measure(pic, 0.0F).max_nits == Approx(10000.0).epsilon(0.001));
  pic.fill_grey(64);  // black
  CHECK(measure(pic, 0.0F).max_nits == Approx(0.0).margin(1e-6));
}

TEST_CASE("ovt_hdr_measure: HLG 75 % signal through the BT.2100 OOTF at Lw 1000", "[color][hdr][fast]") {
  Pic pic(16, 16, 1, 10, 18, 9, 0);
  const uint32_t code = 64 + (219 * 4 * 3) / 4;  // 0.75 of the limited range
  pic.fill_grey(code);
  const double ref = grey_nits(code, 10, 18, false);
  const ovt_HdrMeasurement m = measure(pic, 0.0F);
  CHECK(m.max_nits == Approx(ref).epsilon(0.01));
  // HLG peak (code 940) is the nominal display peak of 1000 cd/m².
  pic.fill_grey(940);
  CHECK(measure(pic, 0.0F).max_nits == Approx(1000.0).epsilon(0.01));
}

TEST_CASE("ovt_hdr_measure: HLG uses the mastering display peak as Lw when present", "[color][hdr][fast]") {
  Pic pic(16, 16, 1, 10, 18, 9, 0);
  pic.p.color.mdcv_max_luminance = 4000U * 10000U;  // 4000 cd/m² in 0.0001 units
  pic.fill_grey(940);
  CHECK(measure(pic, 0.0F).max_nits == Approx(4000.0).epsilon(0.01));
}

TEST_CASE("ovt_hdr_measure: SDR 8-bit BT.709 white is 203 cd/m² and sRGB follows its own curve", "[color][hdr][fast]") {
  Pic sdr(16, 16, 1, 8, 1, 1, 0);
  sdr.fill_grey(235);
  CHECK(measure(sdr, 0.0F).max_nits == Approx(203.0).epsilon(0.01));
  sdr.fill_grey(128);
  CHECK(measure(sdr, 0.0F).max_nits == Approx(grey_nits(128, 8, 1, false)).epsilon(0.01));
  Pic srgb(16, 16, 1, 8, 13, 1, 1);
  srgb.fill_grey(128);
  CHECK(measure(srgb, 0.0F).max_nits == Approx(grey_nits(128, 8, 13, true)).epsilon(0.01));
  Pic lin(16, 16, 1, 8, 8, 1, 1);
  lin.fill_grey(255);
  CHECK(measure(lin, 0.0F).max_nits == Approx(203.0).epsilon(0.01));
}

TEST_CASE("ovt_hdr_measure: a saturated colour uses max(R, G, B), not luminance", "[color][hdr][fast]") {
  // Pure red in BT.2020 NCL, 10-bit limited range: Y' = 0.2627 of the range, Cb low, Cr at the top.
  Pic pic(16, 16, 1, 10, 16, 9, 0);
  const double kr = 0.2627;
  const double kb = 0.0593;
  const double rp = 1.0;  // R' = 1, G' = B' = 0
  const double yp = kr * rp;
  const double cb = (0.0 - yp) / (2.0 * (1.0 - kb));
  const double cr = (rp - yp) / (2.0 * (1.0 - kr));
  pic.fill(static_cast<uint32_t>(std::lround(64 + 876 * yp)), static_cast<uint32_t>(std::lround(512 + 896 * cb)),
           static_cast<uint32_t>(std::lround(512 + 896 * cr)));
  const ovt_HdrMeasurement m = measure(pic, 0.0F);
  // R' back from the quantised codes is within one code of 1.0: 10000 cd/m² for PQ.
  CHECK(m.max_nits > 9800.0F);
  CHECK(m.max_nits <= 10000.0F);
}

TEST_CASE("ovt_hdr_measure: p99, min, pct_above_threshold and the histogram over a two-level picture",
          "[color][hdr][fast]") {
  Pic pic(100, 10, 1, 10, 16, 9, 1);
  // Left half code 520 (~100 cd/m²), right half code 769 (~1000 cd/m²). Chroma is neutral everywhere.
  pic.fill_grey(520);
  for (uint32_t y = 0; y < 10; ++y) {
    for (uint32_t x = 50; x < 100; ++x) {
      pic.set(0, x, y, 769);
    }
  }
  const double lo = grey_nits(520, 10, 16, true);
  const double hi = grey_nits(769, 10, 16, true);
  const ovt_HdrMeasurement m = measure(pic, 500.0F);
  CHECK(m.min_nits == Approx(lo).epsilon(0.01));
  CHECK(m.max_nits == Approx(hi).epsilon(0.01));
  CHECK(m.fall_nits == Approx((lo + hi) / 2.0).epsilon(0.01));
  CHECK(m.p99_nits == Approx(hi).epsilon(0.01));  // the 99th percentile sits in the bright half
  CHECK(m.pct_above_threshold == Approx(50.0));
  std::uint64_t sum = 0;
  for (const uint32_t b : m.histogram) {
    sum += b;
  }
  CHECK(sum == 1000U);
  // Bins are log-spaced from 0.0001 to 10000 cd/m²: 100 cd/m² lands in bin 48, 1000 cd/m² in bin 56 (8 bins per
  // decade).
  const auto bin_of = [](double nits) { return static_cast<int>(std::floor((std::log10(nits) + 4.0) * 8.0)); };
  CHECK(m.histogram[bin_of(lo)] == 500U);
  CHECK(m.histogram[bin_of(hi)] == 500U);
  // A threshold above every sample counts nothing; one below everything counts all.
  CHECK(measure(pic, 20000.0F).pct_above_threshold == Approx(0.0));
  CHECK(measure(pic, 0.0F).pct_above_threshold == Approx(100.0));
}

TEST_CASE("ovt_hdr_measure: the conformance window limits the measured area", "[color][hdr][fast]") {
  Pic pic(64, 32, 1, 10, 16, 9, 1);
  pic.fill_grey(520);
  for (uint32_t y = 0; y < 32; ++y) {
    for (uint32_t x = 48; x < 64; ++x) {
      pic.set(0, x, y, 1023);  // a bright right border outside the crop
    }
  }
  pic.p.crop_x = 0;
  pic.p.crop_y = 0;
  pic.p.crop_w = 48;
  pic.p.crop_h = 32;
  const ovt_HdrMeasurement m = measure(pic, 0.0F);
  CHECK(m.max_nits == Approx(grey_nits(520, 10, 16, true)).epsilon(0.01));
  std::uint64_t sum = 0;
  for (const uint32_t b : m.histogram) {
    sum += b;
  }
  CHECK(sum == std::uint64_t{48} * 32);
  pic.p.crop_w = 65;  // outside the picture
  measure(pic, 0.0F, OVT_E_INVALID_ARG);
}

TEST_CASE("ovt_hdr_measure: 4:4:4, 4:2:2, 4:0:0 and 12-bit pictures measure alike", "[color][hdr][fast]") {
  for (const uint8_t cf : {uint8_t{0}, uint8_t{1}, uint8_t{2}, uint8_t{3}}) {
    Pic pic(17, 11, cf, 10, 16, 9, 1);  // odd sizes exercise the rounded-up chroma planes
    pic.fill_grey(769);
    INFO("chroma_format " << int(cf));
    CHECK(measure(pic, 0.0F).max_nits == Approx(grey_nits(769, 10, 16, true)).epsilon(0.01));
  }
  Pic twelve(8, 8, 1, 12, 16, 9, 0);
  twelve.fill_grey(723 * 4);
  CHECK(measure(twelve, 0.0F).max_nits == Approx(grey_nits(723 * 4, 12, 16, false)).epsilon(0.01));
}

TEST_CASE("ovt_hdr_measure: argument and support errors", "[color][hdr][fast]") {
  Pic pic(8, 8, 1, 10, 16, 9, 1);
  pic.fill_grey(769);
  ovt_HdrMeasurement m{};
  m.struct_size = sizeof(ovt_HdrMeasurement);
  CHECK(ovt_hdr_measure(nullptr, 0.0F, &m) == OVT_E_INVALID_ARG);
  CHECK(ovt_hdr_measure(&pic.p, 0.0F, nullptr) == OVT_E_INVALID_ARG);
  CHECK(ovt_hdr_measure(&pic.p, -1.0F, &m) == OVT_E_INVALID_ARG);
  CHECK(ovt_hdr_measure(&pic.p, std::nanf(""), &m) == OVT_E_INVALID_ARG);
  m.struct_size = sizeof(ovt_HdrMeasurement) - 4;
  CHECK(ovt_hdr_measure(&pic.p, 0.0F, &m) == OVT_E_INVALID_ARG);
  m.struct_size = sizeof(ovt_HdrMeasurement);
  pic.p.color.matrix = 14;  // ICtCp: not a Y'CbCr matrix this measurement reads
  CHECK(ovt_hdr_measure(&pic.p, 0.0F, &m) == OVT_E_UNSUPPORTED);
  pic.p.color.matrix = 9;
  pic.p.planes[0].bit_depth = 7;
  CHECK(ovt_hdr_measure(&pic.p, 0.0F, &m) == OVT_E_UNSUPPORTED);
  pic.p.planes[0].bit_depth = 10;
  pic.p.planes[1].data = nullptr;
  CHECK(ovt_hdr_measure(&pic.p, 0.0F, &m) == OVT_E_INVALID_ARG);
}

TEST_CASE("ovt_hdr_measure: a random picture matches the float64 reference within 1 % and is deterministic",
          "[color][hdr][fast]") {
  Pic pic(40, 24, 1, 10, 16, 9, 0);
  std::mt19937 rng(3532);  // NOLINT(cert-msc32-c,cert-msc51-cpp): a fixed seed makes the reference reproducible
  std::uniform_int_distribution<uint32_t> luma(64, 940);
  std::uniform_int_distribution<uint32_t> chroma(300, 724);  // moderate chroma, keeps R'G'B' inside [0, 1]
  for (uint32_t y = 0; y < 24; ++y) {
    for (uint32_t x = 0; x < 40; ++x) {
      pic.set(0, x, y, luma(rng));
    }
  }
  for (uint32_t y = 0; y < 12; ++y) {
    for (uint32_t x = 0; x < 20; ++x) {
      pic.set(1, x, y, chroma(rng));
      pic.set(2, x, y, chroma(rng));
    }
  }
  // Reference: BT.2020 NCL limited range, chroma repeated, maxrgb of the PQ EOTF.
  const double kr = 0.2627;
  const double kb = 0.0593;
  const double kg = 1.0 - kr - kb;
  double ref_max = 0.0;
  double ref_min = 1e9;
  double ref_sum = 0.0;
  std::vector<double> all;
  const auto code_at = [&](std::size_t plane, uint32_t x, uint32_t y) {
    const ovt_PlaneView& v = pic.p.planes[plane];
    uint16_t s = 0;
    std::memcpy(
        &s, pic.planes[plane].data() + static_cast<std::size_t>(y) * v.stride_bytes + static_cast<std::size_t>(x) * 2U,
        2);
    return static_cast<double>(s);
  };
  for (uint32_t y = 0; y < 24; ++y) {
    for (uint32_t x = 0; x < 40; ++x) {
      const double yp = (code_at(0, x, y) - 64.0) / 876.0;
      const double cb = (code_at(1, x / 2, y / 2) - 512.0) / 896.0;
      const double cr = (code_at(2, x / 2, y / 2) - 512.0) / 896.0;
      const double r = yp + 2.0 * (1.0 - kr) * cr;
      const double b = yp + 2.0 * (1.0 - kb) * cb;
      const double g = (yp - kr * r - kb * b) / kg;
      const double nits = std::max({pq_eotf(r), pq_eotf(g), pq_eotf(b)});
      ref_max = std::max(ref_max, nits);
      ref_min = std::min(ref_min, nits);
      ref_sum += nits;
      all.push_back(nits);
    }
  }
  const auto n = static_cast<double>(all.size());
  const ovt_HdrMeasurement a = measure(pic, 500.0F);
  const ovt_HdrMeasurement b = measure(pic, 500.0F);
  CHECK(a.max_nits == b.max_nits);
  CHECK(a.fall_nits == b.fall_nits);
  CHECK(a.p99_nits == b.p99_nits);
  CHECK(a.min_nits == b.min_nits);
  CHECK(a.pct_above_threshold == b.pct_above_threshold);
  CHECK(std::equal(std::begin(a.histogram), std::end(a.histogram), std::begin(b.histogram)));
  CHECK(a.max_nits == Approx(ref_max).epsilon(0.01));
  CHECK(a.fall_nits == Approx(ref_sum / n).epsilon(0.01));
  CHECK(a.min_nits == Approx(ref_min).epsilon(0.01).margin(1e-3));
  std::sort(all.begin(), all.end());
  const double ref_p99 = all[static_cast<std::size_t>(std::ceil(0.99 * n)) - 1];  // nearest rank
  // p99 is read from a 65536-bin log histogram: the bin width is 0.028 % in log10, well inside 1 %.
  CHECK(a.p99_nits == Approx(ref_p99).epsilon(0.01));
  const auto above = static_cast<double>(std::count_if(all.begin(), all.end(), [](double v) { return v > 500.0; }));
  CHECK(a.pct_above_threshold == Approx(100.0 * above / n).margin(0.2));
}
