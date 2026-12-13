// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
// C11: ovt/abi/playback_decoder_v1.h (WI-2.171, chapter 7 §7.6.3) compiles self-contained and first, then with the
// analysis ABI header and every other public header through ovt/ovt.h, so the shared-guard copies of ovt_status
// and ovt_ColorDescription coexist (#211).

// clang-format off
#include "ovt/abi/playback_decoder_v1.h"
#include "ovt/abi/analysis_decoder_v1.h"
#include "ovt/ovt.h"
// clang-format on

#include <stddef.h>

_Static_assert(offsetof(ovt_PlaybackOpen, struct_size) == 0, "D4: struct_size first");
_Static_assert(offsetof(ovt_PlaybackFrame, struct_size) == 0, "D4: struct_size first");
_Static_assert(offsetof(ovt_PlaybackDecoderApi, struct_size) == 0, "D4: struct_size first");
_Static_assert(sizeof(ovt_ColorDescription) == 44, "backbone 0.5.6");
_Static_assert(OVT_PLAYBACK_ABI_VERSION == 1, "v1 header");
_Static_assert(OVT_PLAYBACK_SOFTWARE == 0 && OVT_PLAYBACK_PREFER_HW == 1 && OVT_PLAYBACK_REQUIRE_HW == 2,
               "chapter 12 §12.3.9 prefer_hw values");

int ovt_test_playback_abi_header_c(void);
int ovt_test_playback_abi_header_c(void) {
  ovt_PlaybackOpen open = {0};
  ovt_PlaybackFrame frame = {0};
  ovt_PlaybackDecoderApi api = {0};
  open.struct_size = (uint32_t)sizeof(open);
  open.prefer_hw = OVT_PLAYBACK_PREFER_HW;
  open.hw_mask = OVT_PLAYBACK_HW_ALL;
  frame.struct_size = (uint32_t)sizeof(frame);
  api.struct_size = (uint32_t)sizeof(api);
  api.abi_version = OVT_PLAYBACK_ABI_VERSION;
  return (int)open.struct_size + (int)frame.struct_size + (int)api.abi_version;
}
