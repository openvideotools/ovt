// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the codec_private extraction (chapter 08 §8.7.6, WI-1.233). The unit cases need no corpus; the three
// acceptance tests read corpus files and skip when the corpus cache lacks them.

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

#include "demux/codec_private.h"
#include "demux/demuxer.h"
#include "demux/unit_split.h"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "test_support/corpus.h"

namespace {

using ovt::demux::CodecPrivateBytes;
using ovt::demux::StreamInfo;
using Bytes = std::vector<uint8_t>;

const Bytes kStart = {0, 0, 0, 1};

Bytes annexb(std::initializer_list<Bytes> nals) {
  Bytes out;
  for (const Bytes& n : nals) {
    out.insert(out.end(), kStart.begin(), kStart.end());
    out.insert(out.end(), n.begin(), n.end());
  }
  return out;
}

std::unique_ptr<ovt::fb::TrackInfoT> track_with(const std::string& fourcc, Bytes bytes) {
  auto t = std::make_unique<ovt::fb::TrackInfoT>();
  auto cp = std::make_unique<ovt::fb::CodecPrivateT>();
  cp->fourcc = fourcc;
  cp->bytes = std::move(bytes);
  t->codec_private.push_back(std::move(cp));
  return t;
}

// A named file of a corpus entry (the "primary" file of these synthetic entries can be the MP4 mux of the stream).
std::filesystem::path corpus_sibling(std::string_view id, std::string_view file) {
  const std::filesystem::path path = ovt::test::corpus_or_skip(id).parent_path() / file;
  if (!std::filesystem::exists(path)) {
    FAIL("corpus file missing: " << path.string());
  }
  return path;
}

}  // namespace

TEST_CASE("codec_private: libavformat extradata is passed verbatim for avcC", "[demux][codec_private][fast]") {
  StreamInfo s;
  s.codec = ovt::fb::Codec::H264;
  s.codec_private_fourcc = "avcC";
  s.codec_private = {1, 0x64, 0, 0x1F, 0xFF};
  const CodecPrivateBytes r = ovt::demux::resolve_codec_private(s, nullptr);
  CHECK(r.fourcc == "avcC");
  CHECK(r.bytes == s.codec_private);
}

TEST_CASE("codec_private: the Role A record is preferred over the libavformat copy", "[demux][codec_private][fast]") {
  StreamInfo s;
  s.codec = ovt::fb::Codec::H265;
  s.codec_private_fourcc = "hvcC";
  s.codec_private = {1, 2, 3};
  const auto t = track_with("hvcC", {1, 9, 9, 9});
  const CodecPrivateBytes r = ovt::demux::resolve_codec_private(s, t.get());
  CHECK(r.fourcc == "hvcC");
  CHECK(r.bytes == Bytes{1, 9, 9, 9});
}

TEST_CASE("codec_private: a record of another codec is ignored", "[demux][codec_private][fast]") {
  StreamInfo s;
  s.codec = ovt::fb::Codec::H264;
  s.codec_private_fourcc = "avcC";
  s.codec_private = {1, 2, 3, 4, 5};
  const auto t = track_with("hvcC", {1, 9});
  CHECK(ovt::demux::resolve_codec_private(s, t.get()).bytes == s.codec_private);
}

TEST_CASE("codec_private: VP9 takes vpcC from Role A only", "[demux][codec_private][fast]") {
  StreamInfo s;
  s.codec = ovt::fb::Codec::VP9;
  s.codec_private_fourcc = "vpcC";
  CHECK(ovt::demux::resolve_codec_private(s, nullptr).fourcc == "none");
  const auto t = track_with("vpcC", {1, 2});
  const CodecPrivateBytes r = ovt::demux::resolve_codec_private(s, t.get());
  CHECK(r.fourcc == "vpcC");
  CHECK(r.bytes == Bytes{1, 2});
}

TEST_CASE("codec_private: Annex B passes nothing and pre-pushes VPS, SPS, PPS in that order",
          "[demux][codec_private][fast]") {
  // HEVC NAL headers: VPS 0x40 0x01, SPS 0x42 0x01, PPS 0x44 0x01, SEI 0x4E 0x01.
  StreamInfo s;
  s.codec = ovt::fb::Codec::H265;
  s.codec_private_fourcc = "annexb";
  s.annexb_extradata = annexb({{0x44, 0x01, 0xAA}, {0x4E, 0x01, 0xBB}, {0x42, 0x01, 0xCC}, {0x40, 0x01, 0xDD}});
  const CodecPrivateBytes r = ovt::demux::resolve_codec_private(s, nullptr);
  CHECK(r.fourcc == "annexb");
  CHECK(r.bytes.empty());
  REQUIRE(r.parameter_sets.size() == 3);
  CHECK(r.parameter_sets[0] == Bytes{0x40, 0x01, 0xDD});
  CHECK(r.parameter_sets[1] == Bytes{0x42, 0x01, 0xCC});
  CHECK(r.parameter_sets[2] == Bytes{0x44, 0x01, 0xAA});
}

