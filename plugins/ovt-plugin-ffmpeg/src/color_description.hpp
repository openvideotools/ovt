// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The §7.6.3 colour table of ovt-plugin-ffmpeg (chapter 07 "Filling ovt_ColorDescription", WI-2.172): the H.273 code
// points of the codec context and the frame, the pixel layout, and the HDR side data libavcodec attaches to a decoded
// frame (mastering display, content light level, HDR10+, Dolby Vision) or to the stream (AVCodecContext
// coded_side_data: the Dolby Vision configuration record, static metadata from mdcv/clli). Compiled with the playback
// decoders (playback_sources.cmake: into the plugin and into libovt-core's builtin copy). The merge with the container
// and the VUI is the host's (core/src/color/merge.cpp). Internal; never installed.
#ifndef OVT_PLUGIN_FFMPEG_COLOR_DESCRIPTION_HPP
#define OVT_PLUGIN_FFMPEG_COLOR_DESCRIPTION_HPP

#include <cstdint>

#include "ovt/abi/playback_decoder_v1.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/frame.h>
#include <libavutil/mastering_display_metadata.h>
}

namespace ovt::playback {

/// Bits of fill_color_description()'s result: notes the caller may log.
inline constexpr unsigned kColorRangeUnspecified = 1U;  // color_range was UNSPECIFIED: full_range = 0 assumed

/// Fills @p out from the decoded @p frame and its decoder @p ctx (§7.6.3 table, every row): the scalars (the frame
/// value wins over the context's when it is not "unspecified"), @p chroma_format and @p bit_depth of the pixel layout,
/// then the static and dynamic HDR side data. Frame side data wins over the stream's coded_side_data. Returns
/// kColor* note bits.
unsigned fill_color_description(const AVCodecContext& ctx, const AVFrame& frame, uint8_t chroma_format,
                                uint8_t bit_depth, ovt_ColorDescription* out) noexcept;

/// ST 2086 values of @p m in OVT units: primaries and white point ×50000 (R, G, B order, as FFmpeg already stores
/// them; never reordered again), luminances ×10000. Only the halves flagged by has_primaries / has_luminance; a
/// value with a zero denominator or outside the field's range is left 0 ("absent").
void apply_mastering_display(const AVMasteringDisplayMetadata& m, ovt_ColorDescription* out) noexcept;

/// CTA-861.3 MaxCLL / MaxFALL in cd/m², clamped to the uint16_t fields.
void apply_content_light(const AVContentLightMetadata& c, ovt_ColorDescription* out) noexcept;

/// has_dolby_vision = 1 with the record's profile and level.
void apply_dovi_config(const AVDOVIDecoderConfigurationRecord& r, ovt_ColorDescription* out) noexcept;

}  // namespace ovt::playback

#endif  // OVT_PLUGIN_FFMPEG_COLOR_DESCRIPTION_HPP
