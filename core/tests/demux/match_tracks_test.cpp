// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of track ↔ stream matching, the sample_index mapping and seek_to_sample (chapter 08 §8.1.4, §8.7.3, §8.7.5;
// WI-1.232). The fast cases use in-memory files; the corpus cases run when the files are in the corpus cache.

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "demux/demuxer.h"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "mp4_fixture.h"
#include "ovt/container.h"
#include "test_support/corpus.h"

namespace {

using ovt::demux::Demuxer;
using ovt::demux::match_tracks;
using ovt::demux::sample_map_from;
using ovt::test::demux_fixture::Bytes;
using ovt::test::demux_fixture::make_mp4;
using ovt::test::demux_fixture::Mp4;

using Tracks = std::vector<std::unique_ptr<ovt::fb::TrackInfoT>>;
using Tables = std::vector<std::unique_ptr<ovt::fb::SampleTableT>>;

// Role A of a file: every TrackInfo and SampleTable the container reader builds, through the C API.
struct RoleA {
  Tracks tracks;
  Tables tables;
};

RoleA role_a(std::unique_ptr<ovt::io::RandomAccessFile> file) {
  ovt_File handle{std::move(file)};
  ovt_Container* c = nullptr;
  REQUIRE(ovt_container_open(&handle, &c) == OVT_OK);
  RoleA out;
  const int n = ovt_container_track_count(c);
  for (int i = 0; i < n; ++i) {
    ovt_Buffer buf{};
    if (ovt_container_track_info(c, i, &buf) != OVT_OK) {
      break;  // the reader of this format builds no TrackInfo
    }
    out.tracks.emplace_back(flatbuffers::GetRoot<ovt::fb::TrackInfo>(buf.data)->UnPack());
    delete[] buf.data;  // NOLINT(cppcoreguidelines-owning-memory): ovt_buffer_free() is in the shared library; rule 3a
                        // buffers are new[]
    ovt_Buffer st{};
    REQUIRE(ovt_container_sample_table(c, i, 0, 0, &st) == OVT_OK);
    out.tables.emplace_back(flatbuffers::GetRoot<ovt::fb::SampleTable>(st.data)->UnPack());
    delete[] st.data;  // NOLINT(cppcoreguidelines-owning-memory): as above
  }
  ovt_container_close(c);
  return out;
}

RoleA role_a(const Bytes& bytes) {
  return role_a(std::make_unique<ovt::io::MemoryFile>(bytes, "memory"));
}

std::unique_ptr<Demuxer> open_demuxer(const Bytes& bytes, std::string_view hint) {
  auto r = Demuxer::open(std::make_shared<ovt::io::MemoryFile>(bytes, "memory"), hint);
  INFO("open: " << r.message());
  REQUIRE(r.has_value());
  return std::move(r).value();
}

// Matches and hands every matched stream its sample map, like the stream-open path does.
std::vector<ovt::fb::DiagnosticT> match_and_map(Demuxer& d, RoleA& a) {
  auto diags = match_tracks(a.tracks, d);
  for (size_t i = 0; i < a.tracks.size(); ++i) {
    if (a.tracks[i]->avstream_index >= 0) {
      d.set_sample_map(a.tracks[i]->avstream_index, sample_map_from(*a.tables[i]));
    }
  }
  return diags;
}

std::vector<std::string> codes(const std::vector<ovt::fb::DiagnosticT>& diags) {
  std::vector<std::string> out;
  out.reserve(diags.size());
  for (const auto& d : diags) {
    out.push_back(d.code);
  }
  return out;
}

std::vector<ovt::demux::Packet> read_all(Demuxer& d, std::vector<Bytes>* payloads = nullptr) {
  std::vector<ovt::demux::Packet> out;
  for (;;) {
    auto r = d.read_packet();
    REQUIRE(r.has_value());
    if (!r.value()) {
      return out;
    }
    out.push_back(*r.value());
    if (payloads != nullptr) {
      payloads->emplace_back(r.value()->data.begin(), r.value()->data.end());
    }
  }
}

}  // namespace

// ---- match_tracks (§8.1.4) -----------------------------------------------------------------------------------------

