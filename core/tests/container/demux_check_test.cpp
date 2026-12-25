// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_container_demux_check (WI-1.232b, chapter 08 §8.1.4): the C entry point over match_tracks(). The fast cases
// use the in-memory MP4 of core/tests/demux/mp4_fixture.h and the committed IVF fuzz seed; the [needs-corpus] case is
// acceptance test 1 (every corpus MP4: the DiagnosticList equals what match_tracks returns for the same file).

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/container.hpp"
#include "demux/demuxer.h"
#include "demux/mp4_fixture.h"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"
#include "test_support/corpus.h"

namespace {

using Bytes = std::vector<uint8_t>;
using ovt::demux::Demuxer;
using ovt::test::demux_fixture::make_mp4;

// A (code, message) pair per diagnostic: what the acceptance test compares.
using Rows = std::vector<std::pair<std::string, std::string>>;

Rows rows(const std::vector<ovt::fb::DiagnosticT>& diags) {
  Rows out;
  for (const auto& d : diags) {
    out.emplace_back(d.code, d.message);
  }
  return out;
}

Rows rows(const Bytes& list) {
  flatbuffers::Verifier verifier(list.data(), list.size());
  REQUIRE(verifier.VerifyBuffer<ovt::fb::DiagnosticList>("OVTD"));
  REQUIRE(flatbuffers::BufferHasIdentifier(list.data(), "OVTD"));
  Rows out;
  const auto* root = flatbuffers::GetRoot<ovt::fb::DiagnosticList>(list.data());
  if (root->diagnostics() != nullptr) {
    for (const ovt::fb::Diagnostic* d : *root->diagnostics()) {
      out.emplace_back(d->code()->str(), d->message()->str());
    }
  }
  return out;
}

Bytes take(ovt_Buffer& b) {
  Bytes v;
  if (b.data != nullptr) {
    v.assign(b.data, std::next(b.data, static_cast<std::ptrdiff_t>(b.size)));
  }
  delete[] b.data;  // NOLINT(cppcoreguidelines-owning-memory): ovt_buffer_free() is in the shared library; rule 3a
                    // buffers are new[]
  b = ovt_Buffer{nullptr, 0};
  return v;
}

struct Opened {
  ovt_File handle;
  ovt_Container* c = nullptr;
  ~Opened() { ovt_container_close(c); }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  Opened(Opened&&) = delete;
  Opened& operator=(Opened&&) = delete;
  explicit Opened(std::unique_ptr<ovt::io::RandomAccessFile> file) : handle{std::move(file)} {
    REQUIRE(ovt_container_open(&handle, &c) == OVT_OK);
  }
};

// The C entry point on `file`: the status and, on OVT_OK, the DiagnosticList bytes.
std::pair<ovt_status, Bytes> demux_check(ovt_Container* c) {
  ovt_Buffer out{reinterpret_cast<uint8_t*>(1), 99};  // NOLINT(performance-no-int-to-ptr): a poison value
  const ovt_status st = ovt_container_demux_check(c, &out);
  if (st != OVT_OK) {
    CHECK(out.data == nullptr);
    CHECK(out.size == 0);
    return {st, {}};
  }
  return {st, take(out)};
}

// What acceptance test 1 compares against: match_tracks() on the Role A tracks of the same file, then the sample maps
// and a full packet read for the CNT-0904 half, as WI-1.232's own tests do (match_tracks_test.cpp).
// Corpus files on which libavformat's packet reading ends in an error before the end of the file. The C entry point
// ends its pass there (c_api.cpp read_all_packets); the reference does the same for these files only, and checks that
// the error still happens, so any other read error still fails the test.
// FX-VY-9436R.3_qhd: "hit EOF while reading sub-sample encryption info" after 3 of 6 fragments (spec question #558).
bool read_error_expected(std::string_view id) {
  return id == "mpegff_FX_VY_9436R_3_qhd";
}

Rows reference_rows(ovt_Container* c, std::unique_ptr<ovt::io::RandomAccessFile> file, std::string_view hint,
                    bool expect_read_error = false) {
  std::vector<std::unique_ptr<ovt::fb::TrackInfoT>> tracks;
  std::vector<std::unique_ptr<ovt::fb::SampleTableT>> tables;
  for (int i = 0; i < ovt_container_track_count(c); ++i) {
    ovt_Buffer buf{};
    REQUIRE(ovt_container_track_info(c, i, &buf) == OVT_OK);
    const Bytes info = take(buf);
    tracks.emplace_back(flatbuffers::GetRoot<ovt::fb::TrackInfo>(info.data())->UnPack());
    REQUIRE(ovt_container_sample_table(c, i, 0, 0, &buf) == OVT_OK);
    const Bytes table = take(buf);
    tables.emplace_back(flatbuffers::GetRoot<ovt::fb::SampleTable>(table.data())->UnPack());
  }
  auto r = Demuxer::open(std::move(file), hint);
  REQUIRE(r.has_value());
  Demuxer& d = *r.value();
  std::vector<ovt::fb::DiagnosticT> diags = ovt::demux::match_tracks(tracks, d);
  for (size_t i = 0; i < tracks.size(); ++i) {
    if (tracks[i]->avstream_index >= 0) {
      d.set_sample_map(tracks[i]->avstream_index, ovt::demux::sample_map_from(*tables[i]));
    }
  }
  bool read_error = false;
  for (;;) {
    auto p = d.read_packet();
    if (expect_read_error && !p.has_value()) {
      read_error = true;  // see read_error_expected(): the pass ends here, as in ovt_container_demux_check
      break;
    }
    REQUIRE(p.has_value());
    if (!p.value()) {
      break;
    }
  }
  CHECK(read_error == expect_read_error);  // an allow-listed file that now reads to the end leaves the list
  diags.insert(diags.end(), d.diagnostics().begin(), d.diagnostics().end());
  return rows(diags);
}

}  // namespace

