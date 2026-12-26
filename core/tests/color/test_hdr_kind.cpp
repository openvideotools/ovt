// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.240d (#1577): ovt_color_hdr_kind, the public face of the §8.4.6 step 3 rule that the ISOBMFF and Matroska
// HdrMetadata summaries share (their tests check that the rule gives each track's kind from its description).

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cstdint>

#include "ovt/color.h"

namespace {

ovt_ColorDescription desc(uint8_t primaries, uint8_t transfer) {
  ovt_ColorDescription c{};
  c.struct_size = sizeof(ovt_ColorDescription);
  c.primaries = primaries;
  c.transfer = transfer;
  c.matrix = 2;
  return c;
}

}  // namespace

TEST_CASE("hdr kind: NULL and an empty description are Unknown", "[color][hdr_kind][fast]") {
  CHECK(ovt_color_hdr_kind(nullptr) == OVT_HDR_KIND_UNKNOWN);
  const ovt_ColorDescription zero{};
  CHECK(ovt_color_hdr_kind(&zero) == OVT_HDR_KIND_UNKNOWN);
  const ovt_ColorDescription unspecified = desc(2, 2);
  CHECK(ovt_color_hdr_kind(&unspecified) == OVT_HDR_KIND_UNKNOWN);
}

TEST_CASE("hdr kind: PQ is HDR10 with any ST 2086 field, PQ_NoStatic without", "[color][hdr_kind][fast]") {
  ovt_ColorDescription c = desc(9, 16);
  CHECK(ovt_color_hdr_kind(&c) == OVT_HDR_KIND_PQ_NO_STATIC);
  c.max_cll = 1000;  // MaxCLL / MaxFALL alone are not mastering display metadata
  c.max_fall = 400;
  CHECK(ovt_color_hdr_kind(&c) == OVT_HDR_KIND_PQ_NO_STATIC);
  const int field = GENERATE(0, 1, 2, 3);
  CAPTURE(field);
  ovt_ColorDescription m = c;
  switch (field) {
    case 0:
      m.mdcv_primaries[2][1] = 2999;
      break;
    case 1:
      m.mdcv_white_point[0] = 15635;
      break;
    case 2:
      m.mdcv_max_luminance = 10000000;
      break;
    default:
      m.mdcv_min_luminance = 50;
      break;
  }
  CHECK(ovt_color_hdr_kind(&m) == OVT_HDR_KIND_HDR10);
  m.has_hdr10plus = 1;
  CHECK(ovt_color_hdr_kind(&m) == OVT_HDR_KIND_HDR10_PLUS);
}

TEST_CASE("hdr kind: HDR10+ needs PQ; Dolby Vision wins over every transfer", "[color][hdr_kind][fast]") {
  ovt_ColorDescription pq = desc(9, 16);
  pq.has_hdr10plus = 1;
  CHECK(ovt_color_hdr_kind(&pq) == OVT_HDR_KIND_HDR10_PLUS);
  ovt_ColorDescription hlg = desc(9, 18);
  hlg.has_hdr10plus = 1;
  CHECK(ovt_color_hdr_kind(&hlg) == OVT_HDR_KIND_HLG);
  const uint8_t transfer = GENERATE(uint8_t{1}, uint8_t{2}, uint8_t{16}, uint8_t{18});
  CAPTURE(transfer);
  ovt_ColorDescription dv = desc(9, transfer);
  dv.has_dolby_vision = 1;
  dv.dv_profile = 5;
  CHECK(ovt_color_hdr_kind(&dv) == OVT_HDR_KIND_DOLBY_VISION);
}

TEST_CASE("hdr kind: SDR by transfer or by primaries, else Unknown", "[color][hdr_kind][fast]") {
  for (const uint8_t t : std::array<uint8_t, 5>{1, 6, 13, 14, 15}) {
    const ovt_ColorDescription c = desc(2, t);
    CHECK(ovt_color_hdr_kind(&c) == OVT_HDR_KIND_SDR);
  }
  for (const uint8_t p : std::array<uint8_t, 3>{1, 5, 6}) {
    const ovt_ColorDescription c = desc(p, 2);
    CHECK(ovt_color_hdr_kind(&c) == OVT_HDR_KIND_SDR);
  }
  for (const uint8_t t :
       std::array<uint8_t, 6>{4, 5, 7, 8, 11, 17}) {  // gamma 2.2 / 2.8, SMPTE 240M, linear, xvYCC, SMPTE 428
    const ovt_ColorDescription c = desc(9, t);
    CHECK(ovt_color_hdr_kind(&c) == OVT_HDR_KIND_UNKNOWN);
  }
  const ovt_ColorDescription hlg709 = desc(1, 18);  // the transfer decides before the primaries
  CHECK(ovt_color_hdr_kind(&hlg709) == OVT_HDR_KIND_HLG);
}
