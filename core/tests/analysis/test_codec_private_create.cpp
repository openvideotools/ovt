// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.215 step 4 and acceptance test 3 (#1060): ovt_analysis_open() on a container-backed stream hands the track's
// avcC / hvcC / av1C record to the plugin's create(). The mock plugin writes the bytes it receives to the file named
// by $OVT_MOCK_CREATE_LOG. Role A (ISOBMFF sample tables) and Role B (Matroska through libavformat) are covered, an
// elementary Annex B stream gets nothing.
//
// Deviation: acceptance test 3 names `syn_h265_main10_hev1.mp4`; this test uses the committed 64x48 fixtures of
// core/tests/data/container_stream/ (hevc_hev1.mp4 is the same shape: hev1, hvcC only) so that it needs no corpus.

#include <catch2/catch_test_macros.hpp>

#include <unistd.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "demux/codec_private.h"
#include "demux/demuxer.h"
#include "ovt/analysis.h"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace {

using Bytes = std::vector<uint8_t>;

const std::string g_log = std::string(OVT_TEST_BINARY_DIR) + "/create_log_" + std::to_string(::getpid());
const bool g_env_set = [] {
  const std::string root = OVT_MOCK_PLUGIN_ROOT;
  const std::string path = root + "/planes:" + root + "/hevc_planes:" + root + "/av1_planes";
  const std::string cache = std::string(OVT_TEST_BINARY_DIR) + "/cp_cache/" + std::to_string(::getpid());
  return ::setenv("OVT_PLUGIN_PATH", path.c_str(), 1) == 0 &&     // NOLINT(concurrency-mt-unsafe): before main()
         ::setenv("OVT_CACHE_DIR", cache.c_str(), 1) == 0 &&      // NOLINT(concurrency-mt-unsafe)
         ::setenv("OVT_MOCK_CREATE_LOG", g_log.c_str(), 1) == 0;  // NOLINT(concurrency-mt-unsafe)
}();

std::filesystem::path fixture(std::string_view name) {
  return std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/container_stream" / std::string(name);
}

Bytes read_all(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The payload of the first box of type `fourcc` in an MP4 (a flat search is enough for these fixtures).
Bytes first_box_payload(const Bytes& file, std::string_view fourcc) {
  const auto it = std::search(file.begin(), file.end(), fourcc.begin(), fourcc.end());
  REQUIRE(it != file.end());
  const auto at = static_cast<size_t>(it - file.begin());
  REQUIRE(at >= 4);
  const size_t size = (size_t{file[at - 4]} << 24U) | (size_t{file[at - 3]} << 16U) | (size_t{file[at - 2]} << 8U) |
                      size_t{file[at - 1]};
  REQUIRE(size > 8);
  return {file.begin() + static_cast<std::ptrdiff_t>(at + 4),
          file.begin() + static_cast<std::ptrdiff_t>(at - 4 + size)};
}

// Opens `path` as a stream, builds its index, opens the analysis with `plugin` and returns what create() received.
Bytes create_bytes(const std::filesystem::path& path, const char* plugin) {
  REQUIRE(g_env_set);
  std::filesystem::remove(g_log);
  ovt_File* file = nullptr;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  ovt_Analysis* analysis = nullptr;
  REQUIRE(ovt_file_open(path.string().c_str(), &file) == OVT_OK);
  REQUIRE(ovt_container_open(file, &container) == OVT_OK);
  REQUIRE(ovt_stream_open(container, -1, &stream) == OVT_OK);
  ovt_Buffer index{nullptr, 0};
  REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
  const std::unique_ptr<const uint8_t[]> owner(index.data);  // NOLINT(*-avoid-c-arrays): see container_stream_test
  REQUIRE(ovt_analysis_open(stream, plugin, &analysis) == OVT_OK);
  // The decoder is created by the first frame() call, not by open(): ask for frame 0.
  ovt_Buffer frame{nullptr, 0};
  REQUIRE(ovt_analysis_frame(analysis, 0, 0x1U, nullptr, &frame) == OVT_OK);
  const std::unique_ptr<const uint8_t[]> frame_owner(frame.data);  // NOLINT(*-avoid-c-arrays)
  ovt_analysis_close(analysis);
  ovt_stream_close(stream);
  ovt_container_close(container);
  ovt_file_close(file);
  REQUIRE(std::filesystem::exists(g_log));
  return read_all(g_log);
}

}  // namespace

TEST_CASE("WI-4.215 AT3: create() receives the hvcC of an hev1 MP4", "[analysis][codec_private][fast]") {
  const Bytes expected = first_box_payload(read_all(fixture("hevc_hev1.mp4")), "hvcC");
  CHECK(create_bytes(fixture("hevc_hev1.mp4"), "mockhevcp") == expected);
}

TEST_CASE("WI-4.215: create() receives the avcC of an avc1 MP4 and the av1C of an av01 MP4",
          "[analysis][codec_private][fast]") {
  CHECK(create_bytes(fixture("h264.mp4"), "mockplanes") == first_box_payload(read_all(fixture("h264.mp4")), "avcC"));
  CHECK(create_bytes(fixture("av1.mp4"), "mockav1p") == first_box_payload(read_all(fixture("av1.mp4")), "av1C"));
}

TEST_CASE("WI-4.215: Role B (Matroska) hands libavformat's extradata, an elementary stream hands none",
          "[analysis][codec_private][fast]") {
  // The Matroska CodecPrivate of an H.264 track is the avcC record: the same bytes the x264 MP4 muxer wrote.
  const Bytes got = create_bytes(fixture("h264.mkv"), "mockplanes");
  REQUIRE_FALSE(got.empty());
  CHECK(got[0] == 1);  // avcC configurationVersion
  CHECK(create_bytes(fixture("h264.264"), "mockplanes").empty());
}
