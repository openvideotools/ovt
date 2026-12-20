// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Hardware decoder probe of `ovt doctor` (chapter 12 §12.2.16 step 2, WI-4.544). It uses only the public C API of
// ovt/decode.h, so the CLI compiles it directly (like core/src/container/diagnostics.cpp) and adds no export to
// libovt-core.

#ifndef OVT_CORE_DECODE_HW_PROBE_H
#define OVT_CORE_DECODE_HW_PROBE_H

#include <string>
#include <vector>

namespace ovt::decode {

// One codec at one picture height.
struct HwProbeRow {
  std::string codec;    // "h264", "h265", "av1"
  int height = 0;       // 1080 or 2160
  std::string status;   // "ok": opened with hardware required and decoded the 2 frames; "unavailable": no hardware
                        // path (OVT_E_UNSUPPORTED); "fail": any other error (see detail)
  std::string decoder;  // ovt_decoder_id() when ok ("ffmpeg:hevc_videotoolbox"), else empty
  std::string detail;   // the failing step and status text; empty when ok
};

// Opens each embedded 2-frame stream with ovt_decoder_open(stream, 2 /* hardware required */) and decodes it. Never
// throws; every failure is a row.
[[nodiscard]] std::vector<HwProbeRow> probe_hw_decoders();

}  // namespace ovt::decode

#endif  // OVT_CORE_DECODE_HW_PROBE_H
