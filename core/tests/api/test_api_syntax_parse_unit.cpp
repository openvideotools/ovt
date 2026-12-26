// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_syntax_parse_unit and ovt_file_open_memory (chapter 12 §12.3.8, §12.3.6; WI-1.513, #1362, #1615): acceptance
// tests 1 (an SPS without context), 2 (equivalence with ovt_stream_unit_syntax over every unit of the fixtures, a
// slice with the parameter sets only, a slice whose PPS the context lacks), 3 (the 64 MiB / 4 096-unit limits) and
// 4 (a memory file indexes like the file it was read from).
// SPEC-ASSUMPTION(#1615): the context is raw framed units; the equivalence uses the units reparse_unit_syntax()
// replays (ovt::index::replay_units).

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "index/lazy_syntax.h"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/cxx/model/canonical.hpp"
#include "ovt/cxx/model/schema_id.hpp"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"
#include "ovt/syntax.h"
#include "ovt_model_generated.h"
#include "test_support/corpus.h"

namespace {

namespace fb = ovt::fb;
using Bytes = std::vector<uint8_t>;

constexpr size_t kMiB = size_t{1} << 20U;

Bytes read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  return Bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::filesystem::path fixture(std::string_view name) {
  return std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/container_stream" / name;
}

// The module objects are linked without ovt_buffer_free(): a caller-owned buffer is a new[] array
// (core/src/api/buffer.cpp).
Bytes take(ovt_Buffer& buf) {
  const std::unique_ptr<const uint8_t[]> owner(buf.data);  // NOLINT(*-avoid-c-arrays)
  Bytes out;
  if (buf.data != nullptr) {
    out.assign(buf.data, buf.data + buf.size);
  }
  buf = ovt_Buffer{nullptr, 0};
  return out;
}

std::string last_error_code() {
  const ovt_Buffer b = ovt_last_error();
  if (b.data == nullptr) {
    return "";
  }
  const auto* d = flatbuffers::GetRoot<fb::Diagnostic>(b.data);
  return d->code() == nullptr ? "" : d->code()->str();
}

std::string last_error_message() {
  const ovt_Buffer b = ovt_last_error();
  if (b.data == nullptr) {
    return "";
  }
  const auto* d = flatbuffers::GetRoot<fb::Diagnostic>(b.data);
  return d->message() == nullptr ? "" : d->message()->str();
}

// A raw stream opened through the C API over an in-memory file, with its index built.
struct Indexed {
  Indexed(Bytes bytes, const std::string& name) : data(std::move(bytes)) {
    file.file = std::make_unique<ovt::io::MemoryFile>(data, name);
    REQUIRE(ovt_container_open(&file, &container) == OVT_OK);
    REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_stream_build_index(stream, nullptr, &buf) == OVT_OK);
    index = take(buf);
  }
  ~Indexed() {
    ovt_stream_close(stream);
    ovt_container_close(container);
  }
  Indexed(const Indexed&) = delete;
  Indexed& operator=(const Indexed&) = delete;
  Indexed(Indexed&&) = delete;
  Indexed& operator=(Indexed&&) = delete;

  [[nodiscard]] const fb::StreamIndex& root() const { return *flatbuffers::GetRoot<fb::StreamIndex>(index.data()); }
  [[nodiscard]] const fb::Unit& unit(uint32_t i) const { return *root().units()->Get(i); }
  // The unit's bytes as they lie in the stream: with its start code / obu_size (`framed`) or the bare unit.
  [[nodiscard]] Bytes bytes_of(uint32_t i, bool framed) const {
    const fb::Unit& u = unit(i);
    const uint64_t begin = framed && u.prefix_span() != nullptr ? u.prefix_span()->offset() : u.file_span()->offset();
    const uint64_t end = u.file_span()->offset() + u.file_span()->length();
    return Bytes(data.begin() + static_cast<std::ptrdiff_t>(begin), data.begin() + static_cast<std::ptrdiff_t>(end));
  }
  // The context the index itself replays for unit `i`: those units, framed, concatenated.
  [[nodiscard]] Bytes context_of(uint32_t i) const {
    Bytes out;
    for (const uint32_t u : ovt::index::replay_units(root(), i)) {
      const Bytes b = bytes_of(u, true);
      out.insert(out.end(), b.begin(), b.end());
    }
    return out;
  }
  [[nodiscard]] Bytes stream_syntax(uint32_t i) const {
    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_stream_unit_syntax(stream, i, &buf) == OVT_OK);
    return take(buf);
  }

  Bytes data;
  ovt_File file;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  Bytes index;
};

