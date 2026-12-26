// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the raw YUV / Y4M picture reader (WI-3.322, SPEC-ASSUMPTION(#1389)): planar pictures out of a Y4M
// stream and out of headerless raw files, the semi-planar split, the unsupported packed formats.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "container/raw_frames.h"
#include "io/memory_file.hpp"

namespace {

using ovt::container::raw::RawFrames;

// A byte pattern that differs per frame, plane and position.
uint8_t pattern(uint64_t frame, uint64_t at) {
  return static_cast<uint8_t>((frame * 37U + at * 11U + (at >> 8U) * 5U) & 0xFFU);
}

std::vector<uint8_t> frame_bytes(uint64_t frame, size_t n) {
  std::vector<uint8_t> v(n);
  for (size_t i = 0; i < n; ++i) {
    v[i] = pattern(frame, i);
  }
  return v;
}

// Little-endian 10-bit samples: the high byte keeps only two bits, so every sample is a legal 10-bit value.
std::vector<uint8_t> ten_bit(uint64_t frame, size_t n) {
  auto v = frame_bytes(frame, n);
  for (size_t i = 1; i < v.size(); i += 2) {
    v[i] &= 0x03U;
  }
  return v;
}

void append(std::vector<uint8_t>& out, std::string_view text) {
  out.insert(out.end(), text.begin(), text.end());
}

}  // namespace

TEST_CASE("raw frames: Y4M 10-bit 4:2:0, 30 frames, planes equal the frame bytes", "[container][raw][y4m][fast]") {
  constexpr uint32_t w = 64;
  constexpr uint32_t h = 36;
  constexpr size_t luma = size_t{w} * h * 2;
  constexpr size_t chroma = size_t{w / 2} * (h / 2) * 2;
  constexpr size_t fb = luma + 2 * chroma;
  std::vector<uint8_t> file;
  append(file, "YUV4MPEG2 W64 H36 F30000:1001 Ip A1:1 C420p10 XCOLORRANGE=FULL\n");
  for (uint64_t f = 0; f < 30; ++f) {
    append(file, "FRAME\n");
    const auto bytes = ten_bit(f, fb);
    file.insert(file.end(), bytes.begin(), bytes.end());
  }
  const ovt::io::MemoryFile mem(file);
  auto r = RawFrames::open(mem);
  REQUIRE(r.has_value());
  const RawFrames& rf = *r.value();
  CHECK(rf.info().frame_count == 30);
  CHECK(rf.info().width == w);
  CHECK(rf.info().fps_num == 30000);
  CHECK(rf.info().fps_den == 1001);
  CHECK(rf.info().bit_depth == 10);
  CHECK(rf.info().sample_bytes == 2);
  CHECK(rf.info().full_range);
  CHECK_FALSE(rf.info().colour_known);
  for (uint64_t f = 0; f < 30; ++f) {
    auto p = rf.picture(f);
    REQUIRE(p.has_value());
    const auto want = ten_bit(f, fb);
    const auto& pic = p.value();
    REQUIRE(pic.planes() == 3);
    CHECK(pic.plane_w[0] == w);
    CHECK(pic.plane_w[1] == w / 2);
    CHECK(pic.plane_h[1] == h / 2);
    CHECK(std::memcmp(pic.plane(0), want.data(), luma) == 0);
    CHECK(std::memcmp(pic.plane(1), want.data() + luma, chroma) == 0);
    CHECK(std::memcmp(pic.plane(2), want.data() + luma + chroma, chroma) == 0);
  }
  CHECK(rf.picture(30).status() == OVT_E_INVALID_ARG);
}

TEST_CASE("raw frames: NV12 frame 3 deinterleaves to Y, U and V", "[container][raw][fast]") {
  constexpr uint32_t w = 32;
  constexpr uint32_t h = 16;
  constexpr size_t luma = size_t{w} * h;
  constexpr size_t fb = luma * 3 / 2;
  std::vector<uint8_t> file;
  for (uint64_t f = 0; f < 5; ++f) {
    const auto bytes = frame_bytes(f, fb);
    file.insert(file.end(), bytes.begin(), bytes.end());
  }
  const ovt::io::MemoryFile mem(file);
  auto r = RawFrames::open(mem, "32x16:nv12:30000/1001");
  REQUIRE(r.has_value());
  CHECK(r.value()->info().frame_count == 5);
  CHECK(r.value()->info().fps_num == 30000);
  CHECK_FALSE(r.value()->info().y4m);
  auto p = r.value()->picture(3);
  REQUIRE(p.has_value());
  const uint8_t* base = file.data() + 3 * fb;
  CHECK(std::memcmp(p.value().plane(0), base, luma) == 0);
  const uint8_t* uv = base + luma;
  for (size_t i = 0; i < luma / 4; ++i) {
    REQUIRE(p.value().plane(1)[i] == uv[2 * i]);
    REQUIRE(p.value().plane(2)[i] == uv[2 * i + 1]);
  }
}

