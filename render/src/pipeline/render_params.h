// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ViewState -> pl_render_params and the target pl_frame (chapter 10 §10.3.1, §10.3.2, §10.3.4, §10.3.5; WI-1.403).

#ifndef OVT_RENDER_SRC_PIPELINE_RENDER_PARAMS_H
#define OVT_RENDER_SRC_PIPELINE_RENDER_PARAMS_H

#include <libplacebo/colorspace.h>
#include <libplacebo/gpu.h>
#include <libplacebo/renderer.h>

#include <string>

#include "ovt/render/render_api.h"
#include "ovt/render/video_surface.h"

namespace ovt::render::detail {

// The §10.3.2 row a target renders to: an offscreen target by its format (Rgba8Srgb -> Srgb8, Rgba16F ->
// ScRgbLinear16F, Rgb10A2 -> Pq10), a native target by DisplayTarget.encoding.
OVT_RENDER_API DisplayTarget::OutputEncoding target_encoding(const DisplayTarget& target);

// §10.3.2 target colour space of `encoding` before any ViewState override (primaries, transfer, hdr.max_luma).
OVT_RENDER_API struct pl_color_space target_color(const DisplayTarget& target, DisplayTarget::OutputEncoding encoding);

// §10.3.2 target.repr.bits.color_depth: 8, 16 (float), 10, 10.
OVT_RENDER_API int target_color_depth(DisplayTarget::OutputEncoding encoding);

// True for the float encoding, which never dithers (§10.3.5; libplacebo asserts on dither_params for float targets).
OVT_RENDER_API bool is_float_encoding(DisplayTarget::OutputEncoding encoding);

// §10.2.3 viewport mapping of the source rectangle: device = (image - pan) * zoom + viewport / 2.
OVT_RENDER_API pl_rect2df target_rect(const pl_rect2df& source, const ViewState& view, int width, int height);

// Spec rc126 (#1505): FR-GUI-025, §10.2.3 (WI-1.472b): an sRGB background value (0..1, relative to SDR white) in
// `encoding`, so a grey keeps its luminance relative to SDR white on HDR outputs: Srgb8 as is; ScRgbLinear16F linear
// (1.0 = SDR white); Pq10 the ST 2084 code of value x sdr_white_nits; Hlg10 the BT.2100 HLG signal of a 1000 cd/m²
// display (inverse OOTF with system gamma 1.2, so 203 cd/m² reads 0.75, BT.2408). Alpha is not converted. A NaN or
// non-positive sdr_white_nits falls back to 203 cd/m² (PL_COLOR_SDR_WHITE), the SDR white of the picture's own mapping.
OVT_RENDER_API float background_in_encoding(float srgb, DisplayTarget::OutputEncoding encoding, float sdr_white_nits);

// The checkerboard's two tile colours (sRGB) and its tile size in device pixels.
inline constexpr float kCheckerDarkSrgb = 0x66 / 255.0F;
inline constexpr float kCheckerLightSrgb = 0x99 / 255.0F;
inline constexpr int kCheckerTileDp = 16;

// One render's parameters. pl_render_params points at the other members, so the set is neither copied nor moved:
// build() fills it in place for the render that follows.
class OVT_RENDER_API RenderParamSet {
 public:
  RenderParamSet() = default;
  RenderParamSet(const RenderParamSet&) = delete;
  RenderParamSet& operator=(const RenderParamSet&) = delete;
  RenderParamSet(RenderParamSet&&) = delete;
  RenderParamSet& operator=(RenderParamSet&&) = delete;
  ~RenderParamSet() = default;

  // Fills params from `view` (§10.3.1 filters, §10.3.4 tone and gamut mapping, §10.3.5 dithering) and adjusts
  // target.color.hdr.max_luma for target_peak_override, ToneMap::Clip and ToneMap::None. `source` is the image's
  // colour space. Peak detection is never on, in any mode (R-TM-1, FR-PLN-101, #1985).
  void build(const ViewState& view, DisplayTarget::OutputEncoding encoding, const struct pl_color_space& source,
             struct pl_frame& target);

  [[nodiscard]] const struct pl_render_params& params() const { return params_; }

 private:
  struct pl_render_params params_ = {};
  struct pl_color_map_params cmap_ = {};
  struct pl_dither_params dither_ = {};
};

// §10.3.4 (#1985, Reviewer D): why ToneMap::Auto's contrast recovery cannot apply on `gpu`, empty when it can.
// libplacebo draws it only with a renderable RGBA texture format for its intermediate passes (its FBO formats: 16-bit
// float, 16-bit (s)norm or 8-bit unorm, renderable and sampleable), and not after it turned the pass off on an error
// (`renderer_disabled`, PL_RENDER_ERR_CONTRAST_RECOVERY). Without it, Auto still draws, only without the local
// contrast boost. A null gpu has no reason.
OVT_RENDER_API std::string contrast_recovery_unavailable(pl_gpu gpu, bool renderer_disabled);

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_PIPELINE_RENDER_PARAMS_H