ovt_status parse(fb::Codec codec, const Bytes& unit, bool has_prefix, const Bytes& context, Bytes& out) {
  ovt_Buffer buf{nullptr, 0};
  const ovt_status st = ovt_syntax_parse_unit(static_cast<uint8_t>(codec), unit.data(), unit.size(), has_prefix ? 1 : 0,
                                              context.empty() ? nullptr : context.data(), context.size(), &buf);
  out = take(buf);
  return st;
}

// The first VCL unit of frame `f` (a frame's unit list starts with the AUD / SEI / parameter sets before it).
uint32_t first_slice(const fb::StreamIndex& index, uint32_t f) {
  for (const uint32_t u : *index.frames()->Get(f)->units()) {
    const unsigned type = index.units()->Get(u)->type();
    if ((type >= 1 && type <= 5) || type == 20 || type == 21) {
      return u;
    }
  }
  FAIL("frame without a VCL unit");
  return 0;
}

// Acceptance test 2 over one fixture: every unit, with the index's own context, both framings.
void check_equivalence(const Bytes& bytes, const std::string& name, fb::Codec codec) {
  const Indexed x(bytes, name);
  const uint32_t count = x.root().units()->size();
  REQUIRE(count > 0);
  size_t trees = 0;
  for (uint32_t i = 0; i < count; ++i) {
    CAPTURE(name, i, x.unit(i).type());
    const Bytes want = x.stream_syntax(i);
    const Bytes context = x.context_of(i);
    Bytes got;
    const ovt_status st = parse(codec, x.bytes_of(i, true), true, context, got);
    CAPTURE(last_error_code(), last_error_message(), context.size());
    REQUIRE(st == OVT_OK);
    CHECK(got == want);
    if (codec != fb::Codec::AV1) {  // a bare NAL unit (has_prefix = 0) gives the same tree
      Bytes bare;
      REQUIRE(parse(codec, x.bytes_of(i, false), false, context, bare) == OVT_OK);
      CHECK(bare == want);
    }
    trees += want.empty() ? size_t{0} : size_t{1};
  }
  CHECK(trees > 0);
}

}  // namespace

TEST_CASE("syntax_parse_unit AT1 (WI-1.513): an SPS with its start code and no context equals the stream's tree",
          "[api][syntax][fast]") {
  const Indexed x(read_file(fixture("h264_4gop.264")), "h264_4gop.264");
  const fb::StreamIndex& index = x.root();
  REQUIRE(index.parameter_sets() != nullptr);
  bool seen_sps = false;
  for (const fb::Unit* ps : *index.parameter_sets()) {
    if (ps->type() != 7) {  // SPS
      continue;
    }
    seen_sps = true;
    Bytes got;
    REQUIRE(parse(fb::Codec::H264, x.bytes_of(ps->index(), true), true, {}, got) == OVT_OK);
    CHECK_FALSE(got.empty());
    CHECK(got == x.stream_syntax(ps->index()));
  }
  CHECK(seen_sps);
  // A slice NAL without context: OVT_E_INVALID_ARG, and the last error says why.
  const fb::Unit& slice = x.unit(first_slice(index, 0));
  Bytes out;
  CAPTURE(slice.index(), slice.type(), x.bytes_of(slice.index(), true).size());
  CHECK(parse(fb::Codec::H264, x.bytes_of(slice.index(), true), true, {}, out) == OVT_E_INVALID_ARG);
  CHECK(out.empty());
  CHECK(last_error_message().find("context") != std::string::npos);
}

TEST_CASE("syntax_parse_unit AT1 (WI-1.513): the SPS of syn_h264_gop60_1080p", "[api][syntax][fast][needs-corpus]") {
  // The entry's primary file is its MP4 (recipe 26, generate.py "mp4"); the Annex B stream lies next to it, as in
  // test_syntax_h264_sps_pps.cpp. An MP4's SPS carries a length prefix, which is not Annex B framed
  // (OVT_E_INVALID_ARG).
  const std::filesystem::path path =
      ovt::test::corpus_or_skip("syn_h264_gop60_1080p").parent_path() / "syn_h264_gop60_1080p.264";
  REQUIRE(std::filesystem::is_regular_file(path));
  const Indexed x(read_file(path), "syn_h264_gop60_1080p.264");
  const fb::Unit* sps = nullptr;
  for (const fb::Unit* ps : *x.root().parameter_sets()) {
    if (ps->type() == 7) {
      sps = ps;
      break;
    }
  }
  REQUIRE(sps != nullptr);
  Bytes got;
  REQUIRE(parse(fb::Codec::H264, x.bytes_of(sps->index(), true), true, {}, got) == OVT_OK);
  CHECK(got == x.stream_syntax(sps->index()));
}

