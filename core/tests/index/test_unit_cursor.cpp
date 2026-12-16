// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.171e acceptance test 1: the unit cursors hand out the same per-unit bytes for the Annex B, ISOBMFF and
// Matroska twins of one stream (and for an MPEG-TS remux once its access unit delimiters are set aside), those bytes
// are what the analysis Session reads for its plugin (ovt_stream_unit_bytes at Unit.file_span), and
// parameter_set_units_before() returns the §7.5.3 A3 selection for every random access point. Fixtures: the 64x48
// testsrc2 clips of core/tests/data/container_stream/ (make_container_fixtures.sh); the header-stripped Matroska
// corpus entry of WI-1.126c when the corpus is available.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <flatbuffers/flatbuffers.h>

#include "analysis/session.hpp"
#include "api/stream_internal.hpp"
#include "container/container.hpp"
#include "index/unit_source.h"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"
#include "test_support/corpus.h"

namespace {

namespace fb = ovt::fb;
using Bytes = std::vector<uint8_t>;

std::filesystem::path fixture(std::string_view name) {
  return std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/container_stream" / name;
}

// One opened and indexed stream (the first video track).
struct Indexed {
  explicit Indexed(const std::filesystem::path& path) {
    REQUIRE(ovt_file_open(path.string().c_str(), &file) == OVT_OK);
    REQUIRE(ovt_container_open(file, &container) == OVT_OK);
    REQUIRE(ovt_stream_open(container, -1, &stream) == OVT_OK);
    ovt_Buffer b{nullptr, 0};
    REQUIRE(ovt_stream_build_index(stream, nullptr, &b) == OVT_OK);
    delete[] b.data;  // NOLINT(cppcoreguidelines-owning-memory): the module objects link without ovt_buffer_free
  }
  ~Indexed() {
    ovt_stream_close(stream);
    ovt_container_close(container);
    ovt_file_close(file);
  }
  Indexed(const Indexed&) = delete;
  Indexed& operator=(const Indexed&) = delete;
  Indexed(Indexed&&) = delete;
  Indexed& operator=(Indexed&&) = delete;

  [[nodiscard]] const fb::StreamIndex& si() const {
    return *flatbuffers::GetRoot<fb::StreamIndex>(ovt_stream_index(stream).data);
  }
  [[nodiscard]] const ovt::io::RandomAccessFile& raw_file() const { return *container->file->file; }
  // True when the units are at their file_span (elementary streams, Role A, contiguous Role B).
  [[nodiscard]] bool at_file_span() const { return stream->source == nullptr || stream->source->units_at_file_span(); }
  // The cursor the playback host would use (§7.6.3, #1055).
  [[nodiscard]] std::unique_ptr<ovt::index::UnitCursor> host_cursor() const {
    return at_file_span() ? ovt::index::file_span_cursor(si(), raw_file()) : stream->source->cursor();
  }

  ovt_File* file = nullptr;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
};

struct Unit {
  uint8_t type;
  Bytes bytes;
  bool operator==(const Unit&) const = default;
};

// Where two walks first differ, for the failure message.
std::string first_difference(const std::vector<Unit>& a, const std::vector<Unit>& b) {
  for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
    if (a[i] != b[i]) {
      return "unit " + std::to_string(i) + ": type " + std::to_string(a[i].type) + "/" + std::to_string(b[i].type) +
             ", size " + std::to_string(a[i].bytes.size()) + "/" + std::to_string(b[i].bytes.size());
    }
  }
  return a.size() == b.size() ? "none" : "count " + std::to_string(a.size()) + "/" + std::to_string(b.size());
}

// Every unit of a cursor walk, typed from the index; the walk must end exactly with the index.
std::vector<Unit> walk(const Indexed& x, ovt::index::UnitCursor& cursor) {
  const auto* units = x.si().units();
  REQUIRE(units != nullptr);
  std::vector<Unit> out;
  Bytes bytes;
  while (cursor.next(&bytes)) {
    REQUIRE(out.size() < units->size());
    const fb::Unit* u = units->Get(static_cast<flatbuffers::uoffset_t>(out.size()));
    CHECK(bytes.size() == u->file_span()->length());
    out.push_back(Unit{u->type(), bytes});
  }
  CHECK(out.size() == units->size());
  CHECK_FALSE(cursor.next(&bytes));  // stays at the end
  return out;
}

