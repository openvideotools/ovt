// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// GPU and display probe for `ovt doctor` (chapter 12 §12.2.16, WI-4.544). A render header, not part of the C API of
// core/include.

#ifndef OVT_RENDER_PROBE_H
#define OVT_RENDER_PROBE_H

#include "ovt/render/render_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Probes the Vulkan devices (through libplacebo, headless: no window, no swapchain) and the display
 * (display_probe() of §10.4.5 on the default target) and returns one JSON object:
 *
 *   {"gpu":{"available":bool,"error":"…","devices":[{"name","type","api_version","driver_version","vendor_id",
 *    "device_id"}],"selected":"<device name>","glsl_version":N,"max_texture_2d":N,
 *    "r16_unorm":bool},
 *    "displays":[{"hdr_capable","hdr_active","headroom","potential_headroom","sdr_white_nits","max_nits","min_nits",
 *    "max_fall_nits","supports_pq","supports_hlg","supports_scrgb","wide_gamut","primaries","source","reason",
 *    "platform_detail"}]}
 *
 * Never throws and reports every failure inside the JSON (`available:false` plus `error`). The string is owned by the
 * library and valid until the next call on the same thread.
 */
OVT_RENDER_API const char* ovt_render_probe_json(void) noexcept;

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // OVT_RENDER_PROBE_H
