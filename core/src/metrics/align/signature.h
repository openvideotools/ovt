// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Frame signatures for temporal alignment (chapter 9 §9.3.1 step 2; WI-3.304): the luma plane reduced to 32×18 with
// the exact `area` box filter (integer sums, so the result is identical on every platform), converted to float and
// mean-removed. Internal header of the metrics module (not installed).

#ifndef OVT_SRC_METRICS_ALIGN_SIGNATURE_H
#define OVT_SRC_METRICS_ALIGN_SIGNATURE_H

#include <array>
#include <cstddef>
#include <cstdint>

#include "metrics/normalize/pipeline.h"
#include "ovt/cxx/result.hpp"

namespace ovt::metrics::align {

inline constexpr uint32_t kSignatureWidth = 32;
inline constexpr uint32_t kSignatureHeight = 18;
inline constexpr size_t kSignatureSize = static_cast<size_t>(kSignatureWidth) * kSignatureHeight;  // 576

using Signature = std::array<float, kSignatureSize>;

// Signature of a luma plane: `sample_bytes` is 1 (uint8) or 2 (native-endian uint16). Output cell (cx, cy) is the
// mean of the samples whose centres (x + 0.5, y + 0.5) fall in [cx·W/32, (cx+1)·W/32) × [cy·H/18, (cy+1)·H/18);
// a cell no centre falls in (a plane narrower than 32 or lower than 18 samples) takes the sample nearest to the
// cell centre. OVT_E_INVALID_ARG for an empty plane, a null pointer or a sample size other than 1 or 2.
[[nodiscard]] Result<Signature> compute_signature(const uint8_t* luma, ptrdiff_t stride_bytes, uint32_t width,
                                                  uint32_t height, uint8_t sample_bytes);

// The same for the luma plane of a (cropped) picture view.
[[nodiscard]] Result<Signature> compute_signature(const PictureView& picture);

}  // namespace ovt::metrics::align

#endif  // OVT_SRC_METRICS_ALIGN_SIGNATURE_H