std::vector<Unit> walk(const Indexed& x) {
  const auto cursor = x.host_cursor();
  REQUIRE(cursor != nullptr);
  return walk(x, *cursor);
}

// What the analysis Session feeds its plugin: the unit bytes of ovt_stream_unit_bytes() (Unit.file_span).
std::vector<Unit> session_units(const Indexed& x) {
  std::vector<Unit> out;
  for (const fb::Unit* u : *x.si().units()) {
    ovt_Buffer raw{nullptr, 0};
    REQUIRE(ovt_stream_unit_bytes(x.stream, u->index(), &raw, nullptr) == OVT_OK);
    out.push_back(Unit{u->type(), Bytes(raw.data, raw.data + raw.size)});  // NOLINT(*-pointer-arithmetic)
    delete[] raw.data;                                                     // NOLINT(cppcoreguidelines-owning-memory)
  }
  return out;
}

std::vector<Unit> without(std::vector<Unit> units, uint8_t type) {
  std::erase_if(units, [type](const Unit& u) { return u.type == type; });
  return units;
}

// The twins carry the same units, but a container hoists the parameter sets ahead of the first sample's SEI (avcC /
// hvcC) where the Annex B file interleaves them: compare the multiset, and the order of the coded pictures only.
void check_same_units(const std::vector<Unit>& got, const std::vector<Unit>& want, uint8_t last_vcl_type) {
  INFO(first_difference(got, want));
  const auto vcl = [last_vcl_type](const Unit& u) { return u.type <= last_vcl_type; };
  std::vector<Unit> got_vcl;
  std::vector<Unit> want_vcl;
  std::ranges::copy_if(got, std::back_inserter(got_vcl), vcl);
  std::ranges::copy_if(want, std::back_inserter(want_vcl), vcl);
  REQUIRE_FALSE(got_vcl.empty());
  CHECK(got_vcl == want_vcl);
  const auto by_bytes = [](const Unit& a, const Unit& b) { return a.bytes < b.bytes; };
  std::vector<Unit> got_sorted = got;
  std::vector<Unit> want_sorted = want;
  std::ranges::sort(got_sorted, by_bytes);
  std::ranges::sort(want_sorted, by_bytes);
  CHECK(got_sorted == want_sorted);
}

bool has_diag(const fb::StreamIndex& si, std::string_view text) {
  if (si.diagnostics() == nullptr) {
    return false;
  }
  return std::ranges::any_of(*si.diagnostics(), [&](const fb::Diagnostic* d) {
    return d->code() != nullptr && d->code()->string_view() == "CNT-0001" && d->message() != nullptr &&
           d->message()->string_view().find(text) != std::string_view::npos;
  });
}

// §7.5.3 A3 as the test reads it: the last parameter set of each type before the unit (the fixtures carry one id per
// type; AV1 keeps sequence headers only), in stream order.
std::vector<uint32_t> a3_oracle(const fb::StreamIndex& si, uint32_t first_unit) {
  std::map<uint8_t, uint32_t> last;
  for (const fb::Unit* u : *si.parameter_sets()) {
    if (u->index() < first_unit && (si.codec() != fb::Codec::AV1 || u->type() == 1)) {
      last[u->type()] = u->index();
    }
  }
  std::vector<uint32_t> out;
  out.reserve(last.size());
  for (const auto& [type, index] : last) {
    out.push_back(index);
  }
  std::ranges::sort(out);
  return out;
}

