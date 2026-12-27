// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.240c (#1554): every reader exposes the tracks of its ContainerTree through ovt_container_track_info().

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
  explicit Opened(const Bytes& data, const char* format = nullptr, const char* raw_format = nullptr)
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

// One TrackInfo, copied out of its caller-owned buffer so the checks below can read it after the free.
struct Info {
  Bytes bytes;
  [[nodiscard]] const fb::TrackInfo* get() const { return flatbuffers::GetRoot<fb::TrackInfo>(bytes.data()); }
};

Info track_info(ovt_Container* c, int i) {
  ovt_Buffer b{};
  REQUIRE(ovt_container_track_info(c, i, &b) == OVT_OK);
  Info out{Bytes(b.data, b.data + b.size)};
  delete[] b.data;  // §12.3.1 rule 3a: caller-owned buffers are new[]; status.cpp is not linked into this test
  flatbuffers::Verifier v(out.bytes.data(), out.bytes.size());
  REQUIRE(v.VerifyBuffer<fb::TrackInfo>(nullptr));
  return out;
}

void check_one_video_track(ovt_Container* c, fb::Codec codec) {
  REQUIRE(ovt_container_track_count(c) == 1);
  const Info info = track_info(c, 0);
  const fb::TrackInfo* t = info.get();
  CHECK(t->index() == 0);
  CHECK(t->handler() == fb::HandlerType::Video);
  CHECK(t->codec() == codec);
  ovt_Buffer b{};
  CHECK(ovt_container_track_info(c, 1, &b) == OVT_E_INVALID_ARG);
  CHECK(ovt_container_track_info(c, -1, &b) == OVT_E_INVALID_ARG);
}

}  // namespace

TEST_CASE("track_info: an Annex B stream has one elementary video record", "[container][tracks][c_api][fast]") {
  for (const auto& [file, codec] :
       {std::pair{"hdr/hdr_pq.265", fb::Codec::H265}, std::pair{"container_stream/h264.264", fb::Codec::H264}}) {
    INFO(file);
    Opened o(read_data(file));
    check_one_video_track(o.container, codec);
    const Info info = track_info(o.container, 0);
    const fb::TrackInfo* t = info.get();
    CHECK(t->track_id() == 1);
    CHECK(t->timescale() == 0);  // no container clock: `ovt info` leaves out the TrackInfo-only fields
    CHECK((t->codec_string() == nullptr || t->codec_string()->empty()));
    CHECK(t->enabled());
  }
}

TEST_CASE("track_info: an OBU stream has one elementary AV1 record", "[container][tracks][c_api][fast]") {
  const Bytes td = {0x12, 0x00};  // a temporal delimiter OBU with obu_has_size_field
  Opened o(td, "obu");
  check_one_video_track(o.container, fb::Codec::AV1);
  CHECK(track_info(o.container, 0).get()->timescale() == 0);
}

TEST_CASE("track_info: IVF, Y4M and raw YUV return the track of their tree", "[container][tracks][c_api][fast]") {
  {
    Opened o(read_data("container_stream/av1.ivf"));
    check_one_video_track(o.container, fb::Codec::AV1);
    const Info info = track_info(o.container, 0);
    CHECK(info.get()->coded_width() == 64);
    CHECK(info.get()->coded_height() == 48);
    CHECK(info.get()->timescale() != 0);
  }
  {
    const std::string_view y4m = "YUV4MPEG2 W2 H2 F25:1 Ip A1:1 C420\nFRAME\n\x10\x10\x10\x10\x80\x80";
    Opened o(Bytes(y4m.begin(), y4m.end()));
    REQUIRE(ovt_container_track_count(o.container) == 1);
    const Info info = track_info(o.container, 0);
    CHECK(info.get()->handler() == fb::HandlerType::Video);
    CHECK(info.get()->coded_width() == 2);
  }
  {
    Opened o(Bytes(16 * 16 * 3 / 2, 0x80), "raw", "16x16:yuv420p");
    REQUIRE(ovt_container_track_count(o.container) == 1);
    const Info info = track_info(o.container, 0);
    CHECK(info.get()->handler() == fb::HandlerType::Video);
    CHECK(info.get()->coded_width() == 16);
  }
}

