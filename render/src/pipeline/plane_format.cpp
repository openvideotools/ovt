// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// See plane_format.h.

#include "pipeline/plane_format.h"

#include "overlay/pass_dialect.h"

#if defined(OVT_RENDER_HAVE_GLES) && defined(PL_HAVE_OPENGL) && PL_HAVE_OPENGL
#define OVT_RENDER_PLANE_FORMAT_GL 1
#include <EGL/egl.h>
#include <libplacebo/opengl.h>
#else
#define OVT_RENDER_PLANE_FORMAT_GL 0
#endif

#include <array>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <span>
#include <string_view>

namespace ovt::render::detail {

namespace {

std::atomic<bool> g_force_half{false};

// The spec's test-only switch (WI-A.411 step 4): OVT_RENDER_FORCE_NO_R16=1 in the environment forces the R16F path for
// the whole process, read once. Android tests set the same thing through force_half_planes_for_test() (OvtNativeTest),
// because an app process's environment can't be set from adb.
bool env_forces_half() {
  static const bool forced = [] {
    const char* value = std::getenv("OVT_RENDER_FORCE_NO_R16");  // NOLINT(concurrency-mt-unsafe): read once
    return value != nullptr && std::string_view(value) == "1";
  }();
  return forced;
}

bool sampleable(pl_fmt fmt, std::size_t texel_size) {
  return fmt != nullptr && (fmt->caps & PL_FMT_CAP_SAMPLEABLE) != 0 && fmt->texel_size == texel_size;
}

// binary32 -> binary16, round to nearest even; the inputs here are finite and in [0, 1].
std::uint16_t float_to_half(float value) {
  const auto bits = std::bit_cast<std::uint32_t>(value);
  const std::uint32_t sign = (bits >> 16U) & 0x8000U;
  const auto exponent = static_cast<int>((bits >> 23U) & 0xFFU) - 127 + 15;
  std::uint32_t mantissa = bits & 0x7FFFFFU;
  if (exponent >= 31) {
    return static_cast<std::uint16_t>(sign | 0x7C00U);  // overflow: infinity (not reached for [0, 1])
  }
  if (exponent <= 0) {  // a half subnormal (or zero)
    if (exponent < -10) {
      return static_cast<std::uint16_t>(sign);
    }
    mantissa |= 0x800000U;  // the implicit bit
    const auto shift = static_cast<unsigned>(14 - exponent);
    std::uint32_t half = mantissa >> shift;
    const std::uint32_t rest = mantissa & ((1U << shift) - 1U);
    const std::uint32_t halfway = 1U << (shift - 1U);
    if (rest > halfway || (rest == halfway && (half & 1U) != 0)) {
      ++half;
    }
    return static_cast<std::uint16_t>(sign | half);
  }
  std::uint32_t half = (static_cast<std::uint32_t>(exponent) << 10U) | (mantissa >> 13U);
  const std::uint32_t rest = mantissa & 0x1FFFU;
  if (rest > 0x1000U || (rest == 0x1000U && (half & 1U) != 0)) {
    ++half;  // may carry into the exponent, which is the correct rounding
  }
  return static_cast<std::uint16_t>(sign | half);
}

}  // namespace

PlaneFormat plane_format(pl_gpu gpu, int sample_bytes) {
  PlaneFormat out;
  if (sample_bytes == 1) {
    pl_fmt r8 = pl_find_named_fmt(gpu, "r8");
    out.fmt = sampleable(r8, 1) ? r8 : nullptr;
    return out;
  }
  if (!half_planes_forced()) {
    pl_fmt r16 = pl_find_named_fmt(gpu, "r16");
    if (sampleable(r16, 2)) {
      out.fmt = r16;
      return out;
    }
  }
  // libplacebo names the half-float format "r16hf" ("r16f" takes 32-bit floats from the host).
  pl_fmt r16f = pl_find_named_fmt(gpu, "r16hf");
  if (sampleable(r16f, 2)) {
    out.fmt = r16f;
    out.half = true;
  }
  return out;
}

bool half_planes_forced() {
  return g_force_half.load() || env_forces_half();
}

bool half_planes_forced_by_env() {
  return env_forces_half();
}

bool r16_unorm_available(pl_gpu gpu) {
  return sampleable(pl_find_named_fmt(gpu, "r16"), 2);
}

std::uint16_t unorm16_to_half(std::uint16_t code) {
  return float_to_half(static_cast<float>(code) / 65535.0F);
}

namespace {

// The codes of pictures up to kHalfFallbackMaxBits, the only ones this path takes, by table.
const std::array<std::uint16_t, 2048>& half_table() {
  static const std::array<std::uint16_t, 2048> table = [] {
    std::array<std::uint16_t, 2048> t{};
    for (std::size_t c = 0; c < t.size(); ++c) {
      t.at(c) = unorm16_to_half(static_cast<std::uint16_t>(c));
    }
    return t;
  }();
  return table;
}

}  // namespace

void convert_unorm16_to_half(const void* data, std::size_t stride_bytes, std::uint32_t width, std::uint32_t height,
                             std::vector<std::uint16_t>& out) {
  out.resize(static_cast<std::size_t>(width) * height);
  if (out.empty()) {
    return;
  }
  const std::array<std::uint16_t, 2048>& table = half_table();
  // The last row needs only its own samples, not the whole stride.
  const std::size_t size =
      (static_cast<std::size_t>(height - 1U) * stride_bytes) + (2U * static_cast<std::size_t>(width));
  const std::span<const unsigned char> bytes(static_cast<const unsigned char*>(data), size);
  std::size_t o = 0;
  for (std::uint32_t y = 0; y < height; ++y) {
    const std::span<const unsigned char> row =
        bytes.subspan(static_cast<std::size_t>(y) * stride_bytes, std::size_t{2} * width);
    for (std::size_t x = 0; x < width; ++x) {
      // Little-endian samples (§10.2.1), read bytewise: rows need not be 2-byte aligned.
      const auto lo = static_cast<std::uint16_t>(row[2U * x]);
      const auto hi = static_cast<std::uint16_t>(row[(2U * x) + 1U]);
      const auto code = static_cast<std::uint16_t>(lo | (hi << 8U));
      out[o++] = code < table.size() ? table[code] : unorm16_to_half(code);
    }
  }
}

int half_subnormals_sampled(pl_gpu gpu, std::string& err) {
  pl_fmt half = pl_find_named_fmt(gpu, "r16hf");
  pl_fmt rgba8 = pl_find_named_fmt(gpu, "rgba8");
  pl_fmt pos_fmt = pl_find_vertex_fmt(gpu, PL_FMT_FLOAT, 2);
  constexpr auto kRenderRead = static_cast<enum pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_HOST_READABLE);
  if (!sampleable(half, 2) || rgba8 == nullptr || (rgba8->caps & kRenderRead) != kRenderRead || pos_fmt == nullptr) {
    err = "no r16hf, no renderable and host-readable rgba8, or no vec2 vertex format";
    return -1;
  }
  PassDialect dialect;
  if (!PassDialect::of(gpu, dialect, err)) {
    return -1;
  }
  constexpr int kCodes = 4;
  std::array<std::uint16_t, kCodes> halves{};
  for (std::size_t c = 0; c < halves.size(); ++c) {
    halves.at(c) = unorm16_to_half(static_cast<std::uint16_t>(c));
  }
  struct pl_tex_params sp = {};
  sp.w = kCodes;
  sp.h = 1;
  sp.format = half;
  sp.sampleable = true;
  sp.initial_data = halves.data();
  pl_tex src = pl_tex_create(gpu, &sp);
  struct pl_tex_params tp = {};
  tp.w = kCodes;
  tp.h = 1;
  tp.format = rgba8;
  tp.renderable = true;
  tp.host_readable = true;
  pl_tex dst = pl_tex_create(gpu, &tp);
  // Writes the code as (code + 0.25) / 255, which an RGBA8 target stores as `code` whether the driver rounds or
  // truncates (as the GL id buffer, pass_dialect.h).
  const std::string vertex = dialect.header({}) + R"glsl(
layout(location = 0) in vec2 pos;
void main() {
  gl_Position = vec4(pos, 0.0, 1.0);
}
)glsl";
  const std::string fragment = dialect.header({}) + dialect.sampler(0, "sampler2D src") + R"glsl(
