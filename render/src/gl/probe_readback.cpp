// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The probe's renderable-copy readback (chapter 10 §10.5.7, WI-A.407); see probe_readback.h.

#include "gl/probe_readback.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <libplacebo/gpu.h>

#include "overlay/pass_dialect.h"

namespace ovt::render::detail {
namespace {

// The pass's constants (std430): the window's first sample, the plane's last sample (texelFetch outside the texture
// is undefined, and an odd window's last texel reads one sample past the window) and the code scale.
struct CopyConstants {
  std::array<int32_t, 2> origin;
  std::array<int32_t, 2> last;
  float scale;
};

constexpr std::array<ConstantField, 3> kFields = {{
    {"origin", PL_VAR_SINT, 2, offsetof(CopyConstants, origin)},
    {"last", PL_VAR_SINT, 2, offsetof(CopyConstants, last)},
    {"scale", PL_VAR_FLOAT, 1, offsetof(CopyConstants, scale)},
}};

// Target texel t holds samples (2 t.x, t.y) and (2 t.x + 1, t.y) of the window: the low and high bytes of the first
// code in R and G, of the second in B and A. A byte k is written as (k + 0.25) / 255, which RGBA8 stores as k whether
// the driver rounds or truncates (as OVT_WRITE_ID, pass_dialect.h). The sample's value v is code / scale for every
// plane format the probe reads (R8, R16, and R16F, whose half floats are exact for codes below 2048, WI-A.411), so
// floor(v x scale + 0.5) gives the code back in highp float.
constexpr const char* kFragmentBody = R"glsl(
layout(location = 0) out vec4 out_color;
uint code_at(ivec2 s) {
  return uint(floor(texelFetch(plane, min(s, pc.last), 0).r * pc.scale + 0.5));
}
void main() {
  ivec2 s = pc.origin + ivec2(2 * int(gl_FragCoord.x), int(gl_FragCoord.y));
  uint a = code_at(s);
  uint b = code_at(s + ivec2(1, 0));
  out_color = (vec4(uvec4(a, a >> 8u, b, b >> 8u) & 0xFFu) + 0.25) / 255.0;
}
)glsl";

constexpr const char* kVertexBody = R"glsl(
layout(location = 0) in vec2 pos;
void main() {
  gl_Position = vec4(pos, 0.0, 1.0);
}
)glsl";

}  // namespace

bool download_texels(pl_gpu gpu, struct pl_tex_transfer_params tp, std::size_t bytes, void* dst) {
  if (!gpu->glsl.vulkan) {
    tp.ptr = dst;
    return pl_tex_download(gpu, &tp);
  }
  struct pl_buf_params bp = {};
  bp.size = bytes;
  bp.host_readable = true;
  pl_buf buf = pl_buf_create(gpu, &bp);
  tp.buf = buf;
  const bool ok = buf != nullptr && pl_tex_download(gpu, &tp) && pl_buf_read(gpu, buf, 0, dst, bytes);
  pl_buf_destroy(gpu, &buf);
  return ok;
}

float code_scale(pl_fmt fmt) {
  if (fmt == nullptr || fmt->num_components < 1) {
    return 0.0F;
  }
  const int depth = fmt->component_depth[0];
  if (fmt->type == PL_FMT_UNORM && depth >= 1 && depth <= 16) {
    return static_cast<float>((1U << static_cast<unsigned>(depth)) - 1U);
  }
  if (fmt->type == PL_FMT_FLOAT && depth == 16) {
    return 65535.0F;  // R16F holds the R16 UNORM value (WI-A.411)
  }
  return 0.0F;
}

bool needs_code_copy(pl_tex tex, bool forced) {
  return forced || !tex->params.host_readable || tex->params.format->type != PL_FMT_UNORM;
}