TEST_CASE("match: a track and its stream match by track_ID without a diagnostic", "[demux][match][fast]") {
  const Mp4 m = make_mp4();
  RoleA a = role_a(m.bytes);
  REQUIRE(a.tracks.size() == 1);
  CHECK(a.tracks[0]->avstream_index == -1);
  auto d = open_demuxer(m.bytes, "isobmff");
  const auto diags = match_tracks(a.tracks, *d);
  CHECK(codes(diags).empty());
  CHECK(a.tracks[0]->avstream_index == 0);
  CHECK(a.tracks[0]->diagnostics.empty());
  // Idempotent: a second run starts from a clean slate.
  CHECK(codes(match_tracks(a.tracks, *d)).empty());
  CHECK(a.tracks[0]->avstream_index == 0);
}

TEST_CASE("match: a renumbered stream matches by order within its media type (CNT-0902)", "[demux][match][fast]") {
  const Mp4 m = make_mp4();
  RoleA a = role_a(m.bytes);
  a.tracks[0]->track_id = 99;  // libavformat reports 7
  auto d = open_demuxer(m.bytes, "isobmff");
  const auto diags = match_tracks(a.tracks, *d);
  REQUIRE(codes(diags) == std::vector<std::string>{"CNT-0902"});
  CHECK(diags[0].severity == ovt::fb::Severity::Info);
  CHECK(a.tracks[0]->avstream_index == 0);
}

TEST_CASE("match: a stream without a track is CNT-0903, a track without a stream CNT-0901", "[demux][match][fast]") {
  const Mp4 m = make_mp4();
  auto d = open_demuxer(m.bytes, "isobmff");
  SECTION("no tracks at all") {
    Tracks none;
    const auto diags = match_tracks(none, *d);
    CHECK(codes(diags) == std::vector<std::string>{"CNT-0903"});
    CHECK(diags[0].severity == ovt::fb::Severity::Info);
  }
  SECTION("a second video track libavformat does not expose") {
    RoleA a = role_a(m.bytes);
    auto extra =
        std::make_unique<ovt::fb::TrackInfoT>(*a.tracks[0]);  // NOLINT(performance-unnecessary-copy-initialization)
    extra->track_id = 42;
    extra->index = 1;
    a.tracks.push_back(std::move(extra));
    const auto diags = match_tracks(a.tracks, *d);
    REQUIRE(codes(diags) == std::vector<std::string>{"CNT-0901"});
    CHECK(diags[0].severity == ovt::fb::Severity::Warning);
    CHECK(diags[0].message.find("42") != std::string::npos);
    CHECK(a.tracks[0]->avstream_index == 0);
    CHECK(a.tracks[1]->avstream_index == -1);
  }
  SECTION("a metadata track is not expected to be a stream") {
    RoleA a = role_a(m.bytes);
    auto meta = std::make_unique<ovt::fb::TrackInfoT>();
    meta->track_id = 5;
    meta->handler = ovt::fb::HandlerType::Metadata;
    a.tracks.push_back(std::move(meta));
    CHECK(codes(match_tracks(a.tracks, *d)).empty());
  }
}

TEST_CASE("match: two tracks with one track_ID match the first and name the other (CNT-0901)", "[demux][match][fast]") {
  const Mp4 m = make_mp4();
  RoleA a = role_a(m.bytes);
  auto dup = std::make_unique<ovt::fb::TrackInfoT>(*a.tracks[0]);
  dup->index = 1;  // same track_id 7
  a.tracks.push_back(std::move(dup));
  auto d = open_demuxer(m.bytes, "isobmff");
  const auto diags = match_tracks(a.tracks, *d);
  REQUIRE(codes(diags) == std::vector<std::string>{"CNT-0901"});  // once, not again at step 6
  CHECK(a.tracks[0]->avstream_index == 0);
  CHECK(a.tracks[1]->avstream_index == -1);
}

