// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.514 (#1362): ovt_color_to_json / ovt_color_from_json and the three H.273 short-name lookups of chapter 12
// §12.3.12 over the hdr_pq.265 description of WI-1.240a acceptance test 1 (#1356) and hand-written images.

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/color.h"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace {

using Bytes = std::vector<uint8_t>;

const std::filesystem::path kData = std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data";

Bytes read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// The merged description of a raw stream through the C API (the path of WI-1.240a acceptance test 1).
ovt_ColorDescription stream_color_of(const std::filesystem::path& path) {
  ovt_File file;
  file.file = std::make_unique<ovt::io::MemoryFile>(read_file(path), path.filename().string());
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  REQUIRE(ovt_container_open(&file, &container) == OVT_OK);
  REQUIRE(ovt_stream_open(container, -1, &stream) == OVT_OK);
  ovt_Buffer index{nullptr, 0};
  REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
  delete[] index.data;  // NOLINT(cppcoreguidelines-owning-memory): the module objects link without ovt_buffer_free
  ovt_ColorDescription c{};
  REQUIRE(ovt_stream_color(stream, &c) == OVT_OK);
  ovt_stream_close(stream);
  ovt_container_close(container);
  return c;
}

std::string to_json(const ovt_ColorDescription& c) {
  ovt_Buffer out{nullptr, 0};
  REQUIRE(ovt_color_to_json(&c, &out) == OVT_OK);
  REQUIRE(out.data != nullptr);
  CHECK(out.data[out.size] == 0);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic): the NUL after size
  std::string text(reinterpret_cast<const char*>(out.data),
                   out.size);  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  delete[] out.data;  // NOLINT(cppcoreguidelines-owning-memory): the module objects link without ovt_buffer_free
  return text;
}

std::string last_error_message() {
  const ovt_Buffer err = ovt_last_error();
  if (err.size == 0) {
    return {};
  }
  return flatbuffers::GetRoot<ovt::fb::Diagnostic>(err.data)->message()->str();
}

// The 44 bytes of the struct, with the padding byte after dv_level zeroed on both sides.
Bytes image(const ovt_ColorDescription& c) {
  Bytes b(sizeof(ovt_ColorDescription));
  std::memcpy(b.data(), &c, sizeof c);
  return b;
}

// hdr_pq.265 (make_hdr_fixtures.sh): BT.2020 / PQ / BT.2020-NCL, top-left siting, a P3-D65 mastering display at
// 10 000 / 0.0001 cd/m², MaxCLL 1000, MaxFALL 400.
const std::string kPq =
    R"({"primaries":9,"transfer":16,"matrix":9,"full_range":0,"chroma_siting":3,"chroma_format":1,"bit_depth":10,)"
    R"("mdcv_primaries":[34000,16000,13250,34500,7500,3000],"mdcv_white_point":[15635,16450],"mdcv_max_luminance":10000000,)"
    R"("mdcv_min_luminance":1,"max_cll":1000,"max_fall":400,"has_hdr10plus":false,"has_dolby_vision":false,)"
    R"("dv_profile":0,"dv_level":0})";

}  // namespace

TEST_CASE("color_json AT1 (WI-1.514): the hdr_pq.265 description round-trips byte-exact", "[color][json][fast]") {
  const ovt_ColorDescription c = stream_color_of(kData / "hdr/hdr_pq.265");
  REQUIRE(c.transfer == 16);
  const std::string text = to_json(c);
  CHECK(text == kPq);
  CHECK(to_json(c) == text);  // deterministic
  ovt_ColorDescription back{};
  std::memset(&back, 0xA5, sizeof back);
  REQUIRE(ovt_color_from_json(text.c_str(), &back) == OVT_OK);
  CHECK(back.struct_size == 44);
  ovt_ColorDescription expected = c;
  expected.struct_size = 44;
  CHECK(image(back) == image(expected));
  CHECK(to_json(back) == text);
}