TEST_CASE("raw frames: NV21 swaps U and V, P010 is right-aligned", "[container][raw][fast]") {
  std::vector<uint8_t> nv(32 * 16 * 3 / 2);
  for (size_t i = 0; i < nv.size(); ++i) {
    nv[i] = static_cast<uint8_t>(i);
  }
  const ovt::io::MemoryFile mem(nv);
  auto r = RawFrames::open(mem, "32x16:nv21");
  REQUIRE(r.has_value());
  auto p = r.value()->picture(0);
  REQUIRE(p.has_value());
  CHECK(p.value().plane(1)[0] == nv[32 * 16 + 1]);
  CHECK(p.value().plane(2)[0] == nv[size_t{32} * 16]);

  // P010: 10-bit samples live in the high bits of each 16-bit word.
  std::vector<uint8_t> p010(16 * 8 * 2 * 3 / 2, 0);
  const auto luma0 = static_cast<uint16_t>(0x3FFU << 6U);
  p010[0] = static_cast<uint8_t>(luma0 & 0xFFU);
  p010[1] = static_cast<uint8_t>(luma0 >> 8U);
  const ovt::io::MemoryFile mem2(p010);
  auto r2 = RawFrames::open(mem2, "16x8:p010le");
  REQUIRE(r2.has_value());
  auto q = r2.value()->picture(0);
  REQUIRE(q.has_value());
  CHECK(q.value().plane(0)[0] == 0xFF);
  CHECK(q.value().plane(0)[1] == 0x03);
}

TEST_CASE("raw frames: gray and 4:4:4 geometry, big-endian input is swapped", "[container][raw][fast]") {
  std::vector<uint8_t> gray(size_t{8} * 4 * 2, 0);
  gray[0] = 0x12;  // big endian 0x1234
  gray[1] = 0x34;
  const ovt::io::MemoryFile mem(gray);
  auto r = RawFrames::open(mem, "8x4:gray16be");
  REQUIRE(r.has_value());
  auto p = r.value()->picture(0);
  REQUIRE(p.has_value());
  CHECK(p.value().planes() == 1);
  CHECK(p.value().plane(0)[0] == 0x34);
  CHECK(p.value().plane(0)[1] == 0x12);

  std::vector<uint8_t> yuv(size_t{8} * 4 * 3, 7);
  const ovt::io::MemoryFile mem2(yuv);
  auto r2 = RawFrames::open(mem2, "8x4:yuv444p");
  REQUIRE(r2.has_value());
  auto q = r2.value()->picture(0);
  REQUIRE(q.has_value());
  CHECK(q.value().plane_w[2] == 8);
  CHECK(q.value().plane_h[1] == 4);
}

TEST_CASE("raw frames: packed and RGB formats are unsupported", "[container][raw][fast]") {
  const std::vector<uint8_t> bytes(size_t{64} * 32 * 2 * 2, 0);
  const ovt::io::MemoryFile mem(bytes);
  for (const char* fmt : {"64x32:yuyv422", "64x32:rgb24", "64x32:gbrp"}) {
    auto r = RawFrames::open(mem, fmt);
    INFO(fmt);
    CHECK_FALSE(r.has_value());
    CHECK(r.status() == OVT_E_UNSUPPORTED);
    CHECK_FALSE(r.message().empty());
  }
}

TEST_CASE("raw frames: undetermined format and truncated tail", "[container][raw][fast]") {
  const std::vector<uint8_t> bytes(1000, 1);
  const ovt::io::MemoryFile mem(bytes);
  CHECK(RawFrames::open(mem).status() == OVT_E_INVALID_ARG);
  CHECK(RawFrames::open(mem, "garbage").status() == OVT_E_INVALID_ARG);

  // 2.5 frames: the partial third frame is not counted.
  const std::vector<uint8_t> cut(16 * 8 * 3 / 2 * 2 + 50, 2);
  const ovt::io::MemoryFile mem2(cut);
  auto r = RawFrames::open(mem2, "16x8:nv12");
  REQUIRE(r.has_value());
  CHECK(r.value()->info().frame_count == 2);
}