TEST_CASE("match: verification reports codec type, extradata and frame count differences", "[demux][match][fast]") {
  const Mp4 m = make_mp4();
  auto d = open_demuxer(m.bytes, "isobmff");
  RoleA a = role_a(m.bytes);
  REQUIRE_FALSE(a.tracks[0]->codec_private.empty());
  REQUIRE(a.tracks[0]->codec_private[0]->fourcc == "avcC");
  CHECK(a.tracks[0]->codec_private[0]->bytes == m.avcc);  // acceptance test 1: codec_private byte comparison passes

  SECTION("extradata") {
    a.tracks[0]->codec_private[0]->bytes.back() ^= 0xFFU;
    const auto diags = match_tracks(a.tracks, *d);
    REQUIRE(codes(diags) == std::vector<std::string>{"CNT-0901"});
    CHECK(diags[0].severity == ovt::fb::Severity::Warning);
    CHECK(diags[0].message.find("extradata") != std::string::npos);
    CHECK(a.tracks[0]->avstream_index == 0);  // kept
    REQUIRE(a.tracks[0]->diagnostics.size() == 1);
    CHECK(a.tracks[0]->diagnostics[0]->code == "CNT-0901");
  }
  SECTION("hvcC of an hev1 entry is only Info") {
    a.tracks[0]->codec_private[0]->fourcc = "hvcC";
    a.tracks[0]->sample_entry_fourcc = "hev1";
    const auto diags = match_tracks(a.tracks, *d);
    REQUIRE(codes(diags) == std::vector<std::string>{"CNT-0901"});
    CHECK(diags[0].severity == ovt::fb::Severity::Info);
  }
  SECTION("vpcC is never compared") {
    a.tracks[0]->codec_private[0]->fourcc = "vpcC";
    a.tracks[0]->codec_private[0]->bytes = {1, 2, 3};
    CHECK(codes(match_tracks(a.tracks, *d)).empty());
  }
  SECTION("frame count") {
    a.tracks[0]->sample_count += 1;
    const auto diags = match_tracks(a.tracks, *d);
    REQUIRE(codes(diags) == std::vector<std::string>{"CNT-0901"});
    CHECK(diags[0].message.find("frame count") != std::string::npos);
  }
  SECTION("frame count of a fragmented file is not compared") {
    a.tracks[0]->sample_count += 1;
    a.tracks[0]->is_fragmented = true;
    CHECK(codes(match_tracks(a.tracks, *d)).empty());
  }
  SECTION("codec type") {
    a.tracks[0]->handler = ovt::fb::HandlerType::Audio;
    const auto diags = match_tracks(a.tracks, *d);
    REQUIRE_FALSE(diags.empty());
    CHECK(diags[0].code == "CNT-0901");
    CHECK(diags[0].message.find("codec type") != std::string::npos);
  }
}

TEST_CASE("match: a one-track elementary stream maps trivially", "[demux][match][fast]") {
  Bytes ivf;
  ovt::test::demux_fixture::put(ivf, std::string_view("DKIF\0\0\x20\0VP80\x10\0\x10\0\x1e\0\0\0\x01\0\0\0", 24));
  ovt::test::demux_fixture::put32le(ivf, 3);
  ovt::test::demux_fixture::put32le(ivf, 0);
  for (uint32_t i = 0; i < 3; ++i) {
    ovt::test::demux_fixture::put32le(ivf, 10);
    ovt::test::demux_fixture::put32le(ivf, i);
    ovt::test::demux_fixture::put32le(ivf, 0);
    ivf.insert(ivf.end(), 10, static_cast<uint8_t>(i));
  }
  // The IVF reader has no TrackInfo yet: the one track of a single-stream format is track_ID 1 (§8.1.4).
  RoleA a;
  auto track = std::make_unique<ovt::fb::TrackInfoT>();
  track->track_id = 1;
  track->handler = ovt::fb::HandlerType::Video;
  a.tracks.push_back(std::move(track));
  auto d = open_demuxer(ivf, "ivf");
  const auto diags = match_tracks(a.tracks, *d);
  CHECK(codes(diags).empty());
  REQUIRE(a.tracks.size() == 1);
  CHECK(a.tracks[0]->avstream_index == 0);
}

TEST_CASE("match: describe_matches lists the pairs and the diagnostics", "[demux][match][fast]") {
  const Mp4 m = make_mp4();
  RoleA a = role_a(m.bytes);
  a.tracks[0]->codec_private[0]->bytes.back() ^= 0xFFU;
  auto d = open_demuxer(m.bytes, "isobmff");
  const auto diags = match_tracks(a.tracks, *d);
  const std::string text = ovt::demux::describe_matches(a.tracks, *d, diags);
  CHECK(text.find("track_ID 7 (vide) -> stream 0\n") == 0);
  CHECK(text.find("WARNING CNT-0901 ") != std::string::npos);
  Tracks none;
  CHECK(ovt::demux::describe_matches(none, *d, match_tracks(none, *d)).find("stream 0 -> no track") == 0);
}

