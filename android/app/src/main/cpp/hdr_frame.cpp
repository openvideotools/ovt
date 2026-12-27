// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// See hdr_frame.h.

#include "hdr_frame.h"

#include <algorithm>

namespace ovt::android_shell {

HdrFrame build_pattern_frame(OutputEncoding encoding, int width, int height) {
  HdrFrame frame;
  if (encoding == OutputEncoding::Srgb8 || width <= 0 || height <= 0) {
    return frame;
  }
  frame.width = width;
  frame.height = height;
  frame.encoding = encoding;
  frame.transfer = encoding == OutputEncoding::Pq10 ? kH273TransferPq : kH273TransferHlg;
  const std::size_t samples = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  for (auto& plane : frame.planes) {
    plane.assign(samples, 0);
  }
  // hdr_pattern.h codes are (R, G, B); the planes are G, B, R.
  constexpr std::array<std::size_t, 3> kCodeOfPlane{1, 2, 0};
  for (const PatternRect& rect : build_test_pattern(width, height, encoding)) {
    const int x0 = std::clamp(rect.x, 0, width);
    const int y0 = std::clamp(rect.y, 0, height);
    const int x1 = std::clamp(rect.x + rect.width, x0, width);
    const int y1 = std::clamp(rect.y + rect.height, y0, height);
    for (std::size_t p = 0; p < 3; ++p) {
      const std::uint16_t code = std::min<std::uint16_t>(rect.code.at(kCodeOfPlane.at(p)), 1023);
      std::vector<std::uint16_t>& plane = frame.planes.at(p);
      for (int y = y0; y < y1; ++y) {
        const auto row = static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        std::fill(plane.begin() + static_cast<std::ptrdiff_t>(row + static_cast<std::size_t>(x0)),
                  plane.begin() + static_cast<std::ptrdiff_t>(row + static_cast<std::size_t>(x1)), code);
      }
    }
  }
  return frame;
}

}  // namespace ovt::android_shell