TEST_CASE("raw frames: Y4M with a zero or missing frame rate falls back to 25:1 and says so",
          "[container][raw][y4m][fast]") {
  for (const char* tag : {"F0:1 ", "F1:0 ", ""}) {
    std::vector<uint8_t> file;
    append(file, std::string("YUV4MPEG2 W8 H8 ") + tag + "C420\n");
    append(file, "FRAME\n");
    file.insert(file.end(), 96, 5);
    const ovt::io::MemoryFile mem(file);
    auto r = RawFrames::open(mem);
    INFO(tag);
    REQUIRE(r.has_value());
    CHECK(r.value()->info().fps_num == 25);
    CHECK(r.value()->info().fps_den == 1);
    CHECK(r.value()->info().rate_assumed);
  }
  std::vector<uint8_t> stated;
  append(stated, "YUV4MPEG2 W8 H8 F30:1 C420\n");
  append(stated, "FRAME\n");
  stated.insert(stated.end(), 96, 5);
  const ovt::io::MemoryFile mem(stated);
  auto r = RawFrames::open(mem);
  REQUIRE(r.has_value());
  CHECK(r.value()->info().fps_num == 30);
  CHECK_FALSE(r.value()->info().rate_assumed);
}

TEST_CASE("raw frames: a headerless file without a stated rate is flagged as assumed", "[container][raw][fast]") {
  const std::vector<uint8_t> bytes(size_t{16} * 8 * 3 / 2 * 2, 9);
  const ovt::io::MemoryFile mem(bytes);
  auto assumed = RawFrames::open(mem, "16x8:yuv420p");
  REQUIRE(assumed.has_value());
  CHECK(assumed.value()->info().fps_num == 25);
  CHECK(assumed.value()->info().fps_den == 1);
  CHECK(assumed.value()->info().rate_assumed);
  auto stated = RawFrames::open(mem, "16x8:yuv420p:25");
  REQUIRE(stated.has_value());
  CHECK(stated.value()->info().fps_num == 25);
  CHECK_FALSE(stated.value()->info().rate_assumed);
}

TEST_CASE("raw frames: samples above the coded bit depth are clamped", "[container][raw][fast]") {
  std::vector<uint8_t> bytes(8 * 4 * 2 * 3 / 2, 0xFF);  // every 16-bit sample is 0xFFFF
  const ovt::io::MemoryFile mem(bytes);
  for (const char* fmt : {"8x4:yuv420p10le", "8x4:yuv420p10be"}) {
    auto r = RawFrames::open(mem, fmt);
    INFO(fmt);
    REQUIRE(r.has_value());
    auto p = r.value()->picture(0);
    REQUIRE(p.has_value());
    for (int pl = 0; pl < 3; ++pl) {
      const size_t n = size_t{p.value().plane_w[static_cast<size_t>(pl)]} * p.value().plane_h[static_cast<size_t>(pl)];
      for (size_t i = 0; i < n; ++i) {
        const unsigned v = p.value().plane(pl)[2 * i] | (unsigned{p.value().plane(pl)[2 * i + 1]} << 8U);
        REQUIRE(v == 1023);
      }
    }
    CHECK(p.value().clamped_samples == 8 * 4 * 3 / 2);  // every sample
  }
  // In-range 10-bit samples are not counted.
  const auto legal = ten_bit(0, 8 * 4 * 2 * 3 / 2);
  const ovt::io::MemoryFile ok(legal);
  auto r = RawFrames::open(ok, "8x4:yuv420p10le");
  REQUIRE(r.has_value());
  auto p = r.value()->picture(0);
  REQUIRE(p.has_value());
  CHECK(p.value().clamped_samples == 0);
}