// ---- sample_index (§8.7.3) -----------------------------------------------------------------------------------------

TEST_CASE("sample_index: ISOBMFF packets are numbered 0,1,2,... by file position", "[demux][match][fast]") {
  const Mp4 m = make_mp4(12);
  RoleA a = role_a(m.bytes);
  auto d = open_demuxer(m.bytes, "isobmff");
  CHECK(codes(match_and_map(*d, a)).empty());
  const auto got = read_all(*d);
  REQUIRE(got.size() == 12);
  for (size_t i = 0; i < got.size(); ++i) {
    CHECK(got[i].sample_index == static_cast<int64_t>(i));
  }
  CHECK(d->diagnostics().empty());
}

TEST_CASE("sample_index: without a map every packet is -1 and nothing is reported", "[demux][match][fast]") {
  const Mp4 m = make_mp4();
  auto d = open_demuxer(m.bytes, "isobmff");
  for (const auto& p : read_all(*d)) {
    CHECK(p.sample_index == -1);
  }
  CHECK(d->diagnostics().empty());
}

TEST_CASE("sample_index: a packet whose position is unknown is matched by DTS, then CNT-0904", "[demux][match][fast]") {
  const Mp4 m = make_mp4();
  RoleA a = role_a(m.bytes);
  auto d = open_demuxer(m.bytes, "isobmff");
  match_and_map(*d, a);
  SECTION("positions that match nothing: DTS decides") {
    ovt::demux::SampleMap map = sample_map_from(*a.tables[0]);
    for (auto& o : map.offset) {
      o += 1;  // no exact offset match
    }
    d->set_sample_map(0, std::move(map));
    const auto got = read_all(*d);
    REQUIRE(got.size() == m.sizes.size());
    for (size_t i = 0; i < got.size(); ++i) {
      CHECK(got[i].sample_index == static_cast<int64_t>(i));
    }
    CHECK(d->diagnostics().empty());
  }
  SECTION("neither matches: -1 and one CNT-0904 for the stream") {
    ovt::demux::SampleMap map = sample_map_from(*a.tables[0]);
    for (auto& o : map.offset) {
      o += 1;
    }
    for (auto& t : map.dts) {
      t += 1000;
    }
    d->set_sample_map(0, std::move(map));
    for (const auto& p : read_all(*d)) {
      CHECK(p.sample_index == -1);
    }
    REQUIRE(d->diagnostics().size() == 1);
    CHECK(d->diagnostics()[0].code == "CNT-0904");
    CHECK(d->diagnostics()[0].severity == ovt::fb::Severity::Info);
  }
}

// ---- seek_to_sample (§8.7.5) ---------------------------------------------------------------------------------------

TEST_CASE("seek_to_sample: the next packet is the sync sample at or before the target", "[demux][match][fast]") {
  const Mp4 m = make_mp4(20);  // sync samples 0, 5, 10, 15
  RoleA a = role_a(m.bytes);
  auto d = open_demuxer(m.bytes, "isobmff");
  match_and_map(*d, a);
  for (int i = 0; i < 12; ++i) {
    REQUIRE(d->read_packet().has_value());  // move past the target so the seek really goes back
  }
  const auto st = d->seek_to_sample(0, 13);
  INFO(st.message());
  REQUIRE(st.has_value());
  int64_t expected = 10;
  bool first = true;
  for (;;) {
    auto r = d->read_packet();
    REQUIRE(r.has_value());
    if (!r.value()) {
      break;
    }
    if (first) {
      CHECK(r.value()->keyframe);
      CHECK(r.value()->sample_index <= 13);
      first = false;
    }
    CHECK(r.value()->sample_index == expected++);  // no gaps up to the end
  }
  CHECK(expected == 20);

  CHECK(d->seek_to_sample(0, 20).status() == OVT_E_INVALID_ARG);
  CHECK(d->seek_to_sample(0, -1).status() == OVT_E_INVALID_ARG);
  CHECK(d->seek_to_sample(3, 0).status() == OVT_E_INVALID_ARG);
}

TEST_CASE("seek_to_sample: a stream without a map is OVT_E_UNSUPPORTED", "[demux][match][fast]") {
  const Mp4 m = make_mp4();
  auto d = open_demuxer(m.bytes, "isobmff");
  CHECK(d->seek_to_sample(0, 0).status() == OVT_E_UNSUPPORTED);
}

