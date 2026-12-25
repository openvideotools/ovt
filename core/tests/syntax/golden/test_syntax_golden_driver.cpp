// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Hand tests of the header-parser golden driver (chapter 14 §14.4.1, §14.4.2, WI-1.572 part d): the pieces the
// golden CTest entries rely on but cannot check themselves, on hand-made inputs with the expected results worked
// out by hand: the picture cut of tools/goldens/gen_h26x.py truncate(), CBS name reduction and split-read merging,
// the element walk of compare_elements() with the coverage-only span rule of #663, and the gstparse comparison
// with GStreamer's zero-fill. The parsers' own fields are hand-checked in core/tests/syntax/{h264,h265,av1}/.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "syntax_golden.h"

namespace {

namespace sg = ovt::test::syntax_golden;
using Bytes = std::vector<uint8_t>;
using Units = std::vector<std::span<const uint8_t>>;

sg::Element el(uint32_t unit, std::string name, int64_t offset, uint64_t length, nlohmann::json value) {
  return sg::Element{unit, std::move(name), offset, length, std::move(value)};
}

// A committed seed of the index_builder fuzz target without its selector byte.
Bytes seed(std::string_view name) {
  std::ifstream in(std::filesystem::path(OVT_INDEX_BUILDER_SEEDS) / name, std::ios::binary);
  REQUIRE(in.good());
  Bytes b{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  REQUIRE(b.size() > 1);
  b.erase(b.begin());
  return b;
}

}  // namespace

TEST_CASE("syntax golden driver: Annex B units and the picture cut of gen_h26x.py", "[syntax][golden][fast]") {
  SECTION("H.264: the cut drops the AUD, SEI and parameter sets in front of picture N + 1") {
    // AUD, SPS, PPS, IDR (first_mb_in_slice 0), second slice of the IDR (first_mb_in_slice 1: ue '010'),
    // AUD, SEI, P slice (first_mb_in_slice 0), AUD, P slice.
    const Bytes s = {0,    0, 0,    1,    0x09, 0x10, 0,    0,    1,    0x67, 0x42, 0,    0,    1,    0x68,
                     0xCE, 0, 0,    1,    0x65, 0x88, 0x84, 0,    0,    1,    0x65, 0x40, 0x84, 0,    0,
                     0,    1, 0x09, 0x30, 0,    0,    1,    0x06, 0x05, 0x01, 0,    0,    1,    0x41, 0x9A,
                     0x02, 0, 0,    1,    0x09, 0x30, 0,    0,    1,    0x41, 0x9A, 0x04};
    const Units units = sg::annexb_units(s);
    REQUIRE(units.size() == 10);
    CHECK(units[1].size() == 2);  // the start code's zero bytes are not part of the unit
    CHECK(units[3].front() == 0x65);
    CHECK(sg::cut_to_pictures(units, sg::Codec::kH264, 0).size() == 10);  // 0 keeps everything
    CHECK(sg::cut_to_pictures(units, sg::Codec::kH264, 1).size() == 5);   // before AUD + SEI of picture 2
    CHECK(sg::cut_to_pictures(units, sg::Codec::kH264, 2).size() == 8);
    CHECK(sg::cut_to_pictures(units, sg::Codec::kH264, 3).size() == 10);  // fewer pictures than asked: all
  }
  SECTION("H.265: dependent and non-first segments do not start a picture; a suffix SEI stays") {
    // VPS, SPS, PPS, IDR_W_RADL (first_slice_segment_in_pic_flag 1), second segment (flag 0), suffix SEI (40),
    // AUD (35), TRAIL_R (flag 1).
    const Bytes s = {0,    0,    1,    0x40, 0x01, 0x0C, 0,    0,    1,    0x42, 0x01, 0x01, 0,    0,    1,    0x44,
                     0x01, 0xC1, 0,    0,    1,    0x26, 0x01, 0xAF, 0,    0,    1,    0x26, 0x01, 0x20, 0,    0,
                     1,    0x50, 0x01, 0x84, 0,    0,    1,    0x46, 0x01, 0x10, 0,    0,    1,    0x02, 0x01, 0xD0};
    const Units units = sg::annexb_units(s);
    REQUIRE(units.size() == 8);
    CHECK(sg::cut_to_pictures(units, sg::Codec::kH265, 1).size() == 6);
    CHECK(sg::looks_like_annexb(s));
    CHECK_FALSE(sg::looks_like_annexb(std::span<const uint8_t>(s).subspan(3)));
  }
}

TEST_CASE("syntax golden driver: CBS names lose their subscripts, are renamed, and split reads merge",
          "[syntax][golden][fast]") {
  const nlohmann::json golden = nlohmann::json::parse(R"([
    {"unit": 1, "name": "luma_weight_l0[2]", "bit_offset": 40, "bit_length": 3, "value": 2},
    {"unit": 0, "name": "num_units_in_tick_64bits", "bit_offset": 8, "bit_length": 32, "value": 1},
    {"unit": 0, "name": "num_units_in_tick_64bits", "bit_offset": 40, "bit_length": 32, "value": 2},
    {"unit": 0, "name": "vui_hrd_parameters_present_flag", "bit_offset": 72, "bit_length": 1, "value": 0}
  ])");
  const std::vector<sg::Element> got =
      sg::golden_elements(golden, {{"vui_hrd_parameters_present_flag", "nal_hrd_parameters_present_flag"}});
  // Sorted by (unit, offset); the two 32-bit halves of the 64-bit read are one element (1 << 32 | 2).
  const std::vector<sg::Element> expected = {
      el(0, "num_units_in_tick_64bits", 8, 64, (uint64_t{1} << 32U) | 2U),
      el(0, "nal_hrd_parameters_present_flag", 72, 1, 0),
      el(1, "luma_weight_l0", 40, 3, 2),
  };
  CHECK(got == expected);
}

