// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The WI-0.052 test pattern as a decoded picture for VideoSurface (WI-A.401b part 2, chapter 10 §10.4.3): the frame
// hdr_surface.cpp sends with set_frame() on the NATIVE GL path. Platform-independent, so the host test
// android/app/src/test/cpp/test_hdr_frame.cpp checks it without the NDK.
//
// Conversion (Reviewer D's C5): none. The pattern's colours are already full-range 10-bit R'G'B' codes in the output's
// encoding (hdr_pattern.h), so the frame carries them unchanged as a 4:4:4 identity-matrix picture (H.273
// MatrixCoefficients 0, planes G, B, R as the renderer's GBR order), full range, BT.2020 primaries and the PQ or HLG
// transfer. A YCbCr 4:2:0 (P010-like) frame would add a lossy BT.2020 NCL matrix and chroma subsampling at every
// patch edge for no gain: the renderer reads both. Samples are 16-bit little-endian words with the code in the low 10
// bits, the layout of PlaneData.sample_bytes == 2.

#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "hdr_pattern.h"

namespace ovt::android_shell {

// H.273 code points of the frame's colour description.
inline constexpr std::uint8_t kH273PrimariesBt2020 = 9;
inline constexpr std::uint8_t kH273TransferPq = 16;
inline constexpr std::uint8_t kH273TransferHlg = 18;
inline constexpr std::uint8_t kH273MatrixIdentity = 0;

// The pattern frame's fixed size: the renderer scales it to the window, and a fixed size keeps the upload once per
// encoding (resizes do not rebuild it).
inline constexpr int kFrameWidth = 960;
inline constexpr int kFrameHeight = 540;

struct HdrFrame {
  int width = 0;
  int height = 0;
  OutputEncoding encoding = OutputEncoding::Srgb8;
  std::uint8_t transfer = 0;                         // H.273 TransferCharacteristics
  std::array<std::vector<std::uint16_t>, 3> planes;  // G, B, R; width * height samples each, no row padding

  // The code of plane `p` (0 = G, 1 = B, 2 = R) at (x, y).
  [[nodiscard]] std::uint16_t at(int p, int x, int y) const {
    return planes.at(static_cast<std::size_t>(p))
        .at((static_cast<std::size_t>(y) * static_cast<std::size_t>(width)) + static_cast<std::size_t>(x));
  }
};

// The pattern of build_test_pattern(width, height, encoding) as a frame: black, then each rectangle in order.
// `encoding` must be Pq10 or Hlg10 (the SDR display keeps the plain-GLES pattern until WI-A.454); Srgb8 gives an
// empty frame.
HdrFrame build_pattern_frame(OutputEncoding encoding, int width = kFrameWidth, int height = kFrameHeight);

}  // namespace ovt::android_shell
