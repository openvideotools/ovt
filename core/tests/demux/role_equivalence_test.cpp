// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.215b (chapter 08 §8.1.1 rule 4, #1358): Matroska and MPEG-TS feed the analysis path through their own readers
// (Role A). Acceptance test 1: the unit bytes Role A produces for a track equal those of the libavformat packet path
// (Role B) for the same track; acceptance test 2: Reader::seek_sample lands on a Cues-listed keyframe. Plus the MPEG-TS
// track_info() built from the PMT.

#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <flatbuffers/flatbuffers.h>
#include <nlohmann/json.hpp>

#include "container/container.hpp"
#include "container/ebml/ebml_walk.hpp"
#include "index/unit_source.h"
#include "io/ovt_file.hpp"
#include "mkv_fixture.h"
#include "ovt/container.h"
#include "ovt/status.h"
#include "ovt_container_generated.h"
#include "test_support/corpus.h"

namespace {

namespace fb = ovt::fb;
using Bytes = std::vector<uint8_t>;
using Units = std::vector<Bytes>;

std::filesystem::path fixture(std::string_view name) {
  return std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/container_stream" / name;
}

// An opened container over a file on disk.
struct Opened {
  ovt_File handle;
  ovt_Container* container = nullptr;

  explicit Opened(const std::filesystem::path& path) : handle{ovt::io::RandomAccessFile::open(path.string())} {
    REQUIRE(ovt_container_open(&handle, &container) == OVT_OK);
  }
  ~Opened() { ovt_container_close(container); }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  Opened(Opened&&) = delete;
  Opened& operator=(Opened&&) = delete;
};

// Every unit of the source, in order (the bytes without start code or length prefix).
Units units_of(const ovt::index::UnitSource& source) {
  Units out;
  source.run([&out](const ovt::syntax::ScannedUnit& u,
                    const ovt::index::SampleTiming*) { out.emplace_back(u.bytes.begin(), u.bytes.end()); },
             [](const ovt::index::SourceDiagnostic&) {});
  return out;
}

struct Pair {
  Units a;
  Units b;
  bool exempt = false;    // Role A has no track but libavformat probed a stream out of a file without PSI
  bool compared = false;  // false: the file has no H264/H265/AV1 video track
};

// Role A and Role B of the file's first H264/H265/AV1 track (FR-GEN-005).
Pair both_roles(const std::filesystem::path& path) {
  Opened o(path);
  Pair p;
  auto role_b = ovt::index::open_libavformat_unit_source(*o.container, -1);
  if (!role_b) {
    CHECK(role_b.status() == OVT_E_UNSUPPORTED);  // no such track in libavformat's view either
    CHECK(ovt::index::open_unit_source(*o.container, -1).status() == OVT_E_UNSUPPORTED);
    return p;
  }
  auto role_a = ovt::index::open_unit_source(*o.container, -1);
  p.b = units_of(*role_b.value());
  if (!role_a) {
    // A video stream the PMT names but the file never carries (the ts_h264_dvb excerpt has teletext PES only): the
    // own reader has no track for it and libavformat's stream has no packets.
    INFO("Role A: " << role_a.message());
    CHECK(role_a.status() == OVT_E_UNSUPPORTED);
    // libavformat guessed a stream out of PES the file never names in a PMT: the reader lists no track at all
    p.exempt = !p.b.empty() && o.container->reader->track_count() == 0 &&
               o.container->format == ovt::container::Format::Mpegts;
    CHECK((p.b.empty() || p.exempt));
    return p;
  }
  p.a = units_of(*role_a.value());
  p.compared = true;
  return p;
}

void check_equivalent(const std::filesystem::path& path) {
  INFO(path.string());
  const Pair p = both_roles(path);
  REQUIRE(p.compared);
  REQUIRE_FALSE(p.b.empty());  // the in-tree files carry video
  // The sequence of unit bytes, unit by unit: stronger than comparing a digest of their concatenation, and a
  // difference shows where it is.
  REQUIRE(p.a.size() == p.b.size());
  for (size_t i = 0; i < p.a.size(); ++i) {
    INFO("unit " << i);
    CHECK(p.a[i] == p.b[i]);
  }
}

}  // namespace

// A fixture that is missing fails the test; only corpora that CI cannot fetch may skip.
TEST_CASE("equivalence: Role A and Role B give the same unit bytes on the in-tree MKV and TS files",
          "[demux][equivalence][fast]") {
  for (const char* name :
       {"h264.mkv", "h264_fmo_out_of_band.mkv", "h264.mpegts", "hevc.mpegts", "syn_ts_video_audio.mpegts"}) {
    INFO(name);
    REQUIRE(std::filesystem::exists(fixture(name)));
    check_equivalent(fixture(name));
  }
}

