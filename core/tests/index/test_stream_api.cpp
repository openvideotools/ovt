// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of ovt/index.h (chapter 12 §12.3.8, WI-1.121): ovt_stream_open() over the formats with a unit map,
// ovt_stream_build_index() with its source_hash (chapter 6 §6.2.8) and the random access map (§7.4.2 S11), and
// acceptance test 3: a truncated file still gives OVT_OK, a Diagnostic and every complete frame.

#include <catch2/catch_message.hpp>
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
#include <vector>

#include "index/rap_map.h"
#include "index/source_hash.h"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/cxx/model/canonical.hpp"
#include "ovt/cxx/model/schema_id.hpp"
#include "ovt/cxx/model/validator.hpp"
#include "ovt/index.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"
#include "test_support/corpus.h"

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

void put_le(Bytes& out, uint64_t v, size_t bytes) {
  for (size_t i = 0; i < bytes; ++i) {
    out.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
}

// An IVF file (AV01, 16x16, 1/25 s per tick) with one frame per entry of `frames`.
Bytes make_ivf(const std::vector<Bytes>& frames) {
  Bytes out = {'D', 'K', 'I', 'F'};
  put_le(out, 0, 2);
  put_le(out, 32, 2);
  out.insert(out.end(), {'A', 'V', '0', '1'});
  put_le(out, 16, 2);
  put_le(out, 16, 2);
  put_le(out, 25, 4);  // rate
  put_le(out, 1, 4);   // scale
  put_le(out, frames.size(), 4);
  put_le(out, 0, 4);
  for (size_t i = 0; i < frames.size(); ++i) {
    put_le(out, frames[i].size(), 4);
    put_le(out, i, 8);
    out.insert(out.end(), frames[i].begin(), frames[i].end());
  }
  return out;
}

// Splits a Section 5 stream into temporal units (each starts with a temporal delimiter OBU: 12 00).
std::vector<Bytes> temporal_units(const Bytes& obu) {
  std::vector<Bytes> out;
  for (size_t i = 0; i < obu.size(); ++i) {
    if (i + 1 < obu.size() && obu[i] == 0x12 && obu[i + 1] == 0x00) {
      out.emplace_back();
    }
    REQUIRE_FALSE(out.empty());
    out.back().push_back(obu[i]);
  }
  return out;
}

// A container and a stream over in-memory bytes; `name` gives the format sniffer its extension hint.
struct Opened {
  Opened(std::span<const uint8_t> bytes, const std::string& name) {
    file.file = std::make_unique<ovt::io::MemoryFile>(bytes, name);
    container_status = ovt_container_open(&file, &container);
    if (container_status == OVT_OK) {
      stream_status = ovt_stream_open(container, 0, &stream);
    }
  }
  ~Opened() {
    ovt_stream_close(stream);
    ovt_container_close(container);
  }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  Opened(Opened&&) = delete;
  Opened& operator=(Opened&&) = delete;

  // Builds the index and returns a validated copy.
  Bytes build() {
    REQUIRE(stream != nullptr);
    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_stream_build_index(stream, nullptr, &buf) == OVT_OK);
    // This test links the module objects, not the shared library that exports ovt_buffer_free(): a caller-owned
    // buffer is a new[] array (core/src/api/buffer.cpp), released here the way ovt_buffer_free() does.
    const std::unique_ptr<const uint8_t[]> owner(buf.data);  // NOLINT(*-avoid-c-arrays)
    const std::span<const uint8_t> bytes(buf.data, buf.size);
    Bytes index(bytes.begin(), bytes.end());
    for (const auto& v : ovt::model::validate_stream_index(index)) {
      FAIL_CHECK(v.rule << ": " << v.message);
    }
    return index;
  }

  ovt_File file;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  ovt_status container_status = OVT_E_INTERNAL;
  ovt_status stream_status = OVT_E_INTERNAL;
};

const fb::StreamIndex& root(const Bytes& index) {
  return *flatbuffers::GetRoot<fb::StreamIndex>(index.data());
}

bool has_code(const fb::StreamIndex& si, std::string_view code) {
  return si.diagnostics() != nullptr && std::ranges::any_of(*si.diagnostics(), [code](const fb::Diagnostic* d) {
           return d->code()->string_view() == code;
         });
}

