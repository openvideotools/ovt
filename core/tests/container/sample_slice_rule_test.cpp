// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Chapter 12 §12.3.7 slice rule of ovt_container_sample_table / ovt_container_encryption (spec-question #1671,
// ruled option A): `first` > sample_count is OVT_E_INVALID_ARG, `first` == sample_count an empty view and OVT_OK,
// `count` past the end is clamped, and OVT_E_UNSUPPORTED means only "the format has no such view". One table of
// rows over every reader with a sample table: IVF, Y4M, raw YUV, ISOBMFF, Matroska and MPEG-TS.
// SPEC-ASSUMPTION(#1671): the rule runs ahead of the §12.3.7 text until spec pass 94 folds it in.

#include <catch2/catch_test_macros.hpp>

#include <flatbuffers/flatbuffers.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt_container_generated.h"

namespace {

using Bytes = std::vector<uint8_t>;
namespace fb = ovt::fb;

Bytes read_data(const std::string& rel) {
  std::ifstream in(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data" / rel, std::ios::binary);
  REQUIRE(in);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct Opened {
  ovt_File handle;
  ovt_Container* container = nullptr;
  Opened(const Bytes& data, const char* format, const char* raw_format)
      : handle{std::make_unique<ovt::io::MemoryFile>(data)} {
    const ovt_status s = format == nullptr
                             ? ovt_container_open(&handle, &container)
                             : ovt_container_open_format(&handle, format, raw_format, nullptr, &container);
    REQUIRE(s == OVT_OK);
  }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  ~Opened() { ovt_container_close(container); }
};

// A caller-owned buffer copied out and freed (§12.3.1 rule 3a: new[]; status.cpp is not linked into this test).
struct Taken {
  ovt_status status;
  Bytes bytes;
};

Taken take(ovt_status status, ovt_Buffer& b) {
  Taken out{status, {}};
  if (b.data != nullptr) {
    out.bytes.assign(b.data, b.data + b.size);
    delete[] b.data;
  }
  return out;
}

Taken sample_table(ovt_Container* c, uint32_t first, uint32_t count) {
  ovt_Buffer b{};
  return take(ovt_container_sample_table(c, 0, first, count, &b), b);
}

Taken encryption(ovt_Container* c, uint64_t first, uint64_t count) {
  ovt_Buffer b{};
  return take(ovt_container_encryption(c, 0, first, count, &b), b);
}

uint64_t rows_of(const Taken& t) {
  flatbuffers::Verifier v(t.bytes.data(), t.bytes.size());
  REQUIRE(v.VerifyBuffer<fb::SampleTable>(nullptr));
  return flatbuffers::GetRoot<fb::SampleTable>(t.bytes.data())->count();
}

Bytes y4m_two_frames() {
  const std::string_view head = "YUV4MPEG2 W2 H2 F25:1 Ip A1:1 C420\n";
  const std::string_view frame = "FRAME\n\x10\x10\x10\x10\x80\x80";
  Bytes b(head.begin(), head.end());
  b.insert(b.end(), frame.begin(), frame.end());
  b.insert(b.end(), frame.begin(), frame.end());
  return b;
}

struct Fixture {
  const char* name;
  Bytes data;
  const char* format;      // nullptr: sniffed
  const char* raw_format;  // raw only
  bool has_encryption_view;
};

}  // namespace

TEST_CASE("sample slices: first past the last sample is INVALID_ARG, at it an empty table, count is clamped",
          "[container][sample_table][c_api][fast]") {
  const std::vector<Fixture> fixtures = {
      {"ivf", read_data("container_stream/av1.ivf"), nullptr, nullptr, false},
      {"y4m", y4m_two_frames(), nullptr, nullptr, false},
      {"raw", Bytes(3 * 16 * 16 * 3 / 2, 0x80), "raw", "16x16:yuv420p", false},
      {"isobmff", read_data("container_stream/h264.mp4"), nullptr, nullptr, true},
      {"ebml", read_data("container_stream/h264.mkv"), nullptr, nullptr, false},
      {"mpegts", read_data("container_stream/h264.mpegts"), nullptr, nullptr, false},
  };
  for (const Fixture& f : fixtures) {
    INFO(f.name);
    Opened o(f.data, f.format, f.raw_format);
    REQUIRE(ovt_container_track_count(o.container) >= 1);

    const Taken whole = sample_table(o.container, 0, 0);
    REQUIRE(whole.status == OVT_OK);
    const uint64_t n = rows_of(whole);
    REQUIRE(n >= 2);  // the rows below need a track with samples
    const auto n32 = static_cast<uint32_t>(n);

    // first == sample_count: an empty table and OVT_OK (a pager ends cleanly).
    const Taken at_end = sample_table(o.container, n32, 0);
    CHECK(at_end.status == OVT_OK);
    CHECK(rows_of(at_end) == 0);
    // first > sample_count: OVT_E_INVALID_ARG, nothing returned.
    const Taken past = sample_table(o.container, n32 + 1, 0);
    CHECK(past.status == OVT_E_INVALID_ARG);
    CHECK(past.bytes.empty());
    CHECK(sample_table(o.container, UINT32_MAX, 5).status == OVT_E_INVALID_ARG);
    // count past the end is clamped.
    const Taken tail = sample_table(o.container, n32 - 1, 5);
    CHECK(tail.status == OVT_OK);
    CHECK(rows_of(tail) == 1);
    // an in-range slice is what it says.
    const Taken from_one = sample_table(o.container, 1, 0);
    CHECK(from_one.status == OVT_OK);
    CHECK(rows_of(from_one) == n - 1);

    // The same rule on the encryption view, where the format has one; elsewhere OVT_E_UNSUPPORTED whatever `first`
    // says (rule 2 comes first).
    const Taken enc_whole = encryption(o.container, 0, 0);
    const Taken enc_past = encryption(o.container, n + 1, 0);
    if (f.has_encryption_view) {
      CHECK(enc_whole.status == OVT_OK);
      CHECK(encryption(o.container, n, 0).status == OVT_OK);
      CHECK(enc_past.status == OVT_E_INVALID_ARG);
    } else {
      CHECK(enc_whole.status == OVT_E_UNSUPPORTED);
      CHECK(enc_past.status == OVT_E_UNSUPPORTED);
    }
  }
}

TEST_CASE("sample slices: a format without a sample table stays UNSUPPORTED whatever first says",
          "[container][sample_table][c_api][fast]") {
  Opened o(read_data("container_stream/h264.264"), nullptr, nullptr);  // Annex B: a track, no table (#1554)
  REQUIRE(ovt_container_track_count(o.container) == 1);
  CHECK(sample_table(o.container, 0, 0).status == OVT_E_UNSUPPORTED);
  CHECK(sample_table(o.container, 7, 0).status == OVT_E_UNSUPPORTED);
  CHECK(encryption(o.container, 7, 0).status == OVT_E_UNSUPPORTED);
}