TEST_CASE("syntax golden driver: compare_elements and the coverage-only span rule (#663)", "[syntax][golden][fast]") {
  const std::vector<sg::Element> golden = {
      el(0, "pps_extension_4bits", 30, 4, 1),
      el(0, "pps_3d_extension_flag", 34, 1, 1),
      el(0, "dlts_present_flag", 35, 1, 1),  // pps_3d_extension(), which CBS parses element by element
      el(0, "pps_depth_layers_minus1", 36, 6, 3),
      el(0, "rbsp_stop_one_bit", 42, 1, 1),  // stands for the next element after the extension
      el(1, "first_slice_segment_in_pic_flag", 16, 1, 1),
  };
  SECTION("equal lists give no line; a value, a missing and an extra element one line each") {
    CHECK(sg::compare_elements(golden, golden).empty());
    std::vector<sg::Element> ovt = golden;
    ovt[1].value = 0;
    ovt.erase(ovt.begin() + 3);
    ovt.push_back(el(1, "slice_type", 20, 1, 1));
    const auto lines = sg::compare_elements(golden, ovt);
    REQUIRE(lines.size() == 3);
    CHECK(lines[0].find("pps_3d_extension_flag") != std::string::npos);
    CHECK(lines[1].find("ovt has no element at this offset") != std::string::npos);
    CHECK(lines[2].find("golden has no element at this offset") != std::string::npos);
    CHECK(sg::compare_elements(golden, ovt, 1).back() == "... and 2 more differences");
  }
  // OVT keeps pps_3d_extension() opaque: one marker element over bits 35..42 whose value is the stop bit (42).
  const std::vector<sg::Element> ovt_ext = {golden[0], golden[1], el(0, "opaque:pps_3d_extension", 35, 7, 42),
                                            golden[4], golden[5]};
  std::vector<sg::Element> ovt = ovt_ext;
  const std::vector<sg::Element> no_stop(golden.begin(), golden.begin() + 4);
  std::vector<sg::Element> no_stop_ovt(ovt_ext.begin(), ovt_ext.begin() + 3);
  no_stop_ovt.push_back(ovt_ext.back());
  SECTION("a span that starts at a golden element and ends at the stop bit (or within its byte) is accepted") {
    std::vector<sg::Element> g = no_stop;
    g.push_back(golden.back());
    CHECK(sg::compare_elements(g, no_stop_ovt).empty());
    no_stop_ovt[2].bit_length = 13;  // with the trailing bits up to the byte end (35 + 13 = 48 <= 42 + 8)
    CHECK(sg::compare_elements(g, no_stop_ovt).empty());
    no_stop_ovt[2].bit_length = 16;  // past the stop bit's byte
    CHECK(sg::compare_elements(g, no_stop_ovt).size() == 1);
  }
  SECTION("a span must end where the next golden element starts") {
    CHECK(sg::compare_elements(golden, ovt).empty());  // the dummy golden element at 42 follows the span
    ovt[2].bit_length = 6;
    const auto lines = sg::compare_elements(golden, ovt);
    // pps_depth_layers_minus1 (36..42) now sticks out of the span, and the span stops short of the next element.
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].find("lies beyond ovt opaque:pps_3d_extension") != std::string::npos);
    CHECK(lines[1].find("ends at 41, the next golden element rbsp_stop_one_bit starts at 42") != std::string::npos);
  }
  SECTION("a span that starts off a golden element, or without SYN-H265-0004, is reported") {
    ovt[2].bit_offset = 36;
    ovt[2].bit_length = 6;
    CHECK(sg::compare_elements(golden, ovt).front().find("does not start at a golden element") != std::string::npos);
    ovt[2] = el(0, "opaque:pps_3d_extension (no SYN-H265-0004)", 35, 7, 42);
    CHECK(sg::compare_elements(golden, ovt).front().find("has no SYN-H265-0004 diagnostic") != std::string::npos);
  }
}