TEST_CASE("color_json (WI-1.514): every member survives the round trip, including the Dolby Vision fields",
          "[color][json][fast]") {
  ovt_ColorDescription c{};
  c.struct_size = 44;
  c.primaries = 12;
  c.transfer = 18;
  c.matrix = 14;
  c.full_range = 1;
  c.chroma_siting = 3;
  c.chroma_format = 3;
  c.bit_depth = 12;
  for (uint16_t i = 0; i < 6; ++i) {
    c.mdcv_primaries[i / 2][i % 2] = static_cast<uint16_t>(1000 + i);  // NOLINT(*-constant-array-index)
  }
  c.mdcv_white_point[0] = 65535;
  c.mdcv_white_point[1] = 1;
  c.mdcv_max_luminance = 4294967295U;
  c.mdcv_min_luminance = 7;
  c.max_cll = 65535;
  c.max_fall = 2;
  c.has_hdr10plus = 1;
  c.has_dolby_vision = 1;
  c.dv_profile = 8;
  c.dv_level = 255;
  const std::string text = to_json(c);
  CHECK(
      text ==
      R"({"primaries":12,"transfer":18,"matrix":14,"full_range":1,"chroma_siting":3,"chroma_format":3,"bit_depth":12,)"
      R"("mdcv_primaries":[1000,1001,1002,1003,1004,1005],"mdcv_white_point":[65535,1],"mdcv_max_luminance":4294967295,)"
      R"("mdcv_min_luminance":7,"max_cll":65535,"max_fall":2,"has_hdr10plus":true,"has_dolby_vision":true,)"
      R"("dv_profile":8,"dv_level":255})");
  ovt_ColorDescription back{};
  REQUIRE(ovt_color_from_json(text.c_str(), &back) == OVT_OK);
  CHECK(image(back) == image(c));
  // An all-zero description is a valid image too.
  ovt_ColorDescription zero{};
  zero.struct_size = 44;
  const std::string zero_text = to_json(zero);
  CHECK(zero_text.find("\"mdcv_primaries\":[0,0,0,0,0,0]") != std::string::npos);
  REQUIRE(ovt_color_from_json(zero_text.c_str(), &back) == OVT_OK);
  CHECK(image(back) == image(zero));
}

TEST_CASE(
    "color_json (WI-1.514): missing keys are 0, unknown keys and empty arrays are accepted, numbers may be quoted",
    "[color][json][fast]") {
  ovt_ColorDescription c{};
  REQUIRE(ovt_color_from_json(
              R"({"transfer":"16","primaries_name":"BT.2020","mdcv_primaries":[],"extra":{"a":[1,{}]}})", &c) ==
          OVT_OK);
  CHECK(c.struct_size == 44);
  CHECK(c.transfer == 16);
  CHECK(c.primaries == 0);
  CHECK(c.max_cll == 0);
  CHECK(c.mdcv_primaries[2][1] == 0);
  // The `ovt info` subset of §12.2.1 reads as well.
  REQUIRE(ovt_color_from_json(R"({"primaries":9,"transfer":16,"matrix":9,"full_range":0,"max_cll":1000,"max_fall":400,)"
                              R"("mdcv_max_luminance":10000000,"has_hdr10plus":false,"has_dolby_vision":false})",
                              &c) == OVT_OK);
  CHECK(c.max_fall == 400);
  CHECK(c.mdcv_max_luminance == 10000000);
  CHECK(ovt_color_from_json("{}", &c) == OVT_OK);
  CHECK(c.struct_size == 44);
  CHECK(c.primaries == 0);
}

