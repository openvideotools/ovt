// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The probe's code values on GLES (chapter 10 §10.5.7, WI-A.407, #1089): where a plane texture cannot be downloaded
// as it is, the probe window is read through a renderable copy. A tiny raster pass fetches each sample of the window
// (texelFetch, no filtering), turns it back into its code and writes the code's two bytes into an RGBA8 target, two
// samples per texel; the target is read back with pl_tex_download (glReadPixels on GLES). RGBA8 with
// GL_RGBA / GL_UNSIGNED_BYTE is the one readback every GLES 3.0 device has, as for the GL id buffer (pass_dialect.h).
// A 64 x 64-sample window is therefore 32 x 64 texels, 8 KB, the size of an R16 window: the §10.5.7 budget of
// 3 x 8 KB per download holds. SPEC-ASSUMPTION(#2003): WI-A.407 step 3 names R16 or R32UI for > 8-bit; GLES renders
// R16 only with EXT_texture_norm16 and libplacebo reads back no R32UI there, so the code's bytes go into RGBA8.
// Internal to libovt-render; render thread only, with the GPU's context current.

#ifndef OVT_RENDER_SRC_GL_PROBE_READBACK_H
#define OVT_RENDER_SRC_GL_PROBE_READBACK_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <libplacebo/gpu.h>

#include "overlay/pass_dialect.h"

namespace ovt::render::detail {

// Copies the texels `tp` describes (tp.tex over tp.rc, tp.row_pitch set, tp.buf and tp.ptr unset) into `dst`, which
// holds `bytes`. Vulkan reads through an explicit host-readable pl_buf (libplacebo's pointer download crashes on
// MoltenVK with an imported device); GL straight into host memory, as its GLES backend creates no pl_buf (Spec rc126
// (#1530)). False when the download fails.
bool download_texels(pl_gpu gpu, struct pl_tex_transfer_params tp, std::size_t bytes, void* dst);

// True when the probe must read `tex` through CodeCopy: the texture is not host-readable (R8 and R16 on most GLES
// drivers), or its samples are not the codes themselves (the R16F planes of WI-A.411 hold code / 65535 as half
// floats), or `forced` (the test hook).
bool needs_code_copy(pl_tex tex, bool forced);

// The code a normalised sample of `fmt` stands for is round(value x scale): 2^depth - 1 for an unsigned-normalised
// format (255 for R8, 65535 for R16, which holds LSB-aligned codes, §10.3.1), 65535 for the R16F fallback, which
// carries the R16 UNORM value (frame_upload.cpp). 0 for a format the probe does not read.
float code_scale(pl_fmt fmt);

class CodeCopy {
 public:
  CodeCopy() = default;
  CodeCopy(const CodeCopy&) = delete;
  CodeCopy& operator=(const CodeCopy&) = delete;
  CodeCopy(CodeCopy&&) = delete;
  CodeCopy& operator=(CodeCopy&&) = delete;
  ~CodeCopy() = default;  // the GPU objects go in destroy(), which needs the pl_gpu

  // The codes of the w x h samples of `tex` whose first sample is (x0, y0), row by row, into `samples`. The pass and
  // the target are made on first use and kept. False, leaving `samples` empty, when the GPU cannot run the pass or
  // the readback fails; error() then says why.
  bool read(pl_gpu gpu, pl_tex tex, int x0, int y0, int w, int h, std::vector<uint16_t>& samples);
  // Destroys the pass and the target (before `gpu` goes or another pl_gpu takes over).
  void destroy(pl_gpu gpu);

  [[nodiscard]] const std::string& error() const { return error_; }
  [[nodiscard]] std::size_t last_download_bytes() const { return last_bytes_; }  // tests: the §10.5.7 budget

 private:
  bool create(pl_gpu gpu);

  pl_gpu gpu_ = nullptr;  // the GPU of pass_ and target_
  pl_pass pass_ = nullptr;
  pl_tex target_ = nullptr;
  pl_fmt target_fmt_ = nullptr;
  PassDialect dialect_;  // pass_ was made with pointers into it
  bool failed_ = false;  // the pass cannot be made on this GPU: not tried again until destroy()
  std::string error_;
  std::size_t last_bytes_ = 0;
};

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_GL_PROBE_READBACK_H
