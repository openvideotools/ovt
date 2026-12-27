// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The two GLSL dialects of the overlay passes (chapter 10 §10.5; WI-A.408a). Every pass body is one source compiled
// for both. Only this prelude differs:
//   Vulkan (Vulkan, MoltenVK): #version 450, the constants as a std430 push-constant block, samplers with
//     layout(binding = N), VID = gl_VertexIndex, varyings with layout(location = N).
//   GL (libplacebo's OpenGL backend: GLES >= 3.0 on Android, desktop GL >= 3.3): #version 300 es / 330, the constants
//     as a uniform struct `pc` whose members are pl_var variables named "pc.<member>", samplers bound by name
//     (libplacebo calls glUniform1i), VID = gl_VertexID, varyings matched by name. GL has no push constants
//     (max_pushc_size 0).
// The constants block comes from the pass's ConstantField list, so the bodies only use `pc.<member>`, VID and
// OVT_VARYING(n) (the location of a varying) and read the same in both.
//
// SPEC-ASSUMPTION(#1530): the GL dialect and the GLES 3.00 minimum are D's ruling on #1530 (comment 8057151214).

#ifndef OVT_RENDER_SRC_OVERLAY_PASS_DIALECT_H
#define OVT_RENDER_SRC_OVERLAY_PASS_DIALECT_H

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include <libplacebo/gpu.h>

namespace ovt::render::detail {

// One member of a pass's constants block: its GLSL name, type and offset in the C++ struct, which follows std430.
struct ConstantField {
  const char* name;
  enum pl_var_type type;  // PL_VAR_FLOAT, PL_VAR_SINT or PL_VAR_UINT
  int components;         // 1 to 4 (scalar to vec4)
  std::size_t offset;
};

class PassDialect {
 public:
  // The dialect of `gpu`; false with `err` set when it has neither (a GL older than GLSL ES 3.00 / GLSL 3.30).
  static bool of(pl_gpu gpu, PassDialect& out, std::string& err);

  [[nodiscard]] bool vulkan() const noexcept { return vulkan_; }

  // The #version line, the precision statements (GLES), the macros and the constants block `pc` of `fields`.
  [[nodiscard]] std::string header(std::span<const ConstantField> fields) const;
  // `uniform <decl>;` with layout(binding = `binding`) on Vulkan.
  [[nodiscard]] std::string sampler(int binding, const char* decl) const;

  // 32-bit instance data (WI-A.408b). GLES 3.0 samples no 32-bit float or integer texture through libplacebo (its
  // GL format table has no RGBA32UI, and RGBA32F only where float textures are filterable), so on GL a texel of 4 x 32
  // bits is two RGBA16UI texels side by side, holding the same bytes: the host data is uploaded unchanged into a
  // texture twice as wide. `wide_sampler` declares the sampler and `<fn>(ivec2 t)` returning the texel t (of the
  // RGBA32F / RGBA32UI layout) as a vec4 (`as_float`) or uvec4, bit for bit.
  [[nodiscard]] std::string wide_sampler(int binding, const char* name, const char* fn, bool as_float) const;
  // 32-bit ids (WI-2.435). The block-id texture, which is only sampled, is R32UI on Vulkan and RG16UI on GL holding
  // the same little-endian bytes (low half in R): GLES has no sampleable R32UI in libplacebo. `id_fetch` declares
  // `uint <fn>(ivec2 t)` reading it.
  [[nodiscard]] std::string id_fetch(const char* fn, const char* sampler) const;
  // The fragment output of an id run and OVT_WRITE_ID(v), which stores the uint v. The id buffer is R32UI on Vulkan
  // and RGBA8 on GL holding the id's 4 little-endian bytes as (k + 0.25) / 255, which stores k whether the driver
  // rounds or truncates (GL_DITHER is off, offscreen.cpp): GLES guarantees the readback
  // of RGBA / UNSIGNED_BYTE only, and libplacebo marks other renderable formats host-readable only where the driver
  // reads R8 back losslessly (review of WI-A.408b).
  [[nodiscard]] std::string id_output() const;

  // The pass's constants: a push-constant block of `size` bytes on Vulkan, pl_var variables on GL. Call before
  // pl_pass_create; `params` keeps pointers into this object, which must outlive the call.
  void set_constants(struct pl_pass_params& params, std::span<const ConstantField> fields, std::size_t size);
  // The run's constants from `data` (the C++ struct): push_constants on Vulkan, var_updates on GL. `params` keeps
  // pointers into this object and `data` until pl_pass_run returns.
  void bind_constants(struct pl_pass_run_params& run, void* data);

 private:
  bool vulkan_ = true;
  bool gles_ = false;
  std::vector<struct pl_var> vars_;
  std::vector<std::size_t> offsets_;
  std::vector<std::string> names_;
  std::vector<struct pl_var_update> updates_;
};

// The GLSL declaration of a constants block member, "vec2 pan" (for building the block).
[[nodiscard]] std::string constant_decl(const ConstantField& field);

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_OVERLAY_PASS_DIALECT_H