TEST_CASE("syntax golden driver: ovt_elements and gst_compare on a parsed H.264 SPS", "[syntax][golden][fast]") {
  const Bytes s = seed("seed_s_h264_baseline.bin");
  const std::vector<sg::ParsedUnit> units = sg::parse_h264(sg::annexb_units(s));
  REQUIRE_FALSE(units.empty());
  REQUIRE(units[0].type == 7);  // the seed starts 67 42 c0 0a: SPS, profile_idc 66, level_idc 10
  CHECK_FALSE(units[0].parse_error);

  const std::vector<sg::Element> elements = sg::ovt_elements(std::span(units).first(1), {"nal_ref_idc"}, {});
  REQUIRE(elements.size() > 4);
  CHECK(elements[0] == el(0, "forbidden_zero_bit", 0, 1, 0));
  CHECK(elements[1] == el(0, "nal_unit_type", 3, 5, 7));  // nal_ref_idc is ignored
  CHECK(elements[2] == el(0, "profile_idc", 8, 8, 66));
  CHECK(elements[3] == el(0, "constraint_set0_flag", 16, 1, 1));

  sg::GstMap map;
  map.structs = {"sps"};
  map.unit_types = {{"sps", {7}}};
  const auto golden = [](int profile, int absent) {
    nlohmann::json g;
    g["0"]["sps"] = {{"profile_idc", profile}, {"level_idc", 10}, {"not_parsed_by_ovt", absent}};
    return g;
  };
  CHECK(sg::gst_compare(golden(66, 0), units, map).empty());  // a key OVT lacks must be zero (zero-fill)
  const auto wrong = sg::gst_compare(golden(77, 3), units, map);
  REQUIRE(wrong.size() == 2);
  CHECK(wrong[0].find("level_idc") == std::string::npos);
  map.skip["sps.not_parsed_by_ovt"] = "not in OVT's tree";
  map.rename["sps.profile_idc"] = "level_idc";  // compared with OVT's level_idc (10): a difference
  CHECK(sg::gst_compare(golden(66, 3), units, map).size() == 1);
}
