// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.488b: ovt_picture_export_plane() (ovt/decode.h; chapter 10 §10.8, chapter 12 §12.3.9, #1238, #1315). The
// format rules on a hand-built picture (crop window per plane, big-endian PGM samples above 8 bits, the one-frame Y4M
// header and little-endian planes, the argument and I/O statuses), and acceptance test 1 on a decoded 10-bit frame of
// an index_builder seed: the file is the `P5` header plus the big-endian samples of the decoded plane. Acceptance test
// 2 (the Y4M bytes equal `ovt dump --frames <i> --container y4m`) runs where the CLI is: cli/tests/test_dump.cpp.

#include <unistd.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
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
#include "ovt/abi/playback_decoder_v1.h"
#include "ovt/container.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/status.h"

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

Bytes read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  return Bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

Bytes bytes_of(std::string_view s) {
  return Bytes(s.begin(), s.end());
}

// A scratch directory per test case.
struct Scratch {
  fs::path dir;
  Scratch() {
    static int n = 0;
    dir = fs::temp_directory_path() / ("ovt_plane_export_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
    fs::create_directories(dir);
  }
  ~Scratch() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
  Scratch(Scratch&&) = delete;
  Scratch& operator=(Scratch&&) = delete;
  [[nodiscard]] std::string at(const char* name) const { return (dir / name).string(); }
};

// A 10-bit 4:2:0 picture of 6x4 with padded rows and a 6x2 conformance window at the top (the test of
// picture_frame_from uses the same shape). Sample values: luma (y * 12 + x) / 2 as 16-bit words, chroma 100 + ..
struct Synthetic {
  std::vector<uint8_t> luma = std::vector<uint8_t>(std::size_t{4} * 16, 0xEE);
  std::vector<uint8_t> cb = std::vector<uint8_t>(std::size_t{2} * 8, 0xEE);
  std::vector<uint8_t> cr = std::vector<uint8_t>(std::size_t{2} * 8, 0xEE);
  ovt_Picture picture{};

  Synthetic() {
    for (std::size_t y = 0; y < 4; ++y) {
      for (std::size_t x = 0; x < 6; ++x) {  // little-endian 16-bit words: value 100 * y + x, high byte 0..1
        const unsigned v = (100U * static_cast<unsigned>(y)) + static_cast<unsigned>(x);
        luma[(y * 16) + (2 * x)] = static_cast<uint8_t>(v & 0xFFU);
        luma[(y * 16) + (2 * x) + 1] = static_cast<uint8_t>(v >> 8U);
      }
    }
    for (std::size_t y = 0; y < 2; ++y) {
      for (std::size_t x = 0; x < 3; ++x) {
        cb[(y * 8) + (2 * x)] = static_cast<uint8_t>(10 + (y * 3) + x);
        cb[(y * 8) + (2 * x) + 1] = 0;
        cr[(y * 8) + (2 * x)] = static_cast<uint8_t>(20 + (y * 3) + x);
        cr[(y * 8) + (2 * x) + 1] = 0;
      }
    }
    picture.struct_size = sizeof(ovt_Picture);
    picture.chroma_format = 1;
    picture.color.struct_size = sizeof(ovt_ColorDescription);
    picture.color.chroma_format = 1;
    picture.color.bit_depth = 10;
    picture.color.full_range = 0;
    picture.color.chroma_siting = 3;  // top-left: XCSITING=TOPLEFT
    picture.planes[0] = {sizeof(ovt_PlaneView), luma.data(), 6, 4, 16, 10, 2, 0, 0, 0, {}};
    picture.planes[1] = {sizeof(ovt_PlaneView), cb.data(), 3, 2, 8, 10, 2, 0, 1, 0, {}};
    picture.planes[2] = {sizeof(ovt_PlaneView), cr.data(), 3, 2, 8, 10, 2, 0, 2, 0, {}};
    picture.id = {7, 3};
    picture.crop_w = 6;
    picture.crop_h = 2;
  }
};

// The cropped samples of plane `p` of `pic`, each as two bytes, big-endian (PGM) or little-endian (Y4M).
Bytes plane_words(const ovt_Picture& pic, int p, uint32_t w, uint32_t h, bool big_endian) {
  const ovt_PlaneView& v = pic.planes[p];
  Bytes out;
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      const uint8_t* at = v.data + (static_cast<std::size_t>(y) * v.stride_bytes) + (static_cast<std::size_t>(x) * 2);
      out.push_back(at[big_endian ? 1 : 0]);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
      out.push_back(at[big_endian ? 0 : 1]);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    }
  }
  return out;
}

}  // namespace

