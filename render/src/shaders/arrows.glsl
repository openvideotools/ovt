// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Overlay passes 8 (intra direction strokes) and 9 (MV arrows) of chapter 10 §10.5.6, drawn by vertex pulling
// (§10.5, §10.5.4; WI-2.434). One draw covers a range of instances; every instance has K = 9 vertices: corners 0-5
// are the shaft quad (two triangles) or the 2x2 px dot, 6-8 the head triangle. The vertex buffer holds only the
// integer corner (r8u, or r16u/r32u where the device aligns vertex strides; GL streams a float and the corner is
// VID % 9); the instance data is fetched from two textures: `geom` {ox, oy, vx, vy} (luma samples, float) and `attr`
// {color_idx | flags << 8, id, 0, 0} (uint), read through ovt_geom() and ovt_attr() (PassDialect::wide_sampler:
// RGBA32F / RGBA32UI on Vulkan, two RGBA16UI texels on GL). `palette` holds the §10.5.2 colours (arrows are opaque).
//
// The prelude of pass_arrows.cpp (PassDialect::header, one source for Vulkan and GLES 3.00, #1530) declares `pc`
// (viewport_half, pan, clip, zoom, dpr, min_px, mode, first, tex_w), VID, OVT_VARYING(n), the samplers and fetch
// functions, OVT_CORNER for the vertex stage and the output (`out_color`, or OVT_WRITE_ID for the id run); it defines
// OVT_VERTEX for the vertex stage.

const uint kInstBi = 1u;
const uint kInstDashed = 2u;
const uint kInstGlobal = 4u;
const uint kInstIntraStroke = 32u;
const uint kModeBiDraw = 1u;  // the bi slot of pass 9: cyan, solid
const uint kModeSkipBi = 2u;  // list draws while MvBi is on: bi instances are left to the bi slot

#ifdef OVT_VERTEX

OVT_VARYING(0) flat out vec4 v_color;
OVT_VARYING(1) out float v_dist;  // device px along the shaft from the origin
OVT_VARYING(2) flat out uint v_dashed;
OVT_VARYING(3) flat out uint v_id;  // attr.y: the FrameAnalysis.mvs index of an arrow (id buffer, WI-2.435)

// Outside the clip volume; every vertex of a culled instance (and of an unused triangle) is this same point, so the
// triangle is degenerate with three identical vertices and no tiler rasterises a sliver (WI-2.434 pitfall).
const vec4 kHidden = vec4(-4.0, -4.0, 0.0, 1.0);

vec2 to_device(vec2 image) {
  return (image - pc.pan) * pc.zoom + pc.viewport_half;
}

vec4 to_clip(vec2 device) {
  return vec4(device / pc.viewport_half - 1.0, 0.0, 1.0);
}

void hide() {
  gl_Position = kHidden;
  v_color = vec4(0.0);
  v_dist = 0.0;
  v_dashed = 0u;
  v_id = 0u;
}

void main() {
  int inst = pc.first + VID / 9;
  ivec2 t = ivec2(inst % pc.tex_w, inst / pc.tex_w);
  vec4 g = ovt_geom(t);
  uvec4 a = ovt_attr(t);
  uint flags = a.x >> 8;
  bool bi_draw = (pc.mode & kModeBiDraw) != 0u;
  bool stroke = (flags & kInstIntraStroke) != 0u;
  if ((pc.mode & kModeSkipBi) != 0u && (flags & kInstBi) != 0u) {
    hide();
    return;
  }

  float s = pc.dpr;
  vec2 o = to_device(g.xy);
  vec2 e = to_device(g.xy + g.zw);
  // Culling: the instance's device-px box (head and dot included) misses the drawn picture.
  float m = 6.0 * s + 2.0;
  vec2 lo = min(o, e) - m;
  vec2 hi = max(o, e) + m;
  if (hi.x < pc.clip.x || hi.y < pc.clip.y || lo.x > pc.clip.z || lo.y > pc.clip.w) {
    hide();
    return;
  }

  // §10.5.4 colour rules: list 0 -> 1, list 1 -> 2, bi with MvBi -> 3, global/warped -> 21 (the builder already chose
  // 1, 2, 20 or 21 per instance).
  uint idx = a.x & 0xFFu;
  if (bi_draw && (flags & kInstGlobal) == 0u) {
    idx = 3u;
  }
  vec4 c = vec4(texelFetch(palette, ivec2(int(idx), 0), 0).rgb, 1.0);
  uint k = uint(OVT_CORNER);
  float len = length(e - o);
  vec2 p;
  float dist = 0.0;
  if (len < pc.min_px * s) {
    // Too short on screen: a 2x2 px dot (x dpr) at the origin, snapped to the pixel grid. Strokes have no dot.
    if (stroke || k >= 6u) {
      hide();
      return;
    }
    vec2 ctr = floor(o + 0.5);
    vec2 q[6] = vec2[6](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(-1.0, 1.0), vec2(-1.0, 1.0), vec2(1.0, -1.0),
                        vec2(1.0, 1.0));
    p = ctr + q[k] * s;
  } else {
    // Endpoints snapped to pixel centres so axis-aligned 1-px shafts are crisp.
    vec2 so = floor(o) + 0.5;
    vec2 se = floor(e) + 0.5;
    vec2 d = (e - o) / len;
    vec2 n = vec2(-d.y, d.x);
    float head = stroke ? 0.0 : min(6.0 * s, len);
    float shaft = stroke ? len : max(len - 4.0 * s, 0.0);
    if (k < 6u) {
      if (shaft <= 0.0) {
        hide();
        return;
      }
      // (0,-) (L,-) (0,+) | (0,+) (L,-) (L,+); width 1 px x dpr.
      float along = (k == 1u || k == 4u || k == 5u) ? shaft : 0.0;
      float across = (k == 2u || k == 3u || k == 5u) ? 0.5 * s : -0.5 * s;
      p = so + d * along + n * across;
      dist = along;
    } else {
      if (head <= 0.0) {
        hide();
        return;
      }
      // Isosceles head: 6 px base, 6 px long (x dpr), tip at the vector's end.
      vec2 base = se - d * head;
      p = k == 6u ? se : (k == 7u ? base + n * 3.0 * s : base - n * 3.0 * s);
    }
  }
  gl_Position = to_clip(p);
  v_color = c;
  v_dist = dist;
  // L1 shafts are dashed (§10.5.4 list coding); L0, bi (in the bi slot) and strokes are solid.
  v_dashed = (!bi_draw && !stroke && k < 6u && (flags & kInstDashed) != 0u) ? 1u : 0u;
  v_id = a.y;
}

#elif defined(OVT_ID_OUTPUT)

// Id-buffer run of pass 9 (§10.5.6): 0x80000000 | mv_index, unblended. Dash gaps are written too, so an L1 arrow
// can be picked anywhere along its shaft.
OVT_VARYING(3) flat in uint v_id;

void main() {
  OVT_WRITE_ID(0x80000000u | v_id);
}

#else

OVT_VARYING(0) flat in vec4 v_color;
OVT_VARYING(1) in float v_dist;
OVT_VARYING(2) flat in uint v_dashed;

void main() {
  // 4 px on / 2 px off in device pixels (x dpr).
  if (v_dashed != 0u && mod(v_dist, 6.0 * pc.dpr) >= 4.0 * pc.dpr) {
    discard;
  }
  out_color = v_color;
}

#endif