std::string hex(std::span<const uint8_t> bytes) {
  static constexpr std::string_view kDigits = "0123456789abcdef";
  std::string out;
  for (const uint8_t b : bytes) {
    out += kDigits[b >> 4U];
    out += kDigits[b & 15U];
  }
  return out;
}

// A caller-owned out buffer of the C API, released the way ovt_buffer_free() does (see Opened::build).
Bytes take(ovt_Buffer& b) {
  const std::unique_ptr<const uint8_t[]> owner(b.data);  // NOLINT(*-avoid-c-arrays)
  Bytes out(b.data, std::next(b.data, static_cast<std::ptrdiff_t>(b.size)));
  b = ovt_Buffer{nullptr, 0};
  return out;
}

// The message of the thread's last error (chapter 12 §12.3.3); empty when there is none.
std::string last_error_message() {
  const ovt_Buffer b = ovt_last_error();
  if (b.data == nullptr) {
    return "";
  }
  flatbuffers::Verifier v(b.data, b.size);
  REQUIRE(v.VerifyBuffer<fb::Diagnostic>(nullptr));
  const auto* d = flatbuffers::GetRoot<fb::Diagnostic>(b.data);
  return d->message() == nullptr ? "" : d->message()->str();
}

// WI-1.125c acceptance tests 1 to 3 (#1361) over one built stream.
void check_frame_accessors(Opened& o, const Bytes& index) {
  const fb::StreamIndex& si = root(index);
  const int frames = static_cast<int>(si.frames()->size());
  REQUIRE(ovt_stream_frame_count(o.stream) == frames);
  std::vector<int> display_of(static_cast<size_t>(frames), -1);
  for (uint32_t d = 0; d < si.display_order()->size(); ++d) {
    const int32_t dec = si.display_order()->Get(d);
    REQUIRE((dec >= 0 && dec < frames));
    // A frame owns at most one display slot (second fields share the first field's slot, not a slot of their own).
    REQUIRE(display_of.at(static_cast<size_t>(dec)) == -1);
    display_of.at(static_cast<size_t>(dec)) = static_cast<int>(d);
    CHECK(ovt_stream_display_to_decode(o.stream, static_cast<int>(d)) == dec);
  }
  CHECK(ovt_stream_display_to_decode(o.stream, -1) == -1);
  CHECK(ovt_stream_display_to_decode(o.stream, static_cast<int>(si.display_order()->size())) == -1);
  for (int i = 0; i < frames; ++i) {
    CAPTURE(i);
    const fb::FrameInfo& f = *si.frames()->Get(static_cast<uint32_t>(i));
    // AT2: the two maps invert each other on shown frames; a hidden frame has no display index.
    const int d = ovt_stream_decode_to_display(o.stream, i);
    CHECK(d == display_of.at(static_cast<size_t>(i)));
    if (d >= 0) {
      CHECK(ovt_stream_display_to_decode(o.stream, d) == i);
    } else {
      CHECK((!f.shown() || f.show_existing_of() >= 0 || f.structure() != fb::PictureStructure::Frame));
    }
    // AT1: frame_info verifies as a FrameInfo, equals frames[i] field for field, is canonical and deterministic.
    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_stream_frame_info(o.stream, i, &buf) == OVT_OK);
    const Bytes info = take(buf);
    flatbuffers::Verifier v(info.data(), info.size());
    REQUIRE(v.VerifyBuffer<fb::FrameInfo>(nullptr));
    const fb::FrameInfo& g = *flatbuffers::GetRoot<fb::FrameInfo>(info.data());
    CHECK(g.type() == f.type());
    CHECK(g.poc() == f.poc());
    CHECK(g.size_bytes() == f.size_bytes());
    CHECK(g.is_rap() == f.is_rap());
    CHECK(g.shown() == f.shown());
    REQUIRE(g.id() != nullptr);
    CHECK(g.id()->decode_index() == f.id()->decode_index());
    flatbuffers::FlatBufferBuilder fbb;
    fb::FrameInfoT object;
    f.UnPackTo(&object);
    fbb.Finish(fb::FrameInfo::Pack(fbb, &object));
    CHECK(ovt::model::structural_diff({fbb.GetBufferPointer(), fbb.GetSize()}, info, ovt::model::SchemaId::Model,
                                      "ovt.fb.FrameInfo")
              .empty());
    CHECK(ovt::model::canonicalize(info, ovt::model::SchemaId::Model, "ovt.fb.FrameInfo") == info);
    REQUIRE(ovt_stream_frame_info(o.stream, i, &buf) == OVT_OK);
    CHECK(take(buf) == info);
  }
  // AT3: out of range.
  ovt_Buffer buf{nullptr, 0};
  CHECK(ovt_stream_frame_info(o.stream, frames, &buf) == OVT_E_INVALID_ARG);
  CHECK(buf.data == nullptr);
  CHECK(last_error_message().find("ovt_stream_frame_info") != std::string::npos);
  CHECK(ovt_stream_frame_info(o.stream, -1, &buf) == OVT_E_INVALID_ARG);
  CHECK(ovt_stream_decode_to_display(o.stream, frames) == -1);
  CHECK(ovt_stream_decode_to_display(o.stream, -1) == -1);
  CHECK(ovt_stream_frame_info(o.stream, 0, nullptr) == OVT_E_INVALID_ARG);
}

