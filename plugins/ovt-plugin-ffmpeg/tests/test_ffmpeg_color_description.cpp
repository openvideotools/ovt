// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.172: the §7.6.3 colour table of ovt-plugin-ffmpeg (src/color_description.cpp). The table's rows are checked on
// hand-built AVFrames and codec contexts with hand-written expected values (the copy of color_description.cpp
// compiled into libovt-core's builtin playback decoders, which these tests link); acceptance test 1 decodes the
// synthetic x265 PQ fixture core/tests/data/hdr/hdr_pq.265 through the loaded plugin's playback table. The container /
// VUI merge and acceptance tests 2 and 3 are core/tests/decode/test_decode_color.cpp.

#include <catch2/catch_test_macros.hpp>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/packet.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/frame.h>
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/mem.h>
}

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <vector>

#include "color_description.hpp"
#include "ovt/abi/playback_decoder_v1.h"
#include "plugin_test_util.inc"

namespace {

using ovt::playback::fill_color_description;

struct ContextDeleter {
  void operator()(AVCodecContext* c) const noexcept { avcodec_free_context(&c); }
};
struct FrameDeleter {
  void operator()(AVFrame* f) const noexcept { av_frame_free(&f); }
};
using ContextPtr = std::unique_ptr<AVCodecContext, ContextDeleter>;
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;

ContextPtr make_context() {
  ContextPtr c(avcodec_alloc_context3(nullptr));
  REQUIRE(c != nullptr);
  return c;
}

FramePtr make_frame() {
  FramePtr f(av_frame_alloc());
  REQUIRE(f != nullptr);
  return f;
}

ovt_ColorDescription fill(const AVCodecContext& ctx, const AVFrame& f, unsigned* notes = nullptr) {
  ovt_ColorDescription c{};
  const unsigned n = fill_color_description(ctx, f, 1, 10, &c);
  if (notes != nullptr) {
    *notes = n;
  }
  CHECK(c.struct_size == sizeof(ovt_ColorDescription));
  return c;
}

// The x265 vector of acceptance test 1 as libavcodec's hevc decoder stores the SEI: already R, G, B.
void set_x265_mdcv(AVMasteringDisplayMetadata* m) {
  m->display_primaries[0][0] = av_make_q(34000, 50000);
  m->display_primaries[0][1] = av_make_q(16000, 50000);
  m->display_primaries[1][0] = av_make_q(13250, 50000);
  m->display_primaries[1][1] = av_make_q(34500, 50000);
  m->display_primaries[2][0] = av_make_q(7500, 50000);
  m->display_primaries[2][1] = av_make_q(3000, 50000);
  m->white_point[0] = av_make_q(15635, 50000);
  m->white_point[1] = av_make_q(16450, 50000);
  m->max_luminance = av_make_q(10000000, 10000);
  m->min_luminance = av_make_q(1, 10000);
  m->has_primaries = 1;
  m->has_luminance = 1;
}

void check_x265_mdcv(const ovt_ColorDescription& c) {
  CHECK(c.mdcv_primaries[0][0] == 34000);
  CHECK(c.mdcv_primaries[0][1] == 16000);
  CHECK(c.mdcv_primaries[1][0] == 13250);
  CHECK(c.mdcv_primaries[1][1] == 34500);
  CHECK(c.mdcv_primaries[2][0] == 7500);
  CHECK(c.mdcv_primaries[2][1] == 3000);
  CHECK(c.mdcv_white_point[0] == 15635);
  CHECK(c.mdcv_white_point[1] == 16450);
  CHECK(c.mdcv_max_luminance == 10000000);
  CHECK(c.mdcv_min_luminance == 1);
}

// A Dolby Vision configuration record in the context's coded_side_data, as libavformat's mov/mkv demuxers export it.
void add_dovi_conf(AVCodecContext* ctx, uint8_t profile, uint8_t level) {
  size_t size = 0;
  AVDOVIDecoderConfigurationRecord* rec = av_dovi_alloc(&size);
  REQUIRE(rec != nullptr);
  rec->dv_version_major = 1;
  rec->dv_profile = profile;
  rec->dv_level = level;
  rec->rpu_present_flag = 1;
  rec->bl_present_flag = 1;
  rec->dv_bl_signal_compatibility_id = 1;
  AVPacketSideData* sd =
      av_packet_side_data_new(&ctx->coded_side_data, &ctx->nb_coded_side_data, AV_PKT_DATA_DOVI_CONF, size, 0);
  REQUIRE(sd != nullptr);
  std::memcpy(sd->data, rec, size);
  av_free(rec);
}

// The Annex B stream as one packet per access unit (libavcodec's parser, as test_ffmpeg_playback.cpp packetises).
std::vector<std::vector<uint8_t>> hevc_access_units(const std::vector<uint8_t>& bytes) {
  std::vector<std::vector<uint8_t>> out;
  AVCodecParserContext* parser = av_parser_init(AV_CODEC_ID_HEVC);
  const ContextPtr ctx(avcodec_alloc_context3(avcodec_find_decoder(AV_CODEC_ID_HEVC)));
  REQUIRE((parser != nullptr && ctx != nullptr));
  std::vector<uint8_t> padded = bytes;
  padded.resize(bytes.size() + AV_INPUT_BUFFER_PADDING_SIZE, 0);
  size_t pos = 0;
  for (bool eof = false; !eof;) {
    uint8_t* data = nullptr;
    int size = 0;
    const size_t remaining = bytes.size() - pos;
    eof = remaining == 0;
    pos += static_cast<size_t>(av_parser_parse2(parser, ctx.get(), &data, &size, eof ? nullptr : &padded.at(pos),
                                                static_cast<int>(remaining), AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0));
    if (size > 0) {
      out.emplace_back(data, data + size);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    }
  }
  av_parser_close(parser);
  return out;
}

}  // namespace

