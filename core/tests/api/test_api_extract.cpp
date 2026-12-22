// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.508: ovt_stream_min_cvs_units() and ovt_stream_extract() (chapter 12 §12.3.8) over the committed seeds of the
// index_builder fuzz target. The chain of a frame starts at the RAP before it (the RAP before that for an H.265 RASL
// picture), carries the parameter sets the RAP needs, and drops SEI when asked; the extracted bytes re-frame to
// Annex B, Section 5 OBU or IVF with the temporal units counted in the header.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <numeric>
#include <string>
#include <string_view>
#include <vector>

#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace {

namespace fb = ovt::fb;
using Bytes = std::vector<uint8_t>;

Bytes seed(std::string_view name) {
  std::ifstream in(std::filesystem::path(OVT_INDEX_BUILDER_SEEDS) / name, std::ios::binary);
  REQUIRE(in.good());
  Bytes b{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  REQUIRE(b.size() > 1);
  b.erase(b.begin());
  return b;
}

// The module objects are linked without ovt_buffer_free(): a caller-owned buffer is a new[] array.
Bytes take(ovt_Buffer& buf) {
  const std::unique_ptr<const uint8_t[]> owner(buf.data);  // NOLINT(*-avoid-c-arrays)
  Bytes out;
  if (buf.data != nullptr) {
    out.assign(buf.data, buf.data + buf.size);
  }
  buf = ovt_Buffer{nullptr, 0};
  return out;
}

struct Opened {
  Opened(const Bytes& bytes, const std::string& name) {
    file.file = std::make_unique<ovt::io::MemoryFile>(bytes, name);
    REQUIRE(ovt_container_open(&file, &container) == OVT_OK);
    REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_stream_build_index(stream, nullptr, &buf) == OVT_OK);
    index = take(buf);
  }
  ~Opened() {
    ovt_stream_close(stream);
    ovt_container_close(container);
  }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  Opened(Opened&&) = delete;
  Opened& operator=(Opened&&) = delete;

  [[nodiscard]] const fb::StreamIndex* si() const { return flatbuffers::GetRoot<fb::StreamIndex>(index.data()); }
  [[nodiscard]] const fb::Unit* unit(uint32_t i) const { return si()->units()->Get(i); }
  [[nodiscard]] std::string_view type_name(uint32_t i) const { return unit(i)->type_name()->string_view(); }

  [[nodiscard]] std::vector<uint32_t> min_cvs(int decode_index, bool with_sei) const {
    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_stream_min_cvs_units(stream, decode_index, with_sei ? 1 : 0, &buf) == OVT_OK);
    const Bytes b = take(buf);
    const auto* list = flatbuffers::GetRoot<fb::UIntList>(b.data());
    REQUIRE(list->values() != nullptr);
    return {list->values()->begin(), list->values()->end()};
  }

  [[nodiscard]] Bytes extract(const std::vector<uint32_t>& units, const char* format, ovt_status want = OVT_OK) const {
    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_stream_extract(stream, units.data(), units.size(), format, &buf) == want);
    return take(buf);
  }

  ovt_File file;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  Bytes index;
};

