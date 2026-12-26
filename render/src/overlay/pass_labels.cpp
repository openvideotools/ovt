// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Overlay pass 11: block labels and sample-value text from the SDF glyph atlas (chapter 10 §10.5.1, §10.5.5, §10.5.6,
// §10.6.2 R-ZOOM-3; WI-2.433 steps 2-5).

#include "overlay/pass_labels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <libplacebo/gpu.h>

#include "fonts/dejavu_sans_mono_sdf.h"
#include "overlay/pass_dialect.h"
#include "shaders/sdf_text_glsl.h"

namespace ovt::render::detail {
namespace {

namespace font = ovt::render::fonts;

constexpr int kLineHeight = font::kSdfAscent + font::kSdfDescent;
constexpr int kSampleSlots = 5;           // must match kSlots of sdf_text.glsl
constexpr int kGlyphTexWidth = 1024;      // instance texels per row
constexpr float kSampleTextZoom = 24.0F;  // R-ZOOM-3
constexpr float kThreeLineZoom = 48.0F;

// Constants of both text passes (the block `pc` of kFields; order and offsets follow std430).
struct LabelPassConstants {
  std::array<float, 4> clip{};
  std::array<float, 2> viewport{};
  std::array<float, 2> pan{};
  float zoom = 1.0F;
  float dpr = 1.0F;
  float code_scale = 255.0F;  // texel -> code value (r8: 255, r16 LSB-aligned: 65535)
  float max_code = 255.0F;    // (1 << bit_depth) - 1
  float font_px = 0;
  int32_t glyph_cols = kGlyphTexWidth;
  std::array<int32_t, 2> origin{};
  std::array<int32_t, 2> count{};
  std::array<int32_t, 2> grid{1, 1};
  std::array<int32_t, 2> sub{1, 1};
  std::array<int32_t, 2> picture{};
  int32_t plane = 0;
  int32_t lines = 1;
};
static_assert(sizeof(LabelPassConstants) == 104, "must match the std430 layout of kFields");

// The constants block `pc` of both text passes; one source for both dialects (pass_dialect.h, #1530).
constexpr std::array<ConstantField, 16> kFields = {{
    {"clip", PL_VAR_FLOAT, 4, offsetof(LabelPassConstants, clip)},
    {"viewport", PL_VAR_FLOAT, 2, offsetof(LabelPassConstants, viewport)},
    {"pan", PL_VAR_FLOAT, 2, offsetof(LabelPassConstants, pan)},
    {"zoom", PL_VAR_FLOAT, 1, offsetof(LabelPassConstants, zoom)},
    {"dpr", PL_VAR_FLOAT, 1, offsetof(LabelPassConstants, dpr)},
    {"code_scale", PL_VAR_FLOAT, 1, offsetof(LabelPassConstants, code_scale)},
    {"max_code", PL_VAR_FLOAT, 1, offsetof(LabelPassConstants, max_code)},
    {"font_px", PL_VAR_FLOAT, 1, offsetof(LabelPassConstants, font_px)},
    {"glyph_cols", PL_VAR_SINT, 1, offsetof(LabelPassConstants, glyph_cols)},
    {"origin", PL_VAR_SINT, 2, offsetof(LabelPassConstants, origin)},
    {"count", PL_VAR_SINT, 2, offsetof(LabelPassConstants, count)},
    {"grid", PL_VAR_SINT, 2, offsetof(LabelPassConstants, grid)},
    {"sub", PL_VAR_SINT, 2, offsetof(LabelPassConstants, sub)},
    {"picture", PL_VAR_SINT, 2, offsetof(LabelPassConstants, picture)},
    {"plane", PL_VAR_SINT, 1, offsetof(LabelPassConstants, plane)},
    {"lines", PL_VAR_SINT, 1, offsetof(LabelPassConstants, lines)},
}};

enum class TextPass : uint8_t { Labels, Samples };

// The name in a sampler declaration ("sampler2D atlas" -> "atlas"): the pl_desc name, which GL binds by.
const char* sampler_name(const char* decl) {
  const std::string_view d(decl);
  return decl + d.rfind(' ') + 1;  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

// Sampler declarations, binding = index. Binding 0 (the atlas) is the only one the fragment stage reads.
std::array<const char*, 4> samplers_of(TextPass pass) {
  if (pass == TextPass::Labels) {
    return {"sampler2D atlas", "sampler2D glyph_pos", "sampler2D glyph_attr", "sampler2D palette"};
  }
  return {"sampler2D atlas", "sampler2D plane_y", "sampler2D plane_u", "sampler2D plane_v"};
}

std::string stage_source(const PassDialect& dialect, TextPass pass, const char* stage) {
  std::string src = dialect.header(kFields);
  src += std::string("#define ") + stage + "\n";
  const std::array<std::pair<const char*, int>, 9> constants = {{{"OVT_CELL_W", font::kSdfCellW},
                                                                 {"OVT_CELL_H", font::kSdfCellH},
                                                                 {"OVT_COLUMNS", font::kSdfColumns},
                                                                 {"OVT_ATLAS_W", font::kSdfAtlasWidth},
                                                                 {"OVT_ATLAS_H", font::kSdfAtlasHeight},
                                                                 {"OVT_FONT_PX", font::kSdfFontPx},
                                                                 {"OVT_SPREAD", font::kSdfSpread},
                                                                 {"OVT_ADVANCE", font::kSdfAdvance},
                                                                 {"OVT_LINE_H", kLineHeight}}};
  for (const auto& [name, value] : constants) {
    src += std::string("#define ") + name + " " + std::to_string(value) + "\n";
  }
  const auto samplers = samplers_of(pass);
  for (size_t i = 0; i < samplers.size(); ++i) {
    if (pass == TextPass::Labels && i == 1) {
      src += dialect.wide_sampler(1, "glyph_pos", "ovt_glyph_pos", true);  // RGBA32F, or RGBA16UI pairs on GL
    } else {
      src += dialect.sampler(static_cast<int>(i), samplers.at(i));
    }
  }
  src += shaders::kSdf_text;
  return src;
}

pl_pass create_pass(pl_gpu gpu, PassDialect& dialect, TextPass pass, pl_fmt target_format, std::string& err) {
  if (!PassDialect::of(gpu, dialect, err)) {
    return nullptr;
  }
  if (dialect.vulkan() && gpu->limits.max_pushc_size < sizeof(LabelPassConstants)) {
    err = "the label pass needs " + std::to_string(sizeof(LabelPassConstants)) + " bytes of push constants";
    return nullptr;
  }
  pl_fmt vertex_fmt = pl_find_vertex_fmt(gpu, PL_FMT_FLOAT, 1);
  if (vertex_fmt == nullptr) {
    err = "no float vertex format";
    return nullptr;
  }
  const std::string vertex = stage_source(dialect, pass, pass == TextPass::Labels ? "OVT_LABEL_VS" : "OVT_SAMPLE_VS");
  const std::string fragment = stage_source(dialect, pass, "OVT_SDF_FS");
  const auto samplers = samplers_of(pass);
  std::array<struct pl_desc, 4> descs{};
  for (size_t i = 0; i < descs.size(); ++i) {
    descs.at(i).name = sampler_name(samplers.at(i));
    descs.at(i).type = PL_DESC_SAMPLED_TEX;
    descs.at(i).binding = static_cast<int>(i);
  }
  struct pl_vertex_attrib attrib = {};
  attrib.name = "corner";
  attrib.fmt = vertex_fmt;
  attrib.location = 0;

  // Straight-alpha fragments "over" the premultiplied layer, as the cell passes (pass_fill.cpp).
  struct pl_blend_params blend = {};
  blend.src_rgb = PL_BLEND_SRC_ALPHA;
  blend.dst_rgb = PL_BLEND_ONE_MINUS_SRC_ALPHA;
  blend.src_alpha = PL_BLEND_ONE;
  blend.dst_alpha = PL_BLEND_ONE_MINUS_SRC_ALPHA;

  struct pl_pass_params params = {};
  params.type = PL_PASS_RASTER;
  params.descriptors = descs.data();
  params.num_descriptors = static_cast<int>(descs.size());
  dialect.set_constants(params, kFields, sizeof(LabelPassConstants));
  params.glsl_shader = fragment.c_str();
  params.vertex_type = PL_PRIM_TRIANGLE_LIST;
  params.vertex_attribs = &attrib;
  params.num_vertex_attribs = 1;
  params.vertex_stride = sizeof(float);
  params.vertex_shader = vertex.c_str();
  params.target_format = target_format;
  params.blend_params = &blend;
  params.load_target = true;
  pl_pass p = pl_pass_create(gpu, &params);
  if (p == nullptr) {
    err = "pl_pass_create failed for the label pass";
  }
  return p;
}

LabelPassConstants base_constants(const LabelGeometry& g) {
  LabelPassConstants pc;
  pc.clip = g.clip;
  pc.viewport = {g.viewport_w, g.viewport_h};
  pc.pan = {g.pan_x, g.pan_y};
  pc.zoom = g.zoom;
  pc.dpr = g.dpr > 0.0F ? g.dpr : 1.0F;
  return pc;
}

bool ensure_tex(pl_gpu gpu, pl_tex& tex, const char* fmt_name, int w, int h, std::string& err) {
  if (tex != nullptr && tex->params.w == w && tex->params.h >= h) {
    return true;
  }
  pl_fmt fmt = pl_find_named_fmt(gpu, fmt_name);
  if (fmt == nullptr || (fmt->caps & PL_FMT_CAP_SAMPLEABLE) == 0) {
    err = std::string("label texture format ") + fmt_name + " is not sampleable";
    return false;
  }
  struct pl_tex_params params = {};
  params.w = w;
  params.h = h;
  params.format = fmt;
  params.sampleable = true;
  params.host_writable = true;
  if (!pl_tex_recreate(gpu, &tex, &params)) {
    err = std::string("pl_tex_recreate failed for a label ") + fmt_name + " texture";
    return false;
  }
  return true;
}

// Decodes one UTF-8 code point at `i` (advancing it); malformed input yields U+FFFD.
char32_t next_code_point(std::string_view s, size_t& i) {
  const auto b0 = static_cast<unsigned char>(s[i++]);
  if (b0 < 0x80U) {
    return b0;
  }
  const int extra = (b0 & 0xE0U) == 0xC0U ? 1 : (b0 & 0xF0U) == 0xE0U ? 2 : (b0 & 0xF8U) == 0xF0U ? 3 : -1;
  if (extra < 0 || i + static_cast<size_t>(extra) > s.size()) {
    return 0xFFFD;
  }
  char32_t cp = b0 & (0x3FU >> static_cast<unsigned>(extra));
  for (int k = 0; k < extra; ++k) {
    cp = (cp << 6U) | (static_cast<unsigned char>(s[i++]) & 0x3FU);
  }
  return cp;
}

int digits_of(uint32_t v) {
  int n = 1;
  while (v >= 10) {
    v /= 10;
    ++n;
  }
  return n;
}

}  // namespace

int glyph_index(char32_t cp) {
  if (cp >= 0x20 && cp <= 0x7E) {
    return static_cast<int>(cp - 0x20);
  }
  for (size_t i = 0; i < font::kSdfExtraGlyphs.size(); ++i) {
    if (font::kSdfExtraGlyphs.at(i) == cp) {
      return 95 + static_cast<int>(i);
    }
  }
  return '?' - 0x20;
}

void layout_block_labels(const std::vector<BlockLabel>& labels, float threshold, const LabelGeometry& g,
                         std::vector<GlyphInstance>& out) {
  out.clear();
  const float cell_px = 4.0F * g.zoom;
  if (labels.empty() || cell_px < threshold) {
    return;
  }
  const float dpr = g.dpr > 0.0F ? g.dpr : 1.0F;
  const float font_px = std::clamp(cell_px / 2.0F, 9.0F, 18.0F) * dpr;
  const float scale = font_px / static_cast<float>(font::kSdfFontPx);
  const float advance = static_cast<float>(font::kSdfAdvance) * scale;
  const float line_h = static_cast<float>(kLineHeight) * scale;
  const float pad = static_cast<float>(font::kSdfSpread) * scale;
  for (const BlockLabel& label : labels) {
    if (label.min_side * g.zoom < threshold) {
      continue;
    }
    // Lines and their widths in glyphs.
    std::vector<std::vector<int>> lines(1);
    for (size_t i = 0; i < label.text.size();) {
      const char32_t cp = next_code_point(label.text, i);
      if (cp == U'\n') {
        lines.emplace_back();
      } else {
        lines.back().push_back(glyph_index(cp));
      }
    }
    size_t widest = 0;
    for (const auto& l : lines) {
      widest = std::max(widest, l.size());
    }
    const float cx = ((label.cx - g.pan_x) * g.zoom) + (g.viewport_w / 2.0F);
    const float cy = ((label.cy - g.pan_y) * g.zoom) + (g.viewport_h / 2.0F);
    const float w = static_cast<float>(widest) * advance;
    const float h = static_cast<float>(lines.size()) * line_h;
    if (cx + (w / 2.0F) < g.clip[0] || cx - (w / 2.0F) >= g.clip[2] || cy + (h / 2.0F) < g.clip[1] ||
        cy - (h / 2.0F) >= g.clip[3]) {
      continue;
    }
    for (size_t li = 0; li < lines.size(); ++li) {
      const float line_w = static_cast<float>(lines[li].size()) * advance;
      const float top = cy - (h / 2.0F) + (static_cast<float>(li) * line_h);
      for (size_t k = 0; k < lines[li].size(); ++k) {
        const int glyph = lines[li][k];
        GlyphInstance gi;
        gi.x = cx - (line_w / 2.0F) + (static_cast<float>(k) * advance) - pad;
        gi.y = top - pad;
        const int col = glyph % font::kSdfColumns;
        const int row = glyph / font::kSdfColumns;
        gi.u = static_cast<float>(col * font::kSdfCellW);
        gi.v = static_cast<float>(row * font::kSdfCellH);
        gi.font_px = static_cast<uint8_t>(std::lround(std::min(font_px, 255.0F)));
        gi.color_index = 19;  // §10.5.2 label text
        out.push_back(gi);
      }
    }
  }
}

SampleTextPlan plan_sample_text(const ViewState& view, const LabelGeometry& g, const SamplePlanes& p) {
  SampleTextPlan plan;
  if (!view.show_sample_values || g.zoom < kSampleTextZoom || p.tex[0] == nullptr || p.width <= 0 || p.height <= 0 ||
      view.plane_mode < 0 || view.plane_mode > 4) {
    return plan;
  }
  const bool chroma = p.tex[1] != nullptr && p.tex[2] != nullptr;
  if ((view.plane_mode == 2 || view.plane_mode == 3) && !chroma) {
    return plan;
  }
  if (view.plane_mode == 2 || view.plane_mode == 3) {
    plan.plane = view.plane_mode - 1;
    plan.grid_x = p.sub_x;
    plan.grid_y = p.sub_y;
  } else if (view.plane_mode == 0 && g.zoom >= kThreeLineZoom && chroma) {
    plan.plane = -1;
    plan.lines = 3;
  }
  // Visible text cells: the drawable mapped back to luma samples, clipped to the picture.
  const float x0 = std::max(g.clip[0], 0.0F);
  const float y0 = std::max(g.clip[1], 0.0F);
  const float x1 = std::min(g.clip[2], g.viewport_w);
  const float y1 = std::min(g.clip[3], g.viewport_h);
  if (x1 <= x0 || y1 <= y0) {
    return plan;
  }
  const auto to_cell = [&](float device, float half, float pan, int grid) {
    return static_cast<int>(std::floor((((device - half) / g.zoom) + pan) / static_cast<float>(grid)));
  };
  const int cells_w = (p.width + plan.grid_x - 1) / plan.grid_x;
  const int cells_h = (p.height + plan.grid_y - 1) / plan.grid_y;
  plan.origin_x = std::clamp(to_cell(x0, g.viewport_w / 2.0F, g.pan_x, plan.grid_x), 0, cells_w);
  plan.origin_y = std::clamp(to_cell(y0, g.viewport_h / 2.0F, g.pan_y, plan.grid_y), 0, cells_h);
  const int end_x = std::clamp(to_cell(x1 - 0.001F, g.viewport_w / 2.0F, g.pan_x, plan.grid_x) + 1, 0, cells_w);
  const int end_y = std::clamp(to_cell(y1 - 0.001F, g.viewport_h / 2.0F, g.pan_y, plan.grid_y) + 1, 0, cells_h);
  plan.count_x = end_x - plan.origin_x;
  plan.count_y = end_y - plan.origin_y;
  if (plan.count_x <= 0 || plan.count_y <= 0) {
    return plan;
  }
  // SPEC-ASSUMPTION(#648): decimal only; R-ZOOM-3's OverlayConfig.hex_values is not in the public header.
  // The largest value must fit: 80 % of the text cell across and down, at most 18 px x dpr.
  plan.max_digits = digits_of((1U << static_cast<unsigned>(std::clamp(p.bit_depth, 1, 16))) - 1U);
  const float dpr = g.dpr > 0.0F ? g.dpr : 1.0F;
  const float box_w = g.zoom * static_cast<float>(plan.grid_x);
  const float box_h = g.zoom * static_cast<float>(plan.grid_y);
  const float by_width =
      0.8F * box_w * static_cast<float>(font::kSdfFontPx) / static_cast<float>(plan.max_digits * font::kSdfAdvance);
  const float by_height =
      0.8F * box_h * static_cast<float>(font::kSdfFontPx) / static_cast<float>(plan.lines * kLineHeight);
  plan.font_px = std::min({18.0F * dpr, by_width, by_height});
  plan.draw = true;
  return plan;
}

bool LabelPasses::ensure_atlas(pl_gpu gpu, std::string& err) {
  if (atlas_ != nullptr) {
    return true;
  }
  pl_fmt fmt = pl_find_named_fmt(gpu, "r8");
  constexpr auto kNeeded = static_cast<enum pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_LINEAR);
  if (fmt == nullptr || (fmt->caps & kNeeded) != kNeeded) {
    err = "the SDF atlas format r8 is not linearly sampleable";
    return false;
  }
  struct pl_tex_params params = {};
  params.w = font::kSdfAtlasWidth;
  params.h = font::kSdfAtlasHeight;
  params.format = fmt;
  params.sampleable = true;
  params.host_writable = true;
  params.initial_data = font::kSdfAtlas.data();
  atlas_ = pl_tex_create(gpu, &params);
  if (atlas_ == nullptr) {
    err = "pl_tex_create failed for the SDF atlas";
    return false;
  }
  return true;
}

bool LabelPasses::ensure_corners(pl_gpu gpu, size_t vertices, std::string& err) {
  const bool gl = !gpu->glsl.vulkan;
  if ((gl ? corner_data_.size() : (corners_ != nullptr ? corner_capacity_ : 0)) >= vertices) {
    return true;
  }
  size_t capacity = std::max<size_t>(corner_capacity_ * 2, size_t{6} * 4096);
  while (capacity < vertices) {
    capacity *= 2;
  }
  std::vector<float> data(capacity);
  for (size_t i = 0; i < capacity; ++i) {
    data[i] = static_cast<float>(i % 6);
  }
  if (gl) {
    // Streamed per draw as vertex_data: libplacebo's GLES backend creates no pl_buf (#1530).
    corner_data_ = std::move(data);
    corner_capacity_ = capacity;
    return true;
  }
  pl_buf_destroy(gpu, &corners_);
  corner_capacity_ = 0;
  struct pl_buf_params params = {};
  params.size = capacity * sizeof(float);
  params.drawable = true;
  params.initial_data = data.data();
  corners_ = pl_buf_create(gpu, &params);
  if (corners_ == nullptr) {
    err = "pl_buf_create failed for the label vertex buffer";
    return false;
  }
  corner_capacity_ = capacity;
  return true;
}

bool LabelPasses::draw_labels(pl_gpu gpu, pl_tex target, const std::vector<GlyphInstance>& glyphs, pl_tex palette,
                              const LabelGeometry& g, std::string& err) {
  if (glyphs.empty()) {
    return true;
  }
  const size_t n = glyphs.size();
  const int rows = static_cast<int>((n + kGlyphTexWidth - 1) / kGlyphTexWidth);
  // RGBA32F; on GL the same bytes as RGBA16UI twice as wide (PassDialect::wide_sampler, #1530).
  const bool vk = gpu->glsl.vulkan;
  if (!ensure_atlas(gpu, err) || !ensure_corners(gpu, n * 6, err) ||
      !ensure_tex(gpu, glyph_pos_, vk ? "rgba32f" : "rgba16u", kGlyphTexWidth * (vk ? 1 : 2), rows, err) ||
      !ensure_tex(gpu, glyph_attr_, "rgba8", kGlyphTexWidth, rows, err)) {
    return false;
  }
  const size_t texels = static_cast<size_t>(rows) * kGlyphTexWidth;
  std::vector<float> pos(texels * 4, 0.0F);
  std::vector<uint8_t> attr(texels * 4, 0);
  for (size_t i = 0; i < n; ++i) {
    pos[(i * 4) + 0] = glyphs[i].x;
    pos[(i * 4) + 1] = glyphs[i].y;
    pos[(i * 4) + 2] = glyphs[i].u;
    pos[(i * 4) + 3] = glyphs[i].v;
    attr[(i * 4) + 0] = glyphs[i].font_px;
    attr[(i * 4) + 1] = glyphs[i].color_index;
  }
  // The textures may be taller than this frame needs; only the first `rows` rows are read.
  struct pl_tex_transfer_params tp = {};
  tp.tex = glyph_pos_;
  tp.rc = {0, 0, 0, glyph_pos_->params.w, rows, 1};
  tp.row_pitch = size_t{kGlyphTexWidth} * 16;
  tp.ptr = pos.data();
  if (!pl_tex_upload(gpu, &tp)) {
    err = "pl_tex_upload failed for the glyph instances";
    return false;
  }
  tp.tex = glyph_attr_;
  tp.rc = {0, 0, 0, kGlyphTexWidth, rows, 1};
  tp.row_pitch = size_t{kGlyphTexWidth} * 4;
  tp.ptr = attr.data();
  if (!pl_tex_upload(gpu, &tp)) {
    err = "pl_tex_upload failed for the glyph attributes";
    return false;
  }
  pl_pass& p = passes_.at(0);
  if (p == nullptr) {
    p = create_pass(gpu, dialects_.at(0), TextPass::Labels, target->params.format, err);
    if (p == nullptr) {
      return false;
    }
  }
  std::array<struct pl_desc_binding, 4> bindings{};
  const std::array<pl_tex, 4> textures = {atlas_, glyph_pos_, glyph_attr_, palette};
  for (size_t i = 0; i < bindings.size(); ++i) {
    bindings.at(i).object = textures.at(i);
    bindings.at(i).address_mode = PL_TEX_ADDRESS_CLAMP;
    bindings.at(i).sample_mode = i == 0 ? PL_TEX_SAMPLE_LINEAR : PL_TEX_SAMPLE_NEAREST;
  }
  LabelPassConstants pc = base_constants(g);
  struct pl_pass_run_params run = {};
  run.pass = p;
  run.desc_bindings = bindings.data();
  dialects_.at(0).bind_constants(run, &pc);
  run.target = target;
  set_vertices(run);
  run.vertex_count = static_cast<int>(n * 6);
  pl_pass_run(gpu, &run);
  return true;
}

bool LabelPasses::draw_samples(pl_gpu gpu, pl_tex target, const SampleTextPlan& plan, const SamplePlanes& planes,
                               const LabelGeometry& g, std::string& err) {
  if (!plan.draw) {
    return true;
  }
  const size_t vertices = static_cast<size_t>(plan.count_x) * static_cast<size_t>(plan.count_y) *
                          static_cast<size_t>(plan.lines) * kSampleSlots * 6;
  if (!ensure_atlas(gpu, err) || !ensure_corners(gpu, vertices, err)) {
    return false;
  }
  pl_pass& p = passes_.at(1);
  if (p == nullptr) {
    p = create_pass(gpu, dialects_.at(1), TextPass::Samples, target->params.format, err);
    if (p == nullptr) {
      return false;
    }
  }
  const std::array<pl_tex, 4> textures = {atlas_, planes.tex[0],
                                          planes.tex[1] != nullptr ? planes.tex[1] : planes.tex[0],
                                          planes.tex[2] != nullptr ? planes.tex[2] : planes.tex[0]};
  std::array<struct pl_desc_binding, 4> bindings{};
  for (size_t i = 0; i < bindings.size(); ++i) {
    bindings.at(i).object = textures.at(i);
    bindings.at(i).address_mode = PL_TEX_ADDRESS_CLAMP;
    bindings.at(i).sample_mode = i == 0 ? PL_TEX_SAMPLE_LINEAR : PL_TEX_SAMPLE_NEAREST;
  }
  LabelPassConstants pc = base_constants(g);
  pc.code_scale = planes.tex[0]->params.format->component_depth[0] > 8 ? 65535.0F : 255.0F;
  pc.max_code = static_cast<float>((1U << static_cast<unsigned>(std::clamp(planes.bit_depth, 1, 16))) - 1U);
  pc.font_px = plan.font_px;
  pc.origin = {plan.origin_x, plan.origin_y};
  pc.count = {plan.count_x, plan.count_y};
  pc.grid = {plan.grid_x, plan.grid_y};
  pc.sub = {planes.sub_x, planes.sub_y};
  pc.picture = {planes.width, planes.height};
  pc.plane = plan.plane;
  pc.lines = plan.lines;
  struct pl_pass_run_params run = {};
  run.pass = p;
  run.desc_bindings = bindings.data();
  dialects_.at(1).bind_constants(run, &pc);
  run.target = target;
  set_vertices(run);
  run.vertex_count = static_cast<int>(vertices);
  pl_pass_run(gpu, &run);
  return true;
}

void LabelPasses::set_vertices(struct pl_pass_run_params& run) const {
  if (corners_ != nullptr) {
    run.vertex_buf = corners_;
  } else {
    run.vertex_data = corner_data_.data();
  }
}

void LabelPasses::destroy(pl_gpu gpu) {
  for (pl_pass& p : passes_) {
    pl_pass_destroy(gpu, &p);
  }
  pl_tex_destroy(gpu, &atlas_);
  pl_tex_destroy(gpu, &glyph_pos_);
  pl_tex_destroy(gpu, &glyph_attr_);
  pl_buf_destroy(gpu, &corners_);
  corner_data_.clear();
  corner_capacity_ = 0;
}

}  // namespace ovt::render::detail