TEST_CASE("seek_to_sample: a map with offsets only seeks through the AVIOContext", "[demux][match][fast]") {
  // An IVF stand-in for an elementary stream: libavformat could seek it by time, but the offsets-only map takes the
  // §8.7.5 path of Annex B / OBU streams.
  Bytes ivf;
  std::vector<uint64_t> header_offsets;
  ovt::test::demux_fixture::put(ivf, std::string_view("DKIF\0\0\x20\0VP80\x10\0\x10\0\x1e\0\0\0\x01\0\0\0", 24));
  ovt::test::demux_fixture::put32le(ivf, 9);
  ovt::test::demux_fixture::put32le(ivf, 0);
  for (uint32_t i = 0; i < 9; ++i) {
    header_offsets.push_back(ivf.size());
    ovt::test::demux_fixture::put32le(ivf, 10);
    ovt::test::demux_fixture::put32le(ivf, i);
    ovt::test::demux_fixture::put32le(ivf, 0);
    ivf.insert(ivf.end(), 10, static_cast<uint8_t>(0xB0 + i));
  }
  auto d = open_demuxer(ivf, "ivf");
  ovt::demux::SampleMap map;
  map.offset = header_offsets;
  d->set_sample_map(0, std::move(map));
  for (int i = 0; i < 7; ++i) {
    REQUIRE(d->read_packet().has_value());
  }
  REQUIRE(d->seek_to_sample(0, 3).has_value());
  for (int64_t want = 3; want < 9; ++want) {
    auto r = d->read_packet();
    REQUIRE(r.has_value());
    REQUIRE(r.value().has_value());
    CHECK(r.value()->sample_index == want);
    CHECK(r.value()->data.front() == static_cast<uint8_t>(0xB0 + want));
  }
  REQUIRE_FALSE(d->read_packet().value().has_value());
}

// ---- corpus (acceptance tests 1-3) ---------------------------------------------------------------------------------

namespace {

// A CNT-0901 "extradata differs" finding: (track_ID, configuration box bytes, libavformat extradata bytes).
using ExtradataFinding = std::tuple<int64_t, uint64_t, uint64_t>;

// The findings of one entry's manifest `expected.cnt_0901` (#1751); empty when it has none.
// SPEC-ASSUMPTION(#1751): WI-1.232 acceptance test 1 accepts the extradata mismatches the manifest lists, exactly.
std::multiset<ExtradataFinding> expected_extradata_findings(const nlohmann::json& entry) {
  std::multiset<ExtradataFinding> out;
  if (!entry.contains("expected") || !entry.at("expected").contains("cnt_0901")) {
    return out;
  }
  for (const auto& f : entry.at("expected").at("cnt_0901")) {
    REQUIRE(f.at("item") == "extradata");
    out.emplace(f.at("track_ID").get<int64_t>(), f.at("ours").get<uint64_t>(), f.at("libavformat").get<uint64_t>());
  }
  return out;
}

// Opens `path` twice (Role A and Role B), matches and checks the §8.1.4 acceptance conditions. Returns false when the
// demuxer cannot open the file (the entry is then not part of the sweep).
bool check_corpus_file(const std::filesystem::path& path, const std::multiset<ExtradataFinding>& expected = {}) {
  auto file_a = ovt::io::RandomAccessFile::open(path.string());
  RoleA a = role_a(std::move(file_a));
  auto r = Demuxer::open(ovt::io::RandomAccessFile::open(path.string()), "isobmff");
  if (!r.has_value()) {
    WARN("not opened by the Demuxer: " << path << ": " << r.message());
    return false;
  }
  Demuxer& d = *r.value();
  const auto diags = match_and_map(d, a);
  for (const auto& t : a.tracks) {
    if (t->handler != ovt::fb::HandlerType::Video && t->handler != ovt::fb::HandlerType::Audio &&
        t->handler != ovt::fb::HandlerType::Subtitle) {
      continue;
    }
    INFO(path << " track_ID " << t->track_id << " (" << t->handler_fourcc << ")");
    const bool named = std::ranges::any_of(diags, [&](const auto& dg) {
      return dg.code == "CNT-0901" && dg.message.find("track_ID " + std::to_string(t->track_id)) != std::string::npos;
    });
    CHECK((t->avstream_index >= 0 || named));
  }
  // codec_private byte comparison passes for avcC / hvcC / av1C (a mismatch would be a CNT-0901 on the pair), except
  // for the mismatches the manifest lists, which must all occur with the listed byte counts and nothing else (#1751).
  static const std::regex finding(
      R"(^track_ID (\d+) / stream \d+: extradata differs from the \w+ payload \((\d+) vs (\d+) bytes\)$)");
  std::multiset<ExtradataFinding> got;
  for (const auto& dg : diags) {
    INFO(path << ": " << dg.code << " " << dg.message);
    if (dg.message.find("extradata differs") == std::string::npos) {
      continue;
    }
    std::smatch m;
    REQUIRE(std::regex_match(dg.message, m, finding));
    CHECK(dg.code == "CNT-0901");
    got.emplace(std::stoll(m[1].str()), std::stoull(m[3].str()), std::stoull(m[2].str()));
  }
  INFO(path << ": " << got.size() << " extradata findings, " << expected.size() << " listed in the manifest");
  CHECK(got == expected);
  return true;
}

}  // namespace

