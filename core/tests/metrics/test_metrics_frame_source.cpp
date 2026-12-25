// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-3.322: the raw YUV / Y4M FrameSource of the metrics host (SPEC-ASSUMPTION(#1389)).

#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "metrics/host/frame_source.h"

namespace {

std::filesystem::path write_file(const std::string& name, const std::vector<uint8_t>& bytes) {
  const auto path = std::filesystem::temp_directory_path() / (std::to_string(::getpid()) + "_" + name);
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return path;
}

}  // namespace

TEST_CASE("FrameSource: a raw file gives PictureViews with timing and ids", "[metrics][raw][fast]") {
  constexpr size_t fb = 16 * 8 * 3 / 2;
  std::vector<uint8_t> bytes(fb * 4);
  for (size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<uint8_t>(i * 7);
  }
  const auto path = write_file("fs_raw.yuv", bytes);
  auto src = ovt::metrics::open_raw_frame_source(path.string(), "16x8:yuv420p:30000/1001");
  REQUIRE(src.has_value());
  auto& fs = *src.value();
  CHECK(fs.info().frame_count == 4);
  CHECK(fs.info().bit_depth == 8);
  CHECK_FALSE(fs.info().colour_known);
  CHECK_FALSE(fs.info().rate_assumed);
  auto p = fs.picture(2);
  REQUIRE(p.has_value());
  const auto& v = p.value().view;
  CHECK(v.width == 16);
  CHECK(v.height == 8);
  CHECK(v.plane_w[1] == 8);
  CHECK(v.stride[0] == 16);
  CHECK(v.data[0][0] == bytes[2 * fb]);
  CHECK(v.data[2][0] == bytes[2 * fb + size_t{16} * 8 + size_t{8} * 4]);
  CHECK(v.color.struct_size == sizeof(ovt_ColorDescription));
  CHECK(v.color.transfer == 2);  // unspecified: the pipeline reports VQ-NORM-0001
  CHECK(p.value().id.decode_index == 2);
  CHECK(p.value().id.display_index == 2);
  CHECK(p.value().pts_seconds == 2.0 * 1001 / 30000);
  CHECK(p.value().clamped_samples == 0);
  auto t = fs.timing();
  REQUIRE(t.has_value());
  REQUIRE(t.value().pts_seconds.size() == 4);
  CHECK(t.value().pts_seconds[3] == 3.0 * 1001 / 30000);
  CHECK(fs.picture(4).status() == OVT_E_INVALID_ARG);
  CHECK(ovt::metrics::looks_raw(path.string()));
  std::filesystem::remove(path);
}

TEST_CASE("FrameSource: undetermined and missing raw inputs fail with a status", "[metrics][raw][fast]") {
  const auto path = write_file("fs_unknown.bin", std::vector<uint8_t>(1000, 3));
  CHECK(ovt::metrics::open_raw_frame_source(path.string(), "").status() == OVT_E_INVALID_ARG);
  CHECK(ovt::metrics::open_raw_frame_source(path.string(), "64x32:yuyv422").status() == OVT_E_UNSUPPORTED);
  CHECK(ovt::metrics::open_raw_frame_source("/nonexistent/none.yuv", "64x32:yuv420p").status() == OVT_E_IO);
  CHECK_FALSE(ovt::metrics::looks_raw("/nonexistent/none.mp4"));
  std::filesystem::remove(path);
}

TEST_CASE("FrameSource: the assumed rate and the clamp count reach the host", "[metrics][raw][fast]") {
  const auto path = write_file("fs_clamp.yuv", std::vector<uint8_t>(8 * 4 * 2 * 3 / 2, 0xFF));
  auto src = ovt::metrics::open_raw_frame_source(path.string(), "8x4:yuv420p10le");
  REQUIRE(src.has_value());
  CHECK(src.value()->info().fps_num == 25);
  CHECK(src.value()->info().fps_den == 1);
  CHECK(src.value()->info().rate_assumed);
  auto p = src.value()->picture(0);
  REQUIRE(p.has_value());
  CHECK(p.value().clamped_samples == 8 * 4 * 3 / 2);
  std::filesystem::remove(path);
}
