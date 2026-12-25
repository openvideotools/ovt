// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.240a acceptance tests (#1356): ovt_stream_color over the committed HDR and container-stream fixtures and the
// corpus HDR clips. The colour comes from the stream's own VUI / SEI / metadata OBUs; the container's HdrMetadata
// fills only what the bitstream leaves unspecified (merge_color, §7.6.3, FR-HDR-001).

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/color.h"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/log.h"
#include "ovt/status.h"
#include "ovt_container_generated.h"
#include "test_support/corpus.h"

namespace {

using Bytes = std::vector<uint8_t>;

const std::filesystem::path kData = std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data";

Bytes read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  return Bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct LogCapture {
  std::mutex m;
  std::vector<std::string> lines;
  static void sink(int /*level*/, const char* module, const char* msg, void* user) {
    auto* self = static_cast<LogCapture*>(user);
    const std::lock_guard<std::mutex> lock(self->m);
    self->lines.emplace_back(std::string(module) + ": " + msg);
  }
};

// An opened container and stream over the bytes of a file (the sniffer's `name` hint); closed on scope exit.
struct Opened {
  ovt_File file;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;

  Opened(const Bytes& bytes, const std::string& name) {
    file.file = std::make_unique<ovt::io::MemoryFile>(bytes, name);
    REQUIRE(ovt_container_open(&file, &container) == OVT_OK);
    REQUIRE(ovt_stream_open(container, -1, &stream) == OVT_OK);
  }
  explicit Opened(const std::filesystem::path& path) : Opened(read_file(path), path.filename().string()) {}
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  Opened(Opened&&) = delete;
  Opened& operator=(Opened&&) = delete;
  ~Opened() {
    ovt_stream_close(stream);
    ovt_container_close(container);
  }

  void build() const {
    ovt_Buffer index{nullptr, 0};
    REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
    delete[] index.data;  // NOLINT(cppcoreguidelines-owning-memory): the module objects link without ovt_buffer_free
  }
};

// ovt_stream_color of the file after the index is built, and what it logged.
struct Colour {
  ovt_ColorDescription c{};
  std::vector<std::string> log;
};

Colour colour_of(const Bytes& bytes, const std::string& name) {
  const Opened o(bytes, name);
  o.build();
  LogCapture capture;
  ovt_set_logger(&LogCapture::sink, &capture);
  Colour out;
  const ovt_status st = ovt_stream_color(o.stream, &out.c);
  ovt_set_logger(nullptr, nullptr);
  REQUIRE(st == OVT_OK);
  out.log = capture.lines;
  return out;
}

Colour colour_of(const std::filesystem::path& path) {
  return colour_of(read_file(path), path.filename().string());
}

bool no_static(const ovt_ColorDescription& c) {
  const auto zero = [](uint32_t v) { return v == 0; };
  return zero(c.mdcv_primaries[0][0]) && zero(c.mdcv_primaries[0][1]) && zero(c.mdcv_primaries[1][0]) &&
         zero(c.mdcv_primaries[1][1]) && zero(c.mdcv_primaries[2][0]) && zero(c.mdcv_primaries[2][1]) &&
         zero(c.mdcv_white_point[0]) && zero(c.mdcv_white_point[1]) && zero(c.mdcv_max_luminance) &&
         zero(c.mdcv_min_luminance) && zero(c.max_cll) && zero(c.max_fall);
}

// Every field of two descriptions (the struct has a padding byte, so its bytes are not compared).
bool same(const ovt_ColorDescription& a, const ovt_ColorDescription& b) {
  bool eq = a.struct_size == b.struct_size && a.primaries == b.primaries && a.transfer == b.transfer &&
            a.matrix == b.matrix && a.full_range == b.full_range && a.chroma_siting == b.chroma_siting &&
            a.chroma_format == b.chroma_format && a.bit_depth == b.bit_depth &&
            a.mdcv_max_luminance == b.mdcv_max_luminance && a.mdcv_min_luminance == b.mdcv_min_luminance &&
            a.max_cll == b.max_cll && a.max_fall == b.max_fall && a.has_hdr10plus == b.has_hdr10plus &&
            a.has_dolby_vision == b.has_dolby_vision && a.dv_profile == b.dv_profile && a.dv_level == b.dv_level &&
            a.mdcv_white_point[0] == b.mdcv_white_point[0] && a.mdcv_white_point[1] == b.mdcv_white_point[1];
  for (size_t i = 0; i < 3; ++i) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index): i < 3
    eq = eq && a.mdcv_primaries[i][0] == b.mdcv_primaries[i][0] && a.mdcv_primaries[i][1] == b.mdcv_primaries[i][1];
  }
  return eq;
}