// The IndexSummary of a built stream, verified; the caller checks the fields.
Bytes summary_of(ovt_Stream* stream) {
  ovt_Buffer buf{nullptr, 0};
  REQUIRE(ovt_stream_index_summary(stream, &buf) == OVT_OK);
  const Bytes summary = take(buf);
  flatbuffers::Verifier v(summary.data(), summary.size());
  REQUIRE(v.VerifyBuffer<fb::IndexSummary>(nullptr));
  REQUIRE(ovt::model::canonicalize(summary, ovt::model::SchemaId::Model, "ovt.fb.IndexSummary") == summary);
  return summary;
}

}  // namespace

TEST_CASE("source_hash: SHA-256 of prefix, size and mtime", "[index][fast]") {
  // FIPS 180-4 examples: "abc" and the 56-byte message that needs a second padding block.
  const std::string_view abc = "abc";
  ovt::index::Sha256 a;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): text as bytes
  a.update({reinterpret_cast<const uint8_t*>(abc.data()), abc.size()});
  CHECK(hex(a.finish()) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  const std::string_view two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  ovt::index::Sha256 b;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): text as bytes
  b.update({reinterpret_cast<const uint8_t*>(two.data()), two.size()});
  CHECK(hex(b.finish()) == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  CHECK(hex(ovt::index::Sha256().finish()) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

  // §6.2.8: file[0 : min(size, 1 MiB)] ∥ LE64(size) ∥ LE64(mtime_ns). A MemoryFile has mtime_ns 0.
  Bytes data((size_t{1} << 20U) + 5, 0x5A);
  data[3] = 1;
  ovt::index::Sha256 want;
  want.update(std::span(data).first(size_t{1} << 20U));
  Bytes tail;
  put_le(tail, data.size(), 8);
  put_le(tail, 0, 8);
  want.update(tail);
  const auto expected = want.finish();
  CHECK(ovt::index::source_hash(ovt::io::MemoryFile(data)) == expected);
  data.back() = 0;  // beyond the hashed prefix: the hash does not see it
  CHECK(ovt::index::source_hash(ovt::io::MemoryFile(data)) == expected);
  data.pop_back();  // the size is hashed
  CHECK(ovt::index::source_hash(ovt::io::MemoryFile(data)) != expected);
}

TEST_CASE("stream C API: NULL arguments and functions of later work items", "[index][api][fast]") {
  ovt_Stream* stream = nullptr;
  ovt_Buffer buf{nullptr, 0};
  CHECK(ovt_stream_open(nullptr, 0, &stream) == OVT_E_INVALID_ARG);
  CHECK(ovt_stream_build_index(nullptr, nullptr, &buf) == OVT_E_INVALID_ARG);
  CHECK(ovt_stream_codec(nullptr) == 0);
  CHECK(ovt_stream_index(nullptr).data == nullptr);
  CHECK(ovt_stream_rap_before(nullptr, 0) == -1);
  ovt_stream_close(nullptr);

  const Bytes obu = seed("seed_0_altref_gop.bin");
  Opened o(obu, "stream.obu");
  REQUIRE(o.stream_status == OVT_OK);
  CHECK(ovt_stream_open(o.container, 1, &stream) == OVT_E_INVALID_ARG);  // one track
  CHECK(ovt_stream_open(o.container, 0, nullptr) == OVT_E_INVALID_ARG);
  CHECK(ovt_stream_build_index(nullptr, nullptr, nullptr) == OVT_E_INVALID_ARG);
  CHECK(ovt_stream_index(o.stream).data == nullptr);  // before build_index
  CHECK(ovt_stream_rap_before(o.stream, 0) == -1);
  ovt_ColorDescription color{};
  CHECK(ovt_stream_index_summary(o.stream, &buf) == OVT_E_INVALID_ARG);               // before build_index (WI-1.125c)
  CHECK(ovt_stream_unit_syntax(o.stream, 0, &buf) == OVT_E_INVALID_ARG);              // before build_index (WI-1.125)
  CHECK(ovt_stream_frame_info(o.stream, 0, &buf) == OVT_E_INVALID_ARG);               // before build_index (WI-1.125c)
  CHECK(ovt_stream_color(o.stream, &color) == OVT_E_INVALID_ARG);                     // before build_index (WI-1.240a)
  CHECK(ovt_stream_extract(o.stream, nullptr, 0, "obu", &buf) == OVT_E_INVALID_ARG);  // before build_index (WI-1.508)
  CHECK(ovt_stream_min_cvs_units(o.stream, 0, 0, &buf) == OVT_E_INVALID_ARG);
  CHECK(ovt_stream_frame_count(o.stream) == -1);
  CHECK(ovt_stream_display_to_decode(o.stream, 0) == -1);
  CHECK(ovt_stream_decode_to_display(o.stream, 0) == -1);

  // A track without a unit map: VP9 in IVF has no unit parser.
  const Bytes vp9{'D', 'K', 'I', 'F', 0, 0, 32, 0, 'V', 'P', '9', '0', 16, 0, 16, 0, 25, 0, 0, 0, 1, 0,   0,
                  0,   1,   0,   0,   0, 0, 0,  0, 0,   1,   0,   0,   0,  0, 0,  0, 0,  0, 0, 0, 0, 0x82};
  Opened other(vp9, "clip.ivf");
  REQUIRE(other.container_status == OVT_OK);
  CHECK(other.stream_status == OVT_E_UNSUPPORTED);
  CHECK(other.stream == nullptr);

  // #1930: a Y4M stream opens for the decoder's raw path (chapter 07 §7.6.3 step 0, WI-1.132), with
  // codec Unknown and no unit map, so the index and its getters stay unavailable (was OVT_E_UNSUPPORTED at open).
  const std::string_view y4m = "YUV4MPEG2 W2 H2 F25:1 Ip A1:1 C420\nFRAME\n\x10\x10\x10\x10\x80\x80";
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): text as bytes
  Opened raw({reinterpret_cast<const uint8_t*>(y4m.data()), y4m.size()}, "clip.y4m");
  REQUIRE(raw.container_status == OVT_OK);
  REQUIRE(raw.stream_status == OVT_OK);
  CHECK(ovt_stream_codec(raw.stream) == 0);
  CHECK(ovt_stream_build_index(raw.stream, nullptr, &buf) == OVT_E_UNSUPPORTED);
  CHECK(buf.data == nullptr);
  CHECK(ovt_stream_index(raw.stream).data == nullptr);
  CHECK(ovt_stream_frame_count(raw.stream) == -1);
  CHECK(ovt_stream_rap_before(raw.stream, 0) == -1);
  CHECK(ovt_stream_open(raw.container, 1, &stream) == OVT_E_INVALID_ARG);
}