// Decode indices of the frames whose units `units` cover, ascending and distinct.
std::vector<int64_t> frames_of(const Opened& o, const std::vector<uint32_t>& units) {
  std::vector<int64_t> out;
  for (const uint32_t u : units) {
    if (o.unit(u)->frame() != nullptr) {
      out.push_back(o.unit(u)->frame()->decode_index());
    }
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

uint32_t le32(const Bytes& b, size_t at) {
  return static_cast<uint32_t>(b.at(at)) | (static_cast<uint32_t>(b.at(at + 1)) << 8U) |
         (static_cast<uint32_t>(b.at(at + 2)) << 16U) | (static_cast<uint32_t>(b.at(at + 3)) << 24U);
}

}  // namespace

TEST_CASE("ovt_stream_min_cvs_units: the chain runs from the RAP before to the frame, with its parameter sets",
          "[api][index][fast]") {
  const Bytes data = seed("seed_s_h265_main_bframes.bin");
  Opened o(data, "a.265");
  const int frames = static_cast<int>(o.si()->frames()->size());
  REQUIRE(frames > 4);
  for (const int target : {0, 1, frames - 1}) {
    CAPTURE(target);
    const std::vector<uint32_t> units = o.min_cvs(target, true);
    REQUIRE_FALSE(units.empty());
    CHECK(std::is_sorted(units.begin(), units.end()));
    CHECK(std::adjacent_find(units.begin(), units.end()) == units.end());
    // Frame 0 is the only RAP of this stream: the chain is decode indices 0..target, every unit of them.
    const std::vector<int64_t> covered = frames_of(o, units);
    REQUIRE(covered.size() == static_cast<size_t>(target) + 1);
    CHECK(covered.front() == 0);
    CHECK(covered.back() == target);
    // The parameter sets come first.
    CHECK(o.type_name(units[0]) == "VPS_NUT");
    CHECK(o.type_name(units[1]) == "SPS_NUT");
    CHECK(o.type_name(units[2]) == "PPS_NUT");
    // Every unit of the covered frames is in the chain (the index attaches the leading non-VCL units to the frame).
    for (uint32_t i = 0; i < o.si()->units()->size(); ++i) {
      const fb::Unit* u = o.unit(i);
      if (u->frame() != nullptr && u->frame()->decode_index() <= target) {
        CHECK(std::binary_search(units.begin(), units.end(), i));
      }
    }
  }
}

TEST_CASE("ovt_stream_min_cvs_units: with_sei = 0 drops SEI units and nothing else", "[api][index][fast]") {
  const Bytes data = seed("seed_s_h265_main10_hdr10.bin");
  Opened o(data, "a.265");
  const std::vector<uint32_t> with = o.min_cvs(2, true);
  const std::vector<uint32_t> without = o.min_cvs(2, false);
  REQUIRE(with.size() > without.size());
  for (const uint32_t u : with) {
    const bool is_sei = o.type_name(u).ends_with("SEI_NUT");
    CHECK(std::binary_search(without.begin(), without.end(), u) == !is_sei);
  }
  size_t sei = 0;
  for (const uint32_t u : with) {
    sei += o.type_name(u).ends_with("SEI_NUT") ? 1U : 0U;
  }
  CHECK(sei > 0);
  CHECK(with.size() - without.size() == sei);
}

TEST_CASE("ovt_stream_min_cvs_units: an H.265 RASL picture starts at the RAP before its CRA", "[api][index][fast]") {
  const Bytes data = seed("seed_s_h265_open_gop_cra_eos.bin");
  Opened o(data, "a.265");
  const fb::StreamIndex* si = o.si();
  // Find a RASL unit and its frame, and the CRA it leads.
  int64_t rasl_frame = -1;
  for (uint32_t i = 0; i < si->units()->size(); ++i) {
    if (o.type_name(i).starts_with("RASL") && o.unit(i)->frame() != nullptr) {
      rasl_frame = o.unit(i)->frame()->decode_index();
      break;
    }
  }
  REQUIRE(rasl_frame > 0);
  std::vector<int64_t> raps;
  for (const fb::FrameInfo* f : *si->frames()) {
    if (f->is_rap()) {
      raps.push_back(f->id()->decode_index());
    }
  }
  REQUIRE(raps.size() >= 2);
  // The CRA the RASL picture follows in decode order, and the RAP before that one.
  const auto cra = std::prev(std::upper_bound(raps.begin(), raps.end(), rasl_frame));
  REQUIRE(cra != raps.begin());
  const int64_t chain_start = *std::prev(cra);
  const std::vector<int64_t> covered = frames_of(o, o.min_cvs(static_cast<int>(rasl_frame), true));
  REQUIRE_FALSE(covered.empty());
  CHECK(covered.front() == chain_start);
  CHECK(covered.back() == rasl_frame);
  // A trailing picture of the second CRA starts at that CRA.
  int64_t trail = -1;
  for (const fb::FrameInfo* f : *si->frames()) {
    const int64_t d = f->id()->decode_index();
    if (d > *cra && !f->is_rap()) {
      bool rasl = false;
      for (const uint32_t u : *f->units()) {
        rasl = rasl || o.type_name(u).starts_with("RASL");
      }
      if (!rasl) {
        trail = d;
        break;
      }
    }
  }
  if (trail >= 0) {
    CHECK(frames_of(o, o.min_cvs(static_cast<int>(trail), true)).front() == *cra);
  }
}

TEST_CASE("ovt_stream_min_cvs_units: AV1 chain starts at the key frame before", "[api][index][fast]") {
  const Bytes data = seed("seed_s_av1_aom_420.bin");
  Opened o(data, "a.ivf");
  const int frames = static_cast<int>(o.si()->frames()->size());
  REQUIRE(frames > 3);
  const std::vector<uint32_t> units = o.min_cvs(3, true);
  REQUIRE_FALSE(units.empty());
  // The key frame's temporal delimiter and sequence header open the chain.
  CHECK(o.type_name(units[0]) == "OBU_TEMPORAL_DELIMITER");
  CHECK(o.type_name(units[1]) == "OBU_SEQUENCE_HEADER");
  const std::vector<int64_t> covered = frames_of(o, units);
  CHECK(covered.front() == 0);
  CHECK(covered.back() == 3);
}

TEST_CASE("ovt_stream_extract: Annex B output is the units behind 4-byte start codes", "[api][index][fast]") {
  const Bytes data = seed("seed_s_h264_baseline.bin");
  Opened o(data, "a.264");
  const std::vector<uint32_t> units = {0, 1, 3};
  const Bytes out = o.extract(units, "annexb");
  Bytes want;
  for (const uint32_t u : units) {
    want.insert(want.end(), {0, 0, 0, 1});
    const fb::ByteSpan* span = o.unit(u)->file_span();
    want.insert(want.end(), data.begin() + static_cast<std::ptrdiff_t>(span->offset()),
                data.begin() + static_cast<std::ptrdiff_t>(span->offset() + span->length()));
  }
  CHECK(out == want);
  // Unsorted and repeated indices are sorted and made unique.
  CHECK(o.extract({3, 1, 0, 1}, "annexb") == want);
}

TEST_CASE("ovt_stream_extract: AV1 Section 5 and IVF framing", "[api][index][fast]") {
  const Bytes data = seed("seed_s_av1_aom_420.bin");
  Opened o(data, "a.ivf");
  std::vector<uint32_t> units(21);
  std::iota(units.begin(), units.end(), 0U);
  const Bytes obu = o.extract(units, "obu");
  REQUIRE(obu.size() > 2);
  CHECK((obu[0] == 0x12 && obu[1] == 0x00));  // a temporal delimiter opens the stream
  const Bytes ivf = o.extract(units, "ivf");
  REQUIRE(ivf.size() > 32);
  CHECK(std::string_view(reinterpret_cast<const char*>(ivf.data()), 4) == "DKIF");
  CHECK(std::string_view(reinterpret_cast<const char*>(ivf.data()) + 8, 4) == "AV01");
  CHECK((le32(ivf, 12) & 0xFFFFU) == static_cast<uint32_t>(o.si()->frames()->Get(0)->coded_size()->w()));
  size_t temporal_units = 0;
  size_t payload = 0;
  for (size_t at = 32; at < ivf.size(); ++temporal_units) {
    payload += le32(ivf, at);
    at += 12 + le32(ivf, at);
    REQUIRE(at <= ivf.size());
  }
  CHECK(le32(ivf, 24) == temporal_units);
  CHECK(payload == obu.size());  // the IVF frames carry exactly the Section 5 stream
  size_t delimiters = 0;
  for (const uint32_t u : units) {
    delimiters += o.type_name(u) == "OBU_TEMPORAL_DELIMITER" ? 1U : 0U;
  }
  CHECK(temporal_units == delimiters);
}

TEST_CASE("ovt_stream_extract and ovt_stream_min_cvs_units: invalid arguments and format mismatches",
          "[api][index][fast]") {
  ovt_Buffer buf{reinterpret_cast<const uint8_t*>(1), 1};  // NOLINT(*-reinterpret-cast): must be reset, not read
  CHECK(ovt_stream_min_cvs_units(nullptr, 0, 1, &buf) == OVT_E_INVALID_ARG);
  CHECK(buf.data == nullptr);
  buf = ovt_Buffer{reinterpret_cast<const uint8_t*>(1), 1};  // NOLINT(*-reinterpret-cast)
  const uint32_t one = 0;
  CHECK(ovt_stream_extract(nullptr, &one, 1, "annexb", &buf) == OVT_E_INVALID_ARG);
  CHECK(buf.data == nullptr);

  const Bytes avc = seed("seed_s_h264_baseline.bin");
  Opened o(avc, "a.264");
  const uint32_t n = o.si()->units()->size();
  CHECK(ovt_stream_min_cvs_units(o.stream, -1, 1, &buf) == OVT_E_INVALID_ARG);
  CHECK(ovt_stream_min_cvs_units(o.stream, static_cast<int>(o.si()->frames()->size()), 1, &buf) == OVT_E_INVALID_ARG);
  CHECK(ovt_stream_min_cvs_units(o.stream, 0, 1, nullptr) == OVT_E_INVALID_ARG);
  CHECK(ovt_stream_extract(o.stream, nullptr, 1, "annexb", &buf) == OVT_E_INVALID_ARG);
  CHECK(ovt_stream_extract(o.stream, &one, 0, "annexb", &buf) == OVT_OK);  // nothing selected: empty output
  CHECK(buf.data == nullptr);
  CHECK(buf.size == 0);
  CHECK(ovt_stream_extract(o.stream, &one, 1, nullptr, &buf) == OVT_E_INVALID_ARG);
  CHECK(ovt_stream_extract(o.stream, &one, 1, "annexb", nullptr) == OVT_E_INVALID_ARG);
  CHECK(ovt_stream_extract(o.stream, &n, 1, "annexb", &buf) == OVT_E_INVALID_ARG);  // past the last unit
  CHECK(ovt_stream_extract(o.stream, &one, 1, "mkv", &buf) == OVT_E_INVALID_ARG);   // unknown format
  CHECK(ovt_stream_extract(o.stream, &one, 1, "obu", &buf) == OVT_E_UNSUPPORTED);   // H.264 as OBU
  CHECK(ovt_stream_extract(o.stream, &one, 1, "ivf", &buf) == OVT_E_UNSUPPORTED);
  CHECK(buf.data == nullptr);

  const Bytes av1 = seed("seed_s_av1_aom_420.bin");
  Opened a(av1, "a.ivf");
  CHECK(ovt_stream_extract(a.stream, &one, 1, "annexb", &buf) == OVT_E_UNSUPPORTED);  // AV1 as Annex B
  CHECK(ovt_stream_extract(a.stream, &one, 1, "mp4", &buf) == OVT_E_UNSUPPORTED);     // §12.2.7 format, phase 4
}