bool CodeCopy::create(pl_gpu gpu) {
  if (failed_) {
    return false;
  }
  target_fmt_ = pl_find_named_fmt(gpu, "rgba8");
  constexpr auto kNeeded = static_cast<enum pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_HOST_READABLE);
  pl_fmt pos_fmt = pl_find_vertex_fmt(gpu, PL_FMT_FLOAT, 2);
  if (target_fmt_ == nullptr || (target_fmt_->caps & kNeeded) != kNeeded || pos_fmt == nullptr) {
    error_ = "no renderable and host-readable rgba8, or no vec2 vertex format";
    failed_ = true;
    return false;
  }
  if (!PassDialect::of(gpu, dialect_, error_)) {
    failed_ = true;
    return false;
  }
  const std::string vertex = dialect_.header({}) + kVertexBody;
  const std::string fragment = dialect_.header(kFields) + dialect_.sampler(0, "sampler2D plane") + kFragmentBody;
  struct pl_desc desc = {};
  desc.name = "plane";
  desc.type = PL_DESC_SAMPLED_TEX;
  desc.binding = 0;
  struct pl_vertex_attrib attrib = {};
  attrib.name = "pos";
  attrib.fmt = pos_fmt;
  attrib.offset = 0;
  attrib.location = 0;
  struct pl_pass_params params = {};
  params.type = PL_PASS_RASTER;
  params.descriptors = &desc;
  params.num_descriptors = 1;
  params.glsl_shader = fragment.c_str();
  params.vertex_shader = vertex.c_str();
  params.vertex_type = PL_PRIM_TRIANGLE_LIST;
  params.vertex_attribs = &attrib;
  params.num_vertex_attribs = 1;
  params.vertex_stride = 2 * sizeof(float);
  params.target_format = target_fmt_;
  dialect_.set_constants(params, kFields, sizeof(CopyConstants));
  pass_ = pl_pass_create(gpu, &params);
  if (pass_ == nullptr) {
    error_ = "pl_pass_create failed for the probe copy pass";
    failed_ = true;
    return false;
  }
  gpu_ = gpu;
  return true;
}

bool CodeCopy::read(pl_gpu gpu, pl_tex tex, int x0, int y0, int w, int h, std::vector<uint16_t>& samples) {
  samples.clear();
  last_bytes_ = 0;
  const float scale = code_scale(tex->params.format);
  if (scale <= 0.0F || w <= 0 || h <= 0 || !tex->params.sampleable) {
    error_ = "the plane texture is not a sampleable r8, r16 or r16hf texture";
    return false;
  }
  if (gpu_ != nullptr && gpu_ != gpu) {
    error_ = "the probe copy pass belongs to another pl_gpu";  // destroy() was not called before the GPU changed
    return false;
  }
  if (pass_ == nullptr && !create(gpu)) {
    return false;
  }
  const int tw = (w + 1) / 2;  // two samples per texel
  struct pl_tex_params tp = {};
  tp.w = tw;
  tp.h = h;
  tp.format = target_fmt_;
  tp.renderable = true;
  tp.host_readable = true;
  if (!pl_tex_recreate(gpu, &target_, &tp)) {
    error_ = "cannot allocate the probe copy target";
    return false;
  }
  CopyConstants pc = {};
  pc.origin = {x0, y0};
  pc.last = {tex->params.w - 1, tex->params.h - 1};
  pc.scale = scale;
  constexpr std::array<float, 6> kTriangle = {-1.0F, -1.0F, 3.0F, -1.0F, -1.0F, 3.0F};  // covers the target
  struct pl_desc_binding binding = {};
  binding.object = tex;
  binding.address_mode = PL_TEX_ADDRESS_CLAMP;
  binding.sample_mode = PL_TEX_SAMPLE_NEAREST;  // texelFetch needs a complete texture on GLES; never filtered
  struct pl_pass_run_params run = {};
  run.pass = pass_;
  run.desc_bindings = &binding;
  run.target = target_;
  run.vertex_count = 3;
  run.vertex_data = kTriangle.data();
  dialect_.bind_constants(run, &pc);
  pl_pass_run(gpu, &run);

  const std::size_t pitch = static_cast<std::size_t>(tw) * 4U;
  const std::size_t bytes = pitch * static_cast<std::size_t>(h);
  std::vector<uint8_t> rgba(bytes);
  struct pl_tex_transfer_params xfer = {};
  xfer.tex = target_;
  xfer.rc = {0, 0, 0, tw, h, 1};
  xfer.row_pitch = pitch;
  if (!download_texels(gpu, xfer, bytes, rgba.data())) {
    error_ = "the probe copy readback failed";
    return false;
  }
  last_bytes_ = bytes;
  samples.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
  for (std::size_t y = 0; y < static_cast<std::size_t>(h); ++y) {
    for (std::size_t x = 0; x < static_cast<std::size_t>(w); ++x) {
      const std::size_t at = (y * pitch) + ((x / 2U) * 4U) + ((x % 2U) * 2U);
      samples[(y * static_cast<std::size_t>(w)) + x] = static_cast<uint16_t>(rgba[at] | (rgba[at + 1] << 8U));
    }
  }
  error_.clear();
  return true;
}

void CodeCopy::destroy(pl_gpu gpu) {
  if (gpu_ != nullptr && gpu == gpu_) {
    pl_pass_destroy(gpu, &pass_);
    pl_tex_destroy(gpu, &target_);
  }
  pass_ = nullptr;
  target_ = nullptr;
  target_fmt_ = nullptr;
  gpu_ = nullptr;
  failed_ = false;
  error_.clear();
  last_bytes_ = 0;
}

}  // namespace ovt::render::detail