TEST_CASE("stream C API: a build without out_index keeps the same bytes as a copying build (#2072)",
          "[index][api][fast]") {
  const Bytes obu = seed("seed_0_altref_gop.bin");
  Opened copying(obu, "stream.obu");
  Opened plain(obu, "stream.obu");
  REQUIRE(copying.stream_status == OVT_OK);
  REQUIRE(plain.stream_status == OVT_OK);

  ovt_Buffer copy{nullptr, 0};
  REQUIRE(ovt_stream_build_index(copying.stream, nullptr, &copy) == OVT_OK);
  // NOLINTNEXTLINE(cppcoreguidelines-avoid-c-arrays,modernize-avoid-c-arrays): released as ovt_buffer_free() does
  const std::unique_ptr<const uint8_t[]> owner(copy.data);
  REQUIRE(ovt_stream_build_index(plain.stream, nullptr, nullptr) == OVT_OK);
  const ovt_Buffer kept = ovt_stream_index(plain.stream);
  const ovt_Buffer own = ovt_stream_index(copying.stream);
  REQUIRE(kept.data != nullptr);
  REQUIRE(kept.size == own.size);
  CHECK(std::equal(kept.data, kept.data + kept.size, own.data));
  CHECK(copy.data != own.data);  // the caller's buffer is a copy of the stream's
  CHECK(std::equal(copy.data, copy.data + copy.size, kept.data));
  CHECK(ovt_stream_frame_count(plain.stream) == ovt_stream_frame_count(copying.stream));
}