TEST_CASE("codec_private: H.264 Annex B extradata keeps SPS before PPS", "[demux][codec_private][fast]") {
  const Bytes extra = annexb({{0x68, 0x01}, {0x67, 0x02}, {0x65, 0x03}});  // PPS, SPS, IDR slice
  const auto sets = ovt::demux::annexb_parameter_sets(extra, ovt::fb::Codec::H264);
  REQUIRE(sets.size() == 2);
  CHECK(sets[0] == Bytes{0x67, 0x02});
  CHECK(sets[1] == Bytes{0x68, 0x01});
  CHECK(ovt::demux::annexb_parameter_sets(extra, ovt::fb::Codec::AV1).empty());
  CHECK(ovt::demux::annexb_parameter_sets({}, ovt::fb::Codec::H264).empty());
}

TEST_CASE("codec_private: hev1_main10.mp4 yields the hvcC payload of the tree (acceptance test 1)",
          "[demux][codec_private][needs-corpus]") {
  const auto path = ovt::test::corpus_or_skip("syn_h265_main10_hev1");
  ovt_File handle{ovt::io::RandomAccessFile::open(path.string())};
  ovt_Container* c = nullptr;
  REQUIRE(ovt_container_open(&handle, &c) == OVT_OK);
  auto d = ovt::demux::Demuxer::open(ovt::io::RandomAccessFile::open(path.string()), "isobmff");
  REQUIRE(d.has_value());
  bool found = false;
  for (const StreamInfo& s : d.value()->streams()) {
    if (s.codec != ovt::fb::Codec::H265) {
      continue;
    }
    for (int i = 0; i < ovt_container_track_count(c); ++i) {
      ovt_Buffer buf{};
      REQUIRE(ovt_container_track_info(c, i, &buf) == OVT_OK);
      const auto t = std::unique_ptr<ovt::fb::TrackInfoT>(flatbuffers::GetRoot<ovt::fb::TrackInfo>(buf.data)->UnPack());
      delete[] buf.data;  // NOLINT(cppcoreguidelines-owning-memory): rule 3a buffers are new[]
      if (t->codec != ovt::fb::Codec::H265) {
        continue;
      }
      const CodecPrivateBytes r = ovt::demux::resolve_codec_private(s, t.get());
      CHECK(r.fourcc == "hvcC");
      REQUIRE_FALSE(t->codec_private.empty());
      CHECK(r.bytes == t->codec_private[0]->bytes);
      found = true;
    }
  }
  ovt_container_close(c);
  CHECK(found);
}

TEST_CASE(
    "codec_private: syn_h265_gop60_1080p.265 has no codec_private and VPS/SPS/PPS lead the stream "
    "(acceptance test 2)",
    "[demux][codec_private][needs-corpus]") {
  const auto path = corpus_sibling("syn_h265_gop60_1080p", "syn_h265_gop60_1080p.265");
  auto d = ovt::demux::Demuxer::open(ovt::io::RandomAccessFile::open(path.string()), "");
  REQUIRE(d.has_value());
  REQUIRE(d.value()->streams().size() == 1);
  const CodecPrivateBytes r = ovt::demux::resolve_codec_private(d.value()->streams()[0], nullptr);
  CHECK(r.bytes.empty());
  auto p = d.value()->read_packet();
  REQUIRE(p.has_value());
  REQUIRE(p.value().has_value());
  std::vector<uint8_t> scratch;
  const auto split = ovt::demux::split_units(p.value()->data, ovt::demux::Framing::AnnexB, 0, scratch);
  REQUIRE(split.units.size() >= 3);
  const auto type = [&](size_t i) { return (p.value()->data[split.units[i].offset_in_packet] >> 1) & 0x3F; };
  CHECK(type(0) == 32);
  CHECK(type(1) == 33);
  CHECK(type(2) == 34);
}

TEST_CASE("codec_private: syn_av1_gop60_1080p.ivf has fourcc none (acceptance test 3)",
          "[demux][codec_private][needs-corpus]") {
  const auto path = corpus_sibling("syn_av1_gop60_1080p", "syn_av1_gop60_1080p.ivf");
  auto d = ovt::demux::Demuxer::open(ovt::io::RandomAccessFile::open(path.string()), "ivf");
  REQUIRE(d.has_value());
  REQUIRE(d.value()->streams().size() == 1);
  const CodecPrivateBytes r = ovt::demux::resolve_codec_private(d.value()->streams()[0], nullptr);
  CHECK(r.fourcc == "none");
  CHECK(r.bytes.empty());
}
