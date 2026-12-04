// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Diagnostics on corrupted copies (chapter 14 WI-1.572 acceptance test 2, part d). The first SPS (H.264, H.265) or
// sequence header OBU (AV1) of a committed seed stream is cut to half its bytes, the way `tools/corrupt.py
// --truncate-nal sps --keep-bytes <half>` (H.26x) and `--codec av1 --truncate-obu 1` (AV1: half the payload, obu_size
// rewritten) cut it. Then:
// - at the C boundary (chapter 12 §12.3.1 rule 8, the guard every exception-converting entry point uses) the
//   parser's ParseError on the cut unit becomes OVT_E_CORRUPT, with ovt_last_error() carrying the Diagnostic code
//   and a span inside the unit;
// - the stream is still indexed (chapter 7 §7.2.4: the unit gets the Diagnostic, indexing continues with the next
//   unit) and the units after the cut one have their trees.
// SPEC-ASSUMPTION(#982): the AT2 code pattern SYN-H26[45]-dddd|SYN-AV1-dddd holds for H.265, whose truncated SPS is
// SYN-H265-0003 (table 7.9); H.264 and AV1 have no such code, so their cut unit keeps the BitReader's BR-0001
// (§7.2.4: a ParseError keeps its own code). ovt_stream_unit_syntax() returns OVT_OK with the partial tree and its
// Error Diagnostic, as the CLI and the GUI expect.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <regex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "api/last_error.hpp"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/cxx/bitreader.hpp"
#include "ovt/cxx/syntax/av1/obu_header.hpp"
#include "ovt/cxx/syntax/av1/sequence_header.hpp"
#include "ovt/cxx/syntax/h264/nal_header.hpp"
#include "ovt/cxx/syntax/h264/sps.hpp"
#include "ovt/cxx/syntax/h265/nal_header.hpp"
#include "ovt/cxx/syntax/h265/sps.hpp"
#include "ovt/cxx/syntax/syntax_builder.hpp"
#include "ovt/index.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace {

namespace fb = ovt::fb;
using Bytes = std::vector<uint8_t>;

// A committed seed of the index_builder fuzz target without its selector byte.
Bytes seed(std::string_view name) {
  std::ifstream in(std::filesystem::path(OVT_INDEX_BUILDER_SEEDS) / name, std::ios::binary);
  REQUIRE(in.good());
  Bytes b{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  REQUIRE(b.size() > 1);
  b.erase(b.begin());
  return b;
}

// Cuts the first NAL unit of `type` of an Annex B stream to half its bytes (NAL header included), as
// `corrupt.py --truncate-nal <type> --keep-bytes <half>` does. Returns the kept byte count.
size_t truncate_nal(Bytes& s, bool h265, unsigned type) {
  for (size_t i = 0; i + 3 < s.size(); ++i) {
    if (s[i] != 0 || s[i + 1] != 0 || s[i + 2] != 1) {
      continue;
    }
    const size_t start = i + 3;
    const unsigned t = h265 ? (s[start] >> 1U) & 0x3FU : s[start] & 0x1FU;
    size_t end = start;
    while (end + 2 < s.size() && (s[end] != 0 || s[end + 1] != 0 || s[end + 2] > 1)) {
      ++end;
    }
    if (end + 2 >= s.size()) {
      end = s.size();
    }
    if (t == type) {
      const size_t keep = (end - start) / 2;
      s.erase(s.begin() + static_cast<std::ptrdiff_t>(start + keep), s.begin() + static_cast<std::ptrdiff_t>(end));
      return keep;
    }
    i = end - 1;
  }
  FAIL("no NAL unit of type " << type);
  return 0;
}

// Cuts the payload of the first sequence header OBU of a Section 5 stream to half and rewrites its obu_size, as
// `corrupt.py --codec av1 --truncate-obu 1` does. Every OBU of the seed has a one-byte obu_size.
size_t truncate_sequence_header(Bytes& s) {
  size_t i = 0;
  while (i + 1 < s.size()) {
    const unsigned type = (s[i] >> 3U) & 0xFU;
    const size_t header = (s[i] & 0x04U) != 0 ? 2 : 1;
    REQUIRE((s[i] & 0x02U) != 0);           // obu_has_size_field
    REQUIRE((s[i + header] & 0x80U) == 0);  // one-byte leb128
    const size_t size = s[i + header];
    const size_t payload = i + header + 1;
    if (type == 1) {
      const size_t keep = size / 2;
      s[i + header] = static_cast<uint8_t>(keep);
      s.erase(s.begin() + static_cast<std::ptrdiff_t>(payload + keep),
              s.begin() + static_cast<std::ptrdiff_t>(payload + size));
      return keep;
    }
    i = payload + size;
  }
  FAIL("no sequence header OBU");
  return 0;
}

struct Opened {
  Opened(std::span<const uint8_t> bytes, const std::string& name) {
    file.file = std::make_unique<ovt::io::MemoryFile>(bytes, name);
    REQUIRE(ovt_container_open(&file, &container) == OVT_OK);
    REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
  }
  ~Opened() {
    ovt_stream_close(stream);
    ovt_container_close(container);
  }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  Opened(Opened&&) = delete;
  Opened& operator=(Opened&&) = delete;

  ovt_File file{};
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
};

// The module objects are linked, not the shared library that exports ovt_buffer_free(): a caller-owned buffer is a
// new[] array (core/src/api/buffer.cpp), released here the way ovt_buffer_free() does.
Bytes take(ovt_Buffer buf) {
  const std::unique_ptr<const uint8_t[]> owner(buf.data);  // NOLINT(*-avoid-c-arrays)
  const std::span<const uint8_t> bytes(buf.data, buf.size);
  return {bytes.begin(), bytes.end()};
}

// The parser of the cut unit's RBSP (NAL header or OBU header included), run behind the C boundary guard.
ovt_status parse_at_boundary(int codec, std::span<const uint8_t> rbsp) {
  return ovt::api::guarded("syntax", [&] {
    ovt::BitReader br(rbsp);
    ovt::syntax::SyntaxBuilder b(br);
    if (codec == 264) {
      (void)ovt::syntax::h264::parse_nal_header(br, b);
      (void)ovt::syntax::h264::parse_sps(br, b);
    } else if (codec == 265) {
      const auto h = ovt::syntax::h265::parse_nal_header(br, b);
      (void)ovt::syntax::h265::parse_sps(br, b, h.nuh_layer_id);
    } else {
      (void)ovt::syntax::av1::parse_obu_header(br, b);
      (void)ovt::syntax::av1::parse_sequence_header(br, b);
    }
    return OVT_OK;
  });
}

}  // namespace