layout(location = 0) out vec4 out_color;
void main() {
  float code = floor(texelFetch(src, ivec2(gl_FragCoord.xy), 0).r * 65535.0 + 0.5);
  out_color = vec4((code + 0.25) / 255.0, 0.0, 0.0, 1.0);
}
)glsl";
  struct pl_desc desc = {};
  desc.name = "src";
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
  params.target_format = rgba8;
  pl_pass pass = src != nullptr && dst != nullptr ? pl_pass_create(gpu, &params) : nullptr;
  int result = -1;
  if (pass == nullptr) {
    err = "cannot create the textures or the pass";
  } else {
    constexpr std::array<float, 6> kTriangle = {-1.0F, -1.0F, 3.0F, -1.0F, -1.0F, 3.0F};  // covers the target
    struct pl_desc_binding binding = {};
    binding.object = src;
    binding.address_mode = PL_TEX_ADDRESS_CLAMP;
    binding.sample_mode = PL_TEX_SAMPLE_NEAREST;
    struct pl_pass_run_params run = {};
    run.pass = pass;
    run.desc_bindings = &binding;
    run.target = dst;
    run.vertex_count = 3;
    run.vertex_data = kTriangle.data();
    pl_pass_run(gpu, &run);
    std::array<std::uint8_t, std::size_t{4} * kCodes> rgba{};
    struct pl_tex_transfer_params xfer = {};
    xfer.tex = dst;
    xfer.ptr = rgba.data();
    if (!pl_tex_download(gpu, &xfer)) {
      err = "the readback failed";
    } else {
      result = 1;
      for (std::size_t c = 0; c < kCodes; ++c) {
        result = rgba.at(4 * c) == c ? result : 0;
      }
    }
  }
  pl_pass_destroy(gpu, &pass);
  pl_tex_destroy(gpu, &dst);
  pl_tex_destroy(gpu, &src);
  return result;
}

