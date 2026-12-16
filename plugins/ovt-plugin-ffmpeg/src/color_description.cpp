// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The §7.6.3 colour table (WI-2.172); see color_description.hpp.

#include "color_description.hpp"

extern "C" {
#include <libavcodec/packet.h>
#include <libavutil/pixfmt.h>
#include <libavutil/rational.h>
}

#include <cmath>
#include <cstdint>
#include <limits>

namespace ovt::playback {

namespace {

constexpr double kChromaticityScale = 50000.0;  // ST 2086 / H.265 D.3.28: units of 0.00002
constexpr double kLuminanceScale = 10000.0;     // units of 0.0001 cd/m²

// An H.273 code as libavcodec reports it (FFmpeg uses H.273 numbering); a value outside uint8_t is 2, "unspecified",
// never 0: MatrixCoefficients 0 is Identity (AVCOL_SPC_RGB) and must not be produced by accident.
uint8_t h273(int value) noexcept {
  return value >= 0 && value <= std::numeric_limits<uint8_t>::max() ? static_cast<uint8_t>(value) : 2;
}

// lround(q * scale) when it fits in [0, max], else 0 ("absent"): a zero denominator, a negative or an oversized value
// is never wrapped into a plausible-looking number.
template <typename T>
T scaled(AVRational q, double scale) noexcept {
  if (q.den == 0) {
    return 0;
  }
  const double v = av_q2d(q) * scale;
  if (!std::isfinite(v) || v < 0.0 || v > static_cast<double>(std::numeric_limits<T>::max())) {
    return 0;
  }
  return static_cast<T>(std::lround(v));
}

// The payload of an FFmpeg side-data entry whose documented type is T; the caller has checked its size.
template <typename T>
const T& payload(const uint8_t* data) noexcept {
  return *reinterpret_cast<const T*>(data);  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): side-data payload
}

const AVPacketSideData* coded_side_data(const AVCodecContext& ctx, AVPacketSideDataType type) noexcept {
  return ctx.coded_side_data != nullptr && ctx.nb_coded_side_data > 0
             ? av_packet_side_data_get(ctx.coded_side_data, ctx.nb_coded_side_data, type)
             : nullptr;
}

// The frame scalars of the §7.6.3 table; returns kColorRangeUnspecified when neither frame nor context has a range.
unsigned fill_scalars(const AVCodecContext& ctx, const AVFrame& f, ovt_ColorDescription* out) noexcept {
  const auto pick = [](int frame, int context, int unspecified) { return frame != unspecified ? frame : context; };
  out->primaries = h273(pick(f.color_primaries, ctx.color_primaries, AVCOL_PRI_UNSPECIFIED));
  out->transfer = h273(pick(f.color_trc, ctx.color_trc, AVCOL_TRC_UNSPECIFIED));
  out->matrix = h273(pick(f.colorspace, ctx.colorspace, AVCOL_SPC_UNSPECIFIED));
  const int range = pick(f.color_range, ctx.color_range, AVCOL_RANGE_UNSPECIFIED);
  out->full_range = range == AVCOL_RANGE_JPEG ? 1 : 0;
  const int loc = pick(f.chroma_location, ctx.chroma_sample_location, AVCHROMA_LOC_UNSPECIFIED);
  out->chroma_siting = (loc == AVCHROMA_LOC_LEFT || loc == AVCHROMA_LOC_CENTER || loc == AVCHROMA_LOC_TOPLEFT)
                           ? static_cast<uint8_t>(loc)
                           : 0;
  return range == AVCOL_RANGE_UNSPECIFIED ? kColorRangeUnspecified : 0U;
}

}  // namespace

void apply_mastering_display(const AVMasteringDisplayMetadata& m, ovt_ColorDescription* out) noexcept {
  if (m.has_primaries != 0) {
    for (int i = 0; i < 3; ++i) {  // R, G, B: AVMasteringDisplayMetadata is already reordered from the SEI's G, B, R
      for (int j = 0; j < 2; ++j) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index): i < 3, j < 2
        out->mdcv_primaries[i][j] = scaled<uint16_t>(m.display_primaries[i][j], kChromaticityScale);
      }
    }
    out->mdcv_white_point[0] = scaled<uint16_t>(m.white_point[0], kChromaticityScale);
    out->mdcv_white_point[1] = scaled<uint16_t>(m.white_point[1], kChromaticityScale);
  }
  if (m.has_luminance != 0) {
    out->mdcv_max_luminance = scaled<uint32_t>(m.max_luminance, kLuminanceScale);
    out->mdcv_min_luminance = scaled<uint32_t>(m.min_luminance, kLuminanceScale);
  }
}