TEST_CASE("ovt_picture_export_plane: PGM is P5 + the cropped plane, big-endian above 8 bits", "[api][decode][fast]") {
  const Scratch s;
  const Synthetic syn;
  const ovt_Picture& pic = syn.picture;

  REQUIRE(ovt_picture_export_plane(&pic, 0, "pgm", s.at("y.pgm").c_str()) == OVT_OK);
  Bytes want = bytes_of("P5\n6 2\n1023\n");
  const Bytes luma = plane_words(pic, 0, 6, 2, true);
  want.insert(want.end(), luma.begin(), luma.end());
  CHECK(read_file(s.dir / "y.pgm") == want);
  CHECK(luma[0] == 0);         // sample (0,0) = 0: big-endian 00 00
  CHECK(luma[22] == 0);        // sample (5,1): word 11, high byte
  CHECK(luma[23] == 100 + 5);  // sample (5,1) = 105

  // Chroma: the 6x2 window is 3x1 at 4:2:0; the second chroma row (0xEE padding and row 1) is not written.
  REQUIRE(ovt_picture_export_plane(&pic, 1, "pgm", s.at("u.pgm").c_str()) == OVT_OK);
  CHECK(read_file(s.dir / "u.pgm") ==
        Bytes{'P', '5', '\n', '3', ' ', '1', '\n', '1', '0', '2', '3', '\n', 0, 10, 0, 11, 0, 12});
  REQUIRE(ovt_picture_export_plane(&pic, 2, "pgm", s.at("v.pgm").c_str()) == OVT_OK);
  CHECK(read_file(s.dir / "v.pgm").back() == 22);

  SECTION("an 8-bit plane is one byte per sample with maxval 255; no crop window = the whole plane") {
    std::vector<uint8_t> gray(std::size_t{5} * 3);
    for (std::size_t i = 0; i < gray.size(); ++i) {
      gray[i] = static_cast<uint8_t>(i);
    }
    ovt_Picture mono{};
    mono.struct_size = sizeof(ovt_Picture);
    mono.chroma_format = 0;
    mono.planes[0] = {sizeof(ovt_PlaneView), gray.data(), 5, 3, 5, 8, 1, 0, 0, 0, {}};
    REQUIRE(ovt_picture_export_plane(&mono, 0, "pgm", s.at("g.pgm").c_str()) == OVT_OK);
    Bytes mono_want = bytes_of("P5\n5 3\n255\n");
    mono_want.insert(mono_want.end(), gray.begin(), gray.end());
    CHECK(read_file(s.dir / "g.pgm") == mono_want);
    // SPEC-ASSUMPTION(#1315): a chroma plane of a 4:0:0 picture is an argument error.
    CHECK(ovt_picture_export_plane(&mono, 1, "pgm", s.at("none.pgm").c_str()) == OVT_E_INVALID_ARG);
    CHECK_FALSE(fs::exists(s.dir / "none.pgm"));
  }
}