TEST_CASE("demux_check: NULL arguments are OVT_E_INVALID_ARG", "[container][demux_check][fast]") {
  ovt_Buffer out{nullptr, 0};
  CHECK(ovt_container_demux_check(nullptr, &out) == OVT_E_INVALID_ARG);
  const auto mp4 = make_mp4(4);
  Opened o(std::make_unique<ovt::io::MemoryFile>(mp4.bytes, "memory.mp4"));
  CHECK(ovt_container_demux_check(o.c, nullptr) == OVT_E_INVALID_ARG);
}

TEST_CASE("demux_check: an MP4 whose track matches its stream returns an empty DiagnosticList",
          "[container][demux_check][fast]") {
  const auto mp4 = make_mp4(10);
  Opened o(std::make_unique<ovt::io::MemoryFile>(mp4.bytes, "memory.mp4"));
  const auto [st, list] = demux_check(o.c);
  REQUIRE(st == OVT_OK);
  CHECK(rows(list).empty());
  // The same answer as match_tracks() plus a full read on the same file (acceptance test 1 on the synthetic MP4).
  CHECK(rows(list) == reference_rows(o.c, std::make_unique<ovt::io::MemoryFile>(mp4.bytes, "memory.mp4"), "isobmff"));
  // The handle stays usable: the demuxer was opened and closed inside the call.
  CHECK(ovt_container_track_count(o.c) == 1);
  const auto again = demux_check(o.c);
  CHECK(again.first == OVT_OK);
  CHECK(again.second == list);  // deterministic (§0.7.5)
}

