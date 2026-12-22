// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The `area` box filter of the normalisation stage (chapter 9 §9.2.4 "Target resolution and kernels"; WI-3.302).
// Internal header of the metrics module (not installed).

#ifndef OVT_SRC_METRICS_NORMALIZE_RESAMPLE_AREA_H
#define OVT_SRC_METRICS_NORMALIZE_RESAMPLE_AREA_H

#include <cstddef>
#include <cstdint>

namespace ovt::metrics {

// One plane of integer samples (1 byte, or 2 bytes little-endian) and its destination.
struct AreaPlane {
  const uint8_t* src = nullptr;
  ptrdiff_t src_stride = 0;
  uint32_t src_w = 0, src_h = 0;
  uint8_t* dst = nullptr;
  ptrdiff_t dst_stride = 0;
  uint32_t dst_w = 0, dst_h = 0;
  uint32_t sample_bytes = 1;
};

// True when `resample_area` can scale src to dst: both sizes are non-zero and dst is not larger than src in either
// dimension (area is a downscale kernel; for any upscale the caller falls back to bicubic, §9.2.4).
[[nodiscard]] bool area_supported(uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h) noexcept;

// Box filter with fractional coverage weights: output sample (j, k) is the mean of the source area
// [j*sw/dw, (j+1)*sw/dw) x [k*sh/dh, (k+1)*sh/dh), every source sample weighted by the length of its overlap. All
// arithmetic is integer, so the result is bit-identical on every platform: the mean is rounded half up, and for an
// integer ratio it is exact whenever the block sum is divisible by the block size. Precondition: area_supported().
void resample_area(const AreaPlane& p) noexcept;

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_NORMALIZE_RESAMPLE_AREA_H