// The make_hdr_fixtures.sh master display G(13250,34500) B(7500,3000) R(34000,16000) WP(15635,16450) L(10000000,1),
// MaxCLL 1000, MaxFALL 400, in ovt_ColorDescription order R, G, B (also recipe 15a of syn_av1_pq_hdr_obu).
void check_pq_static(const ovt_ColorDescription& c) {
  CHECK(c.mdcv_primaries[0][0] == 34000);
  CHECK(c.mdcv_primaries[0][1] == 16000);
  CHECK(c.mdcv_primaries[1][0] == 13250);
  CHECK(c.mdcv_primaries[1][1] == 34500);
  CHECK(c.mdcv_primaries[2][0] == 7500);
  CHECK(c.mdcv_primaries[2][1] == 3000);
  CHECK(c.mdcv_white_point[0] == 15635);
  CHECK(c.mdcv_white_point[1] == 16450);
  CHECK(c.mdcv_max_luminance == 10000000U);
  CHECK(c.mdcv_min_luminance == 1U);
  CHECK(c.max_cll == 1000);
  CHECK(c.max_fall == 400);
}

void check_triple(const ovt_ColorDescription& c, uint8_t primaries, uint8_t transfer, uint8_t matrix) {
  CHECK(c.struct_size == sizeof(ovt_ColorDescription));
  CHECK(int{c.primaries} == primaries);
  CHECK(int{c.transfer} == transfer);
  CHECK(int{c.matrix} == matrix);
}

uint32_t be32(const Bytes& b, size_t at) {
  return (uint32_t{b.at(at)} << 24U) | (uint32_t{b.at(at + 1)} << 16U) | (uint32_t{b.at(at + 2)} << 8U) |
         uint32_t{b.at(at + 3)};
}

// hdr_pq.mp4 with its colr nclx rewritten to BT.709 / BT.709 / BT.709 while the SPS VUI keeps BT.2020 / PQ /
// BT.2020-NCL: the colr-vs-VUI conflict of syn_h265_main10_pq_hdr_mismatch (chapter 14 §14.2 recipe 23).
Bytes with_bt709_colr(Bytes b) {
  const std::string_view nclx = "colrnclx";
  const auto it = std::search(b.begin(), b.end(), nclx.begin(), nclx.end());
  REQUIRE(it != b.end());
  const auto at = static_cast<size_t>(std::distance(b.begin(), it)) + nclx.size();
  REQUIRE(be32(b, at) == 0x00090010U);  // primaries 9, transfer 16
  for (const size_t i : {at + 1, at + 3, at + 5}) {
    b[i] = 1;
  }
  return b;
}

// The --hdr view of the same file (ovt probe --hdr prints this HdrMetadata): kind and diagnostic codes.
struct HdrView {
  ovt::fb::HdrKind kind = ovt::fb::HdrKind::SDR;
  std::vector<std::string> codes;
};

HdrView hdr_view(const Bytes& bytes, const std::string& name) {
  const Opened o(bytes, name);
  ovt_Buffer buf{nullptr, 0};
  REQUIRE(ovt_container_hdr_metadata(o.container, 0, nullptr, &buf, nullptr) == OVT_OK);
  HdrView v;
  const auto* m = flatbuffers::GetRoot<ovt::fb::HdrMetadata>(buf.data);
  v.kind = m->kind();
  for (flatbuffers::uoffset_t i = 0; m->diagnostics() != nullptr && i < m->diagnostics()->size(); ++i) {
    v.codes.push_back(m->diagnostics()->Get(i)->code()->str());
  }
  delete[] buf.data;  // NOLINT(cppcoreguidelines-owning-memory): the module objects link without ovt_buffer_free
  return v;
}