TEST_CASE("stream C API: Annex B and OBU streams are indexed with their codec, hash and RAP map",
          "[index][api][fast]") {
  struct Case {
    const char* seed;
    const char* name;
    fb::Codec codec;
    uint32_t frames;
    std::array<int, 3> rap_before;  // of decode index 0, 5 and 7
  };
  const std::array<Case, 3> cases = {{{"seed_0_altref_gop.bin", "a.obu", fb::Codec::AV1, 9, {0, 0, 0}},
                                      {"seed_2_h264_bframes.bin", "a.264", fb::Codec::H264, 12, {0, 0, 6}},
                                      {"seed_3_h265_open_gop.bin", "a.265", fb::Codec::H265, 12, {0, 4, 4}}}};
  for (const Case& c : cases) {
    CAPTURE(c.name);
    const Bytes data = seed(c.seed);
    Opened o(data, c.name);
    REQUIRE(o.stream_status == OVT_OK);
    CHECK(ovt_stream_codec(o.stream) == static_cast<uint8_t>(c.codec));
    const Bytes index = o.build();
    const fb::StreamIndex& si = root(index);
    CHECK(si.codec() == c.codec);
    CHECK(si.frames()->size() == c.frames);
    const auto hash = ovt::index::source_hash(ovt::io::MemoryFile(data));
    REQUIRE(si.source_hash()->size() == hash.size());
    CHECK(std::equal(hash.begin(), hash.end(), si.source_hash()->begin()));
    // The handle keeps the same bytes, and a second build gives them again (§0.7.5).
    const ovt_Buffer kept = ovt_stream_index(o.stream);
    REQUIRE(kept.size == index.size());
    CHECK(std::equal(index.begin(), index.end(), kept.data));
    CHECK(o.build() == index);
    CHECK(ovt_stream_rap_before(o.stream, 0) == c.rap_before[0]);
    CHECK(ovt_stream_rap_before(o.stream, 5) == c.rap_before[1]);
    CHECK(ovt_stream_rap_before(o.stream, 7) == c.rap_before[2]);
    CHECK(ovt_stream_rap_before(o.stream, -1) == -1);
    CHECK(ovt_stream_rap_before(o.stream, static_cast<int>(c.frames)) == -1);
  }
}

TEST_CASE("rap_map: RASL pictures after a CRA are skipped when decoding starts there", "[index][h265][fast]") {
  const Bytes data = seed("seed_3_h265_open_gop.bin");
  Opened o(data, "a.265");
  REQUIRE(o.stream_status == OVT_OK);
  const Bytes index = o.build();
  const ovt::index::RapMap raps(root(index));
  REQUIRE(raps.size() == 12);
  // Decode order: IDR P B B | CRA RASL RASL P B B P B. The two leading pictures of the CRA reference the P
  // picture before it.
  for (int d = 0; d < 12; ++d) {
    CAPTURE(d);
    CHECK(raps.skip_when_starting_at_rap(d) == (d == 5 || d == 6));
  }
  CHECK_FALSE(raps.skip_when_starting_at_rap(12));
  CHECK(ovt::index::RapMap().rap_before(0) == -1);
}