TEST_CASE("ffmpeg colour table: scalars, frame over context, pixel layout", "[ffmpeg][color][fast]") {
  const ContextPtr ctx = make_context();
  const FramePtr f = make_frame();
  ctx->color_primaries = AVCOL_PRI_BT709;
  ctx->color_trc = AVCOL_TRC_BT709;
  ctx->colorspace = AVCOL_SPC_BT709;
  ctx->color_range = AVCOL_RANGE_MPEG;
  ctx->chroma_sample_location = AVCHROMA_LOC_LEFT;
  SECTION("the context's values when the frame's are unspecified") {
    const ovt_ColorDescription c = fill(*ctx, *f);
    CHECK(c.primaries == 1);
    CHECK(c.transfer == 1);
    CHECK(c.matrix == 1);
    CHECK(c.full_range == 0);
    CHECK(c.chroma_siting == 1);
    CHECK(c.chroma_format == 1);
    CHECK(c.bit_depth == 10);
    CHECK(c.mdcv_max_luminance == 0);
    CHECK(c.max_cll == 0);
    CHECK(c.has_hdr10plus == 0);
    CHECK(c.has_dolby_vision == 0);
  }
  SECTION("the frame's values win; identity H.273 codes") {
    f->color_primaries = AVCOL_PRI_BT2020;
    f->color_trc = AVCOL_TRC_ARIB_STD_B67;
    f->colorspace = AVCOL_SPC_ICTCP;
    f->color_range = AVCOL_RANGE_JPEG;
    f->chroma_location = AVCHROMA_LOC_TOPLEFT;
    unsigned notes = 0;
    const ovt_ColorDescription c = fill(*ctx, *f, &notes);
    CHECK(c.primaries == 9);
    CHECK(c.transfer == 18);
    CHECK(c.matrix == 14);
    CHECK(c.full_range == 1);
    CHECK(c.chroma_siting == 3);
    CHECK(notes == 0);
  }
  SECTION("matrix 0 (AVCOL_SPC_RGB, Identity) stays 0; a code outside uint8_t becomes 2, unspecified") {
    f->colorspace = AVCOL_SPC_RGB;
    f->color_primaries = static_cast<AVColorPrimaries>(300);  // not an H.273 code: never mapped to a real one
    const ovt_ColorDescription c = fill(*ctx, *f);
    CHECK(c.matrix == 0);
    CHECK(c.primaries == 2);
  }
  SECTION("an unspecified range is limited plus a note; other chroma locations are unknown") {
    ctx->color_range = AVCOL_RANGE_UNSPECIFIED;
    f->chroma_location = AVCHROMA_LOC_BOTTOM;
    unsigned notes = 0;
    const ovt_ColorDescription c = fill(*ctx, *f, &notes);
    CHECK(c.full_range == 0);
    CHECK(c.chroma_siting == 0);
    CHECK(notes == ovt::playback::kColorRangeUnspecified);
  }
}

