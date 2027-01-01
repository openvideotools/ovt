// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// #1989 (debug tests only, log only): what a NATIVE GL draw on a window surface did, step by step, so that CI's
// emulator GL can say where whole patches of the picture drop out of the draw. It records the first draw after frame 1
// has been swapped (Reviewer D: frame 1 is never delayed by it; the fault is sticky for the whole start) and reports
// its own time as ms=. Remove it once #1989 is fixed.
//
// It runs only while the #1968 readback is on (native_readback_points_for_test()) and the switch is set: the
// property debug.ovt.native_diag=1 on Android, OVT_RENDER_NATIVE_DIAG=1 elsewhere (the host tests). Its words go at
// the end of the readback line, as " diag{...}", so a device test's failure message carries them.

#ifndef OVT_RENDER_SRC_SURFACE_NATIVE_DIAG_H
#define OVT_RENDER_SRC_SURFACE_NATIVE_DIAG_H

#include <libplacebo/gpu.h>
#include <libplacebo/renderer.h>

#include <string>
#include <vector>

#include "platform/android_egl_rules.h"

namespace ovt::render::detail {

// Whether the switch is set (read on each call; called once per window surface).
bool native_diag_switch_on();

// The pass list of one pl_render_image call (pl_render_params::info_callback).
class NativeDiagPasses {
 public:
  // Sets params.info_callback / info_priv to this list.
  void attach(struct pl_render_params& params);
  // "passes=<n>[<stage><index>:<signature, 8 hex>:<description, at most 40 characters>;...]".
  [[nodiscard]] std::string words() const;

 private:
  static void on_pass(void* priv, const struct pl_render_info* info);
  std::vector<std::string> passes_;
};

// The inputs of slot A's draw on this frame, as draw_slot() gave them to pl_render_image.
struct NativeDiagDraw {
  pl_gpu gpu = nullptr;
  pl_renderer renderer = nullptr;
  const struct pl_frame* image = nullptr;
  const struct pl_frame* target = nullptr;  // the window's frame; its crop is where the picture goes
  const struct pl_render_params* params = nullptr;
  pl_rect2df src{};  // the picture rectangle drawn, in luma samples
  int width = 0;     // the window's size
  int height = 0;
};

// Reads, at each point (window pixels, origin top left):
//  planes: each source plane's texel there (hex bytes; "nr" where the plane is not host-readable), so upload and
//          draw can be told apart;
//  twin:   the same draw into an RGBA8 texture of the window's size;
//  then the twin again with one thing changed each time: nodither, nodeband, noscale (no scalers), clip (tone
//  mapping clip), nolut, fresh (a new pl_renderer, so no cached shaders or objects), fresh2 (that renderer's second
//  draw). Only when the draw is suspect (twin and fresh more than 12 apart in a channel at a point), the words say
//  "suspect", nocache follows (the live renderer with every uniform pushed, libplacebo patch 0004's switch; ends in
//  " u:<updates pushed>") and then lowbit. nocache tells something only in a control run
//  (debug.ovt.gl_uniform_cache=1, platform/gl_uniforms.h): with the fix on, twin already pushes every uniform. It
//  turns the switch on for the whole process while it draws, so another surface's draw at that moment pushes every
//  uniform too (accepted, Reviewer D). Then lowbit: the live renderer with force_low_bit_depth_fbos, its pool textures
//  recreated. It runs last and only then, since it changes the live renderer; the device test fails on "suspect"
//  (Reviewer D). errors[] gives the cached render errors of the live and the fresh renderer; twin, fresh, fresh2
//  and lowbit end with their passes' shader signatures, " s:<sig>.<sig>…".
// `twin` is the caller's texture, made or resized here. Returns the words without the passes.
std::string native_diag_run(const NativeDiagDraw& draw, const std::vector<ReadbackPoint>& points, pl_tex& twin);

// Host test seam (#1989): every later native_diag_run treats its draw as suspect (see above), as a mismatch would.
void native_diag_force_suspect_for_test(bool on);

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_SURFACE_NATIVE_DIAG_H
