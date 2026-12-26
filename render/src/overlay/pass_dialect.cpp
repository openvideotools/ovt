// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "overlay/pass_dialect.h"

#include <span>
#include <string>

#include <libplacebo/gpu.h>

namespace ovt::render::detail {
namespace {

const char* scalar_type(enum pl_var_type type) {
  switch (type) {
    case PL_VAR_SINT:
      return "int";
    case PL_VAR_UINT:
      return "uint";
    default:
      return "float";
  }
}

const char* vector_prefix(enum pl_var_type type) {
  switch (type) {
    case PL_VAR_SINT:
      return "ivec";
    case PL_VAR_UINT:
      return "uvec";
    default:
      return "vec";
  }
}

}  // namespace

std::string constant_decl(const ConstantField& field) {
  const std::string type = field.components == 1
                               ? std::string(scalar_type(field.type))
                               : std::string(vector_prefix(field.type)) + std::to_string(field.components);
  return type + " " + field.name;
}

bool PassDialect::of(pl_gpu gpu, PassDialect& out, std::string& err) {
  out = PassDialect{};
  if (gpu->glsl.vulkan) {
    return true;
  }
  out.vulkan_ = false;
  out.gles_ = gpu->glsl.gles;
  const int need = out.gles_ ? 300 : 330;
  if (gpu->glsl.version < need) {
    err = std::string("the overlay passes need GLSL ") + (out.gles_ ? "ES 3.00" : "3.30") + ", the GPU offers " +
          std::to_string(gpu->glsl.version);
    return false;
  }
  return true;
}

std::string PassDialect::header(std::span<const ConstantField> fields) const {
  std::string src;
  if (vulkan_) {
    src = "#version 450\n#define VID gl_VertexIndex\n#define OVT_VARYING(n) layout(location = n)\n";
  } else if (gles_) {
    // GLES 3.00 is the minimum (#1530); highp is required in fragment shaders there and has no default for the
    // integer samplers.
    src =
        "#version 300 es\nprecision highp float;\nprecision highp int;\nprecision highp sampler2D;\n"
        "precision highp usampler2D;\nprecision highp isampler2D;\n#define VID gl_VertexID\n#define OVT_VARYING(n)\n";
  } else {
    src = "#version 330\n#define VID gl_VertexID\n#define OVT_VARYING(n)\n";
  }
  if (fields.empty()) {
    return src;
  }
  std::string members;
  for (const ConstantField& f : fields) {
    members += "  " + constant_decl(f) + ";\n";
  }
  if (vulkan_) {
    src += "layout(std430, push_constant) uniform PushC {\n" + members + "} pc;\n";
  } else {
    src += "struct PushC {\n" + members + "};\nuniform PushC pc;\n";
  }
  return src;
}

std::string PassDialect::sampler(int binding, const char* decl) const {
  if (vulkan_) {
    return "layout(binding = " + std::to_string(binding) + ") uniform " + decl + ";\n";
  }
  return std::string("uniform ") + decl + ";\n";  // libplacebo binds GL samplers by name (glUniform1i)
}

std::string PassDialect::wide_sampler(int binding, const char* name, const char* fn, bool as_float) const {
  const std::string n(name);
  const std::string f(fn);
  if (vulkan_) {
    return sampler(binding, ((as_float ? "sampler2D " : "usampler2D ") + n).c_str()) + (as_float ? "vec4 " : "uvec4 ") +
           f + "(ivec2 t) {\n  return texelFetch(" + n + ", t, 0);\n}\n";
  }
  // Texel 2x holds the low and high halves of the first two words, texel 2x + 1 those of the last two.
  std::string src = sampler(binding, ("usampler2D " + n).c_str());
  src += "uvec4 " + f + "_bits(ivec2 t) {\n";
  src += "  uvec4 a = texelFetch(" + n + ", ivec2(2 * t.x, t.y), 0);\n";
  src += "  uvec4 b = texelFetch(" + n + ", ivec2(2 * t.x + 1, t.y), 0);\n";
  src += "  return uvec4(a.x | (a.y << 16), a.z | (a.w << 16), b.x | (b.y << 16), b.z | (b.w << 16));\n}\n";
  src += (as_float ? "vec4 " : "uvec4 ") + f + "(ivec2 t) {\n  return " +
         (as_float ? "uintBitsToFloat(" + f + "_bits(t))" : f + "_bits(t)") + ";\n}\n";
  return src;
}

std::string PassDialect::id_fetch(const char* fn, const char* sampler_name) const {
  const std::string n(sampler_name);
  if (vulkan_) {
    return std::string("uint ") + fn + "(ivec2 t) {\n  return texelFetch(" + n + ", t, 0).r;\n}\n";
  }
  return std::string("uint ") + fn + "(ivec2 t) {\n  uvec4 v = texelFetch(" + n +
         ", t, 0);\n  return v.r | (v.g << 16);\n}\n";
}

std::string PassDialect::id_output() const {
  if (vulkan_) {
    return "layout(location = 0) out uint out_id;\n#define OVT_WRITE_ID(v) out_id = (v)\n";
  }
  return "layout(location = 0) out vec4 out_id;\n"
         "#define OVT_WRITE_ID(v) out_id = (vec4(uvec4((v), (v) >> 8, (v) >> 16, (v) >> 24) & 0xFFu) + 0.25) / 255.0\n";
}

void PassDialect::set_constants(struct pl_pass_params& params, std::span<const ConstantField> fields,
                                std::size_t size) {
  vars_.clear();
  offsets_.clear();
  names_.clear();
  updates_.clear();
  if (vulkan_) {
    params.push_constants_size = size;
    return;
  }
  names_.reserve(fields.size());
  for (const ConstantField& f : fields) {
    names_.push_back(std::string("pc.") + f.name);
  }
  for (std::size_t i = 0; i < fields.size(); ++i) {
    struct pl_var v = {};
    v.name = names_[i].c_str();
    v.type = fields[i].type;
    v.dim_v = fields[i].components;
    v.dim_m = 1;
    v.dim_a = 1;
    vars_.push_back(v);
    offsets_.push_back(fields[i].offset);
  }
  params.variables = vars_.data();
  params.num_variables = static_cast<int>(vars_.size());
}

void PassDialect::bind_constants(struct pl_pass_run_params& run, void* data) {
  if (vulkan_) {
    run.push_constants = data;
    return;
  }
  updates_.resize(vars_.size());
  const auto* bytes = static_cast<const unsigned char*>(data);
  for (std::size_t i = 0; i < vars_.size(); ++i) {
    updates_[i].index = static_cast<int>(i);
    updates_[i].data = bytes + offsets_[i];  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  }
  run.var_updates = updates_.data();
  run.num_var_updates = static_cast<int>(updates_.size());
}

}  // namespace ovt::render::detail
