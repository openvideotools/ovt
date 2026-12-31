// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.132 (chapter 07 §7.6.3 step 0, spec-question #1774): y4m and raw YUV pictures through ovt_decoder_*, the
// host's raw path with decoder id "raw". Acceptance tests 1-4, the decoder_id rules, the stream contract of #1930 and
// the AT5 stand-in (decoder pictures byte-equal to the WI-3.322 metrics FrameSource pictures; the `ovt compare` line is
// WI-3.530's, ruling on #1930).

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <flatbuffers/flatbuffers.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "metrics/host/frame_source.h"
#include "ovt/container.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/log.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint32_t kW = 64;
constexpr uint32_t kH = 36;
constexpr size_t kLuma10 = size_t{kW} * kH * 2;
constexpr size_t kChroma10 = size_t{kW / 2} * (kH / 2) * 2;
constexpr size_t kFrame10 = kLuma10 + (2 * kChroma10);

void append(Bytes& out, std::string_view text) {
  out.insert(out.end(), text.begin(), text.end());
}

// The generating bytes of frame `f` (WI-3.322 AT1's pattern): little-endian 10-bit samples, high byte two bits.
Bytes ten_bit(uint64_t f, size_t n) {
  Bytes v(n);
  for (size_t i = 0; i < n; ++i) {
    v[i] = static_cast<uint8_t>((f * 37U + i * 11U + (i >> 8U) * 5U) & 0xFFU);
    if (i % 2 == 1) {
      v[i] &= 0x03U;
    }
  }
  return v;
}

// 8-bit bytes of frame `f`, offset by `salt` (a second file differs).
Bytes eight_bit(uint64_t f, size_t n, unsigned salt) {
  Bytes v(n);
  for (size_t i = 0; i < n; ++i) {
    v[i] = static_cast<uint8_t>((f * 13U + i * 7U + salt) & 0xFFU);
  }
  return v;
}

// The synthetic 64x36 C420p10 Y4M of WI-3.322 AT1 with `frames` frames at `rate` ("F30000:1001", or "" for none).
Bytes y4m_10bit(uint64_t frames, std::string_view rate = "F30000:1001") {
  Bytes file;
  append(file, "YUV4MPEG2 W64 H36 ");
  if (!rate.empty()) {
    append(file, rate);
    append(file, " ");
  }
  append(file, "Ip A1:1 C420p10 XCOLORRANGE=FULL\n");
  for (uint64_t f = 0; f < frames; ++f) {
    append(file, "FRAME\n");
    const Bytes b = ten_bit(f, kFrame10);
    file.insert(file.end(), b.begin(), b.end());
  }
  return file;
}

Bytes y4m_8bit(uint64_t frames, unsigned salt) {
  constexpr size_t fb = (size_t{kW} * kH * 3) / 2;
  Bytes file;
  append(file, "YUV4MPEG2 W64 H36 F25:1 Ip A1:1 C420jpeg\n");
  for (uint64_t f = 0; f < frames; ++f) {
    append(file, "FRAME\n");
    const Bytes b = eight_bit(f, fb, salt);
    file.insert(file.end(), b.begin(), b.end());
  }
  return file;
}

// A container and stream over bytes in memory; `raw_format` set opens the container as headerless raw.
struct Opened {
  explicit Opened(const Bytes& bytes, const char* name = "clip.y4m", const char* raw_format = nullptr) {
    memory.file = std::make_unique<ovt::io::MemoryFile>(bytes, name);
    container_status = raw_format == nullptr
                           ? ovt_container_open(&memory, &container)
                           : ovt_container_open_format(&memory, "raw", raw_format, nullptr, &container);
    if (container_status == OVT_OK) {
      stream_status = ovt_stream_open(container, -1, &stream);
    }
  }
  ~Opened() {
    ovt_stream_close(stream);
    ovt_container_close(container);
  }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  Opened(Opened&&) = delete;
  Opened& operator=(Opened&&) = delete;

  ovt_File memory;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  ovt_status container_status = OVT_E_INTERNAL;
  ovt_status stream_status = OVT_E_INTERNAL;
};