TEST_CASE("syntax_parse_unit AT2 (WI-1.513): equals ovt_stream_unit_syntax over every unit of the fixtures",
          "[api][syntax][fast]") {
  check_equivalence(read_file(fixture("hevc.265")), "hevc.265", fb::Codec::H265);
  check_equivalence(read_file(fixture("h264_4gop.264")), "h264_4gop.264", fb::Codec::H264);
  check_equivalence(read_file(fixture("av1.ivf")), "av1.ivf", fb::Codec::AV1);
}

TEST_CASE("syntax_parse_unit AT2 (WI-1.513): a slice with the parameter sets only, and with its PPS missing",
          "[api][syntax][fast]") {
  const Indexed x(read_file(fixture("h264_4gop.264")), "h264_4gop.264");
  const fb::StreamIndex& index = x.root();
  // The first slice of the last frame: its index context holds earlier VCL units too; SPS + PPS alone must do.
  const uint32_t slice = first_slice(index, index.frames()->size() - 1);
  Bytes sets;
  Bytes sps_only;
  for (const fb::Unit* ps : *index.parameter_sets()) {
    if (ps->index() >= slice) {
      break;
    }
    const Bytes b = x.bytes_of(ps->index(), true);
    sets.insert(sets.end(), b.begin(), b.end());
    if (ps->type() == 7) {
      sps_only.insert(sps_only.end(), b.begin(), b.end());
    }
  }
  REQUIRE_FALSE(sets.empty());
  REQUIRE(sps_only.size() < sets.size());  // the stream has a PPS
  Bytes got;
  REQUIRE(parse(fb::Codec::H264, x.bytes_of(slice, true), true, sets, got) == OVT_OK);
  CHECK(got == x.stream_syntax(slice));
  // Without the PPS the slice header names a set the context lacks: OVT_E_CORRUPT with the §7 code.
  CHECK(parse(fb::Codec::H264, x.bytes_of(slice, true), true, sps_only, got) == OVT_E_CORRUPT);
  CHECK(got.empty());
  CHECK(last_error_code().rfind("SYN-H264-", 0) == 0);
  // Twice the same call, twice the same bytes (§0.7.5).
  Bytes again;
  REQUIRE(parse(fb::Codec::H264, x.bytes_of(slice, true), true, sets, again) == OVT_OK);
  CHECK(again == x.stream_syntax(slice));
}

TEST_CASE("syntax_parse_unit AT2 (WI-1.513): an AV1 frame without a sequence header is SYN-GEN-0102",
          "[api][syntax][fast]") {
  const Indexed x(read_file(fixture("av1.ivf")), "av1.ivf");
  const fb::StreamIndex& index = x.root();
  uint32_t frame_obu = UINT32_MAX;
  for (uint32_t i = 0; i < index.units()->size(); ++i) {
    const unsigned type = index.units()->Get(i)->type();
    if (type == 6 || type == 3) {  // OBU_FRAME / OBU_FRAME_HEADER
      frame_obu = i;
      break;
    }
  }
  REQUIRE(frame_obu != UINT32_MAX);
  const Bytes unit = x.bytes_of(frame_obu, true);
  Bytes out;
  // No context at all: the argument rule.
  CHECK(parse(fb::Codec::AV1, unit, true, {}, out) == OVT_E_INVALID_ARG);
  // A context without a sequence header (one temporal delimiter OBU): the frame header cannot be parsed.
  CHECK(parse(fb::Codec::AV1, unit, true, Bytes{0x12, 0x00}, out) == OVT_E_CORRUPT);
  CHECK(out.empty());
  CHECK(last_error_code() == "SYN-GEN-0102");
  // With the sequence header it parses like the stream.
  CHECK(parse(fb::Codec::AV1, unit, true, x.context_of(frame_obu), out) == OVT_OK);
  CHECK(out == x.stream_syntax(frame_obu));
  // A bare OBU (has_prefix = 0) whose obu_size is present is accepted too.
  CHECK(parse(fb::Codec::AV1, unit, false, x.context_of(frame_obu), out) == OVT_OK);
  CHECK(out == x.stream_syntax(frame_obu));
}