TEST_CASE("match: every corpus MP4 matches all vide/soun/subt tracks (acceptance test 1)",
          "[demux][match][needs-corpus]") {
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
    if (check_corpus_file(*path, expected_extradata_findings(entry))) {
      ++checked;
    }
  }
  if (checked == 0) {
    SKIP("no corpus MP4 is present");
  }
}

TEST_CASE("sample_index: a fragmented MP4 reads 0,1,2,... without gaps (acceptance test 2)",
          "[demux][match][needs-corpus]") {
  // mpegff_10_fragments: a fragmented container-smoke file (cta_cmaf_video_cmfv stays unverified until #517).
  const auto path = ovt::test::corpus_or_skip("mpegff_10_fragments");
  RoleA a = role_a(ovt::io::RandomAccessFile::open(path.string()));
  auto r = Demuxer::open(ovt::io::RandomAccessFile::open(path.string()), "isobmff");
  REQUIRE(r.has_value());
  match_and_map(*r.value(), a);
  const auto got = read_all(*r.value());
  REQUIRE(got.size() > 10);
  std::map<int, int64_t> next;  // per stream: the file may interleave audio and video
  for (const auto& p : got) {
    REQUIRE(p.sample_index == next[p.avstream_index]++);
  }
}

TEST_CASE("seek_to_sample: sample 500 starts at a sync sample at or before it (acceptance test 3)",
          "[demux][match][fast]") {
  const Mp4 m = make_mp4(620);  // sync samples every 5th
  RoleA a = role_a(m.bytes);
  REQUIRE(a.tables.at(0)->count > 500);
  auto d = open_demuxer(m.bytes, "isobmff");
  match_and_map(*d, a);
  REQUIRE(d->seek_to_sample(0, 503).has_value());
  auto first = d->read_packet();
  REQUIRE(first.has_value());
  REQUIRE(first.value().has_value());
  CHECK(first.value()->keyframe);
  int64_t next = first.value()->sample_index;
  CHECK(next == 500);
  while (next < 503) {
    auto p = d->read_packet();
    REQUIRE(p.has_value());
    REQUIRE(p.value().has_value());
    ++next;
    REQUIRE(p.value()->sample_index == next);
  }
  REQUIRE(d->seek_to_sample(0, 500).has_value());
  CHECK(d->read_packet().value()->sample_index == 500);
}

TEST_CASE("sample_map_from: a timescale above INT32_MAX or a hostile dts never overflows", "[demux][match][fast]") {
  const Mp4 m = make_mp4();
  RoleA a = role_a(m.bytes);
  auto d = open_demuxer(m.bytes, "isobmff");
  match_and_map(*d, a);
  SECTION("timescale above INT32_MAX") {
    a.tables[0]->timescale = 0x90000000U;
    CHECK(sample_map_from(*a.tables[0]).dts.empty());
  }
  SECTION("extreme dts") {
    ovt::demux::SampleMap map = sample_map_from(*a.tables[0]);
    for (auto& o : map.offset) {
      o += 1;
    }
    for (auto& t : map.dts) {
      t = std::numeric_limits<int64_t>::max();
    }
    d->set_sample_map(0, map);
    for (const auto& p : read_all(*d)) {
      CHECK(p.sample_index == -1);
    }
    CHECK(d->seek_to_sample(0, 3).has_value());  // the rescale saturates; the offsets path answers
  }
}
