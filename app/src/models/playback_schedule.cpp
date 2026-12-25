// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/playback_schedule.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace ovt::app {

PlaybackSchedule::PlaybackSchedule(std::vector<PlaybackFrame> frames, std::int64_t timebase_num,
                                   std::int64_t timebase_den)
    : frames_(std::move(frames)) {
  due_.reserve(frames_.size());
  bool increasing = timebase_num > 0 && timebase_den > 0;
  for (std::size_t i = 1; increasing && i < frames_.size(); ++i) {
    increasing = frames_[i].pts > frames_[i - 1].pts;
  }
  from_timestamps_ = increasing && frames_.size() > 1;
  const double ns_per_tick =
      from_timestamps_ ? 1e9 * static_cast<double>(timebase_num) / static_cast<double>(timebase_den) : 0.0;
  for (std::size_t i = 0; i < frames_.size(); ++i) {
    if (from_timestamps_) {
      due_.push_back(std::llround(static_cast<double>(frames_[i].pts - frames_[0].pts) * ns_per_tick));
    } else {
      due_.push_back(static_cast<std::int64_t>(i) * kFallbackFrameNs);
    }
  }
}

std::size_t PlaybackSchedule::slot_at(std::int64_t elapsed_ns) const {
  if (due_.empty()) {
    return 0;
  }
  // The first slot due after `elapsed_ns`, minus one.
  const auto after = std::upper_bound(due_.begin(), due_.end(), elapsed_ns);
  return after == due_.begin() ? 0 : static_cast<std::size_t>(after - due_.begin()) - 1;
}

std::size_t PlaybackSchedule::slot_of_display(int display_index) const {
  const auto it = std::lower_bound(frames_.begin(), frames_.end(), display_index,
                                   [](const PlaybackFrame& f, int d) { return f.display_index < d; });
  return it != frames_.end() && it->display_index == display_index ? static_cast<std::size_t>(it - frames_.begin())
                                                                   : frames_.size();
}

double PlaybackSchedule::frames_per_second() const {
  if (frames_.size() < 2 || due_.back() <= 0) {
    return 0.0;
  }
  return static_cast<double>(frames_.size() - 1) * 1e9 / static_cast<double>(due_.back());
}

}  // namespace ovt::app