TEST_CASE("track_info: an MPEG-TS has one record per PES PID", "[container][tracks][c_api][fast]") {
  Opened o(read_data("container_stream/syn_ts_video_audio.mpegts"));
  REQUIRE(ovt_container_track_count(o.container) == 2);
  const Info video = track_info(o.container, 0);
  CHECK(video.get()->index() == 0);
  CHECK(video.get()->track_id() == 0x100);  // track_id = PID
  CHECK(video.get()->handler() == fb::HandlerType::Video);
  CHECK(video.get()->codec() == fb::Codec::H265);
  const Info audio = track_info(o.container, 1);
  CHECK(audio.get()->index() == 1);
  CHECK(audio.get()->track_id() == 0x101);
  CHECK(audio.get()->handler() == fb::HandlerType::Audio);
  ovt_Buffer b{};
  CHECK(ovt_container_track_info(o.container, 2, &b) == OVT_E_INVALID_ARG);
}

// #1668: the MXF placeholder (§8.6.7, libavformat-backed) lists one TrackInfo per stream in its tree, and track_info(i)
// serves that same record; it used to answer OVT_E_UNSUPPORTED for every index.
TEST_CASE("track_info: an MXF file serves the tracks its tree lists", "[container][tracks][c_api][mxf][fast]") {
  Opened o(read_data("mxf/op1a_mpeg2_pcm.mxf"));
  const ovt_Buffer tree_bytes = ovt_container_tree(o.container);
  REQUIRE(tree_bytes.data != nullptr);
  flatbuffers::Verifier v(tree_bytes.data, tree_bytes.size);
  REQUIRE(v.VerifyBuffer<fb::ContainerTree>(nullptr));
  const auto* tree = flatbuffers::GetRoot<fb::ContainerTree>(tree_bytes.data);
  REQUIRE(tree->format() != nullptr);
  CHECK(tree->format()->string_view() == "mxf");
  REQUIRE(tree->tracks() != nullptr);
  REQUIRE(tree->tracks()->size() == 2);
  REQUIRE(ovt_container_track_count(o.container) == 2);
  for (flatbuffers::uoffset_t i = 0; i < tree->tracks()->size(); ++i) {
    INFO("track " << i);
    const fb::TrackInfo* in_tree = tree->tracks()->Get(i);
    const Info info = track_info(o.container, static_cast<int>(i));
    const fb::TrackInfo* served = info.get();
    CHECK(served->index() == i);
    CHECK(in_tree->index() == served->index());
    CHECK(in_tree->track_id() == served->track_id());
    CHECK(in_tree->handler() == served->handler());
    CHECK(in_tree->codec() == served->codec());
    CHECK(in_tree->timescale() == served->timescale());
    CHECK(in_tree->duration() == served->duration());
    CHECK(in_tree->width() == served->width());
    CHECK(in_tree->height() == served->height());
    CHECK(in_tree->sample_rate() == served->sample_rate());
    CHECK(in_tree->channel_count() == served->channel_count());
  }
  const Info video = track_info(o.container, 0);
  CHECK(video.get()->handler() == fb::HandlerType::Video);
  CHECK(video.get()->coded_width() == 64);
  CHECK(video.get()->coded_height() == 48);
  const Info audio = track_info(o.container, 1);
  CHECK(audio.get()->handler() == fb::HandlerType::Audio);
  CHECK(audio.get()->sample_rate() == 48000);
  ovt_Buffer b{};
  CHECK(ovt_container_track_info(o.container, 2, &b) == OVT_E_INVALID_ARG);
  CHECK(ovt_container_track_info(o.container, -1, &b) == OVT_E_INVALID_ARG);
  // fuzz_isobmff_tree expands every node of the tree: the root of the placeholder is a no-op, nothing else exists.
  CHECK(ovt_container_expand(o.container, 0) == OVT_OK);
  CHECK(ovt_container_expand(o.container, 16) == OVT_E_INVALID_ARG);
}