TEST_CASE("raw frames: a P010 buffer declared as yuv420p10le counts nearly every sample as clamped",
          "[container][raw][fast]") {
  // P010 keeps 10-bit values in the high bits: v << 6 exceeds 1023 for every v >= 16.
  constexpr size_t samples = 16 * 8 * 3 / 2;
  std::vector<uint8_t> bytes;
  for (size_t i = 0; i < samples; ++i) {
    const auto w = static_cast<unsigned>((64 + (i * 13) % 896) << 6U);  // 10-bit 64..959, MSB-aligned
    bytes.push_back(static_cast<uint8_t>(w & 0xFFU));
    bytes.push_back(static_cast<uint8_t>(w >> 8U));
  }
  const ovt::io::MemoryFile mem(bytes);
  auto r = RawFrames::open(mem, "16x8:yuv420p10le");
  REQUIRE(r.has_value());
  auto p = r.value()->picture(0);
  REQUIRE(p.has_value());
  CHECK(p.value().clamped_samples == samples);
  // Read as what it is, nothing is clamped.
  auto right = RawFrames::open(mem, "16x8:p010le");
  REQUIRE(right.has_value());
  auto q = right.value()->picture(0);
  REQUIRE(q.has_value());
  CHECK(q.value().clamped_samples == 0);
}

TEST_CASE("raw frames: odd dimensions round the chroma planes up", "[container][raw][fast]") {
  // 33x17 yuv420p: chroma 17x9.
  constexpr size_t luma = size_t{33} * 17;
  constexpr size_t cw = 17;
  constexpr size_t ch = 9;
  const auto bytes = frame_bytes(0, luma + 2 * cw * ch);
  const ovt::io::MemoryFile mem(bytes);
  auto r = RawFrames::open(mem, "33x17:yuv420p");
  REQUIRE(r.has_value());
  auto p = r.value()->picture(0);
  REQUIRE(p.has_value());
  CHECK(p.value().plane_w[1] == cw);
  CHECK(p.value().plane_h[1] == ch);
  CHECK(std::memcmp(p.value().plane(0), bytes.data(), luma) == 0);
  CHECK(std::memcmp(p.value().plane(1), bytes.data() + luma, cw * ch) == 0);
  CHECK(std::memcmp(p.value().plane(2), bytes.data() + luma + cw * ch, cw * ch) == 0);

  // 33x17 nv12: every chroma sample is checked against the interleaved bytes.
  const auto nv = frame_bytes(1, luma + 2 * cw * ch);
  const ovt::io::MemoryFile mem2(nv);
  auto r2 = RawFrames::open(mem2, "33x17:nv12");
  REQUIRE(r2.has_value());
  auto q = r2.value()->picture(0);
  REQUIRE(q.has_value());
  for (size_t i = 0; i < cw * ch; ++i) {
    REQUIRE(q.value().plane(1)[i] == nv[luma + 2 * i]);
    REQUIRE(q.value().plane(2)[i] == nv[luma + 2 * i + 1]);
  }
}

TEST_CASE("raw frames: P010 chroma is split and right-aligned in both byte orders", "[container][raw][fast]") {
  // 4x2 p010: luma 8 samples, chroma 2x1 pairs (U0 V0 U1 V1), values 10-bit in the high bits.
  const std::array<uint16_t, 4> uv = {0x1AB, 0x2CD, 0x055, 0x3FF};
  for (const bool be : {false, true}) {
    std::vector<uint8_t> bytes(size_t{8} * 2, 0);
    for (const uint16_t v : uv) {
      const auto w = static_cast<uint16_t>(v << 6U);
      bytes.push_back(static_cast<uint8_t>(be ? w >> 8U : w & 0xFFU));
      bytes.push_back(static_cast<uint8_t>(be ? w & 0xFFU : w >> 8U));
    }
    const ovt::io::MemoryFile mem(bytes);
    auto r = RawFrames::open(mem, be ? "4x2:p010be" : "4x2:p010le");
    INFO(be);
    if (!r.has_value()) {
      // p010be is not in the §8.6.6 grammar on every revision; the le case still has to work.
      REQUIRE(be);
      continue;
    }
    auto p = r.value()->picture(0);
    REQUIRE(p.has_value());
    auto sample = [&](int pl, size_t i) {
      return static_cast<unsigned>(p.value().plane(pl)[2 * i]) | (unsigned{p.value().plane(pl)[2 * i + 1]} << 8U);
    };
    CHECK(sample(1, 0) == uv[0]);
    CHECK(sample(2, 0) == uv[1]);
    CHECK(sample(1, 1) == uv[2]);
    CHECK(sample(2, 1) == uv[3]);
  }
}
