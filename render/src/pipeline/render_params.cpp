// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ViewState -> pl_render_params and the target pl_frame (chapter 10 §10.3.1, §10.3.2, §10.3.4, §10.3.5; WI-1.403).

#include "pipeline/render_params.h"

#include <algorithm>
#include <cmath>

#include <libplacebo/filters.h>
#include <libplacebo/gamut_mapping.h>
#include <libplacebo/shaders/colorspace.h>
#include <libplacebo/shaders/dithering.h>
#include <libplacebo/tone_mapping.h>

#include "pipeline/view_transform.h"

namespace ovt::render::detail {
namespace {

const struct pl_gamut_map_function* gamut_function(GamutMap g) {
  switch (g) {
    case GamutMap::Relative:
      return &pl_gamut_map_relative;
    case GamutMap::Saturation:
      return &pl_gamut_map_saturation;
    case GamutMap::Absolute:
      return &pl_gamut_map_absolute;
    case GamutMap::Desaturate:
      return &pl_gamut_map_desaturate;
    case GamutMap::Darken:
      return &pl_gamut_map_darken;
    case GamutMap::Clip:
      return &pl_gamut_map_clip;
    case GamutMap::Highlight:
      return &pl_gamut_map_highlight;
    case GamutMap::Perceptual:
      break;
  }
  return &pl_gamut_map_perceptual;
}

const struct pl_filter_config* downscale_filter(Downscale d) {
  switch (d) {
    case Downscale::Box:
      return &pl_filter_box;
    case Downscale::Lanczos:
      return &pl_filter_lanczos;
    case Downscale::Bilinear:
      break;
  }
  return &pl_filter_bilinear;
}

// The source peak libplacebo would assume when the stream carries no mastering metadata (PQ 10000, HLG 1000, SDR 203).
float source_peak(const struct pl_color_space& source) {
  struct pl_color_space inferred = source;
  pl_color_space_infer(&inferred);
  return inferred.hdr.max_luma;
}

}  // namespace

DisplayTarget::OutputEncoding target_encoding(const DisplayTarget& target) {
  if (target.kind != DisplayTarget::Kind::OffscreenTexture) {
    return target.encoding;
  }
  switch (target.offscreen_format) {
    case DisplayTarget::OffscreenFormat::Rgba16F:
      return DisplayTarget::OutputEncoding::ScRgbLinear16F;
    case DisplayTarget::OffscreenFormat::Rgb10A2:
      return DisplayTarget::OutputEncoding::Pq10;
    case DisplayTarget::OffscreenFormat::Rgba8Srgb:
      break;
  }
  return DisplayTarget::OutputEncoding::Srgb8;
}

struct pl_color_space target_color(const DisplayTarget& target, DisplayTarget::OutputEncoding encoding) {
  struct pl_color_space c = pl_color_space_unknown;
  // Headroom above 1 describes an HDR output whose peak the platform reported (§10.4.5).
  const float display_peak = target.headroom * target.sdr_white_nits;
  const bool peak_known = target.headroom > 1.0F && display_peak > 0.0F;
  switch (encoding) {
    case DisplayTarget::OutputEncoding::Srgb8:
      c.primaries = PL_COLOR_PRIM_BT_709;
      c.transfer = PL_COLOR_TRC_SRGB;
      c.hdr.max_luma = PL_COLOR_SDR_WHITE;
      break;
    case DisplayTarget::OutputEncoding::ScRgbLinear16F:
      c.primaries = PL_COLOR_PRIM_BT_709;
      c.transfer = PL_COLOR_TRC_LINEAR;
      c.hdr.max_luma = display_peak;
      break;
    case DisplayTarget::OutputEncoding::Pq10:
      c.primaries = PL_COLOR_PRIM_BT_2020;
      c.transfer = PL_COLOR_TRC_PQ;
      c.hdr.max_luma = peak_known ? display_peak : 1000.0F;
      break;
    case DisplayTarget::OutputEncoding::Hlg10:
      c.primaries = PL_COLOR_PRIM_BT_2020;
      c.transfer = PL_COLOR_TRC_HLG;
      c.hdr.max_luma = 1000.0F;
      break;
  }
  return c;
}

int target_color_depth(DisplayTarget::OutputEncoding encoding) {
  switch (encoding) {
    case DisplayTarget::OutputEncoding::ScRgbLinear16F:
      return 16;
    case DisplayTarget::OutputEncoding::Pq10:
    case DisplayTarget::OutputEncoding::Hlg10:
      return 10;
    case DisplayTarget::OutputEncoding::Srgb8:
      break;
  }
  return 8;
}

bool is_float_encoding(DisplayTarget::OutputEncoding encoding) {
  return encoding == DisplayTarget::OutputEncoding::ScRgbLinear16F;
}

pl_rect2df target_rect(const pl_rect2df& source, const ViewState& view, int width, int height) {
  // §10.2.3 forward mapping through the shared view transform (WI-1.409): every edge is snapped to a whole device pixel
  // at zoom >= 1, the same rounding sample_at_device() inverts.
  const ViewportSize vp{width, height};
  const Point a = image_to_device(view, vp, static_cast<double>(source.x0), static_cast<double>(source.y0));
  const Point b = image_to_device(view, vp, static_cast<double>(source.x1), static_cast<double>(source.y1));
  return pl_rect2df{static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(b.x), static_cast<float>(b.y)};
}

float background_in_encoding(float srgb, DisplayTarget::OutputEncoding encoding, float sdr_white_nits) {
  // SDR white as the picture's mapping has it (PL_COLOR_SDR_WHITE, 203 cd/m²) when the target gives none: a NaN or
  // non-positive DisplayTarget::sdr_white_nits (e.g. DisplayCaps' "relative") must not make the clear colour NaN.
  if (!std::isfinite(sdr_white_nits) || sdr_white_nits <= 0.0F) {
    sdr_white_nits = 203.0F;
  }
  const double c = std::clamp(static_cast<double>(srgb), 0.0, 1.0);
  const double linear = c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);  // IEC 61966-2-1
  switch (encoding) {
    case DisplayTarget::OutputEncoding::Srgb8:
      return srgb;
    case DisplayTarget::OutputEncoding::ScRgbLinear16F:
      return static_cast<float>(linear);
    case DisplayTarget::OutputEncoding::Pq10: {
      // ST 2084 inverse EOTF (§10.7.2 constants).
      constexpr double m1 = 2610.0 / 16384.0;
      constexpr double m2 = 2523.0 / 4096.0 * 128.0;
      constexpr double c1 = 3424.0 / 4096.0;
      constexpr double c2 = 2413.0 / 4096.0 * 32.0;
      constexpr double c3 = 2392.0 / 4096.0 * 32.0;
      const double y = std::clamp(linear * static_cast<double>(sdr_white_nits) / 10000.0, 0.0, 1.0);
      const double ym = std::pow(y, m1);
      return static_cast<float>(std::pow((c1 + (c2 * ym)) / (1.0 + (c3 * ym)), m2));
    }
    case DisplayTarget::OutputEncoding::Hlg10: {
      // Display light of a 1000 cd/m² HLG display -> scene light (inverse OOTF, gamma 1.2) -> OETF (BT.2100).
      const double scene =
          std::pow(std::clamp(linear * static_cast<double>(sdr_white_nits) / 1000.0, 0.0, 1.0), 1.0 / 1.2);
      constexpr double a = 0.17883277;
      constexpr double b = 1.0 - (4.0 * a);
      const double hc = 0.5 - (a * std::log(4.0 * a));
      return static_cast<float>(scene <= 1.0 / 12.0 ? std::sqrt(3.0 * scene) : (a * std::log((12.0 * scene) - b)) + hc);
    }
  }
  return srgb;
}

