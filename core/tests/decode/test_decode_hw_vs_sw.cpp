// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.574 acceptance test 2 (chapter 14 §14.5.1, §14.5.5 `test_decode_hw_vs_sw`): the platform's hardware playback
// path (ovt_decoder_open with prefer_hw = 2: VideoToolbox, MediaCodec or VA-API) against the software path, picture
// for picture: identical coded size, crop, chroma format and bit depth, luma PSNR >= 50 dB for 8-bit and >= 56 dB above
// 8 bits, and a record of whether the hardware output was bit-exact. A machine without a hardware path for a stream
// skips it; the test needs the device, so it carries [needs-display] (not in the PR lane) and the Mac Mini record is
// docs/acceptance/wi/WI-1.574.md.

#include <fmt/format.h>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "md5_support.hpp"
#include "ovt/abi/playback_decoder_v1.h"
#include "ovt/container.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"
#include "playback_hw.hpp"
#include "test_support/corpus.h"

namespace {

namespace dt = ovt::test::decode;
using Bytes = std::vector<uint8_t>;

// An indexed stream over a committed index_builder seed (selector byte dropped) or a corpus file.
struct Source {
  explicit Source(const std::filesystem::path& path) {
    REQUIRE(ovt_file_open(path.string().c_str(), &disk) == OVT_OK);
    REQUIRE(ovt_container_open(disk, &container) == OVT_OK);
    finish();
  }
  Source(const Bytes& bytes, const std::string& hint) {
    memory.file = std::make_unique<ovt::io::MemoryFile>(bytes, hint);
    REQUIRE(ovt_container_open(&memory, &container) == OVT_OK);
    finish();
  }
  ~Source() {
    ovt_stream_close(stream);
    ovt_container_close(container);
    ovt_file_close(disk);
  }
  Source(const Source&) = delete;
  Source& operator=(const Source&) = delete;
  Source(Source&&) = delete;
  Source& operator=(Source&&) = delete;

  void finish() {
    REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
    ovt_Buffer index{nullptr, 0};
    REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
    delete[] index.data;  // NOLINT(cppcoreguidelines-owning-memory): the module objects link without ovt_buffer_free
  }