TEST_CASE("ffmpeg colour table: MDCV and CLL conversions with units", "[ffmpeg][color][fast]") {
  const ContextPtr ctx = make_context();
  const FramePtr f = make_frame();
  SECTION("frame side data: x265 vector, R, G, B kept as FFmpeg stores it") {
    AVMasteringDisplayMetadata* m = av_mastering_display_metadata_create_side_data(f.get());
    REQUIRE(m != nullptr);
    set_x265_mdcv(m);
    AVContentLightMetadata* cll = av_content_light_metadata_create_side_data(f.get());
    REQUIRE(cll != nullptr);
    cll->MaxCLL = 1000;
    cll->MaxFALL = 400;
    const ovt_ColorDescription c = fill(*ctx, *f);
    check_x265_mdcv(c);
    CHECK(c.max_cll == 1000);
    CHECK(c.max_fall == 400);
  }
  SECTION("only the flagged halves; rounding; out-of-range and zero-denominator values are absent") {
    AVMasteringDisplayMetadata* m = av_mastering_display_metadata_create_side_data(f.get());
    REQUIRE(m != nullptr);
    set_x265_mdcv(m);
    m->has_primaries = 0;
    m->max_luminance = av_make_q(1000, 1);   // 1000 cd/m² as a plain rational
    m->min_luminance = av_make_q(3, 40000);  // 0.000075 cd/m² rounds to 1
    AVContentLightMetadata* cll = av_content_light_metadata_create_side_data(f.get());
    REQUIRE(cll != nullptr);
    cll->MaxCLL = 70000;  // beyond uint16_t: clamped
    cll->MaxFALL = 65535;
    ovt_ColorDescription c = fill(*ctx, *f);
    CHECK(c.mdcv_primaries[0][0] == 0);
    CHECK(c.mdcv_white_point[1] == 0);
    CHECK(c.mdcv_max_luminance == 10000000);
    CHECK(c.mdcv_min_luminance == 1);
    CHECK(c.max_cll == 65535);
    CHECK(c.max_fall == 65535);
    m->has_primaries = 1;
    m->display_primaries[0][0] = av_make_q(1, 0);
    m->display_primaries[0][1] = av_make_q(-1, 2);
    m->white_point[0] = av_make_q(3, 2);  // 75000: beyond uint16_t
    c = fill(*ctx, *f);
    CHECK(c.mdcv_primaries[0][0] == 0);
    CHECK(c.mdcv_primaries[0][1] == 0);
    CHECK(c.mdcv_white_point[0] == 0);
    CHECK(c.mdcv_primaries[1][0] == 13250);
  }
  SECTION("the stream's coded_side_data when the frame has none; the frame's wins") {
    AVPacketSideData* sd =
        av_packet_side_data_new(&ctx->coded_side_data, &ctx->nb_coded_side_data, AV_PKT_DATA_MASTERING_DISPLAY_METADATA,
                                sizeof(AVMasteringDisplayMetadata), 0);
    REQUIRE(sd != nullptr);
    auto* box =
        reinterpret_cast<AVMasteringDisplayMetadata*>(sd->data);  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    *box = AVMasteringDisplayMetadata{};
    set_x265_mdcv(box);
    AVPacketSideData* cl = av_packet_side_data_new(&ctx->coded_side_data, &ctx->nb_coded_side_data,
                                                   AV_PKT_DATA_CONTENT_LIGHT_LEVEL, sizeof(AVContentLightMetadata), 0);
    REQUIRE(cl != nullptr);
    *reinterpret_cast<AVContentLightMetadata*>(cl->data) =
        AVContentLightMetadata{4000, 1000};  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    ovt_ColorDescription c = fill(*ctx, *f);
    check_x265_mdcv(c);
    CHECK(c.max_cll == 4000);
    AVContentLightMetadata* own = av_content_light_metadata_create_side_data(f.get());
    REQUIRE(own != nullptr);
    own->MaxCLL = 1000;
    own->MaxFALL = 400;
    c = fill(*ctx, *f);
    CHECK(c.max_cll == 1000);
    CHECK(c.max_fall == 400);
  }
}

