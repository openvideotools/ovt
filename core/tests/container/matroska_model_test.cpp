// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the Matroska model (chapter 08 §8.6.7, WI-4.202): TrackInfo, HdrMetadata (Colour, MasteringMetadata, Dolby
// Vision BlockAdditionMapping and RPU probe), EncryptionInfo, the SampleTable with lacing, and the model-level
// diagnostics CNT-EBML-0006..0008. Synthetic files are written in memory; the corpus tests compare with `mkvinfo -v
// -v -z` and `mediainfo --Output=JSON` where those tools exist.

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/ebml/matroska_model.hpp"
#include "io/memory_file.hpp"
#include "ovt/color.h"
#include "test_support/corpus.h"

namespace {

namespace ebml = ovt::container::ebml;
using Bytes = std::vector<uint8_t>;

void append(Bytes& out, const Bytes& more) {
  out.insert(out.end(), more.begin(), more.end());
}

Bytes id_bytes(uint32_t id) {
  Bytes b;
  for (int shift = 24; shift >= 0; shift -= 8) {
    if (!b.empty() || ((id >> shift) & 0xFFU) != 0) {
      b.push_back(static_cast<uint8_t>(id >> shift));
    }
  }
  return b;
}

// The shortest size vint of `n` (RFC 8794 §4).
Bytes vint(uint64_t n) {
  unsigned len = 1;
  while (len < 8 && n >= (1ULL << (7 * len)) - 1) {
    ++len;
  }
  Bytes b(len);
  for (unsigned i = 0; i < len; ++i) {
    b[len - 1 - i] = static_cast<uint8_t>(n >> (8 * i));
  }
  b[0] |= static_cast<uint8_t>(0x80U >> (len - 1));
  return b;
}

Bytes element(uint32_t id, const Bytes& payload) {
  Bytes b = id_bytes(id);
  append(b, vint(payload.size()));
  append(b, payload);
  return b;
}

Bytes uint_el(uint32_t id, uint64_t v) {
  Bytes p;
  do {
    p.insert(p.begin(), static_cast<uint8_t>(v));
    v >>= 8U;
  } while (v != 0);
  return element(id, p);
}

Bytes float_el(uint32_t id, double v) {
  Bytes p(8);
  const auto bits = std::bit_cast<uint64_t>(v);
  for (unsigned i = 0; i < 8; ++i) {
    p[7 - i] = static_cast<uint8_t>(bits >> (8 * i));
  }
  return element(id, p);
}

Bytes text_el(uint32_t id, std::string_view s) {
  return element(id, Bytes(s.begin(), s.end()));
}

Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes b;
  for (const Bytes& p : parts) {
    append(b, p);
  }
  return b;
}

constexpr uint32_t kEbml = 0x1A45DFA3;
constexpr uint32_t kSegment = 0x18538067;
constexpr uint32_t kInfo = 0x1549A966;
constexpr uint32_t kTimestampScale = 0x2AD7B1;
constexpr uint32_t kDuration = 0x4489;
constexpr uint32_t kTracks = 0x1654AE6B;
constexpr uint32_t kTrackEntry = 0xAE;

// A TrackEntry with the mandatory children.
Bytes track(uint64_t number, uint64_t type, std::string_view codec, const Bytes& extra = {}) {
  return element(kTrackEntry, cat({uint_el(0xD7, number), uint_el(0x73C5, number + 100), uint_el(0x83, type),
                                   text_el(0x86, codec), extra}));
}

Bytes video(uint32_t w, uint32_t h, const Bytes& extra = {}) {
  return element(0xE0, cat({uint_el(0xB0, w), uint_el(0xBA, h), extra}));
}

Bytes colour(uint64_t primaries, uint64_t transfer, uint64_t matrix, const Bytes& extra = {}) {
  return element(0x55B0, cat({uint_el(0x55BB, primaries), uint_el(0x55BA, transfer), uint_el(0x55B1, matrix),
                              uint_el(0x55B9, 1), uint_el(0x55B2, 10), uint_el(0x55B3, 1), uint_el(0x55B4, 1), extra}));
}

