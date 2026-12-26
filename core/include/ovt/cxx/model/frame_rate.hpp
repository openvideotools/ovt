// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The assumed frame rate of a stream in the frame-count time base (chapter 06 §6.2.6, issue #1539).
// C++ helper header (D22): semi-public, no ABI promise, never included from a C header.
//
// An elementary stream without usable stream timing is indexed in the 1/1 frame-count base (pts = display slot)
// and carries Info SYN-GEN-0104. The index never invents seconds; every consumer that needs a rate (playback,
// Timeline seconds, frame navigation, `ovt index` bit rate, the metrics coded source) treats that base as
// kAssumedFrameRate frames per second and shows the rate as assumed. 25 fps is the default of FFmpeg's raw H.264,
// H.265 and AV1 readers, so OVT and FFmpeg time such files alike.
// SPEC-ASSUMPTION(#1539): §6.2.6 does not name the assumed rate until the ruling is folded in.

#ifndef OVT_CXX_MODEL_FRAME_RATE_HPP
#define OVT_CXX_MODEL_FRAME_RATE_HPP

#include <algorithm>
#include <cstdint>
#include <string_view>

#include "ovt_model_generated.h"

namespace ovt::model {

/// The rate assumed for the frame-count base, as a fraction (frames per second = num / den).
struct FrameRate {
  std::int32_t num = 0;
  std::int32_t den = 1;
  [[nodiscard]] constexpr double fps() const noexcept { return static_cast<double>(num) / den; }
};
inline constexpr FrameRate kAssumedFrameRate{25, 1};

/// The diagnostic that marks the frame-count base, and its §7.9 message (the tooltip of the "(assumed)" readout).
inline constexpr std::string_view kFrameCountBaseCode = "SYN-GEN-0104";
inline constexpr std::string_view kFrameCountBaseMessage = "no timing information; frame-count time base";

/// True when the index carries SYN-GEN-0104, i.e. its elementary-stream frames are in the frame-count base.
[[nodiscard]] inline bool has_frame_count_base(const fb::StreamIndex& index) noexcept {
  const auto* diags = index.diagnostics();
  return diags != nullptr && std::ranges::any_of(*diags, [](const fb::Diagnostic* d) {
           return d->code() != nullptr &&
                  std::string_view(d->code()->c_str(), d->code()->size()) == kFrameCountBaseCode;
         });
}

/// True when `timebase_num / timebase_den` of a frame of `index` is the frame-count base: 1/1 and SYN-GEN-0104
/// present (`frame_count_base` is has_frame_count_base(index), computed once by the caller). A container that
/// really has a 1/1 time base carries no SYN-GEN-0104 and is not affected.
[[nodiscard]] constexpr bool is_frame_count_base(bool frame_count_base, std::int64_t timebase_num,
                                                 std::int64_t timebase_den) noexcept {
  return frame_count_base && timebase_num == 1 && timebase_den == 1;
}

/// The time base to schedule and measure seconds in: the frame's own, or 1/kAssumedFrameRate for the frame-count
/// base (pts counts display slots there, so one slot lasts 1/25 s).
struct TimeBase {
  std::int64_t num = 0;
  std::int64_t den = 0;
  bool assumed = false;
};
[[nodiscard]] constexpr TimeBase effective_time_base(bool frame_count_base, std::int64_t timebase_num,
                                                     std::int64_t timebase_den) noexcept {
  if (is_frame_count_base(frame_count_base, timebase_num, timebase_den)) {
    return TimeBase{kAssumedFrameRate.den, kAssumedFrameRate.num, true};
  }
  return TimeBase{timebase_num, timebase_den, false};
}

}  // namespace ovt::model

#endif  // OVT_CXX_MODEL_FRAME_RATE_HPP
