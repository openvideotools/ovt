// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.172: the colour of the pictures ovt/decode.h hands out (chapter 07 §7.6.3 "Filling ovt_ColorDescription"): the
// §7.6.3 merge of core/src/color/merge.cpp (frame side data > codec context > container > VUI, DEC-HDR-0001) and the
// acceptance tests over the synthetic HDR fixtures of core/tests/data/hdr (make_hdr_fixtures.sh). Acceptance test 2
// (Dolby Vision 8.1) and 3 (colr against the VUI) use hdr_pq.mp4 with a dvvC box added, or its colr rewritten, in
// memory. SPEC-ASSUMPTION(#1081): the corpus assets hdr_hdr10plus_dv81 (manual download) and
// syn_h265_main10_pq_hdr_mismatch (MP4Box) are replaced by these in-memory variants.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "color/merge.hpp"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/abi/playback_decoder_v1.h"
#include "ovt/color.h"
#include "ovt/container.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/log.h"
#include "ovt/status.h"

namespace {

using Bytes = std::vector<uint8_t>;
using ovt::color::merge_color;

const std::filesystem::path kHdrDir = std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/hdr";

Bytes read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  return Bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

ovt_ColorDescription described(uint8_t primaries, uint8_t transfer, uint8_t matrix) {
  ovt_ColorDescription c{};
  c.struct_size = sizeof(ovt_ColorDescription);
  c.primaries = primaries;
  c.transfer = transfer;
  c.matrix = matrix;
  return c;
}

// ---- ISOBMFF edits of hdr_pq.mp4 (moov after mdat, so no chunk offset moves) ------------------------------------

uint32_t be32(const Bytes& b, size_t at) {
  REQUIRE(at + 4 <= b.size());
  return (uint32_t{b[at]} << 24U) | (uint32_t{b[at + 1]} << 16U) | (uint32_t{b[at + 2]} << 8U) | uint32_t{b[at + 3]};
}

void put_be32(Bytes& b, size_t at, uint32_t v) {
  for (size_t i = 0; i < 4; ++i) {
    b[at + i] = static_cast<uint8_t>(v >> (24U - (8U * i)));
  }
}

// The offset of the first box of `type` among the boxes in [begin, end); REQUIREs that it exists.
size_t child(const Bytes& b, size_t begin, size_t end, std::string_view type) {
  for (size_t at = begin; at + 8 <= end;) {
    const uint32_t size = be32(b, at);
    REQUIRE(size >= 8);
    if (std::string_view(reinterpret_cast<const char*>(&b[at + 4]), 4) ==
        type) {  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      return at;
    }
    at += size;
  }
  FAIL("no " << type << " box");
  return 0;
}

// hdr_pq.mp4 with a 24-byte dvvC (DOVIDecoderConfigurationRecord: version 1.0, profile 8, level `level`, RPU and BL
// present, bl_signal_compatibility_id 1 = HDR10) appended to its hvc1 sample entry: a Dolby Vision 8.1 track.
Bytes with_dvvc(Bytes b, uint8_t level) {
  std::vector<size_t> path;  // moov, trak, mdia, minf, stbl, stsd, hvc1
  path.push_back(child(b, 0, b.size(), "moov"));
  for (const std::string_view type : {"trak", "mdia", "minf", "stbl"}) {
    path.push_back(child(b, path.back() + 8, path.back() + be32(b, path.back()), type));
  }
  path.push_back(child(b, path.back() + 8, path.back() + be32(b, path.back()), "stsd"));
  path.push_back(child(b, path.back() + 16, path.back() + be32(b, path.back()), "hvc1"));       // FullBox + entry_count
  const auto bits = static_cast<uint16_t>((8U << 9U) | (uint32_t{level} << 3U) | 0x4U | 0x1U);  // rpu, bl
  Bytes dvvc(32, 0);  // size, 'dvvC', the record and its 16 reserved bytes
  dvvc[3] = 32;
  const std::string_view type = "dvvC";
  std::copy(type.begin(), type.end(), dvvc.begin() + 4);
  dvvc[8] = 1;  // dv_version_major
  dvvc[10] = static_cast<uint8_t>(bits >> 8U);
  dvvc[11] = static_cast<uint8_t>(bits & 0xFFU);
  dvvc[12] = 0x10;  // dv_bl_signal_compatibility_id 1 (HDR10)
  const size_t end_of_entry = path.back() + be32(b, path.back());
  b.insert(b.begin() + static_cast<std::ptrdiff_t>(end_of_entry), dvvc.begin(), dvvc.end());
  for (const size_t box : path) {
    put_be32(b, box, be32(b, box) + static_cast<uint32_t>(dvvc.size()));
  }
  return b;
}

// hdr_pq.mp4 whose colr nclx says BT.709 / BT.709 / BT.709 while the SPS VUI keeps BT.2020 / PQ / BT.2020-NCL: the
// colr-vs-VUI conflict of syn_h265_main10_pq_hdr_mismatch (chapter 14 §14.2 recipe 23).
Bytes with_bt709_colr(Bytes b) {
  const std::string_view nclx = "colrnclx";
  const auto it = std::search(b.begin(), b.end(), nclx.begin(), nclx.end());
  REQUIRE(it != b.end());
  const auto at = static_cast<size_t>(std::distance(b.begin(), it)) + nclx.size();
  REQUIRE(be32(b, at) == 0x00090010U);  // primaries 9, transfer 16
  for (const size_t i : {at + 1, at + 3, at + 5}) {
    b[i] = 1;
  }
  return b;
}

// ---- decoding ----------------------------------------------------------------------------------------------------

// The colour of every picture of `bytes` (the sniffer's `name` hint) and the log lines ovt/decode.h wrote meanwhile.
struct Decoded {
  std::vector<ovt_ColorDescription> colors;
  std::vector<std::string> log;
};

struct LogCapture {
  std::mutex m;
  std::vector<std::string> lines;
  static void sink(int /*level*/, const char* /*module*/, const char* msg, void* user) {
    auto* self = static_cast<LogCapture*>(user);
    const std::lock_guard<std::mutex> lock(self->m);
    self->lines.emplace_back(msg);
  }
};

Decoded decode(const Bytes& bytes, const std::string& name) {
  LogCapture capture;
  ovt_set_logger(&LogCapture::sink, &capture);
  ovt_File memory;
  memory.file = std::make_unique<ovt::io::MemoryFile>(bytes, name);
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  ovt_Decoder* dec = nullptr;
  Decoded out;
  REQUIRE(ovt_container_open(&memory, &container) == OVT_OK);
  REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
  ovt_Buffer index{nullptr, 0};
  REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
  delete[] index.data;  // NOLINT(cppcoreguidelines-owning-memory): the module objects link without ovt_buffer_free
  REQUIRE(ovt_decoder_open(stream, OVT_PLAYBACK_SOFTWARE, &dec) == OVT_OK);
  for (;;) {
    ovt_Picture* pic = nullptr;
    REQUIRE(ovt_decoder_next(dec, &pic) == OVT_OK);
    if (pic == nullptr) {
      break;
    }
    out.colors.push_back(pic->color);
    ovt_picture_release(pic);
  }
  ovt_decoder_close(dec);
  ovt_stream_close(stream);
  ovt_container_close(container);
  ovt_set_logger(nullptr, nullptr);
  out.log = capture.lines;
  return out;
}

size_t count_code(const Decoded& d, std::string_view code) {
  return static_cast<size_t>(std::count_if(d.log.begin(), d.log.end(),
                                           [&](const std::string& l) { return l.find(code) != std::string::npos; }));
}

// Acceptance test 1's mastering display (x265 G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)
// L(10000000,1), stored R, G, B) and the max-cll=1000,400 of the fixtures.
void check_hdr10(const ovt_ColorDescription& c) {
  CHECK(c.struct_size == sizeof(ovt_ColorDescription));
  CHECK(c.primaries == 9);
  CHECK(c.transfer == 16);
  CHECK(c.matrix == 9);
  CHECK(c.full_range == 0);
  CHECK(c.chroma_format == 1);
  CHECK(c.bit_depth == 10);
  const std::array<std::array<uint16_t, 2>, 3> want{{{34000, 16000}, {13250, 34500}, {7500, 3000}}};
  for (size_t i = 0; i < 3; ++i) {
    CAPTURE(i);
    CHECK(c.mdcv_primaries[i][0] == want.at(i)[0]);  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
    CHECK(c.mdcv_primaries[i][1] == want.at(i)[1]);  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
  }
  CHECK(c.mdcv_white_point[0] == 15635);
  CHECK(c.mdcv_white_point[1] == 16450);
  CHECK(c.mdcv_max_luminance == 10000000);
  CHECK(c.mdcv_min_luminance == 1);
  CHECK(c.max_cll == 1000);
  CHECK(c.max_fall == 400);
  CHECK(c.has_hdr10plus == 0);
}

}  // namespace

