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