// AT3: Given a truncated file (last unit cut), When indexed, Then OVT_OK with Diagnostic IO-0001 / SYN-AV1-0101
// and all complete frames present.
TEST_CASE("index_truncated_file: OVT_OK, a diagnostic and every complete frame", "[index][api][fast]") {
  const Bytes obu = seed("seed_0_altref_gop.bin");
  Opened whole_obu(obu, "whole.obu");
  REQUIRE(whole_obu.stream_status == OVT_OK);
  const Bytes whole_index = whole_obu.build();
  const uint32_t frames = root(whole_index).frames()->size();
  REQUIRE(frames == 9);
  CHECK_FALSE(has_code(root(whole_index), "SYN-GEN-0105"));
  CHECK_FALSE(has_code(root(whole_index), "SYN-AV1-0101"));

  SECTION("IVF: the last frame's payload is cut") {
    const std::vector<Bytes> units = temporal_units(obu);
    REQUIRE(units.size() == 7);
    const Bytes ivf = make_ivf(units);
    Opened whole(ivf, "whole.ivf");
    REQUIRE(whole.stream_status == OVT_OK);
    CHECK(ovt_stream_codec(whole.stream) == static_cast<uint8_t>(fb::Codec::AV1));
    const Bytes ivf_index = whole.build();
    REQUIRE(root(ivf_index).frames()->size() == frames);
    CHECK(root(ivf_index).frames()->Get(0)->timebase_den() == 25);  // container timing
    CHECK(root(ivf_index).frames()->Get(frames - 1)->pts() == 6);

    Opened cut(std::span<const uint8_t>(ivf).first(ivf.size() - 5), "cut.ivf");
    REQUIRE(cut.stream_status == OVT_OK);
    const Bytes index = cut.build();
    const fb::StreamIndex& si = root(index);
    CHECK(has_code(si, "IO-0001"));
    // The last temporal unit holds one frame; the eight before it are complete.
    REQUIRE(si.frames()->size() >= frames - 1);
    for (uint32_t i = 0; i + 1 < frames; ++i) {
      CAPTURE(i);
      CHECK(si.frames()->Get(i)->size_bytes() == root(ivf_index).frames()->Get(i)->size_bytes());
      CHECK(si.frames()->Get(i)->type() == root(ivf_index).frames()->Get(i)->type());
    }
  }
  SECTION("OBU stream: the frame OBU of the last but one temporal unit is cut") {
    // The stream ends with a 19-byte frame OBU, a temporal delimiter and a 3-byte show_existing_frame header.
    Opened cut(std::span<const uint8_t>(obu).first(obu.size() - 8), "cut.obu");
    REQUIRE(cut.stream_status == OVT_OK);
    const Bytes index = cut.build();
    const fb::StreamIndex& si = root(index);
    CHECK((has_code(si, "SYN-AV1-0101") || has_code(si, "SYN-GEN-0105")));
    REQUIRE(si.frames()->size() >= frames - 2);
    for (uint32_t i = 0; i + 2 < frames; ++i) {
      CAPTURE(i);
      CHECK(si.frames()->Get(i)->size_bytes() == root(whole_index).frames()->Get(i)->size_bytes());
    }
  }
  SECTION("Annex B: the last slice is cut inside its header") {
    for (const char* name : {"seed_2_h264_bframes.bin", "seed_3_h265_open_gop.bin"}) {
      CAPTURE(name);
      const Bytes data = seed(name);
      const bool h264 = std::string_view(name).find("h264") != std::string_view::npos;
      Opened cut(std::span<const uint8_t>(data).first(data.size() - 5), h264 ? "cut.264" : "cut.265");
      REQUIRE(cut.stream_status == OVT_OK);
      const Bytes index = cut.build();
      CHECK(has_code(root(index), "BR-0001"));  // the reader ran off the unit: it belongs to no frame
      CHECK(root(index).frames()->size() == 11);
    }
  }
}

TEST_CASE("stream C API: frame accessors before the index is built name the function (WI-1.125c AT3)",
          "[index][api][fast]") {
  const Bytes obu = seed("seed_0_altref_gop.bin");
  Opened o(obu, "stream.obu");
  REQUIRE(o.stream_status == OVT_OK);
  ovt_Buffer buf{nullptr, 1};
  CHECK(ovt_stream_index_summary(o.stream, &buf) == OVT_E_INVALID_ARG);
  CHECK(buf.data == nullptr);
  CHECK(buf.size == 0);
  CHECK(last_error_message() == "ovt_stream_index_summary: build the index first");
  CHECK(ovt_stream_frame_info(o.stream, 0, &buf) == OVT_E_INVALID_ARG);
  CHECK(last_error_message() == "ovt_stream_frame_info: build the index first");
  CHECK(ovt_stream_frame_count(o.stream) == -1);
  CHECK(last_error_message() == "ovt_stream_frame_count: build the index first");
  CHECK(ovt_stream_display_to_decode(o.stream, 0) == -1);
  CHECK(last_error_message() == "ovt_stream_display_to_decode: build the index first");
  CHECK(ovt_stream_decode_to_display(o.stream, 0) == -1);
  CHECK(last_error_message() == "ovt_stream_decode_to_display: build the index first");
  // The empty-code Diagnostic round-trips through the JSON reader too (§12.3.3).
  const std::string json = ovt_last_error_json();
  CHECK(json.find("\"code\": \"\"") != std::string::npos);
  CHECK(json.find("ovt_stream_decode_to_display: build the index first") != std::string::npos);
  // NULL handles: -1 / OVT_E_INVALID_ARG, nothing recorded.
  CHECK(ovt_stream_frame_count(nullptr) == -1);
  CHECK(ovt_stream_display_to_decode(nullptr, 0) == -1);
  CHECK(ovt_stream_decode_to_display(nullptr, 0) == -1);
  CHECK(ovt_stream_frame_info(nullptr, 0, &buf) == OVT_E_INVALID_ARG);
  CHECK(ovt_stream_index_summary(nullptr, &buf) == OVT_E_INVALID_ARG);
  CHECK(last_error_message().empty());
}