// ---- the merge ---------------------------------------------------------------------------------------------------

TEST_CASE("merge_color: decoded > container > VUI for the colour triple", "[decode][color][fast]") {
  const ovt_ColorDescription vui = described(9, 18, 9);
  const ovt_ColorDescription box = described(12, 16, 2);
  SECTION("the decoder's specified codes win, and a differing container is DEC-HDR-0001") {
    const auto r = merge_color(described(9, 16, 9), {&box, &vui});
    CHECK(r.color.primaries == 9);
    CHECK(r.color.transfer == 16);
    CHECK(r.color.matrix == 9);
    CHECK(r.conflict ==
          "colour signalling differs between container (primaries 12, transfer 16, matrix 2) and bitstream "
          "(primaries 9, transfer 16, matrix 9)");
  }
  SECTION("unspecified decoded codes come from the container, then the VUI") {
    const auto r = merge_color(described(2, 2, 2), {&box, &vui});
    CHECK(r.color.primaries == 12);
    CHECK(r.color.transfer == 16);
    CHECK(r.color.matrix == 9);  // the container's matrix is unspecified
    // The bitstream side is the VUI here: primaries 9 against the container's 12.
    CHECK(!r.conflict.empty());
  }
  SECTION("agreeing or unspecified codes are no conflict; no container, no conflict") {
    CHECK(merge_color(described(12, 16, 9), {&box, &vui}).conflict.empty());
    CHECK(merge_color(described(1, 1, 1), {nullptr, &vui}).conflict.empty());
    CHECK(merge_color(described(1, 1, 1), {}).color.primaries == 1);
  }
  SECTION("matrix 0 is Identity (GBR), not unspecified: kept, and a differing container is a conflict") {
    const ovt_ColorDescription bt709 = described(1, 1, 1);
    const auto r = merge_color(described(1, 1, 0), {&bt709, nullptr});
    CHECK(r.color.matrix == 0);
    CHECK(r.conflict ==
          "colour signalling differs between container (primaries 1, transfer 1, matrix 1) and bitstream "
          "(primaries 1, transfer 1, matrix 0)");
    // Primaries and transfer 0 are reserved: they say nothing and are filled from the container.
    const auto filled = merge_color(described(0, 0, 2), {&bt709, nullptr});
    CHECK(filled.color.primaries == 1);
    CHECK(filled.color.transfer == 1);
    CHECK(filled.color.matrix == 1);
    CHECK(filled.conflict.empty());
  }
  SECTION("full_range follows the source of the triple") {
    ovt_ColorDescription full = described(2, 2, 2);
    full.full_range = 0;
    ovt_ColorDescription jpeg = described(1, 13, 1);
    jpeg.full_range = 1;
    CHECK(merge_color(full, {&jpeg, nullptr}).color.full_range == 1);
    CHECK(merge_color(described(1, 1, 1), {&jpeg, nullptr}).color.full_range == 0);
  }
}

