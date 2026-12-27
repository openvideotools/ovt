// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Overlay pass 11 of chapter 10 §10.5.6 (WI-2.433): block labels (§10.5.5) and sample-value text (R-ZOOM-3, §10.6.2),
// drawn from the SDF glyph atlas render/fonts/dejavu_sans_mono_sdf.h with render/src/shaders/sdf_text.glsl.
//
// Block labels are laid out on the CPU into a glyph instance texture pair (§10.5.1: RGBA32F {x, y, glyph_u, glyph_v}
// and RGBA8 {font px, colour index, 0, 0}, 6 vertices per glyph, vertex pulling). Sample values need the plane code
// values, which only the GPU holds (the surface keeps no Picture memory), so their vertex shader reads the plane
// textures itself and pulls one glyph slot per (sample, line, digit); slots past the value's last digit collapse to
// degenerate triangles. Internal to libovt-render.

#ifndef OVT_RENDER_SRC_OVERLAY_PASS_LABELS_H
#define OVT_RENDER_SRC_OVERLAY_PASS_LABELS_H

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <libplacebo/gpu.h>

#include "overlay/overlay_set_impl.h"
#include "overlay/pass_dialect.h"
#include "ovt/render/render_api.h"
#include "ovt/render/video_surface.h"

namespace ovt::render::detail {

// Device-space mapping of one overlay draw (§10.2.3): device = (image - pan) * zoom + viewport / 2.
struct LabelGeometry {
  float viewport_w = 0, viewport_h = 0;  // NOLINT(readability-isolate-declaration): drawable, device px
  float zoom = 1.0F;                     // device px per luma sample
  float pan_x = 0, pan_y = 0;            // NOLINT(readability-isolate-declaration): luma samples at the centre
  float dpr = 1.0F;
  std::array<float, 4> clip{};  // device-px rect of the drawn picture (x0, y0, x1, y1); nothing outside it
};

// One glyph quad (§10.5.1 Labels row): top-left of the glyph's atlas cell on screen and of its cell in the atlas.
struct GlyphInstance {
  float x = 0, y = 0;  // NOLINT(readability-isolate-declaration): device px
  float u = 0, v = 0;  // NOLINT(readability-isolate-declaration): atlas px
  uint8_t font_px = 0;
  uint8_t color_index = 0;  // §10.5.2 row
};

// Atlas glyph index of a code point: U+0020..U+007E, then the §10.5.1 extras; anything else draws as '?'.
OVT_RENDER_API int glyph_index(char32_t cp);

// Lays out `labels` for one draw (§10.5.5): nothing when a cell (4 luma samples) is smaller than `threshold` device
// px (OverlayConfig.label_zoom_threshold); otherwise each label centred in its block at font size
// clamp(cell_px / 2, 9, 18) x dpr, skipping blocks narrower than the threshold and labels outside the clip rect.
OVT_RENDER_API void layout_block_labels(const std::vector<BlockLabel>& labels, float threshold, const LabelGeometry& g,
                                        std::vector<GlyphInstance>& out);

// The picture the sample-value text reads (the slot's plane textures, LSB-aligned codes).
struct SamplePlanes {
  std::array<pl_tex, 3> tex{};  // Y, U, V; U and V null for 4:0:0
  int width = 0, height = 0;    // NOLINT(readability-isolate-declaration): coded luma size
  int sub_x = 1, sub_y = 1;     // NOLINT(readability-isolate-declaration): chroma subsampling
  int bit_depth = 8;
};

// What R-ZOOM-3 draws for a view: which plane, on which grid, how many lines and slots.
struct SampleTextPlan {
  bool draw = false;
  int plane = 0;                   // 0 Y, 1 U, 2 V; -1 = three lines Y/U/V (mode 0, zoom >= 48)
  int grid_x = 1, grid_y = 1;      // NOLINT(readability-isolate-declaration): luma samples per text cell
  int origin_x = 0, origin_y = 0;  // NOLINT(readability-isolate-declaration): first visible cell
  int count_x = 0, count_y = 0;    // NOLINT(readability-isolate-declaration): visible cells
  int lines = 1;
  int max_digits = 3;  // decimal digits of the largest code
  float font_px = 0;   // device px
};
OVT_RENDER_API SampleTextPlan plan_sample_text(const ViewState& view, const LabelGeometry& g, const SamplePlanes& p);

class LabelPasses {
 public:
  LabelPasses() = default;
  LabelPasses(const LabelPasses&) = delete;
  LabelPasses& operator=(const LabelPasses&) = delete;
  LabelPasses(LabelPasses&&) = delete;
  LabelPasses& operator=(LabelPasses&&) = delete;
  ~LabelPasses() = default;  // destroy() must have run (the resources belong to a pl_gpu)

  // Blends the glyphs over `target` ("over" into the premultiplied layer). `palette` is the §10.5.2 palette texture.
  bool draw_labels(pl_gpu gpu, pl_tex target, const std::vector<GlyphInstance>& glyphs, pl_tex palette,
                   const LabelGeometry& g, std::string& err);
  bool draw_samples(pl_gpu gpu, pl_tex target, const SampleTextPlan& plan, const SamplePlanes& planes,
                    const LabelGeometry& g, std::string& err);
  void destroy(pl_gpu gpu);

 private:
  bool ensure_atlas(pl_gpu gpu, std::string& err);
  bool ensure_corners(pl_gpu gpu, size_t vertices, std::string& err);
  void set_vertices(struct pl_pass_run_params& run) const;  // corners_, or corner_data_ on GL

  pl_tex atlas_ = nullptr;
  pl_tex glyph_pos_ = nullptr;   // RGBA32F (RGBA16UI pairs on GL, PassDialect::wide_sampler)
  pl_tex glyph_attr_ = nullptr;  // RGBA8
  pl_buf corners_ = nullptr;     // float corner index 0..5 per vertex, grown on demand
  size_t corner_capacity_ = 0;
  std::vector<float> corner_data_;   // GL: the corners streamed as vertex_data (no pl_buf there, #1530)
  std::array<pl_pass, 2> passes_{};  // labels, samples
  std::array<PassDialect, 2> dialects_{};
};

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_OVERLAY_PASS_LABELS_H