TEST_CASE("stream C API: frame_info, frame_count and the display maps over the index (WI-1.125c AT1, AT2)",
          "[index][api][fast]") {
  // AV1 with a hidden ALTREF and a show_existing_frame, H.264 with B-frames (display order != decode order) and an
  // H.265 open GOP: the three codecs' display-order rules of chapter 6 §6.2.5.
  for (const auto& [name, ext] :
       {std::pair{"seed_0_altref_gop.bin", "a.obu"}, std::pair{"seed_2_h264_bframes.bin", "a.264"},
        std::pair{"seed_3_h265_open_gop.bin", "a.265"}}) {
    CAPTURE(name);
    const Bytes data = seed(name);
    Opened o(data, ext);
    REQUIRE(o.stream_status == OVT_OK);
    const Bytes index = o.build();
    check_frame_accessors(o, index);
    const fb::StreamIndex& si = root(index);
    if (si.codec() == fb::Codec::AV1) {
      // The ALTREF GOP seed holds at least one hidden frame, so decode_to_display really returns -1 somewhere.
      CHECK(si.display_order()->size() < si.frames()->size());
    } else {
      // B-frames / an open GOP: the display order really differs from the decode order somewhere.
      bool reordered = false;
      for (uint32_t d = 0; d < si.display_order()->size(); ++d) {
        reordered = reordered || si.display_order()->Get(d) != static_cast<int32_t>(d);
      }
      CHECK(reordered);
    }
  }
}

TEST_CASE("stream C API: index_summary counts frames, units, RAPs, hidden frames, GOPs and types (WI-1.125c)",
          "[index][api][fast]") {
  const Bytes data = seed("seed_2_h264_bframes.bin");
  Opened o(data, "a.264");
  REQUIRE(o.stream_status == OVT_OK);
  const Bytes index = o.build();
  const fb::StreamIndex& si = root(index);
  const Bytes summary = summary_of(o.stream);
  const fb::IndexSummary& sum = *flatbuffers::GetRoot<fb::IndexSummary>(summary.data());
  CHECK(sum.frames() == si.frames()->size());
  CHECK(sum.units() == si.units()->size());
  // Expected values straight from the index: the same rule as `ovt index --summary` (frames before the first RAP
  // belong to no GOP; the last GOP runs to the end).
  uint32_t raps = 0;
  uint32_t hidden = 0;
  uint32_t gop = 0;
  uint32_t gop_max = 0;
  std::array<uint32_t, 8> count{};
  std::array<uint64_t, 8> bytes{};
  for (const fb::FrameInfo* f : *si.frames()) {
    if (f->is_rap()) {
      ++raps;
      gop_max = std::max(gop_max, gop);
      gop = 0;
    }
    if (raps > 0) {
      ++gop;
    }
    hidden += f->shown() ? 0U : 1U;
    ++count.at(static_cast<size_t>(f->type()));
    bytes.at(static_cast<size_t>(f->type())) += f->size_bytes();
  }
  gop_max = std::max(gop_max, gop);
  CHECK(sum.raps() == raps);
  CHECK(raps == 2);  // IDR at 0 and 6 (see the rap_before table of the codec test)
  CHECK(sum.hidden_frames() == hidden);
  CHECK(sum.gop_len_max() == gop_max);
  CHECK(gop_max == 6);
  REQUIRE(sum.stats() != nullptr);
  size_t n = 0;
  fb::FrameType previous = fb::FrameType::I;
  for (const fb::FrameTypeStat* st : *sum.stats()) {
    CAPTURE(fb::EnumNameFrameType(st->type()));
    CHECK((n == 0 || st->type() > previous));  // enum order
    previous = st->type();
    const auto t = static_cast<size_t>(st->type());
    CHECK(st->count() == count.at(t));
    CHECK(count.at(t) > 0);
    CHECK(st->avg_bytes() == bytes.at(t) / count.at(t));
    ++n;
  }
  CHECK(n == static_cast<size_t>(std::ranges::count_if(count, [](uint32_t c) { return c > 0; })));
  CHECK(n >= 2);  // I and at least one inter type
  // Deterministic (§0.7.5) and equal after a rebuild.
  CHECK(summary_of(o.stream) == summary);
  static_cast<void>(o.build());
  CHECK(summary_of(o.stream) == summary);
  CHECK(ovt_stream_index_summary(o.stream, nullptr) == OVT_E_INVALID_ARG);
}