Bytes dv_mapping(uint8_t profile, uint8_t level, uint8_t compat) {
  // DOVIDecoderConfigurationRecord: version 1.0, profile(7) level(6) rpu(1) el(1) bl(1), compat(4).
  Bytes rec(24, 0);
  rec[0] = 1;
  rec[2] = static_cast<uint8_t>((profile << 1U) | (level >> 5U));
  rec[3] = static_cast<uint8_t>(((level & 31U) << 3U) | 0x05U);  // rpu_present, bl_present
  rec[4] = static_cast<uint8_t>(compat << 4U);
  return element(0x41E4, cat({uint_el(0x41F0, 1), uint_el(0x41E7, 0x64767643), element(0x41ED, rec)}));  // 'dvvC'
}

Bytes ebml_header() {
  return element(kEbml, text_el(0x4282, "matroska"));
}

Bytes info(uint64_t scale = 1'000'000, double duration = 0.0) {
  return element(kInfo, cat({uint_el(kTimestampScale, scale), text_el(0x4D80, "t"), text_el(0x5741, "t"),
                             duration != 0.0 ? float_el(kDuration, duration) : Bytes{}}));
}

struct Built {
  Bytes bytes;
  std::unique_ptr<ovt::io::MemoryFile> file;
  ebml::WalkResult walk;
  ebml::MatroskaModel model;
};

std::unique_ptr<Built> build(const Bytes& content) {
  auto b = std::make_unique<Built>();
  b->bytes = cat({ebml_header(), element(kSegment, content)});
  b->file = std::make_unique<ovt::io::MemoryFile>(std::span<const uint8_t>(b->bytes));
  b->walk = ebml::walk(*b->file);
  b->model = ebml::build_matroska_model(*b->file, b->walk);
  return b;
}

std::string describe(const ovt::container::ebml::DiagList& list) {
  std::string out;
  for (const auto& d : list) {
    out += d->code + ": " + d->message + "\n";
  }
  return out;
}

bool has_code(const ovt::container::ebml::DiagList& list, std::string_view code) {
  return std::ranges::any_of(list, [&](const auto& d) { return d->code == code; });
}

ovt_ColorDescription color_of(const ovt::fb::HdrMetadataT& h) {
  REQUIRE(h.color.size() == sizeof(ovt_ColorDescription));
  ovt_ColorDescription c{};
  std::memcpy(&c, h.color.data(), sizeof(c));
  return c;
}

const ovt::fb::HdrSignalT* find_signal(const ovt::fb::HdrMetadataT& h, std::string_view source, bool present) {
  for (const auto& s : h.signals) {
    if (s->source == source && s->present == present) {
      return s.get();
    }
  }
  return nullptr;
}

}  // namespace

TEST_CASE("matroska model: TrackEntry elements become TrackInfo", "[container][matroska][fast]") {
  const Bytes avcc = {1, 0x64, 0, 0x28, 0xFF, 0xE1};
  const auto b = build(cat(
      {info(1'000'000, 2500.0),
       element(
           kTracks,
           cat({track(1, 1, "V_MPEG4/ISO/AVC",
                      cat({element(0x63A2, avcc), text_el(0x22B59C, "fre"), video(1920, 1080, uint_el(0x54B0, 1440))})),
                track(2, 2, "A_OPUS",
                      element(0xE1, cat({float_el(0xB5, 48000.0), uint_el(0x9F, 2), uint_el(0x6264, 16)}))),
                track(3, 0x11, "S_TEXT/UTF8")}))}));
  REQUIRE(b->model.tracks.size() == 3);
  const auto& v = *b->model.tracks[0];
  CHECK(v.index == 0);
  CHECK(v.track_id == 1);
  CHECK(v.handler == ovt::fb::HandlerType::Video);
  CHECK(v.handler_fourcc == "vide");
  CHECK(v.codec == ovt::fb::Codec::H264);
  CHECK(v.timescale == 1000);
  CHECK(v.duration == 2500);
  CHECK(v.duration_seconds == 2.5);
  CHECK(v.language == "fre");
  CHECK(v.coded_width == 1920);
  CHECK(v.coded_height == 1080);
  CHECK(v.width == 1440.0);
  CHECK(v.height == 1080.0);
  REQUIRE(v.codec_private.size() == 1);
  CHECK(v.codec_private[0]->fourcc == "avcC");
  CHECK(v.codec_private[0]->bytes == avcc);
  const auto& a = *b->model.tracks[1];
  CHECK(a.handler == ovt::fb::HandlerType::Audio);
  CHECK(a.codec == ovt::fb::Codec::Unknown);
  CHECK(a.language == "eng");
  CHECK(a.channel_count == 2);
  CHECK(a.sample_rate == 48000.0);
  CHECK(a.sample_size == 16);
  CHECK(b->model.tracks[2]->handler == ovt::fb::HandlerType::Subtitle);
  CHECK(b->model.hdr.size() == 1);  // video tracks only
  INFO(describe(b->model.diagnostics));
  CHECK(b->model.diagnostics.empty());
}