TEST_CASE("equivalence: Role A and Role B give the same unit bytes on every MKV/TS corpus file",
          "[demux][equivalence][fast][needs-corpus][slow-stream-ok]") {
  std::ifstream in(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "tests/corpora/manifest.json");
  REQUIRE(in);
  const auto manifest = nlohmann::json::parse(in);
  int compared = 0;
  int absent = 0;
  std::vector<std::string> differ;
  int exempted = 0;
  for (const auto& entry : manifest.at("entries")) {
    const auto containers = entry.value("containers", std::vector<std::string>{});
    if (containers.size() != 1 || (containers.front() != "matroska" && containers.front() != "mpegts")) {
      continue;
    }
    const std::string id = entry.at("id");
    if (entry.value("unverified", false) || id.find("_broken_") != std::string::npos) {
      continue;
    }
    const auto path = ovt::test::corpus_path(id);
    if (!path) {
      ++absent;  // not in the cache: CI lists these in the PR body
      if (!entry.value("manual_download", false)) {
        CHECK_FALSE(ovt::test::require_corpora());
      }
      continue;
    }
    INFO("corpus " << id);
    const Pair p = both_roles(*path);
    if (p.exempt) {
      // A transport stream without PAT/PMT (WI-4.215b Notes, #2116) has no tracks; libavformat probes one out of the
      // PES. The one such file is named; any other file without a track must have no units (both_roles).
      CHECK(id == "ts_test_125");
      ++exempted;
      continue;
    }
    if (!p.compared) {
      continue;
    }
    if (p.a != p.b) {
      size_t i = 0;
      while (i < p.a.size() && i < p.b.size() && p.a[i] == p.b[i]) {
        ++i;
      }
      differ.push_back(id + ": " + std::to_string(p.a.size()) + " units against " + std::to_string(p.b.size()) +
                       ", first difference at unit " + std::to_string(i));
    }
    ++compared;
  }
  for (const std::string& d : differ) {
    UNSCOPED_INFO(d);
  }
  CHECK(differ.empty());
  CHECK(exempted <= 1);  // ts_test_125 only
  if (compared == 0) {
    SKIP("no MKV/TS corpus file with a video track is present (" << absent << " absent)");
  }
}

TEST_CASE("equivalence: a header-stripped frame is read with ContentCompSettings put back",
          "[demux][equivalence][fast]") {
  // mkv_test3 strips two bytes of every 4-byte NAL length (ContentCompAlgo 3, settings 00 00).
  const auto path = ovt::test::corpus_or_skip("mkv_test3");
  check_equivalent(path);
  Opened o(path);
  Bytes frame;
  const auto got = o.container->reader->read_sample(0, 0, frame);
  REQUIRE(got.has_value());
  CHECK(got->prefix_length == 2);
  CHECK(frame.size() > got->prefix_length);
  CHECK(frame[0] == 0);
  CHECK(frame[1] == 0);
}

TEST_CASE("read_sample: indices out of range and unknown tracks are refused", "[demux][equivalence][fast]") {
  for (const char* name : {"h264.mkv", "h264.mpegts"}) {
    INFO(name);
    Opened o(fixture(name));
    const auto& reader = *o.container->reader;
    Bytes b;
    CHECK(reader.read_sample(-1, 0, b) == std::nullopt);
    CHECK(reader.read_sample(reader.track_count(), 0, b) == std::nullopt);
    CHECK(reader.read_sample(0, UINT64_MAX, b) == std::nullopt);
    const auto n = reader.sample_count(0);
    REQUIRE(n.has_value());
    CHECK(reader.read_sample(0, *n, b) == std::nullopt);
    const auto last = reader.read_sample(0, *n - 1, b);
    REQUIRE(last.has_value());
    CHECK_FALSE(last->truncated);
    CHECK_FALSE(b.empty());
  }
}

namespace {

// The CueTime of every CuePoint of the file's Cues, in TimestampScale ticks.
std::set<uint64_t> cue_times(const std::filesystem::path& path) {
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const ovt::container::ebml::WalkResult walk = ovt::container::ebml::walk(*file);
  std::set<uint64_t> times;
  for (const auto& top : walk.top_level) {
    for (const auto& segment_child : top->children) {
      if (segment_child->description != "Cues") {
        continue;
      }
      for (const auto& point : segment_child->children) {
        for (const auto& c : point->children) {
          if (c->description == "CueTime" && !c->fields.empty()) {
            times.insert(c->fields.front()->uvalue);
          }
        }
      }
    }
  }
  return times;
}

}  // namespace