struct DecoderClose {
  void operator()(ovt_Decoder* d) const noexcept { ovt_decoder_close(d); }
};
using DecoderPtr = std::unique_ptr<ovt_Decoder, DecoderClose>;
struct PictureRelease {
  void operator()(ovt_Picture* p) const noexcept { ovt_picture_release(p); }
};
using PicturePtr = std::unique_ptr<ovt_Picture, PictureRelease>;

// The code and message of the thread's last error ("" when none).
struct LastError {
  std::string code;
  std::string message;
};
LastError last_error() {
  const ovt_Buffer b = ovt_last_error();
  if (b.data == nullptr || b.size == 0) {
    return {};
  }
  flatbuffers::Verifier v(b.data, b.size);
  if (!v.VerifyBuffer<ovt::fb::Diagnostic>(nullptr)) {
    return {};
  }
  const auto* d = flatbuffers::GetRoot<ovt::fb::Diagnostic>(b.data);
  return {d->code() != nullptr ? d->code()->str() : "", d->message() != nullptr ? d->message()->str() : ""};
}

// Plane `p` of `pic` as tightly packed rows.
Bytes plane_bytes(const ovt_Picture& pic, int p) {
  const ovt_PlaneView& v = pic.planes[p];
  const size_t row = size_t{v.width} * v.sample_bytes;
  Bytes out;
  for (uint32_t y = 0; y < v.height; ++y) {
    const uint8_t* at =
        v.data + (size_t{y} * v.stride_bytes);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    out.insert(out.end(), at, at + row);        // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  }
  return out;
}

// Collects the library's log lines (with their level) while alive.
struct LogCapture {
  LogCapture() {
    ovt_set_logger(&receive, this);
    ovt_set_log_level(OVT_LOG_TRACE);
  }
  ~LogCapture() {
    ovt_set_log_level(OVT_LOG_WARN);
    ovt_set_logger(nullptr, nullptr);
  }
  LogCapture(const LogCapture&) = delete;
  LogCapture& operator=(const LogCapture&) = delete;
  LogCapture(LogCapture&&) = delete;
  LogCapture& operator=(LogCapture&&) = delete;
  static void receive(int level, const char* /*module*/, const char* msg, void* user) {
    static_cast<LogCapture*>(user)->lines.push_back({level, msg != nullptr ? msg : ""});
  }
  [[nodiscard]] size_t count(int level, std::string_view needle) const {
    return static_cast<size_t>(std::ranges::count_if(
        lines, [&](const Line& l) { return l.level == level && l.text.find(needle) != std::string::npos; }));
  }
  struct Line {
    int level;
    std::string text;
  };
  std::vector<Line> lines;
};

ovt_status open_ex(ovt_Stream* s, uint8_t prefer_hw, const char* id, DecoderPtr& out,
                   uint8_t grain = OVT_FILM_GRAIN_APPLY) {
  ovt_DecoderOptions o{};
  o.struct_size = sizeof(o);
  o.prefer_hw = prefer_hw;
  o.film_grain = grain;
  o.decoder_id = id;
  ovt_Decoder* d = nullptr;
  const ovt_status st = ovt_decoder_open_ex(s, &o, &d);
  out.reset(d);
  return st;
}

}  // namespace

