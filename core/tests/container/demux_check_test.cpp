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
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/container.hpp"
#include "container/ebml/matroska_reader.hpp"
#include "demux/demuxer.h"
#include "demux/mkv_fixture.h"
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
using ovt::test::demux_fixture::make_mkv;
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

// ---- Matroska: packet -> sample mapping through the block payload position (WI-4.203, §8.7.3 step 3 (#1559, rc126))
// --------

namespace {

// The `sample_index` of every packet of the Matroska/WebM file at `path`, per container track number, in packet
// order, after installing the SampleMap (with the block positions) the way ovt_container_demux_check does.
struct MkvMapping {
  std::map<uint64_t, std::vector<int64_t>> indices;
  std::map<uint64_t, std::vector<int64_t>> positions;         // AVPacket::pos per packet
  std::map<uint64_t, uint64_t> samples;                       // SampleTable.count per track
  std::map<uint64_t, std::vector<uint64_t>> table_offset;     // SampleTable.offset per track
  std::map<uint64_t, std::vector<uint64_t>> table_block_pos;  // Reader::sample_positions per track
  std::vector<ovt::fb::DiagnosticT> diagnostics;
};

MkvMapping map_mkv(const std::shared_ptr<ovt::io::RandomAccessFile>& file, bool with_block_pos) {
  MkvMapping out;
  ovt_status why = OVT_OK;
  const auto reader = ovt::container::ebml::make_reader(*file, &why);
  REQUIRE(reader != nullptr);
  std::vector<std::unique_ptr<ovt::fb::TrackInfoT>> tracks;
  std::vector<std::unique_ptr<ovt::fb::SampleTableT>> tables;
  std::vector<std::vector<uint64_t>> positions;
  for (int i = 0; i < reader->track_count(); ++i) {
    const Bytes info = reader->track_info(i);
    REQUIRE_FALSE(info.empty());
    tracks.emplace_back(flatbuffers::GetRoot<ovt::fb::TrackInfo>(info.data())->UnPack());
    const Bytes table = reader->sample_table(i, 0, 0);
    REQUIRE_FALSE(table.empty());
    tables.emplace_back(flatbuffers::GetRoot<ovt::fb::SampleTable>(table.data())->UnPack());
    positions.push_back(reader->sample_positions(i));
  }
  auto opened = Demuxer::open(file, "ebml");
  REQUIRE(opened.has_value());
  Demuxer& d = *opened.value();
  out.diagnostics = ovt::demux::match_tracks(tracks, d);
  std::map<int, uint64_t> track_of;
  for (size_t i = 0; i < tracks.size(); ++i) {
    if (tracks[i]->avstream_index < 0) {
      continue;
    }
    track_of[tracks[i]->avstream_index] = tracks[i]->track_id;
    out.samples[tracks[i]->track_id] = tables[i]->count;
    out.table_offset[tracks[i]->track_id] = tables[i]->offset;
    out.table_block_pos[tracks[i]->track_id] = positions[i];
    ovt::demux::SampleMap map = ovt::demux::sample_map_from(*tables[i]);
    if (with_block_pos) {
      REQUIRE(positions[i].size() == map.offset.size());
      map.block_pos = positions[i];
    }
    d.set_sample_map(tracks[i]->avstream_index, std::move(map));
  }
  for (;;) {
    auto p = d.read_packet();
    REQUIRE(p.has_value());
    if (!p.value()) {
      break;
    }
    const auto it = track_of.find(p.value()->avstream_index);
    if (it != track_of.end()) {
      out.indices[it->second].push_back(p.value()->sample_index);
      out.positions[it->second].push_back(p.value()->file_pos);
    }
  }
  const auto& more = d.diagnostics();
  out.diagnostics.insert(out.diagnostics.end(), more.begin(), more.end());
  return out;
}

MkvMapping map_mkv(const std::filesystem::path& path, bool with_block_pos) {
  return map_mkv(std::shared_ptr<ovt::io::RandomAccessFile>(ovt::io::RandomAccessFile::open(path.string())),
                 with_block_pos);
}

// Every packet of every mapped track got its own sample, in order: sample_index = 0, 1, 2, ...
void check_one_to_one(const MkvMapping& m) {
  REQUIRE_FALSE(m.indices.empty());
  for (const auto& [track, idx] : m.indices) {
    INFO("track " << track);
    CHECK(idx.size() == m.samples.at(track));
    bool in_order = true;
    for (size_t i = 0; i < idx.size(); ++i) {
      in_order = in_order && idx[i] == static_cast<int64_t>(i);
    }
    CHECK(in_order);
  }
  for (const auto& dg : m.diagnostics) {
    CHECK(dg.code != "CNT-0904");
  }
}

}  // namespace

