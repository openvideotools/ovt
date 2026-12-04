// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// SDF text of overlay pass 11 (chapter 10 §10.5.1, §10.5.5, §10.6.2 R-ZOOM-3; WI-2.433 steps 3-5). One file, three
// stages: render/src/overlay/pass_labels.cpp prepends `#version 450`, one of OVT_LABEL_VS / OVT_SAMPLE_VS / OVT_SDF_FS,
// the atlas constants (OVT_CELL_W, OVT_CELL_H, OVT_COLUMNS, OVT_ATLAS_W, OVT_ATLAS_H, OVT_FONT_PX, OVT_SPREAD,
// OVT_ADVANCE, OVT_LINE_H), the sampler declarations and the push constant block `pc`. GLSL 4.50 for libplacebo's
// Vulkan backend; nothing here needs more than GLSL 3.30 / ES 3.00 apart from gl_VertexIndex.

#if defined(OVT_LABEL_VS) || defined(OVT_SAMPLE_VS)

layout(location = 0) in float corner;
layout(location = 0) flat out vec4 v_glyph;  // top-left of the glyph's cell on screen (device px), cell origin (atlas px)
layout(location = 1) flat out vec4 v_fill;
layout(location = 2) flat out vec4 v_outline;
layout(location = 3) flat out float v_scale;

// Two triangles per glyph: corners (0,0) (1,0) (0,1) (0,1) (1,0) (1,1) of the glyph's atlas cell.
vec2 corner_offset(int c) {
  return vec2((c == 1 || c == 4 || c == 5) ? 1.0 : 0.0, (c == 2 || c == 3 || c == 5) ? 1.0 : 0.0);
}

// Emits one corner of the quad whose atlas cell starts at `cell_uv` (atlas px) and whose top-left on screen is
// `top_left` (device px), at `scale` device px per atlas px.
void emit_glyph(vec2 top_left, vec2 cell_uv, float scale) {
  vec2 k = corner_offset(int(corner + 0.5));
  vec2 cell = vec2(OVT_CELL_W, OVT_CELL_H);
  vec2 p = top_left + k * cell * scale;
  gl_Position = vec4(p / pc.viewport * 2.0 - 1.0, 0.0, 1.0);  // Vulkan clip space: y = -1 is the top row
  v_glyph = vec4(top_left, cell_uv);
  v_scale = scale;
}

void emit_nothing() {
  gl_Position = vec4(-2.0, -2.0, 0.0, 1.0);  // every corner identical: a degenerate, culled triangle
  v_glyph = vec4(0.0);
  v_fill = vec4(0.0);
  v_outline = vec4(0.0);
  v_scale = 1.0;
}

vec2 glyph_cell(int glyph) {
  return vec2(glyph % OVT_COLUMNS, glyph / OVT_COLUMNS) * vec2(OVT_CELL_W, OVT_CELL_H);
}

#endif

#ifdef OVT_LABEL_VS
// Block labels: instance i = texel (i % glyph_cols, i / glyph_cols) of the glyph textures.
void main() {
  int inst = gl_VertexIndex / 6;
  ivec2 t = ivec2(inst % pc.glyph_cols, inst / pc.glyph_cols);
  vec4 g = texelFetch(glyph_pos, t, 0);
  vec4 a = texelFetch(glyph_attr, t, 0) * 255.0;
  emit_glyph(g.xy, g.zw, a.x / float(OVT_FONT_PX));
  v_fill = texelFetch(palette, ivec2(int(a.y + 0.5), 0), 0);
  v_outline = vec4(0.0, 0.0, 0.0, 204.0 / 255.0);  // §10.5.2 row 19: #000000 A 0xCC outline
}
#endif

#ifdef OVT_SAMPLE_VS
const int kSlots = 5;  // up to 65535

float code_at(int plane, ivec2 luma) {
  ivec2 p = plane == 0 ? luma : luma / pc.sub;
  vec4 t = plane == 0 ? texelFetch(plane_y, p, 0) : plane == 1 ? texelFetch(plane_u, p, 0) : texelFetch(plane_v, p, 0);
  return floor(t.r * pc.code_scale + 0.5);
}