TEST_CASE("raw decoder: AT1 every Y4M 10-bit 4:2:0 picture equals the generating bytes, id raw, software",
          "[decode][raw][fast]") {
  constexpr uint64_t kFrames = 30;
  const Opened o(y4m_10bit(kFrames));
  REQUIRE(o.stream_status == OVT_OK);
  ovt_Decoder* raw = nullptr;
  REQUIRE(ovt_decoder_open(o.stream, 0, &raw) == OVT_OK);
  DecoderPtr dec(raw);
  CHECK(std::string_view(ovt_decoder_id(dec.get())) == "raw");
  for (uint64_t f = 0; f < kFrames; ++f) {
    ovt_Picture* p = nullptr;
    REQUIRE(ovt_decoder_next(dec.get(), &p) == OVT_OK);
    REQUIRE(p != nullptr);
    const PicturePtr pic(p);
    const Bytes want = ten_bit(f, kFrame10);
    CHECK(pic->struct_size == sizeof(ovt_Picture));
    CHECK(pic->hw_decoded == 0);
    CHECK(pic->chroma_format == 1);
    CHECK(pic->id.decode_index == static_cast<int32_t>(f));
    CHECK(pic->id.display_index == static_cast<int32_t>(f));
    CHECK(pic->planes[0].width == kW);
    CHECK(pic->planes[0].height == kH);
    CHECK(pic->planes[1].width == kW / 2);
    CHECK(pic->planes[2].height == kH / 2);
    CHECK(pic->planes[0].bit_depth == 10);
    CHECK(pic->planes[0].sample_bytes == 2);
    CHECK(pic->planes[2].plane == 2);
    CHECK(pic->crop_w == static_cast<int32_t>(kW));
    CHECK(pic->crop_h == static_cast<int32_t>(kH));
    CHECK(pic->color.full_range == 1);  // XCOLORRANGE=FULL
    CHECK(pic->color.primaries == 2);   // Y4M states no primaries, transfer or matrix: unspecified
    CHECK(pic->color.bit_depth == 10);
    CHECK(plane_bytes(*pic, 0) == Bytes(want.begin(), want.begin() + kLuma10));
    CHECK(plane_bytes(*pic, 1) == Bytes(want.begin() + kLuma10, want.begin() + kLuma10 + kChroma10));
    CHECK(plane_bytes(*pic, 2) == Bytes(want.begin() + kLuma10 + kChroma10, want.end()));
  }
  ovt_Picture* end = nullptr;
  CHECK(ovt_decoder_next(dec.get(), &end) == OVT_OK);
  CHECK(end == nullptr);
}

TEST_CASE("raw decoder: AT2 prefer_hw = 2 is DEC-PLAY-0003 at open, prefer_hw = 1 opens with one fallback line",
          "[decode][raw][fast]") {
  const Opened o(y4m_10bit(3));
  REQUIRE(o.stream_status == OVT_OK);
  DecoderPtr dec;
  CHECK(open_ex(o.stream, 2, nullptr, dec) == OVT_E_UNSUPPORTED);
  CHECK(dec == nullptr);
  const LastError e = last_error();
  CHECK(e.code == "DEC-PLAY-0003");
  CHECK(e.message == "raw pictures have no hardware path");
  ovt_Decoder* raw = nullptr;
  CHECK(ovt_decoder_open(o.stream, 2, &raw) == OVT_E_UNSUPPORTED);
  CHECK(raw == nullptr);

  const LogCapture log;
  REQUIRE(open_ex(o.stream, 1, nullptr, dec) == OVT_OK);
  CHECK(std::string_view(ovt_decoder_id(dec.get())) == "raw");
  CHECK(log.count(OVT_LOG_INFO, "no hardware path") == 1);
  ovt_Picture* p = nullptr;
  REQUIRE(ovt_decoder_next(dec.get(), &p) == OVT_OK);
  const PicturePtr pic(p);
  REQUIRE(pic != nullptr);
  CHECK(pic->hw_decoded == 0);
  CHECK(log.count(OVT_LOG_INFO, "no hardware path") == 1);  // once, at open

  // film_grain = SKIP is a no-op on the raw path.
  DecoderPtr skip;
  CHECK(open_ex(o.stream, 0, nullptr, skip, OVT_FILM_GRAIN_SKIP) == OVT_OK);
}