TEST_CASE("seek_sample: on an MKV it lands on a Cues-listed keyframe at or before the target",
          "[demux][equivalence][fast]") {
  const auto path = fixture("h264.mkv");
  const std::set<uint64_t> cues = cue_times(path);
  REQUIRE_FALSE(cues.empty());
  Opened o(path);
  const auto& reader = *o.container->reader;
  const auto n = reader.sample_count(0);
  REQUIRE(n.has_value());
  REQUIRE(*n > 1);
  const std::vector<uint8_t> bytes = reader.sample_table(0, 0, 0);
  const fb::SampleTable& t = *flatbuffers::GetRoot<fb::SampleTable>(bytes.data());
  // The spec's target is sample 1000; a file shorter than that is sought at its last sample.
  const uint64_t target = std::min<uint64_t>(1000, *n - 1);
  const auto at = reader.seek_sample(0, target);
  REQUIRE(at.has_value());
  CHECK(*at <= target);
  CHECK(t.is_sync()->Get(static_cast<flatbuffers::uoffset_t>(*at)) != 0);
  CHECK(cues.contains(static_cast<uint64_t>(t.dts()->Get(static_cast<flatbuffers::uoffset_t>(*at)))));
  // Every sample in between is not a keyframe.
  for (uint64_t i = *at + 1; i <= target; ++i) {
    CHECK(t.is_sync()->Get(static_cast<flatbuffers::uoffset_t>(i)) == 0);
  }
  CHECK(reader.seek_sample(0, *n) == std::nullopt);
  CHECK(reader.seek_sample(5, 0) == std::nullopt);
}

TEST_CASE("track_info: an MPEG-TS track is built from the PMT", "[demux][equivalence][fast]") {
  Opened o(fixture("syn_ts_video_audio.mpegts"));
  const auto& reader = *o.container->reader;
  REQUIRE(reader.track_count() == 2);
  const std::vector<uint8_t> video = reader.track_info(0);
  const std::vector<uint8_t> audio = reader.track_info(1);
  REQUIRE_FALSE(video.empty());
  REQUIRE_FALSE(audio.empty());
  const fb::TrackInfo& v = *flatbuffers::GetRoot<fb::TrackInfo>(video.data());
  const fb::TrackInfo& a = *flatbuffers::GetRoot<fb::TrackInfo>(audio.data());
  CHECK(v.handler_fourcc()->string_view() == "vide");
  CHECK(a.handler_fourcc()->string_view() == "soun");
  CHECK(v.enabled());
  CHECK(v.in_movie());
  CHECK(v.timescale() == 90000);
  CHECK(v.sample_count() == reader.sample_count(0).value_or(0));
  CHECK(reader.track_info(2).empty());
}

namespace {

// A Matroska file whose one track carries a ContentEncoding (WI-4.215b, #2115), written to a temp file.
struct CompressedMkv {
  std::filesystem::path path;
  explicit CompressedMkv(const ovt::test::demux_fixture::Compression& c, std::string_view tag) {
    path = std::filesystem::temp_directory_path() /
           ("ovt_wi4215b_" + std::to_string(::getpid()) + "_" + std::string(tag) + ".mkv");
    const auto fx = ovt::test::demux_fixture::make_mkv(c);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(fx.bytes.data()),  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
              static_cast<std::streamsize>(fx.bytes.size()));
  }
  ~CompressedMkv() { std::filesystem::remove(path); }
  CompressedMkv(const CompressedMkv&) = delete;
  CompressedMkv& operator=(const CompressedMkv&) = delete;
  CompressedMkv(CompressedMkv&&) = delete;
  CompressedMkv& operator=(CompressedMkv&&) = delete;
};

}  // namespace

TEST_CASE("read_sample: ContentCompression applies to frames only when ContentEncodingScope has bit 1",
          "[demux][equivalence][fast]") {
  using ovt::test::demux_fixture::Compression;
  struct Case {
    uint64_t algo;
    uint64_t scope;
    bool served;
    uint32_t prefix;
  };
  const std::vector<Case> cases = {
      {3, 1, true, 2},   // header stripping on the frames: the settings come back in front
      {3, 3, true, 2},   // frames and CodecPrivate
      {3, 2, true, 0},   // CodecPrivate only: the frames are stored as they are
      {3, 4, true, 0},   // the next encoding only
      {0, 1, false, 0},  // zlib on the frames: refused
      {1, 1, false, 0}, {2, 1, false, 0}, {0, 2, true, 0},  // zlib on CodecPrivate only: the frames are readable
  };
  int n = 0;
  for (const Case& c : cases) {
    CAPTURE(c.algo, c.scope);
    const CompressedMkv mkv(Compression{c.algo, c.scope, {0xAA, 0xBB}}, std::to_string(n++));
    Opened o(mkv.path);
    Bytes frame;
    const auto got = o.container->reader->read_sample(0, 0, frame);
    REQUIRE(got.has_value() == c.served);
    if (c.served) {
      CHECK(got->prefix_length == c.prefix);
      CHECK((c.prefix == 0 || (frame.size() > 2 && frame[0] == 0xAA && frame[1] == 0xBB)));
    }
  }
}