TEST_CASE("ovt_picture_export_plane: y4m is the one-frame `ovt dump` Y4M, F25:1, planes little-endian",
          "[api][decode][fast]") {
  const Scratch s;
  const Synthetic syn;
  const ovt_Picture& pic = syn.picture;
  REQUIRE(ovt_picture_export_plane(&pic, -1, "y4m", s.at("f.y4m").c_str()) == OVT_OK);
  // SPEC-ASSUMPTION(#1315): one picture has no rate, so F is the §12.2.6 default.
  Bytes want = bytes_of("YUV4MPEG2 W6 H2 F25:1 Ip A0:0 C420p10 XCOLORRANGE=LIMITED XCSITING=TOPLEFT\nFRAME\n");
  for (int p = 0; p < 3; ++p) {
    const Bytes plane = plane_words(pic, p, p == 0 ? 6 : 3, p == 0 ? 2 : 1, false);
    want.insert(want.end(), plane.begin(), plane.end());
  }
  CHECK(read_file(s.dir / "f.y4m") == want);

  SECTION("full range and unknown siting change the tags; the export is deterministic") {
    Synthetic other;
    other.picture.color.full_range = 1;
    other.picture.color.chroma_siting = 0;
    REQUIRE(ovt_picture_export_plane(&other.picture, -1, "y4m", s.at("a.y4m").c_str()) == OVT_OK);
    REQUIRE(ovt_picture_export_plane(&other.picture, -1, "y4m", s.at("b.y4m").c_str()) == OVT_OK);
    const Bytes a = read_file(s.dir / "a.y4m");
    CHECK(a == read_file(s.dir / "b.y4m"));
    const std::string header(a.begin(), std::find(a.begin(), a.end(), uint8_t{'\n'}));
    CHECK(header == "YUV4MPEG2 W6 H2 F25:1 Ip A0:0 C420p10 XCOLORRANGE=FULL");
  }
  SECTION("y4m takes every plane: a plane index is an argument error") {
    // SPEC-ASSUMPTION(#1315)
    CHECK(ovt_picture_export_plane(&pic, 0, "y4m", s.at("p.y4m").c_str()) == OVT_E_INVALID_ARG);
    CHECK_FALSE(fs::exists(s.dir / "p.y4m"));
  }
}

TEST_CASE("ovt_picture_export_plane: argument and I/O statuses", "[api][decode][fast]") {
  const Scratch s;
  Synthetic syn;
  ovt_Picture& pic = syn.picture;
  const std::string path = s.at("x.pgm");
  // SPEC-ASSUMPTION(#1315): the statuses below.
  CHECK(ovt_picture_export_plane(nullptr, 0, "pgm", path.c_str()) == OVT_E_INVALID_ARG);
  CHECK(ovt_picture_export_plane(&pic, 0, nullptr, path.c_str()) == OVT_E_INVALID_ARG);
  CHECK(ovt_picture_export_plane(&pic, 0, "pgm", nullptr) == OVT_E_INVALID_ARG);
  CHECK(ovt_picture_export_plane(&pic, 0, "png", path.c_str()) == OVT_E_INVALID_ARG);
  CHECK(std::string_view(ovt_last_error_json()).find("expected pgm or y4m") != std::string_view::npos);
  CHECK(ovt_picture_export_plane(&pic, 3, "pgm", path.c_str()) == OVT_E_INVALID_ARG);
  CHECK(ovt_picture_export_plane(&pic, -1, "pgm", path.c_str()) == OVT_E_INVALID_ARG);
  CHECK(ovt_picture_export_plane(&pic, 0, "PGM", path.c_str()) == OVT_E_INVALID_ARG);  // case matters, as in `ovt dump`
  CHECK_FALSE(fs::exists(path));

  pic.planes[0].is_signed = 1;  // a Residual view is not a picture plane
  CHECK(ovt_picture_export_plane(&pic, 0, "pgm", path.c_str()) == OVT_E_UNSUPPORTED);
  CHECK(ovt_picture_export_plane(&pic, -1, "y4m", path.c_str()) == OVT_E_UNSUPPORTED);
  pic.planes[0].is_signed = 0;

  const std::string missing = (s.dir / "no-such-dir" / "x.pgm").string();
  CHECK(ovt_picture_export_plane(&pic, 0, "pgm", missing.c_str()) == OVT_E_IO);
  const std::string_view detail(ovt_last_error_json());
  CHECK(detail.find("API-0004") != std::string_view::npos);
  CHECK(detail.find("no-such-dir") != std::string_view::npos);
  // A success on the same thread clears the detail (§12.3.3).
  REQUIRE(ovt_picture_export_plane(&pic, 0, "pgm", path.c_str()) == OVT_OK);
  CHECK(std::string_view(ovt_last_error_json()) == "null");
}

// ---- acceptance test 1 on a decoded frame -----------------------------------------------------------------------