TEST_CASE("demux_check: an IVF stream matches the reader's track (#1554)", "[container][demux_check][fast]") {
  // Before WI-1.240c the IVF reader built no TrackInfo, so libavformat's one stream had no track to match and this
  // file gave CNT-0903 (§8.1.4 step 5; the unmatched-stream rule itself is covered by match_tracks_test.cpp).
  const auto path = std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/fuzz/corpus/ivf/seed_0_av1_gop.ivf";
  Opened o(ovt::io::RandomAccessFile::open(path.string()));
  REQUIRE(std::string(ovt_container_format(o.c)) == "ivf");
  REQUIRE(ovt_container_track_count(o.c) == 1);
  const auto [st, list] = demux_check(o.c);
  REQUIRE(st == OVT_OK);
  CHECK(rows(list).empty());
}

TEST_CASE("demux_check: a stream without a Role A track is CNT-0903", "[container][demux_check][fast]") {
  // Every reader lists its tracks since WI-1.240c (#1554), so the same IVF file opens under a stub reader with none:
  // libavformat's one stream then has no track to match (§8.1.4 step 5).
  const auto path = std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/fuzz/corpus/ivf/seed_0_av1_gop.ivf";
  Opened o(ovt::io::RandomAccessFile::open(path.string()));
  o.c->reader = std::make_unique<ovt::container::Reader>();
  REQUIRE(ovt_container_track_count(o.c) == 0);
  const auto [st, list] = demux_check(o.c);
  REQUIRE(st == OVT_OK);
  const Rows got = rows(list);
  REQUIRE(got.size() == 1);
  CHECK(got[0].first == "CNT-0903");
  CHECK(got[0].second.find("stream 0") != std::string::npos);
}

TEST_CASE("demux_check: a headerless raw file has no libavformat demuxer (OVT_E_UNSUPPORTED)",
          "[container][demux_check][fast]") {
  // Acceptance test 3, core half: `ovt probe --demux-check` turns this status into one CLI-0012 naming the format.
  const Bytes frames(static_cast<size_t>(16 * 16 * 3 / 2 * 2), 0x80);  // two 16x16 yuv420p frames
  ovt_File handle{std::make_unique<ovt::io::MemoryFile>(frames, "clip.yuv")};
  ovt_Container* c = nullptr;
  REQUIRE(ovt_container_open_format(&handle, "raw", "16x16:yuv420p", nullptr, &c) == OVT_OK);
  REQUIRE(std::string(ovt_container_format(c)) == "raw");
  const auto [st, list] = demux_check(c);
  CHECK(st == OVT_E_UNSUPPORTED);
  CHECK(list.empty());
  ovt_container_close(c);
}

TEST_CASE("demux_check: every corpus MP4 gives the diagnostics of match_tracks (acceptance test 1)",
          "[container][demux_check][needs-corpus]") {
  std::ifstream in(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "tests/corpora/manifest.json");
  REQUIRE(in);
  const auto manifest = nlohmann::json::parse(in);
  int checked = 0;
  for (const auto& entry : manifest.at("entries")) {
    const auto containers = entry.value("containers", std::vector<std::string>{});
    if (containers.size() != 1 || containers.front() != "isobmff" || entry.value("unverified", false)) {
      continue;
    }
    const std::string id = entry.at("id");
    if (id.find("_broken_") != std::string::npos) {
      continue;
    }
    const auto path = ovt::test::corpus_path(id);
    if (!path) {
      if (!entry.value("manual_download", false)) {
        CHECK_FALSE(ovt::test::require_corpora());
      }
      continue;
    }
    INFO(id << ": " << *path);
    Opened o(ovt::io::RandomAccessFile::open(path->string()));
    const auto [st, list] = demux_check(o.c);
    if (st != OVT_OK) {
      // The Demuxer cannot open the file (see match_tracks_test.cpp: such an entry is not part of the sweep).
      WARN(id << ": ovt_container_demux_check returned " << ovt_status_string(st));
      CHECK(st != OVT_E_INVALID_ARG);
      continue;
    }
    CHECK(rows(list) ==
          reference_rows(o.c, ovt::io::RandomAccessFile::open(path->string()), "isobmff", read_error_expected(id)));
    ++checked;
  }
  if (checked == 0) {
    SKIP("no corpus MP4 is present");
  }
}
