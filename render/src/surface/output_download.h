// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Test access to a VideoSurface: CPU download of an OffscreenTexture surface's output (chapter 10 WI-1.400 step 5)
// and the slot A chroma shift (WI-1.401). Internal to libovt-render: the render tests use it, and the PNG export of
// §10.8 will use the download. Not a public header (it lives under render/src/).

#ifndef OVT_RENDER_SRC_SURFACE_OUTPUT_DOWNLOAD_H
#define OVT_RENDER_SRC_SURFACE_OUTPUT_DOWNLOAD_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ovt/render/render_api.h"
#include "ovt/render/video_surface.h"

namespace ovt::render::detail {

struct OutputPixels {
  int width = 0;
  int height = 0;
  size_t texel_bytes = 0;      // 4 for Rgba8Srgb and Rgb10A2, 8 for Rgba16F
  std::vector<uint8_t> bytes;  // width * height * texel_bytes, rows tightly packed, top row first
};

// Waits for the GPU and copies the output texture of `surface` (which must be the VideoSurface of create() with an
// OffscreenTexture target, after render()) into `out`. Returns false, leaving `out` empty, when there is no output.
OVT_RENDER_API bool download_output(const VideoSurface& surface, OutputPixels& out);

// The chroma-plane shift (pl_plane.shift_x/y of plane 1) of the picture in slot A, as set by the chroma siting
// (§10.3.1, WI-1.401). Returns false when slot A holds no picture with chroma planes.
OVT_RENDER_API bool slot_a_chroma_shift(const VideoSurface& surface, float& shift_x, float& shift_y);

// Replaces the millisecond clock the Flicker compare mode reads in render() (steady_clock by default; WI-1.410) and
// restarts the flicker phase at the clock's current value.
OVT_RENDER_API void set_compare_clock(VideoSurface& surface, std::function<int64_t()> clock_ms);

// WI-2.435 (§10.5.7): waits up to timeout_ns for the id-buffer downloads in flight (true when none is left), forces
// the 1x1 region readback of the GLES fallback, and counts the probe's sample-window downloads of slot A.
OVT_RENDER_API bool wait_id_readback(VideoSurface& surface, uint64_t timeout_ns);
OVT_RENDER_API void set_id_region_mode(VideoSurface& surface, bool region);
OVT_RENDER_API uint64_t probe_window_downloads(const VideoSurface& surface);
// WI-A.407 (§10.5.7): every plane of slots A and B is read through the renderable copy of gl/probe_readback.h, as on
// a GLES device whose plane textures cannot be read back, and the largest single plane download of slot A's last
// window, in bytes (the 8 KB per plane of the §10.5.7 budget).
OVT_RENDER_API void force_probe_code_copy(VideoSurface& surface, bool force);
OVT_RENDER_API size_t probe_window_plane_bytes(const VideoSurface& surface);
// The raw id-buffer value at device pixel (px, py), 0 = none, also outside the picture where pick() does not look
// (review of WI-A.408b: the whole buffer is cleared every frame).
OVT_RENDER_API uint32_t id_buffer_at(VideoSurface& surface, int px, int py);

// WI-A.408a AT3 (Spec rc126 (#1530)): `pass` becomes unavailable with `reason`, as on a GPU that cannot run it.
OVT_RENDER_API bool force_overlay_pass_failure(VideoSurface& surface, OverlayPass pass, const std::string& reason);

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_SURFACE_OUTPUT_DOWNLOAD_H