TEST_CASE("demux: lacing_xiph.webm packets of one laced block map to consecutive samples",
          "[container][demux_check][needs-corpus][fast]") {
  const auto path = ovt::test::corpus_or_skip("syn_webm_lacing_xiph");
  const MkvMapping m = map_mkv(path, true);
  check_one_to_one(m);  // AT2: sample_index +1 per packet, all four packets of each block
  const auto& pos = m.positions.at(1);
  REQUIRE(pos.size() >= 8);
  CHECK(pos[0] == pos[1]);  // libavformat reports the block payload for every frame of a laced block
  CHECK(pos[0] == pos[3]);
  CHECK(pos[3] != pos[4]);
}

TEST_CASE("demux: a synthetic Matroska file with SimpleBlocks, BlockGroups and lacing maps every packet",
          "[container][demux_check][fast]") {
  // WI-4.203 / #1559: libavformat's `pos` is the payload of the SimpleBlock, or of the inner Block of a BlockGroup,
  // for every frame of a laced block; the frames map to consecutive samples in order.
  const auto fx = make_mkv();
  const MkvMapping m = map_mkv(std::make_shared<ovt::io::MemoryFile>(fx.bytes, "fixture.mkv"), true);
  check_one_to_one(m);
  REQUIRE(m.indices.contains(1));
  CHECK(m.table_offset.at(1) == fx.frame_offset);
  std::vector<uint64_t> expected_pos;
  expected_pos.reserve(fx.frame_block.size());
  for (const uint64_t blk : fx.frame_block) {
    expected_pos.push_back(fx.block_pos[blk]);
  }
  CHECK(m.table_block_pos.at(1) == expected_pos);
  const auto& pos = m.positions.at(1);
  REQUIRE(pos.size() == expected_pos.size());
  for (size_t i = 0; i < pos.size(); ++i) {
    INFO("packet " << i);
    CHECK(pos[i] == static_cast<int64_t>(expected_pos[i]));
  }
}

TEST_CASE("demux: mkv_test1 (SimpleBlocks only) maps every packet to its sample",
          "[container][demux_check][needs-corpus][fast]") {
  check_one_to_one(map_mkv(ovt::test::corpus_or_skip("mkv_test1"), true));
}

TEST_CASE("demux: mkv_test2 (BlockGroups beside SimpleBlocks) maps every packet to its sample",
          "[container][demux_check][needs-corpus][slow]") {
  check_one_to_one(map_mkv(ovt::test::corpus_or_skip("mkv_test2"), true));
}

TEST_CASE("demux: sample_by_block_pos orders the frames of a block and falls back on a miss",
          "[container][demux_check][fast]") {
  ovt::demux::SampleMap map;
  map.offset = {100, 110, 120, 200, 210, 300};
  map.block_pos = {90, 90, 90, 190, 190, 290};
  using ovt::demux::sample_by_block_pos;
  CHECK(sample_by_block_pos(map, -1, 90) == 0);
  CHECK(sample_by_block_pos(map, 0, 90) == 1);
  CHECK(sample_by_block_pos(map, 1, 90) == 2);
  CHECK(sample_by_block_pos(map, 2, 90) == -1);  // a fourth packet of a three-frame block
  CHECK(sample_by_block_pos(map, 2, 190) == 3);
  CHECK(sample_by_block_pos(map, 4, 290) == 5);
  CHECK(sample_by_block_pos(map, -1, 190) == 3);  // after a seek
  CHECK(sample_by_block_pos(map, -1, 91) == -1);  // no such block
  CHECK(sample_by_block_pos(map, 0, -1) == -1);   // pos unknown
  map.block_pos.clear();
  CHECK(sample_by_block_pos(map, -1, 90) == -1);  // no block positions: the offset search maps instead
}