TEST_CASE("matroska model: Colour and MasteringMetadata become HDR10 HdrMetadata", "[container][matroska][hdr][fast]") {
  const Bytes mastering = element(
      0x55D0, cat({float_el(0x55D1, 0.68), float_el(0x55D2, 0.32), float_el(0x55D3, 0.265), float_el(0x55D4, 0.69),
                   float_el(0x55D5, 0.15), float_el(0x55D6, 0.06), float_el(0x55D7, 0.3127), float_el(0x55D8, 0.329),
                   float_el(0x55D9, 1000.0), float_el(0x55DA, 0.0001)}));
  const Bytes statics = cat({uint_el(0x55BC, 1000), uint_el(0x55BD, 400), mastering});
  const auto b = build(
      cat({info(), element(kTracks, track(1, 1, "V_MPEGH/ISO/HEVC", video(3840, 2160, colour(9, 16, 9, statics))))}));
  REQUIRE(b->model.hdr.size() == 1);
  const auto& h = *b->model.hdr[0];
  CHECK(h.kind == ovt::fb::HdrKind::HDR10);
  const ovt_ColorDescription c = color_of(h);
  CHECK(c.struct_size == 44);
  CHECK(c.primaries == 9);
  CHECK(c.transfer == 16);
  CHECK(c.matrix == 9);
  CHECK(c.full_range == 0);  // Range 1 = broadcast (limited)
  CHECK(c.bit_depth == 10);
  CHECK(c.chroma_format == 1);
  CHECK(c.max_cll == 1000);
  CHECK(c.max_fall == 400);
  CHECK(c.mdcv_primaries[0][0] == 34000);  // R x 0.68 / 0.00002
  CHECK(c.mdcv_primaries[1][1] == 34500);  // G y
  CHECK(c.mdcv_white_point[0] == 15635);
  CHECK(c.mdcv_max_luminance == 10'000'000);
  CHECK(c.mdcv_min_luminance == 1);
  CHECK(find_signal(h, "mkv_colour", true) != nullptr);
  CHECK(find_signal(h, "mkv_blockadd_dv", true) == nullptr);
}

TEST_CASE("matroska model: HLG, PQ without statics, SDR and no Colour", "[container][matroska][hdr][fast]") {
  const auto kind_of = [](const Bytes& video_children) {
    const auto b = build(cat({info(), element(kTracks, track(1, 1, "V_AV1", video(64, 64, video_children)))}));
    REQUIRE(b->model.hdr.size() == 1);
    return std::make_pair(b->model.hdr[0]->kind, has_code(b->model.hdr[0]->diagnostics, "CNT-5012"));
  };
  CHECK(kind_of(colour(9, 18, 9)).first == ovt::fb::HdrKind::HLG);
  const auto pq = kind_of(colour(9, 16, 9));
  CHECK(pq.first == ovt::fb::HdrKind::PQ_NoStatic);
  CHECK(pq.second);
  CHECK(kind_of(colour(1, 1, 1)).first == ovt::fb::HdrKind::SDR);
  CHECK(kind_of(colour(2, 2, 2)).first == ovt::fb::HdrKind::Unknown);
  CHECK(kind_of({}).first == ovt::fb::HdrKind::Unknown);
}

TEST_CASE("matroska model: a Dolby Vision BlockAdditionMapping gives DolbyVision profile 5",
          "[container][matroska][hdr][fast]") {
  const auto b =
      build(cat({info(), element(kTracks, track(1, 1, "V_MPEGH/ISO/HEVC",
                                                cat({video(1920, 1080, colour(2, 2, 2)), dv_mapping(5, 6, 0)})))}));
  REQUIRE(b->model.hdr.size() == 1);
  const auto& h = *b->model.hdr[0];
  CHECK(h.kind == ovt::fb::HdrKind::DolbyVision);
  CHECK(h.dv_profile == 5);
  CHECK(h.dv_level == 6);
  CHECK(h.dv_bl_compat_id == 0);
  CHECK(h.dv_rpu_present);
  CHECK(h.dv_bl_present);
  CHECK_FALSE(h.dv_el_present);
  CHECK(find_signal(h, "mkv_blockadd_dv", true) != nullptr);
  const ovt_ColorDescription c = color_of(h);
  CHECK(c.has_dolby_vision == 1);
  CHECK(c.dv_profile == 5);
  REQUIRE(b->model.tracks[0]->codec_private.size() == 1);
  CHECK(b->model.tracks[0]->codec_private[0]->fourcc == "dvvC");
  CHECK(b->model.tracks[0]->codec_private[0]->bytes.size() == 24);
}

