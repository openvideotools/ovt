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
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/ebml/matroska_model.hpp"
#include "container/ebml/matroska_reader.hpp"
#include "container/isobmff/box_context.h"
#include "container/isobmff/box_walk.h"
#include "io/memory_file.hpp"
#include "ovt/color.h"
#include "ovt/cxx/jobs.hpp"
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
constexpr uint32_t kCluster = 0x1F43B675;
constexpr uint32_t kClusterTimestamp = 0xE7;
constexpr uint32_t kSimpleBlock = 0xA3;
constexpr uint32_t kBlockGroup = 0xA0;
constexpr uint32_t kBlock = 0xA1;
constexpr uint32_t kReferenceBlock = 0xFB;
constexpr uint32_t kBlockAdditions = 0x75A1;
constexpr uint32_t kBlockMore = 0xA6;
constexpr uint32_t kBlockAddID = 0xEE;
constexpr uint32_t kBlockAdditional = 0xA5;
constexpr uint32_t kCues = 0x1C53BB6B;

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

Bytes dv_mapping(uint8_t profile, uint8_t level, uint8_t compat, uint64_t id = 1, uint64_t type = 0x64767643) {
  // DOVIDecoderConfigurationRecord: version 1.0, profile(7) level(6) rpu(1) el(1) bl(1), compat(4).
  Bytes rec(24, 0);
  rec[0] = 1;
  rec[2] = static_cast<uint8_t>((profile << 1U) | (level >> 5U));
  rec[3] = static_cast<uint8_t>(((level & 31U) << 3U) | 0x05U);  // rpu_present, bl_present
  rec[4] = static_cast<uint8_t>(compat << 4U);
  return element(0x41E4, cat({uint_el(0x41F0, id), uint_el(0x41E7, type), element(0x41ED, rec)}));  // 'dvvC'
}

Bytes block_payload(uint64_t track_no, int16_t rel, uint8_t flags, const Bytes& lace_and_data) {
  Bytes p = vint(track_no);
  p.push_back(static_cast<uint8_t>(static_cast<uint16_t>(rel) >> 8U));
  p.push_back(static_cast<uint8_t>(rel));
  p.push_back(flags);
  append(p, lace_and_data);
  return p;
}

Bytes simple_block(uint64_t track_no, int16_t rel, uint8_t flags, const Bytes& body) {
  return element(kSimpleBlock, block_payload(track_no, rel, flags, body));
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
  ovt::jobs::Cancel cancel;
};