namespace {

// A committed seed of the index_builder fuzz target without its selector byte.
Bytes seed(std::string_view name) {
  Bytes b = read_file(fs::path(OVT_INDEX_BUILDER_SEEDS) / name);
  REQUIRE(b.size() > 1);
  return Bytes(b.begin() + 1, b.end());
}

struct Stream {
  ovt_File memory{};
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  Stream(const Bytes& bytes, const std::string& name) {
    memory.file = std::make_unique<ovt::io::MemoryFile>(bytes, name);
    REQUIRE(ovt_container_open(&memory, &container) == OVT_OK);
    REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
    ovt_Buffer index{nullptr, 0};
    REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
    delete[] index.data;  // NOLINT(cppcoreguidelines-owning-memory): the module objects link without ovt_buffer_free
  }
  ~Stream() {
    ovt_stream_close(stream);
    ovt_container_close(container);
  }
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;
  Stream(Stream&&) = delete;
  Stream& operator=(Stream&&) = delete;
};

struct ReleasePicture {
  void operator()(ovt_Picture* p) const { ovt_picture_release(p); }
};

}  // namespace

TEST_CASE("ovt_picture_export_plane: AT1, a decoded 10-bit frame as PGM is P5 + the big-endian plane",
          "[api][decode][fast][third_party]") {
  const Scratch s;
  const Stream stream(seed("seed_s_h265_main10_hdr10.bin"), "h265_main10_hdr10.hevc");  // 96x64 4:2:0 10-bit
  ovt_Decoder* raw_decoder = nullptr;
  REQUIRE(ovt_decoder_open(stream.stream, OVT_PLAYBACK_SOFTWARE, &raw_decoder) == OVT_OK);
  std::unique_ptr<ovt_Decoder, void (*)(ovt_Decoder*)> decoder(raw_decoder, &ovt_decoder_close);
  ovt_Picture* raw = nullptr;
  REQUIRE(ovt_decoder_frame(decoder.get(), 2, &raw) == OVT_OK);
  const std::unique_ptr<ovt_Picture, ReleasePicture> pic(raw);
  REQUIRE(pic != nullptr);
  REQUIRE(pic->planes[0].bit_depth == 10);
  REQUIRE(pic->planes[0].sample_bytes == 2);

  for (int plane = 0; plane < 3; ++plane) {
    DYNAMIC_SECTION("plane " << plane) {
      const std::string name =
          plane == 0 ? std::string("y.pgm") : (plane == 1 ? std::string("u.pgm") : std::string("v.pgm"));
      REQUIRE(ovt_picture_export_plane(pic.get(), plane, "pgm", s.at(name.c_str()).c_str()) == OVT_OK);
      const uint32_t w = plane == 0 ? 96 : 48;
      const uint32_t h = plane == 0 ? 64 : 32;
      Bytes want = bytes_of("P5\n" + std::to_string(w) + " " + std::to_string(h) + "\n1023\n");
      const Bytes samples = plane_words(*pic, plane, w, h, true);
      want.insert(want.end(), samples.begin(), samples.end());
      const Bytes got = read_file(s.dir / name);
      REQUIRE(got.size() == want.size());
      CHECK(got == want);
      // Every sample fits 10 bits: the high byte of the big-endian word is at most 3.
      for (std::size_t i = want.size() - samples.size(); i < got.size(); i += 2) {
        REQUIRE(got[i] <= 3);
      }
    }
  }
  // The pictures the decoder handed out stay valid after the decoder closes (§12.3.9): export again then.
  ovt_decoder_close(decoder.release());
  REQUIRE(ovt_picture_export_plane(pic.get(), -1, "y4m", s.at("f.y4m").c_str()) == OVT_OK);
  const Bytes y4m = read_file(s.dir / "f.y4m");
  const std::string header(y4m.begin(), std::find(y4m.begin(), y4m.end(), uint8_t{'\n'}));
  CHECK(header.starts_with("YUV4MPEG2 W96 H64 F25:1 Ip A0:0 C420p10 XCOLORRANGE=LIMITED"));
  CHECK(y4m.size() == header.size() + 1 + 6 + (std::size_t{96} * 64 * 3));
}