// Sample values (R-ZOOM-3): vertex = ((cell * lines + line) * kSlots + slot) * 6 + corner.
void main() {
  int inst = gl_VertexIndex / 6;
  int slot = inst % kSlots;
  int rest = inst / kSlots;
  int line = rest % pc.lines;
  int cell_index = rest / pc.lines;
  ivec2 cell = pc.origin + ivec2(cell_index % pc.count.x, cell_index / pc.count.x);
  ivec2 luma = cell * pc.grid;
  if (luma.x >= pc.picture.x || luma.y >= pc.picture.y) {
    emit_nothing();
    return;
  }
  int plane = pc.plane >= 0 ? pc.plane : line;
  int code = int(code_at(plane, luma));
  int digits = code >= 10000 ? 5 : code >= 1000 ? 4 : code >= 100 ? 3 : code >= 10 ? 2 : 1;
  if (slot >= digits) {
    emit_nothing();
    return;
  }
  int div = 1;
  for (int i = slot + 1; i < digits; ++i) {
    div *= 10;
  }
  int glyph = 16 + (code / div) % 10;  // '0' is U+0030, glyph 0x30 - 0x20

  float scale = pc.font_px / float(OVT_FONT_PX);
  vec2 box0 = (vec2(luma) - pc.pan) * pc.zoom + pc.viewport * 0.5;
  vec2 centre = box0 + vec2(pc.grid) * pc.zoom * 0.5;
  float width = float(digits * OVT_ADVANCE) * scale;
  float height = float(pc.lines * OVT_LINE_H) * scale;
  vec2 pen = vec2(centre.x - width * 0.5 + float(slot * OVT_ADVANCE) * scale,
                  centre.y - height * 0.5 + float(line * OVT_LINE_H) * scale);
  emit_glyph(pen - vec2(OVT_SPREAD) * scale, glyph_cell(glyph), scale);

  // Auto-contrast against the sample shown (the Y sample in the three-line view): white text with a black outline
  // over values below 50 % of the code range, black with a white outline otherwise.
  float shown = pc.plane >= 0 ? float(code) : code_at(0, luma);
  bool dark = shown < 0.5 * pc.max_code;
  v_fill = dark ? vec4(1.0) : vec4(0.0, 0.0, 0.0, 1.0);
  v_outline = dark ? vec4(0.0, 0.0, 0.0, 204.0 / 255.0) : vec4(1.0, 1.0, 1.0, 204.0 / 255.0);
}
#endif

#ifdef OVT_SDF_FS
layout(location = 0) flat in vec4 v_glyph;
layout(location = 1) flat in vec4 v_fill;
layout(location = 2) flat in vec4 v_outline;
layout(location = 3) flat in float v_scale;
layout(location = 0) out vec4 out_color;

// Bilinear SDF value at atlas position `uv` (atlas px), within the cell starting at `cell`. Filtered here with
// texelFetch rather than by the sampler, and positioned from gl_FragCoord rather than an interpolated varying: the
// hardware's sub-texel weight precision and varying interpolation differ between Vulkan drivers (lavapipe, MoltenVK),
// which moved anti-aliased edge pixels by more than the golden tolerance.
float sdf_at(vec2 uv, vec2 cell) {
  vec2 t = uv - 0.5;
  vec2 f = fract(t);
  ivec2 lo = ivec2(cell);
  ivec2 hi = lo + ivec2(OVT_CELL_W - 1, OVT_CELL_H - 1);
  ivec2 i0 = clamp(ivec2(floor(t)), lo, hi);
  ivec2 i1 = clamp(ivec2(floor(t)) + 1, lo, hi);
  float a = texelFetch(atlas, ivec2(i0.x, i0.y), 0).r;
  float b = texelFetch(atlas, ivec2(i1.x, i0.y), 0).r;
  float c = texelFetch(atlas, ivec2(i0.x, i1.y), 0).r;
  float d = texelFetch(atlas, ivec2(i1.x, i1.y), 0).r;
  return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}
void main() {
  vec2 p = gl_FragCoord.xy;
  if (p.x < pc.clip.x || p.y < pc.clip.y || p.x >= pc.clip.z || p.y >= pc.clip.w) {
    discard;
  }
  // Distance to the outline in device px (> 0 outside). Measuring in device px keeps the anti-aliased edge one
  // device pixel wide at every size; the outline is 1 px x dpr, so HiDPI text does not turn bold.
  vec2 uv = v_glyph.zw + (p - v_glyph.xy) / v_scale;
  float d = (0.5 - sdf_at(uv, v_glyph.zw)) * 2.0 * float(OVT_SPREAD) * v_scale;
  float fa = clamp(0.5 - d, 0.0, 1.0) * v_fill.a;
  float oa = clamp(0.5 - (d - pc.dpr), 0.0, 1.0) * v_outline.a * (1.0 - fa);
  float a = fa + oa;
  if (a <= 0.0) {
    discard;
  }
  out_color = vec4((v_fill.rgb * fa + v_outline.rgb * oa) / a, a);
}
#endif