TEST_CASE("matroska model: ContentEncryption becomes EncryptionInfo", "[container][matroska][fast]") {
  const Bytes enc =
      element(0x6D80, element(0x6240, element(0x5035, cat({uint_el(0x47E1, 5), element(0x47E2, {1, 2, 3, 4}),
                                                           element(0x47E7, uint_el(0x47E8, 1))}))));
  const auto b = build(
      cat({info(), element(kTracks, cat({track(1, 1, "V_VP9", cat({video(8, 8), enc})), track(2, 2, "A_OPUS")}))}));
  REQUIRE(b->model.encryption.size() == 1);
  CHECK(b->model.encryption[0]->track_id == 1);
  CHECK(b->model.encryption[0]->scheme_type == "AES-CTR");
  CHECK(b->model.encryption[0]->default_kid == Bytes{1, 2, 3, 4});
  CHECK(b->model.tracks[0]->is_encrypted);
  CHECK_FALSE(b->model.tracks[1]->is_encrypted);
}

TEST_CASE("matroska model: CNT-EBML-0006, 0007 and 0008", "[container][matroska][fast]") {
  SECTION("invalid value size: a uinteger of 9 bytes stays opaque and is reported") {
    const Bytes bad = element(0xD7, Bytes(9, 1));  // TrackNumber with 9 value bytes
    const auto b =
        build(cat({info(), element(kTracks, element(kTrackEntry, cat({bad, uint_el(0x73C5, 1), uint_el(0x83, 1),
                                                                      text_el(0x86, "V_AV1")})))}));
    INFO(describe(b->model.diagnostics));
    CHECK(has_code(b->model.diagnostics, "CNT-EBML-0006"));
    CHECK(has_code(b->model.diagnostics, "CNT-EBML-0008") == false);
  }
  SECTION("walk bound: reported once, with the bound that was hit") {
    auto b = build(info());
    b->walk.bound_hit = true;
    b->walk.bound_kind = ebml::BoundKind::Depth;
    const auto m = ebml::build_matroska_model(*b->file, b->walk);
    INFO(describe(m.diagnostics));
    CHECK(std::ranges::count_if(m.diagnostics, [](const auto& d) { return d->code == "CNT-EBML-0007"; }) == 1);
    CHECK(m.diagnostics.front()->message.find("depth bound (32)") != std::string::npos);
  }
  SECTION("mandatory elements missing: Info and TrackNumber") {
    const auto b = build(
        element(kTracks, element(kTrackEntry, cat({uint_el(0x73C5, 1), uint_el(0x83, 1), text_el(0x86, "V_AV1")}))));
    INFO(describe(b->model.diagnostics));
    const auto missing = [&](std::string_view what) {
      return std::ranges::any_of(b->model.diagnostics, [&](const auto& d) {
        return d->code == "CNT-EBML-0008" && d->message.find(what) != std::string::npos;
      });
    };
    CHECK(missing("TrackNumber"));
    CHECK(missing("Info"));
    CHECK_FALSE(missing("TrackType"));
  }
  SECTION("a complete file raises none") {
    const auto b = build(cat({info(), element(kTracks, track(1, 1, "V_AV1", video(8, 8)))}));
    CHECK(b->model.diagnostics.empty());
  }
}

// ---- real files: the Matroska test suite, MediaInfo and mkvinfo -------------------------------------------------

namespace {

bool tool_exists(const char* name) {
  // NOLINTNEXTLINE(cert-env33-c,concurrency-mt-unsafe): a fixed `command -v` probe of an oracle tool name.
  return std::system((std::string("command -v ") + name + " >/dev/null 2>&1").c_str()) == 0;
}

std::string run_tool(const std::string& command) {
  std::string out;
  // NOLINTNEXTLINE(cert-env33-c): the test runs a fixed oracle command on a corpus path.
  FILE* p = popen(command.c_str(), "r");
  REQUIRE(p != nullptr);
  std::array<char, 4096> buf{};
  while (fgets(buf.data(), static_cast<int>(buf.size()), p) != nullptr) {
    out += buf.data();
  }
  pclose(p);
  return out;
}

}  // namespace