void RenderParamSet::build(const ViewState& view, DisplayTarget::OutputEncoding encoding,
                           const struct pl_color_space& source, struct pl_frame& target) {
  params_ = pl_render_default_params;

  // §10.3.1 filters: nearest-neighbour from 1:1 upwards (pixel-exact inspection), the ViewState downscaler below.
  const double zoom = view.zoom > 0.0 ? view.zoom : 1.0;
  params_.upscaler = zoom_filter(zoom) == ZoomFilter::Nearest ? &pl_filter_nearest : &pl_filter_bilinear;
  params_.downscaler = downscale_filter(view.downscale);
  params_.plane_upscaler = view.chroma_upscale == ChromaUpscale::Nearest ? &pl_filter_nearest : &pl_filter_bilinear;
  params_.skip_anti_aliasing = zoom >= 1.0;
  params_.antiringing_strength = 0.0F;
  // The surface clears the target to background_rgba first; libplacebo must not clear the border again.
#if PL_API_VER >= 346
  params_.border = PL_CLEAR_SKIP;
#else
  params_.skip_target_clearing = true;
#endif

  // §10.3.2 target frame.
  target.repr = pl_color_repr_rgb;
  target.repr.bits.color_depth = target_color_depth(encoding);
  // libplacebo infers sample_depth from the texture only for UNORM formats; left 0 on a float target,
  // pl_color_repr_normalize defaults it to 8 and scales the output by (2^16 - 1) / (2^8 - 1) = 257. A float target
  // holds normalised values directly, so sample and colour depth must match.
  if (is_float_encoding(encoding)) {
    target.repr.bits.sample_depth = target.repr.bits.color_depth;
  }
  if (view.target_peak_override > 0.0F) {
    target.color.hdr.max_luma = view.target_peak_override;
  }

  // §10.3.4 tone and gamut mapping.
  cmap_ = pl_color_map_default_params;
  cmap_.metadata = PL_HDR_METADATA_ANY;
  cmap_.contrast_recovery = 0.0F;
  // R-TM-1 (#1985): no peak detection in any mode, so a frame draws the same whatever was shown before it.
  params_.peak_detect_params = nullptr;
  switch (view.tone_map) {
    case ToneMap::Auto:
      cmap_.tone_mapping_function = &pl_tone_map_spline;
      cmap_.contrast_recovery = 0.3F;  // per frame, from this frame alone
      break;
    case ToneMap::BT2390:
      cmap_.tone_mapping_function = &pl_tone_map_bt2390;
      break;
    case ToneMap::BT2446A:
      cmap_.tone_mapping_function = &pl_tone_map_bt2446a;
      break;
    case ToneMap::Spline:
      cmap_.tone_mapping_function = &pl_tone_map_spline;
      break;
    case ToneMap::Clip:
      cmap_.tone_mapping_function = &pl_tone_map_clip;
      target.color.hdr.max_luma = view.clip_nits;
      break;
    case ToneMap::None:
      cmap_.tone_mapping_function = &pl_tone_map_clip;
      target.color.hdr.max_luma = source_peak(source);
      break;
  }
  // The gamut-clip overlay is not pl_gamut_map_highlight (whose output depends on the target gamut) but its own
  // target-independent pass (§10.7.8, WI-4.453, render/src/measure/false_color.cpp), so it leaves gamut_map alone.
  // SPEC-ASSUMPTION(#490): §10.7.8 wins over the §10.3.4 sentence that names Highlight as the overlay.
  cmap_.gamut_mapping = gamut_function(view.gamut_map);
  params_.color_map_params = &cmap_;

  // §10.3.5 dithering: blue noise at the target depth; never for float targets or with ViewState.dither off.
  if (view.dither && !is_float_encoding(encoding)) {
    dither_ = pl_dither_default_params;
    dither_.method = PL_DITHER_BLUE_NOISE;
    dither_.lut_size = 6;
    dither_.temporal = false;
    params_.dither_params = &dither_;
  } else {
    params_.dither_params = nullptr;
  }
}

std::string contrast_recovery_unavailable(pl_gpu gpu, bool renderer_disabled) {
  if (gpu == nullptr) {
    return {};
  }
  if (renderer_disabled) {
    return "libplacebo turned it off after an error in its pass";
  }
  struct Candidate {
    enum pl_fmt_type type;
    int depth;
  };
  for (const Candidate c : {Candidate{PL_FMT_FLOAT, 16}, Candidate{PL_FMT_UNORM, 16}, Candidate{PL_FMT_SNORM, 16},
                            Candidate{PL_FMT_UNORM, 8}}) {
    if (pl_find_fmt(gpu, c.type, 4, c.depth, 0,
                    static_cast<enum pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE)) != nullptr) {
      return {};
    }
  }
  return "no renderable and sampleable RGBA texture format for its intermediate passes";
}

}  // namespace ovt::render::detail