TEST_CASE("raw decoder: AT3 seek is a direct lookup, pts is index x frame duration, the end is a NULL picture",
          "[decode][raw][fast]") {
  const Opened o(y4m_10bit(10));
  REQUIRE(o.stream_status == OVT_OK);
  ovt_Decoder* raw = nullptr;
  REQUIRE(ovt_decoder_open(o.stream, 0, &raw) == OVT_OK);
  const DecoderPtr dec(raw);

  REQUIRE(ovt_decoder_seek(dec.get(), 7) == OVT_OK);
  ovt_Picture* p = nullptr;
  REQUIRE(ovt_decoder_next(dec.get(), &p) == OVT_OK);
  PicturePtr pic(p);
  REQUIRE(pic != nullptr);
  CHECK(pic->id.display_index == 7);
  // F30000:1001: timescale 30000, one frame = 1001 ticks (the container's clock, §8.6.5).
  CHECK(pic->timebase_num == 1);
  CHECK(pic->timebase_den == 30000);
  CHECK(pic->pts == int64_t{7} * 1001);
  const Bytes seven = ten_bit(7, kFrame10);
  CHECK(plane_bytes(*pic, 0) == Bytes(seven.begin(), seven.begin() + kLuma10));

  CHECK(ovt_decoder_seek(dec.get(), 10) == OVT_E_INVALID_ARG);
  CHECK(ovt_decoder_seek(dec.get(), -1) == OVT_E_INVALID_ARG);

  REQUIRE(ovt_decoder_seek(dec.get(), 9) == OVT_OK);
  REQUIRE(ovt_decoder_next(dec.get(), &p) == OVT_OK);
  pic.reset(p);
  REQUIRE(pic != nullptr);
  CHECK(pic->id.display_index == 9);
  REQUIRE(ovt_decoder_next(dec.get(), &p) == OVT_OK);
  CHECK(p == nullptr);

  // Backwards works too, and ovt_decoder_frame is seek + next.
  REQUIRE(ovt_decoder_frame(dec.get(), 2, &p) == OVT_OK);
  pic.reset(p);
  REQUIRE(pic != nullptr);
  CHECK(pic->id.display_index == 2);
  CHECK(pic->pts == int64_t{2} * 1001);
  CHECK(ovt_decoder_frame(dec.get(), 10, &p) == OVT_E_INVALID_ARG);
  CHECK(p == nullptr);
}

TEST_CASE("raw decoder: a Y4M without F is timed at the assumed 25 fps with CNT-Y4M-0001", "[decode][raw][fast]") {
  const Opened o(y4m_10bit(2, ""));
  REQUIRE(o.stream_status == OVT_OK);
  const LogCapture log;
  ovt_Decoder* raw = nullptr;
  REQUIRE(ovt_decoder_open(o.stream, 0, &raw) == OVT_OK);
  const DecoderPtr dec(raw);
  CHECK(log.count(OVT_LOG_INFO, "[CNT-Y4M-0001]") == 1);
  ovt_Picture* p = nullptr;
  REQUIRE(ovt_decoder_frame(dec.get(), 1, &p) == OVT_OK);
  const PicturePtr pic(p);
  REQUIRE(pic != nullptr);
  CHECK(pic->timebase_den == 25);
  CHECK(pic->pts == 1);
}

TEST_CASE("raw decoder: headerless NV12 is split into planes; no stated rate is CNT-RAW-0004", "[decode][raw][fast]") {
  constexpr uint32_t w = 32;
  constexpr uint32_t h = 16;
  constexpr size_t luma = size_t{w} * h;
  constexpr size_t fb = (luma * 3) / 2;
  Bytes file;
  for (uint64_t f = 0; f < 4; ++f) {
    const Bytes b = eight_bit(f, fb, 0);
    file.insert(file.end(), b.begin(), b.end());
  }
  {
    const Opened o(file, "clip.yuv", "32x16:nv12:30000/1001");
    REQUIRE(o.container_status == OVT_OK);
    REQUIRE(o.stream_status == OVT_OK);
    ovt_Decoder* raw = nullptr;
    REQUIRE(ovt_decoder_open(o.stream, 0, &raw) == OVT_OK);
    const DecoderPtr dec(raw);
    ovt_Picture* p = nullptr;
    REQUIRE(ovt_decoder_frame(dec.get(), 3, &p) == OVT_OK);
    const PicturePtr pic(p);
    REQUIRE(pic != nullptr);
    const Bytes want = eight_bit(3, fb, 0);
    CHECK(plane_bytes(*pic, 0) == Bytes(want.begin(), want.begin() + luma));
    Bytes u;
    Bytes v;
    for (size_t i = luma; i + 1 < fb; i += 2) {
      u.push_back(want[i]);
      v.push_back(want[i + 1]);
    }
    CHECK(plane_bytes(*pic, 1) == u);
    CHECK(plane_bytes(*pic, 2) == v);
    CHECK(pic->planes[0].sample_bytes == 1);
    CHECK(pic->timebase_den == 30000);
    CHECK(pic->pts == int64_t{3} * 1001);
  }
  const Opened o(file, "clip.yuv", "32x16:nv12");
  REQUIRE(o.stream_status == OVT_OK);
  const LogCapture log;
  ovt_Decoder* raw = nullptr;
  REQUIRE(ovt_decoder_open(o.stream, 0, &raw) == OVT_OK);
  const DecoderPtr dec(raw);
  CHECK(log.count(OVT_LOG_INFO, "[CNT-RAW-0004]") == 1);
}