TEST_CASE("corpus: hdr10.mkv MaxCLL and MaxFALL equal mediainfo --Output=JSON",
          "[container][matroska][hdr][needs-corpus][needs-oracle:mediainfo][fast]") {
  const auto path = ovt::test::corpus_or_skip("syn_mkv_hdr10");
  if (!tool_exists("mediainfo")) {
    SKIP("mediainfo is not installed (the oracle image has it)");
  }
  const auto json = nlohmann::json::parse(run_tool("mediainfo --Output=JSON '" + path.string() + "'"));
  std::optional<unsigned> cll;
  std::optional<unsigned> fall;
  for (const auto& t : json["media"]["track"]) {
    if (t.contains("MaxCLL")) {
      cll = static_cast<unsigned>(std::stoul(t["MaxCLL"].get<std::string>()));
      fall = static_cast<unsigned>(std::stoul(t["MaxFALL"].get<std::string>()));
    }
  }
  REQUIRE(cll.has_value());
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const auto walk = ebml::walk(*file);
  const auto model = ebml::build_matroska_model(*file, walk);
  REQUIRE(model.hdr.size() == 1);
  CHECK(model.hdr[0]->kind == ovt::fb::HdrKind::HDR10);
  const ovt_ColorDescription c = color_of(*model.hdr[0]);
  CHECK(c.max_cll == *cll);
  CHECK(c.max_fall == *fall);
}

TEST_CASE("corpus: dv_p5.mkv is Dolby Vision profile 5 with an mkv_blockadd_dv signal",
          "[container][matroska][hdr][needs-corpus][fast]") {
  const auto path = ovt::test::corpus_or_skip("syn_mkv_dv_p5");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const auto walk = ebml::walk(*file);
  const auto model = ebml::build_matroska_model(*file, walk);
  REQUIRE(model.hdr.size() == 1);
  CHECK(model.hdr[0]->kind == ovt::fb::HdrKind::DolbyVision);
  CHECK(model.hdr[0]->dv_profile == 5);
  CHECK(find_signal(*model.hdr[0], "mkv_blockadd_dv", true) != nullptr);
}

TEST_CASE("corpus: the model of every Matroska test file lists the tracks mkvinfo lists",
          "[container][matroska][needs-corpus][needs-oracle:mkvinfo][slow]") {
  // test4 (live recording, resync) and test7 (damaged) are built too: the model must not fail on them, and their
  // TrackEntry elements are intact. Their frames are compared in WI-4.202b.
  for (int n = 1; n <= 8; ++n) {
    DYNAMIC_SECTION("test" << n) {
      const auto path = ovt::test::corpus_or_skip("mkv_test" + std::to_string(n));
      if (!tool_exists("mkvinfo")) {
        SKIP("mkvinfo is not installed (the oracle image has it)");
      }
      const auto file = ovt::io::RandomAccessFile::open(path.string());
      const auto walk = ebml::walk(*file);
      const auto model = ebml::build_matroska_model(*file, walk);
      std::vector<uint64_t> mine;
      mine.reserve(model.tracks.size());
      for (const auto& t : model.tracks) {
        mine.push_back(t->track_id);
      }
      std::vector<uint64_t> expected;
      static const std::regex re(R"(\+ Track number: (\d+))");
      const std::string text = run_tool("mkvinfo '" + path.string() + "' 2>/dev/null");
      for (auto it = std::sregex_iterator(text.begin(), text.end(), re); it != std::sregex_iterator(); ++it) {
        expected.push_back(std::stoull((*it)[1]));
      }
      CHECK_FALSE(mine.empty());
      CHECK(mine == expected);
    }
  }
}

TEST_CASE("matroska model: a TimestampScale that does not divide 1e9 gives a rounded timescale",
          "[container][matroska][fast]") {
  const auto timescale = [](uint64_t scale) {
    const auto b = build(cat({info(scale), element(kTracks, track(1, 1, "V_AV1", video(8, 8)))}));
    return b->model.tracks.at(0)->timescale;
  };
  CHECK(timescale(1'000'000) == 1000);
  CHECK(timescale(3'000'000) == 333);
  CHECK(timescale(20'833) == 48'001);
  CHECK(timescale(1) == 1'000'000'000);
  CHECK(timescale(4'000'000'000ULL) == 1);
}