  ovt_File memory;
  ovt_File* disk = nullptr;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
};

struct CloseDecoder {
  void operator()(ovt_Decoder* d) const { ovt_decoder_close(d); }
};
using Decoder = std::unique_ptr<ovt_Decoder, CloseDecoder>;

struct ReleasePicture {
  void operator()(ovt_Picture* p) const { ovt_picture_release(p); }
};
using Picture = std::unique_ptr<ovt_Picture, ReleasePicture>;

Picture next(ovt_Decoder* d) {
  ovt_Picture* raw = nullptr;
  REQUIRE(ovt_decoder_next(d, &raw) == OVT_OK);
  return Picture(raw);
}

struct Outcome {
  std::string hw_id;  // empty: no hardware path for this stream on this machine
  int pictures = 0;
  double min_psnr = std::numeric_limits<double>::infinity();
  bool bit_exact = true;
};

// Decodes `source` twice, software and hardware-required, and compares every picture (§14.5.5).
Outcome compare(const Source& source) {
  Outcome o;
  ovt_Decoder* raw = nullptr;
  REQUIRE(ovt_decoder_open(source.stream, OVT_PLAYBACK_SOFTWARE, &raw) == OVT_OK);
  const Decoder sw(raw);
  raw = nullptr;
  const ovt_status st = ovt_decoder_open(source.stream, OVT_PLAYBACK_REQUIRE_HW, &raw);
  if (st != OVT_OK) {
    CHECK(st == OVT_E_UNSUPPORTED);
    return o;
  }
  const Decoder hw(raw);
  o.hw_id = ovt_decoder_id(hw.get());
  for (;;) {
    const Picture s = next(sw.get());
    const Picture h = next(hw.get());
    REQUIRE((s == nullptr) == (h == nullptr));  // same number of pictures
    if (s == nullptr) {
      break;
    }
    CAPTURE(o.pictures, s->id.display_index);
    CHECK(h->hw_decoded == 1);
    CHECK(h->id.display_index == s->id.display_index);
    CHECK(h->id.decode_index == s->id.decode_index);
    // §14.5.5: identical coded size, crop, chroma format and bit depth.
    CHECK(h->planes[0].width == s->planes[0].width);
    CHECK(h->planes[0].height == s->planes[0].height);
    CHECK(h->crop_x == s->crop_x);
    CHECK(h->crop_y == s->crop_y);
    CHECK(h->crop_w == s->crop_w);
    CHECK(h->crop_h == s->crop_h);
    CHECK(h->chroma_format == s->chroma_format);
    const int depth = s->planes[0].bit_depth;
    CHECK(h->planes[0].bit_depth == depth);
    const dt::Planes sp = dt::picture_planes(*s);
    const dt::Planes hp = dt::picture_planes(*h);
    const double psnr = dt::luma_psnr(sp, hp, depth);
    const double floor = depth > 8 ? 56.0 : 50.0;
    CHECK(psnr >= floor);
    o.min_psnr = std::min(o.min_psnr, psnr);
    o.bit_exact = o.bit_exact && !dt::first_difference(sp, hp).found;
    ++o.pictures;
  }
  return o;
}

Bytes seed(std::string_view name) {
  std::ifstream in(std::filesystem::path(OVT_INDEX_BUILDER_SEEDS) / name, std::ios::binary);
  REQUIRE(in.good());
  const Bytes b{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  REQUIRE(b.size() > 1);
  return {b.begin() + 1, b.end()};
}

// The record line of acceptance test 2, one per stream, for docs/acceptance/wi/WI-1.574.md.
void record(std::string_view name, const Outcome& o) {
  if (o.hw_id.empty()) {
    std::cout << fmt::format("hw_vs_sw {}: no hardware path on this machine\n", name);
    return;
  }
  const std::string psnr = std::isinf(o.min_psnr) ? std::string("inf") : fmt::format("{:.2f}", o.min_psnr);
  std::cout << fmt::format("hw_vs_sw {}: {} pictures, {}, min luma PSNR {} dB, bit-exact {}\n", name, o.pictures,
                           o.hw_id, psnr, o.bit_exact ? "yes" : "no");
}

}  // namespace

TEST_CASE("decode_hw_vs_sw: hardware playback path against the software path (WI-1.574 AT2)",
          "[decode][needs-display][third_party]") {
  // 8-bit H.264 and H.265, and Main10 H.265 (the P010 surfaces); 4:2:0 only, which every hardware path decodes.
  struct SeedCase {
    const char* file;
    const char* hint;
  };
  constexpr std::array<SeedCase, 5> kSeeds = {{
      {"seed_s_h264_baseline.bin", "a.264"},
      {"seed_s_h264_high_bpyramid.bin", "a.264"},
      {"seed_s_h265_main_bframes.bin", "a.265"},
      {"seed_s_h265_wpp_slices.bin", "a.265"},
      {"seed_s_h265_main10_hdr10.bin", "a.265"},
  }};
  int compared = 0;
  for (const SeedCase& c : kSeeds) {
    CAPTURE(c.file);
    const Source source(seed(c.file), c.hint);
    const Outcome o = compare(source);
    record(c.file, o);
    compared += o.hw_id.empty() ? 0 : 1;
  }
  // The fast conformance streams when fetched: 8-bit H.264 and H.265, Main10 H.265.
  for (const char* id : {"jvt_BA1_Sony_D", "jctvc_AMP_A_Samsung_7", "jctvc_WPP_A_ericsson_MAIN10_2"}) {
    CAPTURE(id);
    const std::optional<std::filesystem::path> path = ovt::test::corpus_path(id);
    if (!path) {
      std::cout << fmt::format("hw_vs_sw {}: corpus file not fetched\n", id);
      continue;
    }
    const Source source(*path);
    const Outcome o = compare(source);
    record(id, o);
    compared += o.hw_id.empty() ? 0 : 1;
  }
  if (compared == 0) {
    SKIP("no hardware playback path opened on this machine");
  }
}

TEST_CASE("lsb_justify: P010 samples move to the low bits, 8-bit and planar formats stay", "[decode][fast]") {
  const auto frame = [](AVPixelFormat fmt) {
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> f(av_frame_alloc(), [](AVFrame* p) { av_frame_free(&p); });
    REQUIRE(f != nullptr);
    f->format = fmt;
    f->width = 4;
    f->height = 2;
    REQUIRE(av_frame_get_buffer(f.get(), 0) == 0);
    return f;
  };
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic, cppcoreguidelines-pro-bounds-constant-array-index)
  const auto at = [](const AVFrame& f, int plane, int y, int i) {
    return f.data[plane] + (static_cast<ptrdiff_t>(y) * f.linesize[plane]) + (2 * static_cast<ptrdiff_t>(i));
  };
  // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic, cppcoreguidelines-pro-bounds-constant-array-index)
  const auto word = [&](const AVFrame& f, int plane, int y, int i) {
    uint16_t v = 0;
    std::memcpy(&v, at(f, plane, y, i), 2);
    return v;
  };
  const auto set = [&](const AVFrame& f, int plane, int y, int i, uint16_t v) {
    std::memcpy(at(f, plane, y, i), &v, 2);
  };

