// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// PlaybackSchedule (chapter 11 §11.2.3 Play/Pause, FR-DEC-009; WI-1.470): when each frame of a stream is due during
// playback at 1×. The frames are the shown frames in display order from the one playback starts at; frame k is due
// at (pts_k - pts_0) × time base seconds after the start, which is the container frame rate for a constant-rate
// stream and follows the timestamps of a variable-rate one. When the index has no time base, or the timestamps do not
// increase along display order, every frame is due one kFallbackFrameNs after the one before.
// §11.3.8 "25 fps (assumed)" (#1368, #1539; rc126): the 25 fps fallback (FFmpeg's rate for a raw elementary stream).
// No Qt.

#ifndef OVT_APP_MODELS_PLAYBACK_SCHEDULE_H
#define OVT_APP_MODELS_PLAYBACK_SCHEDULE_H

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ovt/cxx/model/frame_rate.hpp"

namespace ovt::app {

// One frame offered to the schedule, in display order.
struct PlaybackFrame {
  int decode_index = -1;
  int display_index = -1;
  std::int64_t pts = 0;
};

class PlaybackSchedule {
 public:
  // One frame at the assumed rate of chapter 06 §6.2.6 (25 fps, #1539).
  static constexpr std::int64_t kFallbackFrameNs =
      std::int64_t{1'000'000'000} * model::kAssumedFrameRate.den / model::kAssumedFrameRate.num;

  PlaybackSchedule() = default;
  // `frames` in display order (shown frames only); the first one is due at 0. The time base is seconds per tick
  // (num / den); den <= 0 means unknown.
  PlaybackSchedule(std::vector<PlaybackFrame> frames, std::int64_t timebase_num, std::int64_t timebase_den);

  [[nodiscard]] std::size_t size() const noexcept { return frames_.size(); }
  [[nodiscard]] bool empty() const noexcept { return frames_.empty(); }
  [[nodiscard]] const PlaybackFrame& frame(std::size_t slot) const { return frames_.at(slot); }
  // When `slot` is due, in ns after the start.
  [[nodiscard]] std::int64_t due_ns(std::size_t slot) const { return due_.at(slot); }
  // True when the due times come from the timestamps; false for the fixed fallback rate.
  [[nodiscard]] bool from_timestamps() const noexcept { return from_timestamps_; }

  // The last slot due at `elapsed_ns` (the frame that should be on screen then); 0 before the second frame is due.
  [[nodiscard]] std::size_t slot_at(std::int64_t elapsed_ns) const;
  // The slot of a display index, or size() when the schedule has no such frame.
  [[nodiscard]] std::size_t slot_of_display(int display_index) const;
  // The frame rate the schedule averages over its length (frames per second); 0 for fewer than two frames.
  [[nodiscard]] double frames_per_second() const;

 private:
  std::vector<PlaybackFrame> frames_;
  std::vector<std::int64_t> due_;
  bool from_timestamps_ = false;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_PLAYBACK_SCHEDULE_H
