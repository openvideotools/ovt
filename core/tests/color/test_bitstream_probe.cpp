// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The bitstream probe (core/src/color/bitstream_probe, WI-1.240a) on hand-built units. #1678: an AV1
// metadata_hdr_mdcv OBU reaches the Sink in ovt_ColorDescription units (0.00002 chromaticity, 0.0001 cd/m²), as an
// H.265 MDCV SEI does, never in AV1's 0.16 / 24.8 / 18.14 fixed point.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "color/bitstream_probe.hpp"

namespace {

using ovt::color::bitstream::Cll;
using ovt::color::bitstream::Codec;
using ovt::color::bitstream::Mdcv;
using ovt::color::bitstream::StreamColour;
using ovt::color::bitstream::UnitPos;

struct Capture final : ovt::color::bitstream::Sink {
  std::optional<Mdcv> mdcv_seen;
  std::string source;
  [[nodiscard]] bool wants_colour() const override { return false; }
  void colour(StreamColour /*s*/, UnitPos /*at*/) override {}
  void mdcv(std::string_view src, UnitPos /*at*/, const Mdcv& m) override {
    mdcv_seen = m;
    source = std::string(src);
  }
  void cll(std::string_view /*source*/, UnitPos /*at*/, const Cll& /*c*/) override {}
  void hdr10plus(std::string_view /*source*/, UnitPos /*at*/, uint8_t /*application_version*/, uint8_t /*num_windows*/,
                 std::string /*summary*/) override {}
  void dolby_rpu(std::string_view /*source*/, UnitPos /*at*/, std::string /*summary*/) override {}
  void dolby_el(std::string_view /*source*/, UnitPos /*at*/, std::string /*summary*/) override {}
  void note(std::string_view /*source*/, UnitPos /*at*/, std::string /*summary*/) override {}
};

void be16(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back(static_cast<uint8_t>(v >> 8U));
  out.push_back(static_cast<uint8_t>(v));
}

void be32(std::vector<uint8_t>& out, uint32_t v) {
  be16(out, v >> 16U);
  be16(out, v & 0xFFFFU);
}

}  // namespace

TEST_CASE("bitstream probe: an AV1 MDCV metadata OBU gives ovt_ColorDescription units (#1678)",
          "[color][bitstream_probe][fast]") {
  // BT.2020 primaries, D65, 1000 / 0.0001 cd/m² in AV1 fixed point (§6.7.4): x, y in 0.16, max in 24.8, min in 18.14.
  std::vector<uint8_t> payload{0x02};  // metadata_type = METADATA_TYPE_HDR_MDCV (leb128)
  for (const auto& [x, y] : std::array<std::array<uint32_t, 2>, 3>{{{44564, 20972}, {17367, 45220}, {9830, 3932}}}) {
    be16(payload, x);
    be16(payload, y);
  }
  be16(payload, 20493);         // white point x (0.3127)
  be16(payload, 21561);         // white point y (0.3290)
  be32(payload, 1000U * 256U);  // luminance_max = 1000 cd/m²
  be32(payload, 2);             // luminance_min = 2 / 16384 cd/m²
  payload.push_back(0x80);      // trailing bits
  std::vector<uint8_t> obu{static_cast<uint8_t>((5U << 3U) | 0x02U), static_cast<uint8_t>(payload.size())};
  obu.insert(obu.end(), payload.begin(), payload.end());

  Capture sink;
  ovt::color::bitstream::probe_unit(Codec::AV1, obu, UnitPos{0, 0}, sink);
  REQUIRE(sink.mdcv_seen.has_value());
  CHECK(sink.source == "obu_metadata_2");
  const Mdcv& m = *sink.mdcv_seen;
  // The values of the H.265 SEI of the same display (hdr_pq.265): R, G, B order, 0.00002 units.
  CHECK(m.x == std::array<uint16_t, 3>{34000, 13250, 7500});
  CHECK(m.y == std::array<uint16_t, 3>{16000, 34500, 3000});
  CHECK(m.wx == 15635);
  CHECK(m.wy == 16450);
  CHECK(m.max == 10000000U);  // 1000 cd/m² in 0.0001 units
  CHECK(m.min == 1U);         // 2 / 16384 cd/m² ≈ 0.0001
  CHECK(ovt::color::bitstream::text(m) ==
        "R (0.6800, 0.3200) G (0.2650, 0.6900) B (0.1500, 0.0600) WP (0.3127, 0.3290) max 1000.0000 min 0.0001 cd/m²");
}