TEST_CASE("color_json AT2 (WI-1.514): a key of the wrong type or range is OVT_E_INVALID_ARG naming the key",
          "[color][json][fast]") {
  ovt_ColorDescription c{};
  const auto fails = [&c](const char* text, std::string_view key, std::string_view what) {
    std::memset(&c, 0xA5, sizeof c);
    const ovt_status st = ovt_color_from_json(text, &c);
    CHECK(st == OVT_E_INVALID_ARG);
    const std::string msg = last_error_message();
    INFO(text << " -> " << msg);
    CHECK(msg == "ovt_color_from_json: " + std::string(key) + ": " + std::string(what));
    CHECK(c.struct_size == 44);  // the output is zeroed except struct_size
    CHECK(c.primaries == 0);
    CHECK(c.max_cll == 0);
  };
  fails(R"({"transfer":"PQ"})", "transfer", "expected an integer");
  fails(R"({"transfer":16.5})", "transfer", "expected an integer");
  fails(R"({"transfer":true})", "transfer", "expected an integer");
  fails(R"({"transfer":256})", "transfer", "out of range");
  fails(R"({"transfer":-1})", "transfer", "out of range");
  fails(R"({"max_cll":65536})", "max_cll", "out of range");
  fails(R"({"mdcv_max_luminance":4294967296})", "mdcv_max_luminance", "out of range");
  fails(R"({"mdcv_max_luminance":"99999999999999999999999"})", "mdcv_max_luminance", "expected an integer");
  fails(R"({"has_hdr10plus":1})", "has_hdr10plus", "expected a boolean");
  fails(R"({"has_dolby_vision":"true"})", "has_dolby_vision", "expected a boolean");
  fails(R"({"mdcv_primaries":5})", "mdcv_primaries", "expected an array");
  fails(R"({"mdcv_primaries":[1,2,3]})", "mdcv_primaries", "expected 6 values");
  fails(R"({"mdcv_white_point":[1,2,3]})", "mdcv_white_point", "expected 2 values");
  fails(R"({"mdcv_white_point":[1,70000]})", "mdcv_white_point", "out of range");
  fails(R"({"mdcv_white_point":[1,"x"]})", "mdcv_white_point", "expected an integer");
  fails("[1,2]", "json", "expected an object");
  fails("{", "json", "not valid JSON");
  fails("", "json", "not valid JSON");
  fails(std::string(40, '[').c_str(), "json", "nested deeper than 32 levels");
  CHECK(ovt_color_from_json(nullptr, &c) == OVT_E_INVALID_ARG);
  CHECK(c.struct_size == 44);
  CHECK(ovt_color_from_json("{}", nullptr) == OVT_E_INVALID_ARG);
  ovt_Buffer out{nullptr, 0};
  CHECK(ovt_color_to_json(nullptr, &out) == OVT_E_INVALID_ARG);
  CHECK(out.data == nullptr);
  CHECK(ovt_color_to_json(&c, nullptr) == OVT_E_INVALID_ARG);
}

TEST_CASE("color_names AT3 (WI-1.514): the H.273 short names, unspecified and reserved, never NULL",
          "[color][json][fast]") {
  CHECK(std::string_view(ovt_color_primaries_name(1)) == "BT.709");
  CHECK(std::string_view(ovt_color_primaries_name(9)) == "BT.2020");
  CHECK(std::string_view(ovt_color_primaries_name(12)) == "P3-D65");
  CHECK(std::string_view(ovt_color_transfer_name(1)) == "BT.709");
  CHECK(std::string_view(ovt_color_transfer_name(16)) == "PQ");
  CHECK(std::string_view(ovt_color_transfer_name(18)) == "HLG");
  CHECK(std::string_view(ovt_color_matrix_name(1)) == "BT.709");
  CHECK(std::string_view(ovt_color_matrix_name(9)) == "BT.2020-NCL");
  CHECK(std::string_view(ovt_color_matrix_name(14)) == "ICtCp");
  CHECK(std::string_view(ovt_color_matrix_name(12)) == "Chroma-derived NCL");
  // H.273 (07/2024) Table 4 additions.
  CHECK(std::string_view(ovt_color_matrix_name(15)) == "IPT-C2");
  CHECK(std::string_view(ovt_color_matrix_name(16)) == "YCgCo-Re");
  CHECK(std::string_view(ovt_color_matrix_name(17)) == "YCgCo-Ro");
  CHECK(std::string_view(ovt_color_matrix_name(18)) == "reserved");
  CHECK(std::string_view(ovt_color_primaries_name(2)) == "unspecified");
  CHECK(std::string_view(ovt_color_transfer_name(2)) == "unspecified");
  CHECK(std::string_view(ovt_color_matrix_name(2)) == "unspecified");
  CHECK(std::string_view(ovt_color_primaries_name(200)) == "reserved");
  CHECK(std::string_view(ovt_color_transfer_name(200)) == "reserved");
  CHECK(std::string_view(ovt_color_matrix_name(200)) == "reserved");
  CHECK(std::string_view(ovt_color_primaries_name(0)) == "reserved");
  CHECK(std::string_view(ovt_color_matrix_name(0)) == "Identity");
  for (int code = 0; code < 256; ++code) {
    const auto c = static_cast<uint8_t>(code);
    REQUIRE(ovt_color_primaries_name(c) != nullptr);
    REQUIRE(ovt_color_transfer_name(c) != nullptr);
    REQUIRE(ovt_color_matrix_name(c) != nullptr);
    CHECK(std::string_view(ovt_color_primaries_name(c)) == std::string_view(ovt_color_primaries_name(c)));  // stable
  }
}