  auto p010 = frame(AV_PIX_FMT_P010LE);
  for (int y = 0; y < 2; ++y) {
    for (int i = 0; i < 4; ++i) {
      set(*p010, 0, y, i, static_cast<uint16_t>((0x3FFU - static_cast<unsigned>(i + y)) << 6U));
    }
  }
  set(*p010, 1, 0, 0, 0x200U << 6U);  // Cb
  set(*p010, 1, 0, 3, 0x123U << 6U);  // Cr of the second pair: the whole interleaved row is shifted
  REQUIRE(ovt::playback::lsb_justify(p010.get()));
  CHECK(word(*p010, 0, 0, 0) == 0x3FF);
  CHECK(word(*p010, 0, 1, 3) == 0x3FB);
  CHECK(word(*p010, 1, 0, 0) == 0x200);
  CHECK(word(*p010, 1, 0, 3) == 0x123);

  auto planar = frame(AV_PIX_FMT_YUV420P10LE);
  set(*planar, 0, 0, 0, 0x3FF);
  REQUIRE(ovt::playback::lsb_justify(planar.get()));
  CHECK(word(*planar, 0, 0, 0) == 0x3FF);

  auto nv12 = frame(AV_PIX_FMT_NV12);
  nv12->data[0][0] = 0xC0;  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  REQUIRE(ovt::playback::lsb_justify(nv12.get()));
  CHECK(nv12->data[0][0] == 0xC0);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

TEST_CASE("md5_support: first_difference, luma_psnr and the sequence MD5", "[decode][fast]") {
  const dt::Plane y8{.width = 2, .height = 2, .sample_bytes = 1, .samples = {10, 20, 30, 40}};
  dt::Plane y8b = y8;
  y8b.samples[3] = 41;
  CHECK_FALSE(dt::first_difference({y8}, {y8}).found);
  const dt::FirstDiff d = dt::first_difference({y8}, {y8b});
  CHECK(d.found);
  CHECK(d.plane == 0);
  CHECK(d.x == 1);
  CHECK(d.y == 1);
  CHECK(d.a == 40);
  CHECK(d.b == 41);
  CHECK(std::isinf(dt::luma_psnr({y8}, {y8}, 8)));
  // One error of 1 in 4 samples: MSE 0.25, PSNR = 10 log10(255^2 / 0.25).
  CHECK(std::abs(dt::luma_psnr({y8}, {y8b}, 8) - 54.1514) < 1e-3);
  const dt::Plane y10{.width = 1, .height = 1, .sample_bytes = 2, .samples = {0xFF, 0x03}};
  dt::Plane y10b = y10;
  y10b.samples[0] = 0xFE;
  const dt::FirstDiff d10 = dt::first_difference({y10}, {y10b});
  CHECK(d10.a == 0x3FF);
  CHECK(d10.b == 0x3FE);
  CHECK(!dt::first_difference({y8}, {y10}).why.empty());
  // The MD5 of the empty input and of "abc" (RFC 1321 test suite) through the plane packing.
  CHECK(dt::planes_md5({}) == "d41d8cd98f00b204e9800998ecf8427e");
  CHECK(dt::planes_md5({dt::Plane{.width = 3, .height = 1, .sample_bytes = 1, .samples = {'a', 'b', 'c'}}}) ==
        "900150983cd24fb0d6963f7d28e17f72");
}