void force_half_planes_for_test(bool force) {
  g_force_half.store(force);
}

std::string gl_caps_words(pl_gpu gpu) {
  pl_fmt r16 = pl_find_named_fmt(gpu, "r16");
  const bool r16_ok = r16 != nullptr && (r16->caps & PL_FMT_CAP_SAMPLEABLE) != 0;
  // "forced": R16 exists but 2-byte planes take R16F (OVT_RENDER_FORCE_NO_R16=1 or the test hook; Reviewer D, R1).
  const char* r16_word = "no";
  if (r16_ok) {
    r16_word = half_planes_forced() ? "forced" : "yes";
  }
  // Reviewer D's condition on WI-A.411: whether R16F's subnormal codes 1-3 survive sampling on this GPU.
  std::string subnormal_err;
  const int subnormals = half_subnormals_sampled(gpu, subnormal_err);
  const char* subnormals_word = "n/a";
  if (subnormals >= 0) {
    subnormals_word = subnormals > 0 ? "yes" : "no";
  }
  return std::string("compute ") + (gpu->glsl.compute ? "yes" : "no") + ", r16 " + r16_word + ", subnormals " +
         subnormals_word;
}

std::string gl_caps_on_current_context_for_test() {
#if OVT_RENDER_PLANE_FORMAT_GL
  if (eglGetCurrentContext() == EGL_NO_CONTEXT) {
    return {};
  }
  struct pl_opengl_params params = pl_opengl_default_params;
  params.get_proc_addr = eglGetProcAddress;
  params.egl_display = eglGetCurrentDisplay();
  params.egl_context = eglGetCurrentContext();
  params.allow_software = true;
  pl_opengl gl = pl_opengl_create(nullptr, &params);
  if (gl == nullptr) {
    return {};
  }
  std::string words = gl_caps_words(gl->gpu);
  pl_opengl_destroy(&gl);
  return words;
#else
  return {};
#endif
}

}  // namespace ovt::render::detail