TEST_CASE("syntax: a half-truncated SPS gives OVT_E_CORRUPT and parsing continues (WI-1.572 AT2)",
          "[syntax][corrupt][fast]") {
  struct Case {
    const char* seed;
    const char* name;
    int codec;  // 264, 265, 1 (AV1)
    unsigned type;
    const char* code;
  };
  const Case c = GENERATE(Case{"seed_s_h264_baseline.bin", "cut.264", 264, 7, "BR-0001"},
                          Case{"seed_s_h265_main_bframes.bin", "cut.265", 265, 33, "SYN-H265-0003"},
                          Case{"seed_s_av1_aom_420.bin", "cut.obu", 1, 1, "BR-0001"});
  INFO(c.seed);
  Bytes s = seed(c.seed);
  const size_t kept = c.codec == 1 ? truncate_sequence_header(s) : truncate_nal(s, c.codec == 265, c.type);
  REQUIRE(kept > 0);

  Opened o(s, c.name);
  ovt_Buffer buf{nullptr, 0};
  REQUIRE(ovt_stream_build_index(o.stream, nullptr, &buf) == OVT_OK);
  const Bytes index_bytes = take(buf);
  const fb::StreamIndex& index = *flatbuffers::GetRoot<fb::StreamIndex>(index_bytes.data());
  REQUIRE(index.units() != nullptr);
  uint32_t cut = index.units()->size();
  for (uint32_t u = 0; u < index.units()->size() && cut == index.units()->size(); ++u) {
    cut = index.units()->Get(u)->type() == c.type ? u : cut;
  }
  REQUIRE(cut + 1 < index.units()->size());
  const fb::Unit& unit = *index.units()->Get(cut);
  // The unit as the parser reads it: the RBSP for H.26x, the OBU as stored for AV1 (which has no RBSP buffer).
  ovt_Buffer unit_buf{nullptr, 0};
  const bool av1 = c.codec == 1;
  REQUIRE(ovt_stream_unit_bytes(o.stream, cut, av1 ? &unit_buf : nullptr, av1 ? nullptr : &unit_buf) == OVT_OK);
  const Bytes rbsp = take(unit_buf);
  REQUIRE_FALSE(rbsp.empty());
  const uint64_t unit_bits = rbsp.size() * 8;

  // At the C boundary: OVT_E_CORRUPT, the Diagnostic in ovt_last_error() with its span inside the unit.
  REQUIRE(parse_at_boundary(c.codec, rbsp) == OVT_E_CORRUPT);
  const ovt_Buffer last = ovt_last_error();
  REQUIRE(last.data != nullptr);
  const auto* d = flatbuffers::GetRoot<fb::Diagnostic>(last.data);
  REQUIRE(d->code() != nullptr);
  CHECK(d->code()->str() == c.code);
  CHECK(d->severity() == fb::Severity::Error);
  REQUIRE(d->span() != nullptr);
  CHECK(d->span()->bit_offset() + d->span()->bit_length() <= unit_bits);
  if (c.codec == 265) {
    CHECK(std::regex_match(d->code()->str(), std::regex(R"(SYN-(H26[45]|AV1)-\d{4})")));
    REQUIRE(d->message() != nullptr);
    CHECK(d->message()->str().starts_with("truncated or malformed SPS (parse error at bit "));
  }

  // In the index: the same Diagnostic on the unit, and indexing went on.
  REQUIRE(unit.diagnostics() != nullptr);
  REQUIRE(unit.diagnostics()->size() == 1);
  const fb::Diagnostic& in_index = *unit.diagnostics()->Get(0);
  CHECK(in_index.code()->str() == c.code);
  REQUIRE(in_index.span() != nullptr);
  CHECK(in_index.span()->bit_offset() == d->span()->bit_offset());
  // ovt_stream_unit_syntax gives the partial tree of the cut unit and the tree of the next one.
  for (const uint32_t u : {cut, cut + 1}) {
    INFO("unit " << u);
    ovt_Buffer tree{nullptr, 0};
    CHECK(ovt_stream_unit_syntax(o.stream, u, &tree) == OVT_OK);
    const Bytes got = take(tree);
    CHECK_FALSE(got.empty());
  }
  CHECK(index.frames() != nullptr);
}