TEST_CASE("syntax_parse_unit (WI-1.513): argument errors name their cause", "[api][syntax][fast]") {
  const Bytes aud{0x00, 0x00, 0x00, 0x01, 0x09, 0xF0};
  Bytes out;
  CHECK(parse(fb::Codec::H264, {}, true, {}, out) == OVT_E_INVALID_ARG);
  ovt_Buffer buf{nullptr, 1};
  CHECK(ovt_syntax_parse_unit(1, aud.data(), aud.size(), 1, nullptr, 0, nullptr) == OVT_E_INVALID_ARG);
  CHECK(ovt_syntax_parse_unit(1, nullptr, 4, 1, nullptr, 0, &buf) == OVT_E_INVALID_ARG);
  CHECK(buf.data == nullptr);
  // No start code where one is announced.
  CHECK(parse(fb::Codec::H264, Bytes{0x09, 0xF0}, true, {}, out) == OVT_E_INVALID_ARG);
  CHECK(last_error_message() == "unit: not Annex B framed");
  // Two units in `unit`.
  Bytes two = aud;
  two.insert(two.end(), aud.begin(), aud.end());
  CHECK(parse(fb::Codec::H264, two, true, {}, out) == OVT_E_INVALID_ARG);
  CHECK(last_error_message() == "unit: more than one unit");
  // A context without a start code.
  CHECK(parse(fb::Codec::H264, aud, true, Bytes{0x67, 0x42}, out) == OVT_E_INVALID_ARG);
  CHECK(last_error_message() == "context: not Annex B framed");
  // An AUD needs nothing: OK, and it records a tree.
  REQUIRE(parse(fb::Codec::H264, aud, true, {}, out) == OVT_OK);
  CHECK_FALSE(out.empty());
  // Another codec value.
  CHECK(parse(static_cast<fb::Codec>(4), aud, true, {}, out) == OVT_E_UNSUPPORTED);  // VP9
}

TEST_CASE("syntax_parse_unit AT3 (WI-1.513): the 64 MiB and 4 096-unit limits", "[api][syntax][fast]") {
  const Bytes aud{0x00, 0x00, 0x00, 0x01, 0x09, 0xF0};
  ovt_Buffer buf{nullptr, 0};
  // The length checks come before any read, so a small buffer with an oversized length is enough.
  CHECK(ovt_syntax_parse_unit(1, aud.data(), 64 * kMiB + 1, 1, nullptr, 0, &buf) == OVT_E_INVALID_ARG);
  CHECK(last_error_message() == "unit too large");
  CHECK(ovt_syntax_parse_unit(1, aud.data(), aud.size(), 1, aud.data(), 64 * kMiB + 1, &buf) == OVT_E_INVALID_ARG);
  CHECK(last_error_message() == "context too large");
  CHECK(buf.data == nullptr);
  Bytes many;
  for (int i = 0; i < 4097; ++i) {
    many.insert(many.end(), aud.begin(), aud.end());
  }
  Bytes out;
  CHECK(parse(fb::Codec::H264, aud, true, many, out) == OVT_E_INVALID_ARG);
  CHECK(last_error_message() == "context too large");
  many.resize(many.size() - aud.size());  // 4 096 units pass
  CHECK(parse(fb::Codec::H264, aud, true, many, out) == OVT_OK);
}

// ---- ovt_file_open_memory (acceptance test 4) -----------------------------------------------------------------

namespace {

struct FileClose {
  void operator()(ovt_File* f) const noexcept { ovt_file_close(f); }
};
using File = std::unique_ptr<ovt_File, FileClose>;

// The StreamIndex of the first stream of `file`, with the source hash cleared: the hash covers the file's mtime
// (§6.2.8), which a memory file does not have.
Bytes index_without_hash(ovt_File* file) {
  ovt_Container* container = nullptr;
  REQUIRE(ovt_container_open(file, &container) == OVT_OK);
  ovt_Stream* stream = nullptr;
  REQUIRE(ovt_stream_open(container, -1, &stream) == OVT_OK);
  ovt_Buffer buf{nullptr, 0};
  REQUIRE(ovt_stream_build_index(stream, nullptr, &buf) == OVT_OK);
  Bytes index = take(buf);
  ovt_stream_close(stream);
  ovt_container_close(container);
  fb::StreamIndexT t;
  flatbuffers::GetRoot<fb::StreamIndex>(index.data())->UnPackTo(&t);
  REQUIRE(t.source_hash.size() == 32);
  t.source_hash.clear();
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::StreamIndex::Pack(fbb, &t));
  return ovt::model::canonicalize({fbb.GetBufferPointer(), fbb.GetSize()}, ovt::model::SchemaId::Model,
                                  "ovt.fb.StreamIndex");
}

}  // namespace