void check_parameter_sets_before_every_rap(const Indexed& x) {
  const fb::StreamIndex& si = x.si();
  int raps = 0;
  for (const fb::FrameInfo* f : *si.frames()) {
    if (!f->is_rap() || f->units() == nullptr || f->units()->empty()) {
      continue;
    }
    ++raps;
    const uint32_t first = *std::ranges::min_element(*f->units());
    INFO("RAP at decode index " << f->id()->decode_index() << ", first unit " << first);
    const std::vector<uint32_t> got = ovt::analysis::parameter_set_units_before(si, first, x.raw_file());
    CHECK(got == a3_oracle(si, first));  // empty when the RAP's own access unit opens the stream
  }
  CHECK(raps > 0);
}

}  // namespace

TEST_CASE("unit cursor: the Annex B, ISOBMFF and Matroska twins walk to the same bytes (WI-2.171e AT1)",
          "[index][container][fast]") {
  const Indexed annexb(fixture("h264.264"));
  REQUIRE(annexb.at_file_span());
  const std::vector<Unit> want = walk(annexb);
  REQUIRE_FALSE(want.empty());
  CHECK(want == session_units(annexb));
  for (const char* name : {"h264.mp4", "h264_frag.mp4", "h264.mkv"}) {
    INFO(name);
    const Indexed x(fixture(name));
    CHECK(x.at_file_span());
    CHECK_FALSE(has_diag(x.si(), "not stored contiguously"));
    const std::vector<Unit> got = walk(x);
    check_same_units(got, want, 5);
    CHECK(session_units(x) == got);
    check_parameter_sets_before_every_rap(x);
  }
  check_parameter_sets_before_every_rap(annexb);
  // A Role B source also offers its packet walk; on contiguous packets it reads the same bytes as the file_span.
  const Indexed mkv(fixture("h264.mkv"));
  REQUIRE(mkv.stream->source != nullptr);
  const auto packets = mkv.stream->source->cursor();
  REQUIRE(packets != nullptr);
  check_same_units(walk(mkv, *packets), want, 5);
}

TEST_CASE("unit cursor: MPEG-TS packets are walked through the Demuxer, never read at file_span (WI-2.171e AT1)",
          "[index][container][fast]") {
  // The mpegts muxer inserts an access unit delimiter per picture; the rest of the units are the ISOBMFF twin's.
  struct Case {
    const char* ts;
    const char* mp4;
    uint8_t aud;
    uint8_t last_vcl;
  };
  for (const Case& c : {Case{"h264.mpegts", "h264.mp4", 9, 5}, Case{"hevc.mpegts", "hevc.mp4", 35, 31}}) {
    INFO(c.ts);
    const Indexed ts(fixture(c.ts));
    REQUIRE(ts.stream->source != nullptr);
    CHECK_FALSE(ts.at_file_span());
    CHECK(has_diag(ts.si(), "not stored contiguously"));
    const std::vector<Unit> got = walk(ts);
    check_same_units(without(got, c.aud), walk(Indexed(fixture(c.mp4))), c.last_vcl);
    CHECK(got.size() > without(got, c.aud).size());
    check_parameter_sets_before_every_rap(ts);
  }
  // AV1: the IVF twin keeps its temporal delimiters (OBU type 2), which the ISOBMFF sample never carries.
  const Indexed av1(fixture("av1.mp4"));
  CHECK(av1.at_file_span());
  CHECK(walk(av1) == without(walk(Indexed(fixture("av1.ivf"))), 2));  // OBUs keep their order in both
  check_parameter_sets_before_every_rap(av1);
}

TEST_CASE("unit cursor: a header-stripped Matroska corpus entry walks alike by file_span and by packet (WI-2.171e AT1)",
          "[index][container][fast][needs-corpus]") {
  const Indexed x(ovt::test::corpus_or_skip("mkv_test3"));
  REQUIRE(x.stream->source != nullptr);
  CHECK(x.at_file_span());  // WI-1.126c: the stripped prefix is located, the unit bytes follow it in the file
  const std::vector<Unit> spans = walk(x);
  CHECK(spans == session_units(x));
  const auto packets = x.stream->source->cursor();
  REQUIRE(packets != nullptr);
  CHECK(walk(x, *packets) == spans);
  check_parameter_sets_before_every_rap(x);
}