TEST_CASE("raw decoder: AT4 a packed format is raw_frames' OVT_E_UNSUPPORTED, nothing decoded", "[decode][raw][fast]") {
  constexpr size_t fb = size_t{kW} * kH * 3;
  const Bytes file(fb * 2, 0x40);
  // Packed RGB opens as a raw container and reaches the decoder, which raw_frames refuses.
  const Opened rgb(file, "clip.rgb", "64x36:rgb24");
  REQUIRE(rgb.container_status == OVT_OK);
  REQUIRE(rgb.stream_status == OVT_OK);
  ovt_Decoder* raw = nullptr;
  CHECK(ovt_decoder_open(rgb.stream, 0, &raw) == OVT_E_UNSUPPORTED);
  CHECK(raw == nullptr);
  CHECK(last_error().message.find("rgb24") != std::string::npos);
  // Packed YUYV is refused one step earlier, at the container: the §8.6.6 grammar does not accept packed 4:2:2 yet
  // (FR-CNT-014 "added by a later WI"), so no stream reaches the decoder (PR deviation, #1930).
  const Opened yuyv(file, "clip.yuv", "64x36:yuyv422");
  CHECK(yuyv.container_status == OVT_E_INVALID_ARG);
  CHECK(yuyv.stream == nullptr);
}

TEST_CASE("raw decoder: decoder_id rules, pictures outlive the decoder", "[decode][raw][fast]") {
  const Opened o(y4m_10bit(2));
  REQUIRE(o.stream_status == OVT_OK);
  ovt_Decoder* raw = nullptr;
  REQUIRE(ovt_decoder_open_with(o.stream, "raw", &raw) == OVT_OK);
  DecoderPtr dec(raw);
  CHECK(std::string_view(ovt_decoder_id(dec.get())) == "raw");
  for (const char* id : {"ffmpeg", "ffmpeg:h264", "dav1d", "nonsense"}) {
    INFO(id);
    ovt_Decoder* other = nullptr;
    CHECK(ovt_decoder_open_with(o.stream, id, &other) == OVT_E_UNSUPPORTED);
    CHECK(other == nullptr);
    CHECK(last_error().code == "DEC-PLAY-0003");
  }
  // "raw" with prefer_hw = 2 in the options: a named decoder ignores prefer_hw.
  DecoderPtr named;
  CHECK(open_ex(o.stream, 2, "raw", named) == OVT_OK);

  ovt_Picture* p = nullptr;
  REQUIRE(ovt_decoder_next(dec.get(), &p) == OVT_OK);
  REQUIRE(p != nullptr);
  ovt_picture_ref(p);
  dec.reset();  // §12.3.9: the picture owns its planes
  const Bytes want = ten_bit(0, kFrame10);
  CHECK(plane_bytes(*p, 0) == Bytes(want.begin(), want.begin() + kLuma10));
  ovt_picture_release(p);
  CHECK(plane_bytes(*p, 2) == Bytes(want.begin() + kLuma10 + kChroma10, want.end()));
  ovt_picture_release(p);
}