TEST_CASE("ffmpeg colour table: HDR10+ and Dolby Vision presence, profile and level", "[ffmpeg][color][fast]") {
  const ContextPtr ctx = make_context();
  const FramePtr f = make_frame();
  SECTION("AVDynamicHDRPlus on the frame") {
    REQUIRE(av_dynamic_hdr_plus_create_side_data(f.get()) != nullptr);
    CHECK(fill(*ctx, *f).has_hdr10plus == 1);
  }
  SECTION("an RPU on the frame without a configuration record: present, profile 0") {
    REQUIRE(av_frame_new_side_data(f.get(), AV_FRAME_DATA_DOVI_RPU_BUFFER, 16) != nullptr);
    const ovt_ColorDescription c = fill(*ctx, *f);
    CHECK(c.has_dolby_vision == 1);
    CHECK(c.dv_profile == 0);
    CHECK(c.dv_level == 0);
  }
  SECTION("the stream's configuration record gives profile and level") {
    add_dovi_conf(ctx.get(), 8, 6);
    const ovt_ColorDescription c = fill(*ctx, *f);
    CHECK(c.has_dolby_vision == 1);
    CHECK(c.dv_profile == 8);
    CHECK(c.dv_level == 6);
  }
}

TEST_CASE("ffmpeg playback colour: AT1 x265 PQ fixture decoded through the plugin's table",
          "[ffmpeg][color][fast][third_party]") {
  const ovt::analysis::LoadedPlugin& p = ovt_ffmpeg_test::plugin();
  REQUIRE(p.playback != nullptr);
  const ovt_PlaybackDecoderApi& api = *p.playback;
  ovt_PlaybackOpen o{};
  o.struct_size = sizeof(ovt_PlaybackOpen);
  o.codec = 2;  // H265
  o.prefer_hw = OVT_PLAYBACK_SOFTWARE;
  o.hw_mask = OVT_PLAYBACK_HW_ALL;
  o.threads = 1;
  ovt_PlaybackDecoder* dec = nullptr;
  REQUIRE(api.open(&o, &dec) == OVT_OK);
  const std::vector<uint8_t> bytes =
      ovt_ffmpeg_test::read_file(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/hdr/hdr_pq.265");
  std::vector<ovt_ColorDescription> colors;
  const auto drain = [&] {
    for (;;) {
      ovt_PlaybackFrame f{};
      f.struct_size = sizeof(ovt_PlaybackFrame);
      REQUIRE(api.next(dec, &f) == OVT_OK);
      if (f.ref == nullptr) {
        return;
      }
      colors.push_back(f.color);
      api.frame_release(f.ref);
    }
  };
  int64_t ordinal = 0;
  for (const std::vector<uint8_t>& au : hevc_access_units(bytes)) {
    REQUIRE(api.push(dec, au.data(), au.size(), ordinal, ordinal, ordinal, 0) == OVT_OK);
    ++ordinal;
    drain();
  }
  REQUIRE(api.flush(dec) == OVT_OK);
  drain();
  api.close(dec);
  REQUIRE(colors.size() == 3);
  for (const ovt_ColorDescription& c : colors) {
    CHECK(c.primaries == 9);
    CHECK(c.transfer == 16);
    CHECK(c.matrix == 9);
    CHECK(c.bit_depth == 10);
    check_x265_mdcv(c);  // mdcv_primaries == {{34000,16000},{13250,34500},{7500,3000}}
    CHECK(c.max_cll == 1000);
    CHECK(c.max_fall == 400);
  }
}