void check_mismatch(const Bytes& bytes, const std::string& name) {
  const Colour c = colour_of(bytes, name);
  check_triple(c.c, 9, 16, 9);  // a specified bitstream code wins (FR-HDR-001)
  REQUIRE(c.log.size() == 1);
  CHECK(c.log[0] ==
        "index: ovt_stream_color: colour signalling differs between container (primaries 1, transfer 1, matrix 1) and "
        "bitstream (primaries 9, transfer 16, matrix 9)");
  // The container view classifies by the box (§8.4.6 step 3, #770): SDR with CNT-5001.
  const HdrView v = hdr_view(bytes, name);
  CHECK(v.kind == ovt::fb::HdrKind::SDR);
  CHECK(std::ranges::count(v.codes, "CNT-5001") == 1);
}

}  // namespace

TEST_CASE("AT a1: hdr_pq.265 gives BT.2020 / PQ with the SEI mastering display and light level",
          "[color][stream_color][fast]") {
  const Colour c = colour_of(kData / "hdr/hdr_pq.265");
  check_triple(c.c, 9, 16, 9);
  CHECK(c.c.full_range == 0);
  CHECK(c.c.chroma_format == 1);
  CHECK(c.c.bit_depth == 10);  // libx265 Main 10 (ffprobe: yuv420p10le, bt2020nc, smpte2084, bt2020)
  check_pq_static(c.c);
  CHECK(c.c.has_hdr10plus == 0);
  CHECK(c.c.has_dolby_vision == 0);
  CHECK(c.log.empty());
}

TEST_CASE("AT a1: hdr_pq.mp4 gives the same description as its elementary stream", "[color][stream_color][fast]") {
  const Colour mp4 = colour_of(kData / "hdr/hdr_pq.mp4");
  const Colour raw = colour_of(kData / "hdr/hdr_pq.265");
  CHECK(same(mp4.c, raw.c));
  CHECK(mp4.log.empty());
}

TEST_CASE("AT a2: hdr_hlg.mp4 and sdr_bt709.mp4 give their triples and no static metadata",
          "[color][stream_color][fast]") {
  const Colour hlg = colour_of(kData / "hdr/hdr_hlg.mp4");
  check_triple(hlg.c, 9, 18, 9);
  CHECK(no_static(hlg.c));
  const Colour sdr = colour_of(kData / "hdr/sdr_bt709.mp4");
  check_triple(sdr.c, 1, 1, 1);
  CHECK(no_static(sdr.c));
}

TEST_CASE("AT a4: a colr that contradicts the VUI loses to it, is logged once, and the --hdr view says SDR",
          "[color][stream_color][fast]") {
  check_mismatch(with_bt709_colr(read_file(kData / "hdr/hdr_pq.mp4")), "mismatch.mp4");
}

TEST_CASE("AT a4: syn_h265_main10_pq_hdr_mismatch", "[color][stream_color][needs-corpus]") {
  const std::filesystem::path p = ovt::test::corpus_or_skip("syn_h265_main10_pq_hdr_mismatch");
  check_mismatch(read_file(p), p.filename().string());
}

TEST_CASE("AT a5: raw H.264, H.264 and HEVC in MPEG-TS, AV1 in IVF give the stream's own triple",
          "[color][stream_color][fast]") {
  // The container_stream fixtures carry no colour description (make_container_fixtures.sh), so every code is the
  // H.273 "unspecified" 2, never 0, and there is no static metadata.
  const char* name = GENERATE("h264.264", "h264.mpegts", "hevc.265", "hevc.mpegts", "av1.ivf", "h264.mkv");
  CAPTURE(name);
  const Colour c = colour_of(kData / "container_stream" / name);
  check_triple(c.c, 2, 2, 2);
  CHECK(c.c.chroma_format == 1);
  CHECK(c.c.bit_depth == 8);
  CHECK(no_static(c.c));
  CHECK(c.log.empty());
}