TEST_CASE("raw decoder: \"raw\" on a compressed stream is DEC-PLAY-0003", "[decode][raw][fast]") {
  // A one-NAL H.264 Annex B stream is enough: the id is refused before any table or index is looked at.
  const Bytes annexb{0, 0, 0, 1, 0x67, 0x42, 0x00, 0x1E, 0xAB, 0x40, 0x50, 0x1E, 0xC8};
  const Opened o(annexb, "clip.264");
  REQUIRE(o.stream_status == OVT_OK);
  REQUIRE(ovt_stream_codec(o.stream) != 0);
  ovt_Decoder* raw = nullptr;
  CHECK(ovt_decoder_open_with(o.stream, "raw", &raw) == OVT_E_UNSUPPORTED);
  CHECK(raw == nullptr);
  CHECK(last_error().code == "DEC-PLAY-0003");
}

TEST_CASE("raw decoder: #1930 a y4m stream opens without a unit map, the index stays OVT_E_UNSUPPORTED",
          "[decode][raw][fast]") {
  const Opened o(y4m_10bit(3));
  REQUIRE(o.container_status == OVT_OK);
  REQUIRE(o.stream_status == OVT_OK);
  CHECK(ovt_stream_codec(o.stream) == 0);
  ovt_Buffer b{nullptr, 0};
  CHECK(ovt_stream_build_index(o.stream, nullptr, &b) == OVT_E_UNSUPPORTED);
  CHECK(b.data == nullptr);
  CHECK(ovt_stream_index(o.stream).data == nullptr);
  CHECK(ovt_stream_frame_count(o.stream) == -1);
  ovt_Stream* second = nullptr;
  CHECK(ovt_stream_open(o.container, 1, &second) == OVT_E_INVALID_ARG);
  CHECK(second == nullptr);
}

TEST_CASE("raw decoder: AT5 stand-in, decoder pictures byte-equal the metrics FrameSource pictures of two Y4M files",
          "[decode][raw][metrics][fast]") {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / ("ovt_raw_decoder_" + std::to_string(::getpid()));
  fs::create_directories(dir);
  for (const unsigned salt : {0U, 91U}) {
    INFO("salt " << salt);
    const fs::path path = dir / ("clip" + std::to_string(salt) + ".y4m");
    const Bytes bytes = y4m_8bit(5, salt);
    {
      std::ofstream out(path, std::ios::binary);
      out.write(reinterpret_cast<const char*>(bytes.data()),  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
                static_cast<std::streamsize>(bytes.size()));
      REQUIRE(out.good());
    }
    auto source = ovt::metrics::open_raw_frame_source(path.string(), "");
    REQUIRE(source.has_value());
    ovt_File* file = nullptr;
    REQUIRE(ovt_file_open(path.string().c_str(), &file) == OVT_OK);
    ovt_Container* container = nullptr;
    REQUIRE(ovt_container_open(file, &container) == OVT_OK);
    ovt_Stream* stream = nullptr;
    REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
    ovt_Decoder* raw = nullptr;
    REQUIRE(ovt_decoder_open(stream, 0, &raw) == OVT_OK);
    DecoderPtr dec(raw);
    for (uint64_t f = 0; f < 5; ++f) {
      ovt_Picture* p = nullptr;
      REQUIRE(ovt_decoder_next(dec.get(), &p) == OVT_OK);
      const PicturePtr pic(p);
      REQUIRE(pic != nullptr);
      auto sp = source.value()->picture(f);
      REQUIRE(sp.has_value());
      const auto& view = sp.value().view;
      REQUIRE(view.planes() == 3);
      for (int plane = 0; plane < 3; ++plane) {
        const auto i = static_cast<size_t>(plane);
        Bytes want;
        for (uint32_t y = 0; y < view.plane_h[i]; ++y) {
          const ptrdiff_t at = static_cast<ptrdiff_t>(y) * view.stride[i];
          const size_t n = size_t{view.plane_w[i]} * view.sample_bytes;
          const uint8_t* row = view.data[i] + at;  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
          want.insert(want.end(), row, row + n);   // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        }
        CHECK(plane_bytes(*pic, plane) == want);
      }
    }
    dec.reset();  // before the stream and file it reads
    ovt_stream_close(stream);
    ovt_container_close(container);
    ovt_file_close(file);
  }
  std::error_code ec;
  fs::remove_all(dir, ec);
}