void apply_content_light(const AVContentLightMetadata& c, ovt_ColorDescription* out) noexcept {
  constexpr unsigned kMax = std::numeric_limits<uint16_t>::max();
  out->max_cll = static_cast<uint16_t>(c.MaxCLL < kMax ? c.MaxCLL : kMax);
  out->max_fall = static_cast<uint16_t>(c.MaxFALL < kMax ? c.MaxFALL : kMax);
}

void apply_dovi_config(const AVDOVIDecoderConfigurationRecord& r, ovt_ColorDescription* out) noexcept {
  out->has_dolby_vision = 1;
  out->dv_profile = r.dv_profile;
  out->dv_level = r.dv_level;
}

unsigned fill_color_description(const AVCodecContext& ctx, const AVFrame& frame, uint8_t chroma_format,
                                uint8_t bit_depth, ovt_ColorDescription* out) noexcept {
  *out = ovt_ColorDescription{};
  out->struct_size = sizeof(ovt_ColorDescription);
  const unsigned notes = fill_scalars(ctx, frame, out);
  out->chroma_format = chroma_format;
  out->bit_depth = bit_depth;

  // Static metadata: the frame's (SEI 137/144, AV1 metadata OBUs), else the stream's (mdcv/clli via coded_side_data).
  if (const AVFrameSideData* sd = av_frame_get_side_data(&frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
      sd != nullptr && sd->size >= sizeof(AVMasteringDisplayMetadata)) {
    apply_mastering_display(payload<AVMasteringDisplayMetadata>(sd->data), out);
  } else if (const AVPacketSideData* p = coded_side_data(ctx, AV_PKT_DATA_MASTERING_DISPLAY_METADATA);
             p != nullptr && p->size >= sizeof(AVMasteringDisplayMetadata)) {
    apply_mastering_display(payload<AVMasteringDisplayMetadata>(p->data), out);
  }
  if (const AVFrameSideData* sd = av_frame_get_side_data(&frame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);
      sd != nullptr && sd->size >= sizeof(AVContentLightMetadata)) {
    apply_content_light(payload<AVContentLightMetadata>(sd->data), out);
  } else if (const AVPacketSideData* p = coded_side_data(ctx, AV_PKT_DATA_CONTENT_LIGHT_LEVEL);
             p != nullptr && p->size >= sizeof(AVContentLightMetadata)) {
    apply_content_light(payload<AVContentLightMetadata>(p->data), out);
  }

  // HDR10+: presence only. SPEC-ASSUMPTION(#1081): the playback ABI has no channel for the AVDynamicHDRPlus payload;
  // the HDR panel gets HDR10+ details from HdrMetadata (WI-1.223).
  if (av_frame_get_side_data(&frame, AV_FRAME_DATA_DYNAMIC_HDR_PLUS) != nullptr) {
    out->has_hdr10plus = 1;
  }
  // Dolby Vision: the configuration record of the stream gives profile and level; an RPU on the frame alone says
  // only that Dolby Vision is present (profile 0).
  if (const AVPacketSideData* p = coded_side_data(ctx, AV_PKT_DATA_DOVI_CONF);
      p != nullptr && p->size >= sizeof(AVDOVIDecoderConfigurationRecord)) {
    apply_dovi_config(payload<AVDOVIDecoderConfigurationRecord>(p->data), out);
  } else if (av_frame_get_side_data(&frame, AV_FRAME_DATA_DOVI_RPU_BUFFER) != nullptr ||
             av_frame_get_side_data(&frame, AV_FRAME_DATA_DOVI_METADATA) != nullptr) {
    out->has_dolby_vision = 1;
  }
  return notes;
}

}  // namespace ovt::playback