TEST_CASE("file_open_memory AT4 (WI-1.513): h264.mpegts in memory indexes like the file", "[api][io][fast]") {
  const std::filesystem::path path = fixture("h264.mpegts");
  const Bytes bytes = read_file(path);
  ovt_File* raw = nullptr;
  REQUIRE(ovt_file_open(path.string().c_str(), &raw) == OVT_OK);
  const File from_path(raw);
  REQUIRE(ovt_file_open_memory(bytes.data(), bytes.size(), 0, &raw) == OVT_OK);
  const File borrowed(raw);
  CHECK(ovt_file_size(borrowed.get()) == bytes.size());
  CHECK(std::string(ovt_file_display_name(borrowed.get())) == "memory:" + std::to_string(bytes.size()));
  const Bytes want = index_without_hash(from_path.get());
  CHECK(index_without_hash(borrowed.get()) == want);
  CHECK(index_without_hash(borrowed.get()) == want);  // twice, the same bytes
}

TEST_CASE("file_open_memory (WI-1.513): copy, borrow, empty file and argument errors", "[api][io][fast]") {
  Bytes bytes(70000);
  for (size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<uint8_t>(i * 7U);
  }
  ovt_File* raw = nullptr;
  SECTION("copy = 1 outlives the source") {
    REQUIRE(ovt_file_open_memory(bytes.data(), bytes.size(), 1, &raw) == OVT_OK);
    const File file(raw);
    const Bytes original = bytes;
    std::fill(bytes.begin(), bytes.end(), uint8_t{0});
    std::array<uint8_t, 16> out{};
    size_t n = 0;
    REQUIRE(ovt_file_read(file.get(), 65536, out.data(), out.size(), &n) == OVT_OK);
    CHECK(n == out.size());
    CHECK(std::equal(out.begin(), out.end(), original.begin() + 65536));
    REQUIRE(ovt_file_read(file.get(), 69990, out.data(), out.size(), &n) == OVT_OK);
    CHECK(n == 10);  // a short read at the tail
    REQUIRE(ovt_file_read(file.get(), 70000, out.data(), out.size(), &n) == OVT_OK);
    CHECK(n == 0);
  }
  SECTION("copy = 0 reads the caller's bytes in place") {
    REQUIRE(ovt_file_open_memory(bytes.data(), bytes.size(), 0, &raw) == OVT_OK);
    const File file(raw);
    bytes[100] = 0xAB;
    uint8_t one = 0;
    REQUIRE(ovt_file_read(file.get(), 100, &one, 1, nullptr) == OVT_OK);
    CHECK(one == 0xAB);
  }
  SECTION("size 0 is a valid empty file") {
    REQUIRE(ovt_file_open_memory(nullptr, 0, 1, &raw) == OVT_OK);
    const File file(raw);
    CHECK(ovt_file_size(file.get()) == 0);
    CHECK(std::string(ovt_file_display_name(file.get())) == "memory:0");
    uint8_t one = 0;
    size_t n = 7;
    REQUIRE(ovt_file_read(file.get(), 0, &one, 1, &n) == OVT_OK);
    CHECK(n == 0);
  }
  SECTION("argument errors") {
    CHECK(ovt_file_open_memory(bytes.data(), bytes.size(), 0, nullptr) == OVT_E_INVALID_ARG);
    raw = reinterpret_cast<ovt_File*>(1);  // NOLINT(performance-no-int-to-ptr): a sentinel the call must clear
    CHECK(ovt_file_open_memory(nullptr, 4, 1, &raw) == OVT_E_INVALID_ARG);
    CHECK(raw == nullptr);
    CHECK(ovt_file_open_memory(bytes.data(), bytes.size(), 2, &raw) == OVT_E_INVALID_ARG);
    CHECK(ovt_file_open_memory(bytes.data(), bytes.size(), -1, &raw) == OVT_E_INVALID_ARG);
  }
}