TEST_CASE("stream C API: a partial index exposes exactly the frames it holds (WI-1.125c)", "[index][api][fast]") {
  // The OBU stream cut inside its last but one temporal unit: the accessors see the complete frames only, and the
  // summary of that index equals the summary of the uncut stream's first frames.
  const Bytes obu = seed("seed_0_altref_gop.bin");
  Opened whole(obu, "a.obu");
  REQUIRE(whole.stream_status == OVT_OK);
  const Bytes whole_index = whole.build();
  Opened cut(std::span<const uint8_t>(obu).first(obu.size() - 8), "cut.obu");
  REQUIRE(cut.stream_status == OVT_OK);
  const Bytes cut_index = cut.build();
  const int frames = ovt_stream_frame_count(cut.stream);
  REQUIRE(frames == static_cast<int>(root(cut_index).frames()->size()));
  CHECK(frames < ovt_stream_frame_count(whole.stream));
  check_frame_accessors(cut, cut_index);
  for (int i = 0; i < frames; ++i) {
    ovt_Buffer a{nullptr, 0};
    ovt_Buffer b{nullptr, 0};
    REQUIRE(ovt_stream_frame_info(cut.stream, i, &a) == OVT_OK);
    REQUIRE(ovt_stream_frame_info(whole.stream, i, &b) == OVT_OK);
    const Bytes fa = take(a);
    const Bytes fb_ = take(b);
    // The same frame of both indexes: same bytes except for the units' diagnostics the cut may add to its last frame.
    CHECK(flatbuffers::GetRoot<fb::FrameInfo>(fa.data())->size_bytes() ==
          flatbuffers::GetRoot<fb::FrameInfo>(fb_.data())->size_bytes());
  }
  const Bytes summary = summary_of(cut.stream);
  CHECK(flatbuffers::GetRoot<fb::IndexSummary>(summary.data())->frames() == static_cast<uint32_t>(frames));
}

TEST_CASE("stream C API: hidden frames of the libaom vectors have no display index (WI-1.125c AT2)",
          "[index][api][fast][needs-corpus]") {
  // Spec rc119 (#1361): AT2 names av1-1-b8-01-size-66x66.ivf, but that vector holds two shown frames and no
  // hidden one; av1-1-b8-05-mv (a hidden ALTREF shown later by show_existing_frame) is the vector that exercises the
  // -1 arm, so both run and only the second must have hidden frames.
  for (const auto& [id, must_hide] :
       {std::pair{"aom_av1_1_b8_01_size_66x66", false}, std::pair{"aom_av1_1_b8_05_mv", true}}) {
    CAPTURE(id);
    const std::filesystem::path path = ovt::test::corpus_or_skip(id);
    std::ifstream in(path, std::ios::binary);
    REQUIRE(in.good());
    const Bytes ivf{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    Opened o(ivf, path.filename().string());
    REQUIRE(o.stream_status == OVT_OK);
    const Bytes index = o.build();
    check_frame_accessors(o, index);
    const fb::StreamIndex& si = root(index);
    const auto hidden =
        static_cast<uint32_t>(std::ranges::count_if(*si.frames(), [](const fb::FrameInfo* f) { return !f->shown(); }));
    CHECK((hidden > 0) == must_hide);
    CHECK(si.display_order()->size() + hidden == si.frames()->size());
    const Bytes summary = summary_of(o.stream);
    CHECK(flatbuffers::GetRoot<fb::IndexSummary>(summary.data())->hidden_frames() == hidden);
  }
}
