// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The texture format of a picture plane (chapter 10 §10.3.1; WI-A.411, #1736). Internal to libovt-render.
//
// 1-byte samples go to R8 UNORM and 2-byte samples to R16 UNORM, LSB-aligned and never pre-shifted. A GLES 3.0 pl_gpu
// without EXT_texture_norm16 has no sampleable R16, so there 2-byte samples go to R16F instead. Each code c is
// converted on the CPU to the half float nearest to c / 65535, the value R16 UNORM would sample, so every consumer of
// the plane (repr.bits.sample_depth = 16, the label pass's 65535 scale, plane views) sees the same numbers. A half
// float has 11 significant bits, and round(h * 65535) == c holds for every c < 2048 (checked for each code by
// test_plane_format.cpp). That keeps every 9-, 10- and 11-bit code; 12-bit pictures, whose codes would merge, are
// refused there with RND-0001 (Reviewer D's ruling on #1736).

#ifndef OVT_RENDER_SRC_PIPELINE_PLANE_FORMAT_H
#define OVT_RENDER_SRC_PIPELINE_PLANE_FORMAT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <libplacebo/gpu.h>

#include "pipeline/plane_format_hooks.h"

namespace ovt::render::detail {

// The highest bit depth whose codes survive the R16F fallback exactly.
inline constexpr unsigned kHalfFallbackMaxBits = 11;

struct PlaneFormat {
  pl_fmt fmt = nullptr;  // nullptr: no usable format
  bool half = false;     // R16F fallback: upload with convert_unorm16_to_half()
};

// The format for planes of `sample_bytes` (1 or 2) on `gpu`.
PlaneFormat plane_format(pl_gpu gpu, int sample_bytes);

// True while 2-byte planes are forced onto R16F where R16 exists: by OVT_RENDER_FORCE_NO_R16=1 (env, true for the
// whole process) or by force_half_planes_for_test(). The NATIVE GL line then says "r16 forced" (Reviewer D, R1).
bool half_planes_forced();
// True when OVT_RENDER_FORCE_NO_R16=1 is set; upload_picture() logs that once per process, so a stray variable shows up
// in the first log rather than as an unexplained precision loss or a 12-bit RND-0001 on a GPU that has R16.
bool half_planes_forced_by_env();

// True when `gpu` samples R16 UNORM (no fallback needed); `ovt doctor`'s gpu.r16_unorm.
bool r16_unorm_available(pl_gpu gpu);

// Reviewer D's condition on WI-A.411: codes 1 to 3 are half subnormals at the code / 65535 scale, and a GPU may flush
// them to 0 when it samples. Samples an R16F texture of codes 0..3 on `gpu` and returns 1 when they read back
// exactly, 0 when they don't (flushed), -1 when it cannot tell (no r16hf or no RGBA8 readback; `err` says why). For the
// `NATIVE GL:` log line's "subnormals yes|no|n/a"; a real device that flushes them is what would make it a fix.
// It tests fetching only (texelFetch, no sampler filtering): linear filtering between subnormal and normal texels is
// not covered, and a GPU could still flush inside its filter unit.
int half_subnormals_sampled(pl_gpu gpu, std::string& err);

// The capability words of the `NATIVE GL:` line (and of WI-A.411's `EMBEDDED GL:` record line): "compute yes|no,
// r16 yes|no|forced, subnormals yes|no|n/a" for `gpu`.
std::string gl_caps_words(pl_gpu gpu);

// Converts a `width` x `height` plane of little-endian 16-bit codes (row pitch `stride_bytes`) to tightly packed half
// floats in `out` (width * height values).
void convert_unorm16_to_half(const void* data, std::size_t stride_bytes, std::uint32_t width, std::uint32_t height,
                             std::vector<std::uint16_t>& out);

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_PIPELINE_PLANE_FORMAT_H