TEST_CASE("merge_color: static and dynamic HDR metadata", "[decode][color][fast]") {
  ovt_ColorDescription decoded = described(9, 16, 9);
  decoded.chroma_format = 1;
  decoded.bit_depth = 10;
  ovt_ColorDescription box = described(9, 16, 9);
  box.mdcv_primaries[0][0] = 35400;  // P3 red, as an mdcv box would carry it
  box.mdcv_max_luminance = 40000000;
  box.max_cll = 4000;
  box.max_fall = 1000;
  box.chroma_siting = 3;
  SECTION("container mdcv / clli fill a picture without SEI") {
    const auto r = merge_color(decoded, {&box, nullptr});
    CHECK(r.color.mdcv_primaries[0][0] == 35400);
    CHECK(r.color.mdcv_max_luminance == 40000000);
    CHECK(r.color.max_cll == 4000);
    CHECK(r.color.max_fall == 1000);
    CHECK(r.color.chroma_siting == 3);
    CHECK(r.color.bit_depth == 10);
  }
  SECTION("the frame's side data wins over the container's") {
    decoded.mdcv_primaries[0][0] = 34000;
    decoded.mdcv_max_luminance = 10000000;
    decoded.max_cll = 1000;
    decoded.chroma_siting = 1;
    const auto r = merge_color(decoded, {&box, nullptr});
    CHECK(r.color.mdcv_primaries[0][0] == 34000);
    CHECK(r.color.mdcv_max_luminance == 10000000);
    CHECK(r.color.max_cll == 1000);
    CHECK(r.color.max_fall == 0);  // the group comes from one source
    CHECK(r.color.chroma_siting == 1);
  }
  SECTION("Dolby Vision: the configuration record's profile wins over an RPU-only finding") {
    decoded.has_dolby_vision = 1;  // RPU side data, no record: profile 0
    box.has_dolby_vision = 1;
    box.dv_profile = 8;
    box.dv_level = 6;
    const auto r = merge_color(decoded, {&box, nullptr});
    CHECK(r.color.has_dolby_vision == 1);
    CHECK(r.color.dv_profile == 8);
    CHECK(r.color.dv_level == 6);
    CHECK(merge_color(decoded, {}).color.dv_profile == 0);
    CHECK(merge_color(decoded, {}).color.has_dolby_vision == 1);
  }
  SECTION("HDR10+ from any source") {
    box.has_hdr10plus = 1;
    CHECK(merge_color(decoded, {&box, nullptr}).color.has_hdr10plus == 1);
    CHECK(merge_color(decoded, {}).color.has_hdr10plus == 0);
  }
}