// fuzz_isobmff_tree's invariant: ovt_container_track_count() equals tree.tracks.size() for every opened file. The
// elementary readers once listed their track but serialised a tree without one, and a mutated ISOBMFF seed that the
// sniffer took for Annex B aborted the fuzz-smoke lane (CI run 51902305456 on #1657). The crash input is now the seed
// core/tests/fuzz/corpus/isobmff_tree/seed_regress_annexb_sniffed_track_count.bin.
TEST_CASE("tree.tracks of an elementary stream lists the one track that track_info() serves",
          "[container][tracks][c_api][fast]") {
  struct Case {
    const char* name;
    Bytes data;
    const char* format;  // nullptr: sniffed
    std::string_view tree_format;
    fb::Codec codec;
  };
  const auto cases = std::vector<Case>{
      {"hdr_pq.265 (sniffed)", read_data("hdr/hdr_pq.265"), nullptr, "annexb", fb::Codec::H265},
      {"h264.264 (sniffed)", read_data("container_stream/h264.264"), nullptr, "annexb", fb::Codec::H264},
      {"temporal delimiter OBU", Bytes{0x12, 0x00}, "obu", "obu", fb::Codec::AV1},
      // 60 zero bytes then a start code: what the fuzz mutation made of an ISOBMFF seed, sniffed as Annex B
      {"zero-padded start code (sniffed)",
       [] {
         Bytes b(60, 0);
         const Bytes start_code_and_type = {0x00, 0x00, 0x01, 0x72, 0x6d, 0x64, 0x69, 0x61};
         b.insert(b.end(), start_code_and_type.begin(), start_code_and_type.end());
         return b;
       }(),
       nullptr, "annexb", fb::Codec::Unknown},
  };
  for (const Case& c : cases) {
    INFO(c.name);
    Opened o(c.data, c.format);
    const ovt_Buffer tree_bytes = ovt_container_tree(o.container);
    REQUIRE(tree_bytes.data != nullptr);
    flatbuffers::Verifier v(tree_bytes.data, tree_bytes.size);
    REQUIRE(v.VerifyBuffer<fb::ContainerTree>(nullptr));
    const auto* tree = flatbuffers::GetRoot<fb::ContainerTree>(tree_bytes.data);
    REQUIRE(tree->format() != nullptr);
    CHECK(tree->format()->string_view() == c.tree_format);
    CHECK(tree->root() == nullptr);  // no box walk for an elementary stream yet
    REQUIRE(tree->tracks() != nullptr);
    REQUIRE(tree->tracks()->size() == 1);
    CHECK(static_cast<int>(tree->tracks()->size()) == ovt_container_track_count(o.container));
    const fb::TrackInfo* in_tree = tree->tracks()->Get(0);
    const Info info = track_info(o.container, 0);
    const fb::TrackInfo* served = info.get();
    CHECK(in_tree->index() == served->index());
    CHECK(in_tree->track_id() == served->track_id());
    CHECK(in_tree->handler() == served->handler());
    CHECK(in_tree->codec() == served->codec());
    CHECK(in_tree->codec() == c.codec);
    CHECK(in_tree->timescale() == 0);
    CHECK(in_tree->duration_seconds() == -1.0);  // unknown (#1669), so the Tracks tab says so instead of 0.000 s
    CHECK(served->duration_seconds() == -1.0);
  }
}

TEST_CASE("tree of an OBU stream keeps the detection finding beside its track", "[container][tracks][c_api][fast]") {
  // A temporal delimiter with obu_has_size_field, framed so that the Annex B parse also succeeds: §8.6.4 step 3
  // reports CNT-OBU-0002 on the tree, and the track is still there.
  const Bytes both = {0x02, 0x01, 0x12, 0x00};
  Opened o(both, "obu");
  const ovt_Buffer tree_bytes = ovt_container_tree(o.container);
  REQUIRE(tree_bytes.data != nullptr);
  const auto* tree = flatbuffers::GetRoot<fb::ContainerTree>(tree_bytes.data);
  REQUIRE(tree->tracks() != nullptr);
  CHECK(tree->tracks()->size() == 1);
  if (const auto* diags = tree->diagnostics(); diags != nullptr) {
    for (const fb::Diagnostic* d : *diags) {
      CHECK(d->code()->string_view() == "CNT-OBU-0002");  // the only root-level finding of an OBU open (§8.6.4)
    }
  }
}