std::unique_ptr<Built> build(const Bytes& content) {
  auto b = std::make_unique<Built>();
  b->bytes = cat({ebml_header(), element(kSegment, content)});
  b->file = std::make_unique<ovt::io::MemoryFile>(std::span<const uint8_t>(b->bytes));
  b->walk = ebml::walk(*b->file);
  b->model = ebml::build_matroska_model(*b->file, b->walk, b->cancel);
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
  // WI-1.240d: the public classifier gives the track's kind from its description alone.
  CHECK(ovt_color_hdr_kind(&c) == static_cast<ovt_HdrKind>(h.kind));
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

TEST_CASE("matroska model: BlockAddID 4 is read as ITU-T T.35, by its header only",
          "[container][matroska][hdr][fast]") {
  const Bytes frame = {1, 2, 3};
  const Bytes dolby = {0xB5, 0x00, 0x3B, 0x00, 0x00, 0x08, 0x00, 0x7C, 0x01};
  const Bytes hdr10plus = {0xB5, 0x00, 0x3C, 0x00, 0x01, 0x04, 0x01, 0x00};
  const auto group = [&](uint64_t add_id, const Bytes& additional) {
    return element(kBlockGroup,
                   cat({element(kBlock, block_payload(1, 0, 0, frame)),
                        element(kBlockAdditions, element(kBlockMore, cat({uint_el(kBlockAddID, add_id),
                                                                          element(kBlockAdditional, additional)})))}));
  };
  const auto cluster = [&](const Bytes& third) {
    return element(kCluster, cat({uint_el(kClusterTimestamp, 0), simple_block(1, 0, 0x80, frame),
                                  simple_block(1, 1, 0, frame), group(4, {0x00, 0x01, 0x02}), third}));
  };
  const Bytes hevc = track(1, 1, "V_MPEGH/ISO/HEVC", video(64, 64));
  const auto count_present = [](const ovt::fb::HdrMetadataT& h, std::string_view source) {
    return std::ranges::count_if(h.signals, [&](const auto& s) { return s->source == source && s->present; });
  };
  SECTION("Dolby header, with the dvcC mapping") {
    const auto b =
        build(cat({info(), element(kTracks, track(1, 1, "V_MPEGH/ISO/HEVC", cat({video(64, 64), dv_mapping(8, 4, 1)}))),
                   cluster(group(4, dolby))}));
    const auto& h = *b->model.hdr[0];
    CHECK(h.kind == ovt::fb::HdrKind::DolbyVision);
    CHECK(h.dv_profile == 8);
    CHECK(h.probed_samples == 4);
    CHECK(count_present(h, "mkv_blockadd_dv") == 2);  // the mapping, then the RPU probe
    const bool found = std::ranges::any_of(h.signals, [](const auto& s) {
      return s->source == "mkv_blockadd_dv" && s->sample_index == 3 && s->box_offset == -1 && s->present;
    });
    CHECK(found);  // frames 0 and 1 are SimpleBlocks, 2 is a T.35 that is not Dolby, 3 carries the Dolby header
    CHECK(h.diagnostics.empty());
  }
  SECTION("Dolby header without the mapping: DolbyVision and CNT-5010") {
    const auto b = build(cat({info(), element(kTracks, hevc), cluster(group(4, dolby))}));
    const auto& h = *b->model.hdr[0];
    CHECK(h.kind == ovt::fb::HdrKind::DolbyVision);
    CHECK(h.dv_profile == 0);
    CHECK(has_code(h.diagnostics, "CNT-5010"));
  }
  SECTION("a BlockAddID 4 that is not T.35 is never a DV RPU") {
    const auto b = build(cat({info(), element(kTracks, hevc), cluster(group(4, {0x01, 0x02, 0x03}))}));
    const auto& h = *b->model.hdr[0];
    CHECK(h.kind == ovt::fb::HdrKind::Unknown);
    CHECK(count_present(h, "mkv_blockadd_dv") == 0);
    CHECK(h.diagnostics.empty());
  }
  SECTION("HDR10+ header sets has_hdr10plus and is not Dolby") {
    const auto b = build(cat({info(), element(kTracks, hevc), cluster(group(4, hdr10plus))}));
    const auto& h = *b->model.hdr[0];
    CHECK(count_present(h, "sei_t35_hdr10plus") == 1);
    CHECK(count_present(h, "mkv_blockadd_dv") == 0);
    CHECK(h.kind != ovt::fb::HdrKind::DolbyVision);
    ovt_ColorDescription c{};
    REQUIRE(h.color.size() == sizeof(c));
    std::memcpy(&c, h.color.data(), sizeof(c));
    CHECK(c.has_hdr10plus == 1);
  }
  SECTION("a mapping that gives the ID another type is not T.35") {
    const auto b = build(cat(
        {info(),
         element(kTracks, track(1, 1, "V_MPEGH/ISO/HEVC", cat({video(64, 64), dv_mapping(8, 4, 1, 4, 0x64766343)}))),
         cluster(group(4, dolby))}));
    CHECK(count_present(*b->model.hdr[0], "mkv_blockadd_dv") == 1);  // the mapping only, the block is skipped
  }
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

namespace {

Bytes data_of(size_t n, uint8_t seed) {
  Bytes d(n);
  for (size_t i = 0; i < n; ++i) {
    d[i] = static_cast<uint8_t>(seed + i);
  }
  return d;
}

Bytes ebml_lace(const std::vector<size_t>& sizes, const std::vector<Bytes>& frames) {
  Bytes lace = {static_cast<uint8_t>(frames.size() - 1)};
  int64_t prev = 0;
  for (size_t i = 0; i + 1 < sizes.size(); ++i) {
    const auto sz = static_cast<int64_t>(sizes[i]);
    if (i == 0) {
      append(lace, vint(static_cast<uint64_t>(sz)));
    } else {
      const int64_t diff = sz - prev;
      const Bytes v = vint(static_cast<uint64_t>(diff + 63));  // one byte: bias 2^6 - 1
      append(lace, v);
    }
    prev = sz;
  }
  for (const Bytes& f : frames) {
    append(lace, f);
  }
  return lace;
}

}  // namespace

TEST_CASE("matroska model: SampleTable expands Xiph, fixed and EBML lacing into frames",
          "[container][matroska][fast]") {
  const Bytes f1 = data_of(300, 1);
  const Bytes f2 = data_of(5, 2);
  const Bytes f3 = data_of(20, 3);
  Bytes xiph = {2, 255, 45, 5};  // three frames: 300, 5, rest
  for (const Bytes* f : {&f1, &f2, &f3}) {
    append(xiph, *f);
  }
  Bytes fixed = {2};
  for (const Bytes* f : {&f3, &f3, &f3}) {
    append(fixed, *f);
  }
  const Bytes e1 = data_of(30, 4);
  const Bytes e2 = data_of(25, 5);
  const Bytes ebml_laced = ebml_lace({30, 25, 20}, {e1, e2, f3});
  const Bytes cluster = element(kCluster, cat({uint_el(kClusterTimestamp, 1000), simple_block(1, 0, 0x80 | 0x02, xiph),
                                               simple_block(1, 40, 0x04, fixed), simple_block(1, 80, 0x06, ebml_laced),
                                               simple_block(2, 5, 0x80, {9, 9})}));
  const auto b = build(
      cat({info(), element(kTracks, cat({track(1, 2, "A_OPUS", uint_el(0x23E383, 20'000'000)), track(2, 1, "V_AV1")})),
           cluster}));
  const auto t = ebml::build_sample_table(*b->file, b->walk, 1, b->cancel);
  REQUIRE(t->count == 9);
  CHECK(t->track_id == 1);
  CHECK(t->timescale == 1000);
  CHECK(t->size == std::vector<uint32_t>{300, 5, 20, 20, 20, 20, 30, 25, 20});
  // every frame's bytes are what was written
  const auto& file = *b->file;
  Bytes got(300);
  REQUIRE(file.read(t->offset[0], 300, got.data()) == 300);
  CHECK(got == f1);
  Bytes got2(20);
  REQUIRE(file.read(t->offset[8], 20, got2.data()) == 20);
  CHECK(got2 == f3);
  CHECK(t->offset[1] == t->offset[0] + 300);
  CHECK(t->dts[0] == 1000);
  CHECK(t->dts[1] == 1020);  // DefaultDuration 20 ms = 20 ticks
  CHECK(t->dts[3] == 1040);
  CHECK(t->dts[6] == 1080);
  CHECK(t->duration[0] == 20);
  CHECK(t->is_sync[0]);
  CHECK_FALSE(t->is_sync[3]);
  CHECK(t->sample_description_index.size() == 9);
  const auto v = ebml::build_sample_table(*b->file, b->walk, 2, b->cancel);
  REQUIRE(v->count == 1);
  CHECK(v->dts[0] == 1005);
  CHECK(ebml::build_sample_table(*b->file, b->walk, 7, b->cancel)->count == 0);
}

TEST_CASE("matroska model: BlockGroup and Cues decide is_sync, BlockDuration the duration",
          "[container][matroska][fast]") {
  const Bytes frame = data_of(10, 7);
  const Bytes g_ref = element(kBlockGroup, cat({element(kBlock, block_payload(1, 10, 0, frame)),
                                                element(kReferenceBlock, {0x7F}), uint_el(0x9B, 33)}));
  const Bytes g_key = element(kBlockGroup, cat({element(kBlock, block_payload(1, 20, 0, frame)), uint_el(0x9B, 40)}));
  const Bytes plain = simple_block(1, 30, 0, frame);   // not a keyframe, but the Cues point at it
  const Bytes plain2 = simple_block(1, 31, 0, frame);  // not cued
  Bytes cluster_payload = cat({uint_el(kClusterTimestamp, 500), g_ref, g_key});
  const uint64_t rel_plain = cluster_payload.size();  // relative to the first payload byte
  cluster_payload = cat({cluster_payload, plain, plain2});
  const Bytes cluster = element(kCluster, cluster_payload);
  const Bytes tracks = element(kTracks, track(1, 1, "V_VP9"));
  // The Cluster is the first Segment child after Info and Tracks: its position is relative to the Segment payload.
  const auto make_cues = [&](uint64_t cluster_pos) {
    return element(kCues,
                   element(0xBB, cat({uint_el(0xB3, 0), element(0xB7, cat({uint_el(0xF7, 1), uint_el(0xF1, cluster_pos),
                                                                           uint_el(0xF0, rel_plain)}))})));
  };
  // Cues sit before the Cluster, so the Cluster position (from the Segment payload) includes their size.
  const Bytes cues_probe = make_cues(info().size() + tracks.size() + 40);
  const uint64_t pos_with_cues = info().size() + tracks.size() + cues_probe.size();
  const Bytes cues = make_cues(pos_with_cues);
  REQUIRE(cues.size() == cues_probe.size());
  const auto b = build(cat({info(), tracks, cues, cluster}));
  const auto t = ebml::build_sample_table(*b->file, b->walk, 1, b->cancel);
  REQUIRE(t->count == 4);
  CHECK(t->is_sync == std::vector<bool>{false, true, true, false});
  CHECK(t->dts == std::vector<int64_t>{510, 520, 530, 531});
  CHECK(t->duration[0] == 33);
  CHECK(t->duration[1] == 40);
  CHECK(t->duration[2] == 0);
}

TEST_CASE("matroska model: a lace that does not fit its Block gives no frames", "[container][matroska][fast]") {
  const Bytes cluster =
      element(kCluster, cat({uint_el(kClusterTimestamp, 0), simple_block(1, 0, 0x02, {1, 200, 1, 2, 3}),
                             simple_block(1, 1, 0x04, {1, 7, 7, 7}), simple_block(1, 2, 0, {5})}));
  const auto b = build(cat({info(), element(kTracks, track(1, 2, "A_OPUS")), cluster}));
  const auto t = ebml::build_sample_table(*b->file, b->walk, 1, b->cancel);
  CHECK(t->count == 1);  // Xiph lace claims 200 bytes of 3; the fixed lace of 3 bytes in 2 frames does not divide
  CHECK(std::ranges::count_if(t->diagnostics, [](const auto& d) { return d->code == "CNT-EBML-0003"; }) == 2);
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
    const auto m = ebml::build_matroska_model(*b->file, b->walk, b->cancel);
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

using FrameList = std::vector<std::pair<uint64_t, uint32_t>>;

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

// Frames per track from `mkvinfo -v -v -z`: "+ Simple block: ... track number N ..." / "+ Block: track number N, ..."
// followed by "+ Frame at <offset> size <size>".
std::map<uint64_t, FrameList> mkvinfo_frames(const std::string& path) {
  std::map<uint64_t, FrameList> out;
  const std::string text = run_tool("mkvinfo -v -v -z '" + path + "' 2>/dev/null");
  static const std::regex track_re(R"(track number (\d+))");
  static const std::regex frame_re(R"(\+ Frame at (\d+) size (\d+))");
  uint64_t track_no = 0;
  size_t pos = 0;
  while (pos < text.size()) {
    const size_t eol = std::min(text.find('\n', pos), text.size());
    const std::string line = text.substr(pos, eol - pos);
    pos = eol + 1;
    std::smatch m;
    if ((line.find("Simple block") != std::string::npos || line.find("+ Block:") != std::string::npos ||
         line.find("+ Block (") != std::string::npos) &&
        std::regex_search(line, m, track_re)) {
      track_no = std::stoull(m[1]);
    } else if (std::regex_search(line, m, frame_re)) {
      out[track_no].emplace_back(std::stoull(m[1]), static_cast<uint32_t>(std::stoul(m[2])));
    }
  }
  return out;
}

void compare_frames_with_mkvinfo(const std::filesystem::path& path) {
  if (!tool_exists("mkvinfo")) {
    SKIP("mkvinfo is not installed (the oracle image has it)");
  }
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const auto walk = ebml::walk(*file);
  const ovt::jobs::Cancel cancel;
  const ebml::MatroskaModel model = ebml::build_matroska_model(*file, walk, cancel);
  const auto expected = mkvinfo_frames(path.string());
  REQUIRE_FALSE(expected.empty());
  for (const auto& track : model.tracks) {
    const auto it = expected.find(track->track_id);
    const auto table = ebml::build_sample_table(*file, walk, track->track_id, cancel);
    FrameList mine;
    for (uint64_t i = 0; i < table->count; ++i) {
      mine.emplace_back(table->offset[i], table->size[i]);
    }
    INFO("track " << track->track_id);
    if (it == expected.end()) {
      CHECK(mine.empty());
    } else {
      CHECK(mine.size() == it->second.size());
      CHECK(mine == it->second);
    }
  }
}

}  // namespace

TEST_CASE("corpus: lacing_xiph.webm frames equal the mkvinfo -v -v -z listing",
          "[container][matroska][needs-corpus][needs-oracle:mkvinfo][fast]") {
  const auto path = ovt::test::corpus_or_skip("syn_webm_lacing_xiph");
  compare_frames_with_mkvinfo(path);
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const auto walk = ebml::walk(*file);
  const ovt::jobs::Cancel cancel;
  const auto t = ebml::build_sample_table(*file, walk, 1, cancel);
  REQUIRE(t->count > 4);
  CHECK(t->offset[1] == t->offset[0] + t->size[0]);  // laced frames follow each other
}

TEST_CASE("corpus: the Matroska test files' frames equal the mkvinfo listing",
          "[container][matroska][needs-corpus][needs-oracle:mkvinfo][slow]") {
  for (const int n : {1, 2, 3, 5, 6, 8}) {
    DYNAMIC_SECTION("test" << n) {
      compare_frames_with_mkvinfo(ovt::test::corpus_or_skip("mkv_test" + std::to_string(n)));
    }
  }
}

namespace {

struct GoldenFrame {
  uint64_t track = 0;
  uint64_t block_pos = 0;
  uint64_t offset = 0;
  uint32_t size = 0;
};

// tests/golden/ebml/<name>.mkvinfo-frames.txt (tests/oracles/normalize/mkvinfo.py): `B track payload_pos ts frames`
// then `F offset size` per frame.
std::vector<GoldenFrame> read_frames_golden(const std::string& name) {
  std::ifstream in(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "tests/golden/ebml" / (name + ".mkvinfo-frames.txt"));
  REQUIRE(in.good());
  std::vector<GoldenFrame> out;
  GoldenFrame cur;
  std::string kind;
  while (in >> kind) {
    if (kind == "#") {
      std::string rest;
      std::getline(in, rest);
    } else if (kind == "B") {
      uint64_t ts = 0;
      uint64_t frames = 0;
      in >> cur.track >> cur.block_pos >> ts >> frames;
    } else {
      in >> cur.offset >> cur.size;
      out.push_back(cur);
    }
  }
  return out;
}

}  // namespace

TEST_CASE("corpus: the Matroska test files' frames and block positions equal the mkvinfo goldens",
          "[container][matroska][needs-corpus][slow]") {
  for (int n = 1; n <= 8; ++n) {
    DYNAMIC_SECTION("test" << n) {
      const auto path = ovt::test::corpus_or_skip("mkv_test" + std::to_string(n));
      const auto golden = read_frames_golden("mkv_test" + std::to_string(n));
      const auto file = ovt::io::RandomAccessFile::open(path.string());
      const auto walk = ebml::walk(*file);
      const ovt::jobs::Cancel cancel;
      const ebml::MatroskaModel model = ebml::build_matroska_model(*file, walk, cancel);
      size_t total = 0;
      for (const auto& track : model.tracks) {
        std::vector<uint64_t> block_pos;
        const auto table = ebml::build_sample_table(*file, walk, track->track_id, cancel, &block_pos);
        REQUIRE(block_pos.size() == table->count);
        size_t i = 0;
        bool same = true;
        for (const GoldenFrame& g : golden) {
          if (g.track != track->track_id) {
            continue;
          }
          same = same && i < table->count && table->offset[i] == g.offset && table->size[i] == g.size &&
                 block_pos[i] == g.block_pos;
          ++i;
        }
        INFO("track " << track->track_id);
        CHECK(same);
        CHECK(i == table->count);
        total += i;
      }
      // A block of a track number without a TrackEntry has no SampleTable. Only test7 has one: a SimpleBlock of
      // track 87 at 451417 with one frame (451423, 28 bytes), which mkvinfo lists and no model track owns.
      std::vector<GoldenFrame> orphans;
      for (const GoldenFrame& g : golden) {
        const bool known = std::any_of(model.tracks.begin(), model.tracks.end(),
                                       [&](const auto& t) { return t->track_id == g.track; });
        if (!known) {
          orphans.push_back(g);
        }
      }
      CHECK(total + orphans.size() == golden.size());
      if (n == 7) {
        REQUIRE(orphans.size() == 1);
        CHECK(orphans[0].track == 87);
        CHECK(orphans[0].offset == 451423);
        CHECK(orphans[0].size == 28);
      } else {
        CHECK(orphans.empty());
      }
    }
  }
}

TEST_CASE("corpus: lacing_xiph.webm laced frames share the block payload position",
          "[container][matroska][needs-corpus][fast]") {
  const auto path = ovt::test::corpus_or_skip("syn_webm_lacing_xiph");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const auto walk = ebml::walk(*file);
  std::vector<uint64_t> block_pos;
  const auto t = ebml::build_sample_table(*file, walk, 1, ovt::jobs::Cancel::never(), &block_pos);
  REQUIRE(block_pos.size() == t->count);
  REQUIRE(t->count >= 8);
  for (size_t i = 0; i < 4; ++i) {
    CHECK(block_pos[i] == block_pos[0]);
    CHECK(block_pos[i] < t->offset[0]);  // the payload starts before the first frame (the lace header)
  }
  CHECK(block_pos[4] > block_pos[3]);
  CHECK(block_pos[4] == block_pos[5]);
}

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
  const ovt::jobs::Cancel cancel;
  const auto model = ebml::build_matroska_model(*file, walk, cancel);
  REQUIRE(model.hdr.size() == 1);
  CHECK(model.hdr[0]->kind == ovt::fb::HdrKind::HDR10);
  const ovt_ColorDescription c = color_of(*model.hdr[0]);
  CHECK(c.max_cll == *cll);
  CHECK(c.max_fall == *fall);
}

TEST_CASE("corpus: dv_p5.mkv is Dolby Vision profile 5 with an mkv_blockadd_dv signal",
          "[container][matroska][hdr][needs-corpus][slow]") {
  const auto path = ovt::test::corpus_or_skip("syn_mkv_dv_p5");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const auto walk = ebml::walk(*file);
  const ovt::jobs::Cancel cancel;
  const auto model = ebml::build_matroska_model(*file, walk, cancel);
  REQUIRE(model.hdr.size() == 1);
  CHECK(model.hdr[0]->kind == ovt::fb::HdrKind::DolbyVision);
  CHECK(model.hdr[0]->dv_profile == 5);
  CHECK(find_signal(*model.hdr[0], "mkv_blockadd_dv", true) != nullptr);
  // WI-4.217 AT1: the in-band probe finds the RPU (NAL 62) in a sync frame and CNT-5011 stays quiet.
  const ovt::fb::HdrSignalT* rpu = find_signal(*model.hdr[0], "nal_62_rpu", true);
  REQUIRE(rpu != nullptr);
  const auto table = ebml::build_sample_table(*file, walk, model.hdr[0]->track_id, cancel);
  REQUIRE(table != nullptr);
  REQUIRE(rpu->sample_index >= 0);
  REQUIRE(static_cast<size_t>(rpu->sample_index) < table->is_sync.size());
  CHECK(table->is_sync[static_cast<size_t>(rpu->sample_index)]);
  for (int64_t i = 0; i < rpu->sample_index; ++i) {  // no sync frame before it carries one the probe missed
    CHECK_FALSE(table->is_sync[static_cast<size_t>(i)]);
  }
  CHECK_FALSE(has_code(model.hdr[0]->diagnostics, "CNT-5011"));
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
      const ovt::jobs::Cancel cancel;
      const auto model = ebml::build_matroska_model(*file, walk, cancel);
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

namespace {

size_t count_synced(const ovt::fb::SampleTableT& t) {
  return static_cast<size_t>(std::ranges::count(t.is_sync, true));
}

// Walk diagnostics of every node already read (the Clusters stay unexpanded).
void collect_codes(const ovt::fb::BoxNodeT& n, std::vector<std::string>& out) {
  for (const auto& d : n.diagnostics) {
    out.push_back(d->code);
  }
  for (const auto& c : n.children) {
    collect_codes(*c, out);  // NOLINT(misc-no-recursion): the tree depth is bounded by kMaxDepth
  }
}

}  // namespace

TEST_CASE("corpus: test4.mkv (live recording) has every Cluster in the table and keyframe-only sync",
          "[container][matroska][needs-corpus][slow]") {
  const auto file = ovt::io::RandomAccessFile::open(ovt::test::corpus_or_skip("mkv_test4").string());
  const auto walk = ebml::walk(*file);
  const ovt::jobs::Cancel cancel;
  // No Cues: is_sync can only come from the keyframe flags.
  const ovt::fb::BoxNodeT* segment = nullptr;
  for (const auto& n : walk.top_level) {
    if (n->description == "Segment") {
      segment = n.get();
    }
  }
  REQUIRE(segment != nullptr);
  CHECK(std::ranges::none_of(segment->children, [](const auto& c) { return c->description == "Cues"; }));
  // Frame counts equal `mkvinfo -v -v -z` (1642 video, 3762 audio frames), which was checked when the test was written.
  const auto video = ebml::build_sample_table(*file, walk, 1, cancel);
  const auto audio = ebml::build_sample_table(*file, walk, 2, cancel);
  CHECK(video->count == 1642);
  CHECK(audio->count == 3762);
  CHECK(video->diagnostics.empty());
  CHECK(count_synced(*video) > 0);
  CHECK(count_synced(*video) < video->count);   // inter-coded frames are not sync
  CHECK(count_synced(*audio) == audio->count);  // audio blocks all carry the keyframe flag
  for (uint64_t i = 0; i < video->count; ++i) {
    REQUIRE(video->offset[i] + video->size[i] <= file->size());
  }
}

TEST_CASE("corpus: test7.mkv (damaged) builds the model and tables without throwing",
          "[container][matroska][needs-corpus][slow]") {
  const auto file = ovt::io::RandomAccessFile::open(ovt::test::corpus_or_skip("mkv_test7").string());
  auto walk = ebml::walk(*file);
  const ovt::jobs::Cancel cancel;
  ebml::MatroskaModel model;
  REQUIRE_NOTHROW(model = ebml::build_matroska_model(*file, walk, cancel));
  REQUIRE(model.tracks.size() == 2);
  // No oracle: mkvinfo's own recovery decides what it lists. mkvinfo reports 864 and 1691 frames for tracks 1 and 2.
  for (const auto& t : model.tracks) {
    std::unique_ptr<ovt::fb::SampleTableT> table;
    REQUIRE_NOTHROW(table = ebml::build_sample_table(*file, walk, t->track_id, cancel));
    CHECK(table->count > 0);
    for (uint64_t i = 0; i < table->count; ++i) {
      REQUIRE(table->offset[i] + table->size[i] <= file->size());
    }
  }
  // The walk's own findings survive in the tree (the model reads the Clusters on temporary copies): expanding the
  // Clusters of the walked tree, as the GUI does, still reports them.
  for (auto& top : walk.top_level) {
    for (auto& c : top->children) {
      ebml::expand_node(*file, *c);
    }
  }
  std::vector<std::string> codes;
  for (const auto& d : walk.diagnostics) {
    codes.push_back(d->code);
  }
  for (const auto& n : walk.top_level) {
    collect_codes(*n, codes);
  }
  INFO(codes.size());
  CHECK(std::ranges::any_of(codes, [](const auto& c) { return c == "CNT-EBML-0003" || c == "CNT-EBML-0005"; }));
}

namespace {

namespace iso = ovt::container::isobmff;

// The ISOBMFF decode of `record` as the payload of box `fourcc` inside a sample entry of `entry`.
std::unique_ptr<ovt::fb::BoxNodeT> isobmff_decode(std::string_view fourcc, const Bytes& record,
                                                  std::string_view entry) {
  Bytes box;
  const auto size = static_cast<uint32_t>(8 + record.size());
  box = {static_cast<uint8_t>(size >> 24U), static_cast<uint8_t>(size >> 16U), static_cast<uint8_t>(size >> 8U),
         static_cast<uint8_t>(size)};
  box.insert(box.end(), fourcc.begin(), fourcc.end());
  append(box, record);
  const ovt::io::MemoryFile file(box);
  iso::BoxContext ctx;
  for (const char* a : {"moov", "trak", "mdia", "minf", "stbl", "stsd"}) {
    ctx.ancestors.push_back({a[0], a[1], a[2], a[3]});
  }
  ctx.ancestors.push_back({entry[0], entry[1], entry[2], entry[3]});
  ctx.sample_entry = {entry[0], entry[1], entry[2], entry[3]};
  ctx.file_size = box.size();
  iso::WalkState st;
  st.file = &file;
  iso::DiagList diags;
  auto nodes = iso::walk_children(st, 0, 0, box.size(), 0, ctx, diags);
  REQUIRE(nodes.size() == 1);
  return std::move(nodes.front());
}

// `rebased`: `a` lost the 64 bits of the synthetic box header from its spans (attach_codec_private).
void check_same_field(const ovt::fb::FieldT& a, const ovt::fb::FieldT& b, uint64_t rebased = 0) {
  INFO(a.name);
  CHECK(a.name == b.name);
  CHECK(a.kind == b.kind);
  CHECK(a.uvalue == b.uvalue);
  CHECK(a.ivalue == b.ivalue);
  CHECK(a.svalue == b.svalue);
  CHECK(a.bytes == b.bytes);
  CHECK((a.span == nullptr) == (b.span == nullptr));
  if (a.span != nullptr && b.span != nullptr) {
    CHECK(a.span->bit_offset() + rebased == b.span->bit_offset());
    CHECK(a.span->bit_length() == b.span->bit_length());
  }
  REQUIRE(a.children.size() == b.children.size());
  for (size_t i = 0; i < a.children.size(); ++i) {
    check_same_field(*a.children[i], *b.children[i], rebased);
  }
}

void check_same_node(const ovt::fb::BoxNodeT& mkv, const ovt::fb::BoxNodeT& ref, uint64_t rebased = 0) {
  INFO(ref.fourcc);
  CHECK(mkv.fourcc == ref.fourcc);
  CHECK(mkv.description == ref.description);
  CHECK(mkv.header_length + (rebased != 0 ? 8U : 0U) == ref.header_length);
  REQUIRE(mkv.fields.size() == ref.fields.size());
  CHECK(!ref.fields.empty());
  for (size_t i = 0; i < ref.fields.size(); ++i) {
    check_same_field(*mkv.fields[i], *ref.fields[i], rebased);
  }
  REQUIRE(mkv.diagnostics.size() == ref.diagnostics.size());
  for (size_t i = 0; i < ref.diagnostics.size(); ++i) {
    CHECK(mkv.diagnostics[i]->code == ref.diagnostics[i]->code);
  }
  REQUIRE(mkv.children.size() == ref.children.size());
  for (size_t i = 0; i < ref.children.size(); ++i) {
    check_same_node(*mkv.children[i], *ref.children[i]);
  }
}

}  // namespace

TEST_CASE("matroska model: CodecPrivate fields equal the ISOBMFF decode of the same bytes",
          "[container][matroska][fast]") {
  const Bytes avcc = {0x01, 0x64, 0x00, 0x28, 0xFF, 0xE1, 0x00, 0x1A, 0x67, 0x64, 0x00, 0x28, 0xAC, 0xD9, 0x40,
                      0x78, 0x02, 0x27, 0xE5, 0xC0, 0x44, 0x00, 0x00, 0x03, 0x00, 0x04, 0x00, 0x00, 0x03, 0x00,
                      0xF0, 0x3C, 0x60, 0xC6, 0x58, 0x01, 0x00, 0x06, 0x68, 0xEB, 0xE3, 0xCB, 0x22, 0xC0};
  Bytes hvcc(23, 0);  // configurationVersion 1, no parameter-set arrays
  hvcc[0] = 1;
  hvcc[1] = 0x02;  // general_profile_idc 2
  hvcc[21] = 0x03;
  const Bytes av1c = {0x81, 0x04, 0x0C, 0x00};
  const auto b =
      build(cat({info(), element(kTracks, cat({track(1, 1, "V_MPEG4/ISO/AVC", element(0x63A2, avcc)),
                                               track(2, 1, "V_MPEGH/ISO/HEVC",
                                                     cat({element(0x63A2, hvcc), video(64, 64), dv_mapping(8, 4, 1)})),
                                               track(3, 1, "V_AV1", element(0x63A2, av1c)),
                                               track(4, 2, "A_OPUS", element(0x63A2, {0x4F, 0x70}))}))}));
  const auto& cp = b->model.codec_private;
  REQUIRE(cp.size() == 4);  // avcC, hvcC, dvvC, av1C: the audio CodecPrivate has no group C decoder
  CHECK(cp[0].track_id == 1);
  CHECK(cp[0].fourcc == "avcC");
  CHECK(cp[1].fourcc == "hvcC");
  CHECK(cp[2].fourcc == "dvvC");
  CHECK(cp[2].track_id == 2);
  CHECK(cp[3].fourcc == "av1C");
  check_same_node(*cp[0].node, *isobmff_decode("avcC", avcc, "avc1"));
  check_same_node(*cp[1].node, *isobmff_decode("hvcC", hvcc, "hvc1"));
  check_same_node(*cp[3].node, *isobmff_decode("av1C", av1c, "av01"));
  SECTION("the spans address the record in the file") {
    // The synthetic 8-byte header sits right before the record; the first field's bytes are the record's first byte.
    const auto& node = *cp[0].node;
    const uint64_t record_begin = b->model.tracks[0]->codec_private[0]->box_offset;
    CHECK(node.file_span->offset() + 8 <= record_begin + 64);  // within the CodecPrivate element header slack
    Bytes at_span(1);
    REQUIRE(b->file->read(node.file_span->offset() + 8, 1, at_span.data()) == 1);
    CHECK(at_span[0] == avcc[0]);
    CHECK(node.file_span->length() == 8 + avcc.size());
  }
}

namespace {

const ovt::fb::BoxNodeT* find_node(const ovt::fb::BoxNodeT& n, std::string_view description) {
  if (n.description == description) {
    return &n;
  }
  for (const auto& c : n.children) {
    if (const auto* r = find_node(*c, description); r != nullptr) {  // NOLINT(misc-no-recursion): test helper
      return r;
    }
  }
  return nullptr;
}

const ovt::fb::BoxNodeT* find_in(const ebml::WalkResult& w, std::string_view description) {
  for (const auto& n : w.top_level) {
    if (const auto* r = find_node(*n, description); r != nullptr) {
      return r;
    }
  }
  return nullptr;
}

}  // namespace

TEST_CASE("matroska model: attached CodecPrivate nodes sit under their element", "[container][matroska][fast]") {
  const Bytes avcc = {0x01, 0x64, 0x00, 0x28, 0xFF, 0xE1, 0x00, 0x1A, 0x67, 0x64, 0x00, 0x28, 0xAC, 0xD9, 0x40,
                      0x78, 0x02, 0x27, 0xE5, 0xC0, 0x44, 0x00, 0x00, 0x03, 0x00, 0x04, 0x00, 0x00, 0x03, 0x00,
                      0xF0, 0x3C, 0x60, 0xC6, 0x58, 0x01, 0x00, 0x06, 0x68, 0xEB, 0xE3, 0xCB, 0x22, 0xC0};
  auto b =
      build(cat({info(), element(kTracks, cat({track(1, 1, "V_MPEG4/ISO/AVC", element(0x63A2, avcc)),
                                               track(2, 1, "V_AV1", cat({video(64, 64), dv_mapping(8, 4, 1)}))}))}));
  REQUIRE(b->model.codec_private.size() == 2);
  const auto* plain = find_in(b->walk, "CodecPrivate");
  REQUIRE(plain != nullptr);
  CHECK(plain->children.empty());  // before the attach the walked tree is the plain walk

  ebml::attach_codec_private(b->walk, b->model);
  CHECK(b->model.codec_private[0].node == nullptr);
  CHECK(b->model.codec_private[1].node == nullptr);

  plain = find_in(b->walk, "CodecPrivate");
  REQUIRE(plain != nullptr);
  REQUIRE(plain->children.size() == 1);
  check_same_node(*plain->children[0], *isobmff_decode("avcC", avcc, "avc1"), 64);
  // Under its element the node is the record itself: inside the element, starting at the record's first byte.
  const auto& at = *plain->children[0]->file_span;
  CHECK(plain->children[0]->header_length == 0);
  CHECK(at.offset() == plain->file_span->offset() + plain->header_length);
  CHECK(at.length() == plain->file_span->length() - plain->header_length);
  Bytes first(1);
  REQUIRE(b->file->read(at.offset(), 1, first.data()) == 1);
  CHECK(first[0] == avcc[0]);
  const auto* extra = find_in(b->walk, "BlockAddIDExtraData");
  REQUIRE(extra != nullptr);
  REQUIRE(extra->children.size() == 1);
  CHECK(extra->children[0]->fourcc == "dvvC");
}

TEST_CASE("matroska model: attaching many CodecPrivate records is one pass over the Segment",
          "[container][matroska][fast]") {
  // A hostile file of many tiny TrackEntry elements, each with a valid CodecPrivate: the attach must not search the
  // Segment once per record (R x N steps); it looks at each node once. Counted, not timed.
  const Bytes avcc = {0x01, 0x64, 0x00, 0x28, 0xFF, 0xE1, 0x00, 0x1A, 0x67, 0x64, 0x00, 0x28, 0xAC, 0xD9, 0x40,
                      0x78, 0x02, 0x27, 0xE5, 0xC0, 0x44, 0x00, 0x00, 0x03, 0x00, 0x04, 0x00, 0x00, 0x03, 0x00,
                      0xF0, 0x3C, 0x60, 0xC6, 0x58, 0x01, 0x00, 0x06, 0x68, 0xEB, 0xE3, 0xCB, 0x22, 0xC0};
  Bytes tracks;
  for (uint64_t n = 1; n <= 1500; ++n) {
    const Bytes t = track(n, 1, "V_MPEG4/ISO/AVC", element(0x63A2, avcc));
    tracks.insert(tracks.end(), t.begin(), t.end());
  }
  auto b = build(cat({info(), element(kTracks, tracks)}));
  const size_t records = b->model.codec_private.size();
  REQUIRE(records >= 1000);
  size_t nodes = 0;
  std::vector<const ovt::fb::BoxNodeT*> stack;
  for (const auto& n : b->walk.top_level) {
    stack.push_back(n.get());
  }
  while (!stack.empty()) {
    const auto* n = stack.back();
    stack.pop_back();
    ++nodes;
    for (const auto& c : n->children) {
      stack.push_back(c.get());
    }
  }
  size_t visited = 0;
  ebml::attach_codec_private(b->walk, b->model, &visited);
  CHECK(visited <= nodes);  // each node of the Segment once, not records x nodes
  size_t attached = 0;
  for (const auto& n : b->walk.top_level) {
    std::vector<const ovt::fb::BoxNodeT*> st{n.get()};
    while (!st.empty()) {
      const auto* x = st.back();
      st.pop_back();
      attached += x->description == "CodecPrivate" && x->children.size() == 1 ? 1U : 0U;
      for (const auto& c : x->children) {
        st.push_back(c.get());
      }
    }
  }
  CHECK(attached == records);
}

TEST_CASE("matroska model: a truncated CodecPrivate is reported, not decoded as if complete",
          "[container][matroska][fast]") {
  // The element claims 100 bytes but its TrackEntry ends after 10: the walk raises CNT-EBML-0003 on the element.
  Bytes cp = {0x63, 0xA2, 0xE4};
  for (uint8_t i = 0; i < 10; ++i) {
    cp.push_back(i == 0 ? 1 : 0);
  }
  auto b = build(cat({info(), element(kTracks, track(1, 1, "V_MPEG4/ISO/AVC", cp))}));
  const auto* node = find_in(b->walk, "CodecPrivate");
  REQUIRE(node != nullptr);
  CHECK(std::ranges::any_of(node->diagnostics, [](const auto& d) { return d->code == "CNT-EBML-0003"; }));
  CHECK(b->model.codec_private.empty());  // no partial fields presented as a record
  ebml::attach_codec_private(b->walk, b->model);
  CHECK(node->children.empty());
}

// ---- the reader (WI-4.202e) -----------------------------------------------------------------------------------

namespace {

std::unique_ptr<ovt::container::Reader> open_reader(const ovt::io::RandomAccessFile& file) {
  ovt_status why = OVT_OK;
  auto r = ebml::make_reader(file, &why);
  REQUIRE(r != nullptr);
  return r;
}

const ovt::fb::ContainerTree* tree_of(const std::vector<uint8_t>& bytes) {
  return flatbuffers::GetRoot<ovt::fb::ContainerTree>(bytes.data());
}

}  // namespace

TEST_CASE("matroska reader: tree with lazy Clusters, tracks, sample table", "[container][matroska][fast]") {
  const Bytes frame = {1, 2, 3, 4};
  const Bytes cluster1 = element(kCluster, cat({uint_el(kClusterTimestamp, 0), simple_block(1, 0, 0x80, frame),
                                                simple_block(2, 5, 0x80, frame), simple_block(1, 40, 0, frame)}));
  const Bytes cluster2 = element(kCluster, cat({uint_el(kClusterTimestamp, 1000), simple_block(1, 0, 0x80, frame)}));
  const auto b = build(cat({info(), element(kTracks, cat({track(1, 1, "V_VP9", video(64, 64)), track(2, 2, "A_OPUS")})),
                            cluster1, cluster2}));
  const auto reader = open_reader(*b->file);
  REQUIRE(reader->track_count() == 2);

  const auto bytes = reader->tree();
  const auto* tree = tree_of(bytes);
  CHECK(tree->format()->str() == "ebml");
  REQUIRE(tree->root()->size() == 2);  // EBML header, Segment
  CHECK(tree->tracks()->size() == 2);
  const auto* segment = tree->root()->Get(1);
  std::vector<uint64_t> cluster_offsets;
  for (const auto* c : *segment->children()) {
    if (c->description()->str() == "Cluster") {
      CHECK((c->children() == nullptr || c->children()->empty()));  // lazy
      cluster_offsets.push_back(c->file_span()->offset());
    }
  }
  REQUIRE(cluster_offsets.size() == 2);
  const auto unexpanded_marks = [](const ovt::fb::BoxNode* n) {
    size_t k = 0;
    if (n->diagnostics() != nullptr) {
      for (const auto* d : *n->diagnostics()) {
        k += d->code()->str() == "CNT-0007" ? 1U : 0U;
      }
    }
    return k;
  };
  for (const auto* c : *segment->children()) {
    CHECK(unexpanded_marks(c) == (c->description()->str() == "Cluster" ? 1U : 0U));
  }

  // expand: bumps the revision once, is idempotent, rejects an offset that is no element, ignores a non-Cluster
  CHECK(reader->tree_revision() == 0);
  CHECK(reader->expand(cluster_offsets[0]) == OVT_OK);
  CHECK(reader->tree_revision() == 1);
  CHECK(reader->expand(cluster_offsets[0]) == OVT_OK);
  CHECK(reader->tree_revision() == 1);
  CHECK(reader->expand(1) == OVT_E_INVALID_ARG);
  CHECK(reader->expand(tree->root()->Get(0)->file_span()->offset()) == OVT_OK);  // the EBML header: nothing to read
  CHECK(reader->tree_revision() == 1);
  const auto expanded = reader->tree();
  const auto* seg2 = tree_of(expanded)->root()->Get(1);
  size_t read = 0;
  for (const auto* c : *seg2->children()) {
    if (c->description()->str() == "Cluster" && c->children() != nullptr && !c->children()->empty()) {
      ++read;
    }
  }
  CHECK(read == 1);
  for (const auto* c : *seg2->children()) {
    if (c->description()->str() == "Cluster") {
      CHECK(unexpanded_marks(c) == (c->file_span()->offset() == cluster_offsets[0] ? 0U : 1U));
    }
  }
  CHECK(reader->expand(cluster_offsets[1]) == OVT_OK);  // every Cluster read: no CNT-0007 left (expand_all)
  const auto all = reader->tree();
  for (const auto* c : *tree_of(all)->root()->Get(1)->children()) {
    CHECK(unexpanded_marks(c) == 0);
  }

  // TrackInfo.sample_count is 0 until the table has been built (track_info starts no scan)
  const auto info0 = reader->track_info(0);
  REQUIRE_FALSE(info0.empty());
  CHECK(flatbuffers::GetRoot<ovt::fb::TrackInfo>(info0.data())->sample_count() == 0);
  CHECK(reader->track_info(2).empty());
  const auto st = reader->sample_table(0, 0, 0);
  REQUIRE_FALSE(st.empty());
  const auto* table = flatbuffers::GetRoot<ovt::fb::SampleTable>(st.data());
  CHECK(table->count() == 3);
  const auto part = reader->sample_table(0, 1, 1);
  CHECK(flatbuffers::GetRoot<ovt::fb::SampleTable>(part.data())->count() == 1);
  CHECK(reader->sample_table(5, 0, 0).empty());
  CHECK(flatbuffers::GetRoot<ovt::fb::TrackInfo>(reader->track_info(0).data())->sample_count() == 3);

  // HDR for the video track only; no encryption without ContentEncryption
  ovt::jobs::Cancel cancel;
  CHECK_FALSE(reader->hdr_metadata(0, cancel).empty());
  CHECK(reader->hdr_metadata(1, cancel).empty());
  CHECK(reader->encryption(0, 0, 0, cancel).empty());
}

TEST_CASE("matroska reader: the tree shows the decoded CodecPrivate under its element", "[container][matroska][fast]") {
  const Bytes avcc = {0x01, 0x64, 0x00, 0x28, 0xFF, 0xE1, 0x00, 0x1A, 0x67, 0x64, 0x00, 0x28, 0xAC, 0xD9, 0x40,
                      0x78, 0x02, 0x27, 0xE5, 0xC0, 0x44, 0x00, 0x00, 0x03, 0x00, 0x04, 0x00, 0x00, 0x03, 0x00,
                      0xF0, 0x3C, 0x60, 0xC6, 0x58, 0x01, 0x00, 0x06, 0x68, 0xEB, 0xE3, 0xCB, 0x22, 0xC0};
  const auto b = build(cat({info(), element(kTracks, track(1, 1, "V_MPEG4/ISO/AVC", element(0x63A2, avcc)))}));
  const auto reader = open_reader(*b->file);
  const auto bytes = reader->tree();
  ovt::fb::ContainerTreeT t;
  tree_of(bytes)->UnPackTo(&t);
  const ovt::fb::BoxNodeT* cp = nullptr;
  for (const auto& n : t.root) {
    cp = cp != nullptr ? cp : find_node(*n, "CodecPrivate");
  }
  REQUIRE(cp != nullptr);
  REQUIRE(cp->children.size() == 1);
  CHECK(cp->children[0]->fourcc == "avcC");
  CHECK(cp->children[0]->file_span->offset() == cp->file_span->offset() + cp->header_length);
  // expand() accepts the offset of the attached node (it starts no Cluster: nothing to read)
  CHECK(reader->expand(cp->children[0]->file_span->offset()) == OVT_OK);
}

TEST_CASE("matroska reader: bytes that are not Matroska", "[container][matroska][fast]") {
  const Bytes junk(64, 0x80);
  const ovt::io::MemoryFile file{std::span<const uint8_t>(junk)};
  ovt_status why = OVT_OK;
  CHECK(ebml::make_reader(file, &why) == nullptr);
  CHECK(why == OVT_E_CORRUPT);
}

TEST_CASE("corpus: h264.mkv reader serves the same frames as the model", "[container][matroska][fast]") {
  const std::string path = std::string(OVT_TEST_SOURCE_DIR) + "/core/tests/data/container_stream/h264.mkv";
  const auto file = ovt::io::RandomAccessFile::open(path);
  const auto reader = open_reader(*file);
  REQUIRE(reader->track_count() == 1);
  const auto walk = ebml::walk(*file);
  const ovt::jobs::Cancel cancel;
  const auto direct = ebml::build_sample_table(*file, walk, 1, cancel);
  const auto st = reader->sample_table(0, 0, 0);
  const auto* table = flatbuffers::GetRoot<ovt::fb::SampleTable>(st.data());
  CHECK(table->count() == direct->count);
  CHECK(table->count() > 0);
  const auto ti = reader->track_info(0);
  CHECK(flatbuffers::GetRoot<ovt::fb::TrackInfo>(ti.data())->sample_count() == direct->count);
}

// ---- WI-4.217: the §8.4.6 sync-sample probe over Matroska blocks
// -----------------------------------------------------

namespace {

// One H.265 NAL unit with its 4-byte length prefix (the Matroska framing of an HEVC track without a CodecPrivate).
Bytes hevc_nal(unsigned type, const Bytes& payload) {
  Bytes nal = {static_cast<uint8_t>(type << 1U), 1};
  append(nal, payload);
  Bytes out = {0, 0, 0, static_cast<uint8_t>(nal.size())};
  append(out, nal);
  return out;
}

Bytes sei_message(uint8_t type, const Bytes& payload) {
  Bytes sei = {type, static_cast<uint8_t>(payload.size())};
  append(sei, payload);
  sei.push_back(0x80);  // rbsp_trailing_bits
  return hevc_nal(39, sei);
}

Bytes mdcv_sei() {  // G, B, R primaries and the white point, then max / min luminance (ST 2086)
  return sei_message(137, {0x33, 0x86, 0x4C, 0x1D, 0x15, 0x3F, 0x08, 0x4C, 0x32, 0xA0, 0x08, 0xFC,
                           0x3D, 0x13, 0x40, 0x42, 0x00, 0x0F, 0x42, 0x40, 0x00, 0x00, 0x00, 0x32});
}

Bytes hdr10plus_sei() {
  Bytes t35 = {0xB5, 0x00, 0x3C, 0x00, 0x01, 0x04, 0x01, 0x40};  // application 4 version 1, num_windows 1
  t35.resize(t35.size() + 48, 0);                                // the targeted-system display fields, all zero
  return sei_message(4, t35);
}

Bytes slice() {
  return hevc_nal(19, {0x80, 0x01, 0x02});
}

Bytes rpu() {
  return hevc_nal(62, {0x19, 0x08, 0x09, 0x80});
}

Bytes frames_block(int16_t rel, bool key, const Bytes& body) {
  return simple_block(1, rel, key ? 0x80 : 0, body);
}

Bytes hevc_cluster(const std::vector<Bytes>& frames, const std::vector<bool>& keys) {
  Bytes out = uint_el(kClusterTimestamp, 0);
  for (size_t i = 0; i < frames.size(); ++i) {
    append(out, frames_block(static_cast<int16_t>(i), keys.at(i), frames.at(i)));
  }
  return element(kCluster, out);
}

}  // namespace

TEST_CASE("matroska model: in-band SEI gives statics, HDR10+ and the sync sample that carries them",
          "[container][matroska][hdr][fast]") {
  const Bytes first = cat({mdcv_sei(), hdr10plus_sei(), slice()});
  const auto b =
      build(cat({info(), element(kTracks, track(1, 1, "V_MPEGH/ISO/HEVC", cat({video(64, 64, colour(9, 16, 9))}))),
                 hevc_cluster({slice(), first}, {true, true})}));
  const auto& h = *b->model.hdr[0];
  CHECK(h.kind == ovt::fb::HdrKind::HDR10Plus);
  const ovt::fb::HdrSignalT* t35 = find_signal(h, "sei_t35_hdr10plus", true);
  REQUIRE(t35 != nullptr);
  CHECK(t35->sample_index == 1);
  CHECK(t35->unit_index == 1);
  CHECK(find_signal(h, "sei_t35_hdr10plus", false) == nullptr);  // the BlockAdditions "absent" row is replaced
  CHECK(find_signal(h, "sei_137", true) != nullptr);
  const ovt_ColorDescription c = color_of(h);
  CHECK(c.has_hdr10plus == 1);
  CHECK(c.mdcv_max_luminance == 1'000'000U);  // 100 cd/m², 0.0001 units
  CHECK(h.probed_samples == 2);
}

TEST_CASE("matroska model: an in-band RPU is the nal_62_rpu signal; without a mapping it is CNT-5010",
          "[container][matroska][hdr][fast]") {
  const auto b = build(cat({info(), element(kTracks, track(1, 1, "V_MPEGH/ISO/HEVC", video(64, 64, colour(9, 16, 9)))),
                            hevc_cluster({slice(), slice(), cat({slice(), rpu()})}, {true, false, true})}));
  const auto& h = *b->model.hdr[0];
  const ovt::fb::HdrSignalT* s = find_signal(h, "nal_62_rpu", true);
  REQUIRE(s != nullptr);
  CHECK(s->sample_index == 2);  // the first sync sample that carries one; sample 1 is not sync
  CHECK(h.kind == ovt::fb::HdrKind::DolbyVision);
  CHECK(h.dv_rpu_present);
  CHECK(has_code(h.diagnostics, "CNT-5010"));
  CHECK_FALSE(has_code(h.diagnostics, "CNT-5011"));
}

TEST_CASE("matroska model: a dvcC mapping whose probed sync samples carry no RPU raises CNT-5011",
          "[container][matroska][hdr][fast]") {
  const auto b =
      build(cat({info(), element(kTracks, track(1, 1, "V_MPEGH/ISO/HEVC", cat({video(64, 64), dv_mapping(8, 4, 1)}))),
                 hevc_cluster({slice(), slice()}, {true, true})}));
  const auto& h = *b->model.hdr[0];
  CHECK(has_code(h.diagnostics, "CNT-5011"));
  CHECK_FALSE(has_code(h.diagnostics, "CNT-5010"));
  CHECK(h.kind == ovt::fb::HdrKind::DolbyVision);
}

TEST_CASE("matroska model: the probe stops after max_sync_samples sync frames", "[container][matroska][hdr][fast]") {
  std::vector<Bytes> frames(12, slice());
  frames[9] = cat({slice(), rpu()});  // the 10th sync sample: past the 8 the probe reads
  const auto b = build(cat({info(), element(kTracks, track(1, 1, "V_MPEGH/ISO/HEVC", video(64, 64))),
                            hevc_cluster(frames, std::vector<bool>(12, true))}));
  const auto& h = *b->model.hdr[0];
  CHECK(find_signal(h, "nal_62_rpu", true) == nullptr);
}

TEST_CASE("matroska model: a track with ContentEncodings is not probed in-band", "[container][matroska][hdr][fast]") {
  const Bytes encodings = element(0x6D80, element(0x6240, element(0x5034, uint_el(0x4254, 3))));  // header stripping
  const auto b = build(cat({info(), element(kTracks, track(1, 1, "V_MPEGH/ISO/HEVC", cat({video(64, 64), encodings}))),
                            hevc_cluster({cat({slice(), rpu()})}, {true})}));
  CHECK(find_signal(*b->model.hdr[0], "nal_62_rpu", true) == nullptr);
}