// ---- acceptance tests over ovt/decode.h --------------------------------------------------------------------------

TEST_CASE("ovt_decoder colour: AT1 MDCV and CLL of the x265 PQ fixture, R, G, B order",
          "[decode][color][fast][third_party]") {
  const char* name = GENERATE("hdr_pq.265", "hdr_pq.mp4");
  CAPTURE(name);
  const Decoded d = decode(read_file(kHdrDir / name), name);
  REQUIRE(d.colors.size() == 3);
  for (const ovt_ColorDescription& c : d.colors) {
    check_hdr10(c);
    CHECK(c.has_dolby_vision == 0);
  }
  CHECK(count_code(d, "DEC-HDR-0001") == 0);
}

TEST_CASE("ovt_decoder colour: AT2 Dolby Vision 8.1 profile and level from dvvC",
          "[decode][color][fast][third_party]") {
  const uint8_t level = GENERATE(uint8_t{4}, uint8_t{9});
  CAPTURE(level);
  const Decoded d = decode(with_dvvc(read_file(kHdrDir / "hdr_pq.mp4"), level), "dv81.mp4");
  REQUIRE(d.colors.size() == 3);
  for (const ovt_ColorDescription& c : d.colors) {
    CHECK(c.has_dolby_vision == 1);
    CHECK(c.dv_profile == 8);
    CHECK(c.dv_level == level);
    check_hdr10(c);  // 8.1 is the HDR10-compatible base layer: its static metadata stays
  }
}

TEST_CASE("ovt_decoder colour: AT3 colr against the VUI is DEC-HDR-0001 and the bitstream value wins",
          "[decode][color][fast][third_party]") {
  const Decoded d = decode(with_bt709_colr(read_file(kHdrDir / "hdr_pq.mp4")), "mismatch.mp4");
  REQUIRE(d.colors.size() == 3);
  for (const ovt_ColorDescription& c : d.colors) {
    check_hdr10(c);  // BT.2020 / PQ of the SPS VUI, not the colr's BT.709
  }
  REQUIRE(count_code(d, "DEC-HDR-0001") == 1);  // once per decoder
  const auto line = std::find_if(d.log.begin(), d.log.end(),
                                 [](const std::string& l) { return l.find("DEC-HDR-0001") != std::string::npos; });
  CHECK(line->find("container (primaries 1, transfer 1, matrix 1) and bitstream (primaries 9, transfer 16, "
                   "matrix 9)") != std::string::npos);
}