TEST_CASE("AT a7: before the index is built the call is refused; two calls give the same description",
          "[color][stream_color][fast]") {
  const Opened o(kData / "hdr/hdr_pq.265");
  ovt_ColorDescription c{};
  CHECK(ovt_stream_color(o.stream, &c) == OVT_E_INVALID_ARG);
  const ovt_Buffer err = ovt_last_error();
  REQUIRE(err.size > 0);
  CHECK(flatbuffers::GetRoot<ovt::fb::Diagnostic>(err.data)->message()->str() == "build the index first");
  CHECK(ovt_stream_color(nullptr, &c) == OVT_E_INVALID_ARG);
  CHECK(ovt_stream_color(o.stream, nullptr) == OVT_E_INVALID_ARG);
  o.build();
  ovt_ColorDescription a{};
  ovt_ColorDescription b{};
  std::memset(&b, 0xA5, sizeof b);
  REQUIRE(ovt_stream_color(o.stream, &a) == OVT_OK);
  REQUIRE(ovt_stream_color(o.stream, &b) == OVT_OK);
  CHECK(same(a, b));
}

TEST_CASE("AT a3: syn_av1_pq_hdr_obu.ivf takes MDCV and CLL from the metadata OBUs",
          "[color][stream_color][needs-corpus]") {
  const Colour c = colour_of(ovt::test::corpus_or_skip("syn_av1_pq_hdr_obu"));
  check_pq_static(c.c);
  CHECK(c.c.bit_depth == 10);
}

TEST_CASE("AT a1, a6, a8: the HEVC PQ corpus clips give BT.2020 / PQ with MDCV and CLL",
          "[color][stream_color][needs-corpus]") {
  // syn_h265_pq_sei_only (recipe 39: SEI only), syn_mkv_hdr10 (Matroska, statics in Colour and the SEI),
  // syn_mkv_hdr10_sei_only (Matroska, statics only in the SEI), syn_h265_main10_pq_hdr (recipe 10, MP4; the WI-1.502
  // AT1 file).
  const char* id =
      GENERATE("syn_h265_pq_sei_only", "syn_mkv_hdr10", "syn_mkv_hdr10_sei_only", "syn_h265_main10_pq_hdr");
  CAPTURE(id);
  const Colour c = colour_of(ovt::test::corpus_or_skip(id));
  check_triple(c.c, 9, 16, 9);
  CHECK(c.c.bit_depth == 10);
  CHECK(c.c.mdcv_max_luminance != 0);
  CHECK(c.c.max_cll == 1000);
  CHECK(c.c.max_fall == 400);
}

TEST_CASE("WI-1.240d: raw streams get the kind of their own description", "[color][stream_color][hdr_kind][fast]") {
  const auto kind = [](const std::filesystem::path& path) {
    const Colour c = colour_of(path);
    return ovt_color_hdr_kind(&c.c);
  };
  // hdr_pq.265 carries the SEI mastering display: HDR10, as its MP4 HdrMetadata says (hdr_summary_test.cpp).
  CHECK(kind(kData / "hdr/hdr_pq.265") == OVT_HDR_KIND_HDR10);
  CHECK(kind(kData / "hdr/hdr_pq.mp4") == OVT_HDR_KIND_HDR10);
  CHECK(kind(kData / "hdr/hdr_hlg.mp4") == OVT_HDR_KIND_HLG);
  CHECK(kind(kData / "hdr/sdr_bars.265") == OVT_HDR_KIND_SDR);
  CHECK(kind(kData / "hdr/sdr_unspecified.265") == OVT_HDR_KIND_UNKNOWN);
  CHECK(kind(kData / "container_stream/hevc.265") == OVT_HDR_KIND_UNKNOWN);
}
