// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "platform/external_window_handover.h"

#include <string>
#include <utility>

namespace ovt::app {

ExternalWindowHandover::ExternalWindowHandover(RefFn acquire, RefFn release, std::chrono::milliseconds bound)
    : acquire_(acquire), release_(release), bound_(bound) {}

ExternalWindowHandover::~ExternalWindowHandover() {
  const std::scoped_lock lock(mutex_);
  if (leaving_ != nullptr) {
    release_(std::exchange(leaving_, nullptr));
  }
  if (renderer_window_ != nullptr) {
    release_(std::exchange(renderer_window_, nullptr));
  }
}

void ExternalWindowHandover::publish(void* window, int width, int height) {
  const std::scoped_lock lock(mutex_);
  published_.window = window;
  published_.width = window != nullptr ? width : 0;
  published_.height = window != nullptr ? height : 0;
  ++published_.generation;
}

bool ExternalWindowHandover::withdraw() {
  std::unique_lock lock(mutex_);
  void* const gone = published_.window;
  published_ = Frame{nullptr, 0, 0, published_.generation + 1, 0};
  if (gone != nullptr) {
    withdrawn_ = true;
  }
  if (gone == nullptr || !in_frame_ || frame_window_ != gone) {
    return true;  // nothing draws into it now; the next frame sees no window and leaves it
  }
  // §11.5.5 item 6: wait only for the frame in flight, at most the bound.
  return frame_ended_.wait_for(lock, bound_, [this] { return !in_frame_; });
}

ExternalWindowHandover::Frame ExternalWindowHandover::begin_frame(const void* renderer) {
  const std::scoped_lock lock(mutex_);
  const bool same_again = withdrawn_ && renderer_window_ != nullptr && published_.window == renderer_window_;
  if (published_.window != renderer_window_ || same_again) {
    // A new window (or none): the renderer leaves the old one in this frame and drops its reference at end_frame().
    if (leaving_ != nullptr) {
      release_(leaving_);  // a frame that never ended (should not happen): do not leak
    }
    leaving_ = renderer_window_;
    presented_ = false;
    // The same address published again after a withdraw() is another surface: leave it in this frame, take it in
    // the next (its generation differs, so the renderer retargets to it as to any new window).
    renderer_window_ = same_again ? nullptr : published_.window;
    if (renderer_window_ != nullptr) {
      acquire_(renderer_window_);
      ++take_;
      take_renderer_ = renderer;
    }
  } else if (renderer_window_ != nullptr && renderer != take_renderer_) {
    ++take_;  // another renderer continues the hold on the same window: it is that renderer's now
    take_renderer_ = renderer;
    presented_ = false;  // #2129: what the earlier renderer presented is not this one's
  }
  withdrawn_ = false;
  in_frame_ = true;
  frame_window_ = renderer_window_;
  frame_start_ = std::chrono::steady_clock::now();
  stage_start_ = frame_start_;
  stage_ = "begin";
  if (same_again) {
    const Frame leave{nullptr, 0, 0, published_.generation, 0};
    ++published_.generation;
    return leave;
  }
  Frame frame = published_;
  frame.take = renderer_window_ != nullptr ? take_ : 0;
  return frame;
}

void ExternalWindowHandover::end_frame() {
  void* drop = nullptr;
  {
    const std::scoped_lock lock(mutex_);
    in_frame_ = false;
    frame_window_ = nullptr;
    drop = std::exchange(leaving_, nullptr);
  }
  frame_ended_.notify_all();
  if (drop != nullptr) {
    release_(drop);
  }
}

void ExternalWindowHandover::release_renderer(std::uint64_t take) {
  void* drop = nullptr;
  void* left = nullptr;
  {
    const std::scoped_lock lock(mutex_);
    if (in_frame_) {
      return;  // end_frame() first; never drop the window of a frame in flight
    }
    if (take != take_) {
      return;  // another hold since (the new shell's renderer): not this renderer's to drop
    }
    drop = std::exchange(renderer_window_, nullptr);
    left = std::exchange(leaving_, nullptr);
    withdrawn_ = false;
    presented_ = false;
  }
  if (left != nullptr) {
    release_(left);
  }
  if (drop != nullptr) {
    release_(drop);
  }
}

bool ExternalWindowHandover::claim(const void* owner) {
  const std::scoped_lock lock(mutex_);
  if (owner_ == nullptr) {
    owner_ = owner;
    presented_ = false;  // #2129: a new claim waits for a present of its own
  }
  return owner_ == owner;
}

bool ExternalWindowHandover::unclaim(const void* owner) {
  const std::scoped_lock lock(mutex_);
  if (owner_ != owner || owner == nullptr) {
    return false;
  }
  owner_ = nullptr;
  return true;
}

const void* ExternalWindowHandover::owner() const {
  const std::scoped_lock lock(mutex_);
  return owner_;
}

void ExternalWindowHandover::set_presented(bool presented) {
  const std::scoped_lock lock(mutex_);
  presented_ = presented && renderer_window_ != nullptr;
}

bool ExternalWindowHandover::presented() const {
  const std::scoped_lock lock(mutex_);
  return presented_;
}

bool ExternalWindowHandover::renderer_holds() const {
  const std::scoped_lock lock(mutex_);
  return renderer_window_ != nullptr;
}

bool ExternalWindowHandover::renderer_holds_only_published() const {
  const std::scoped_lock lock(mutex_);
  if (leaving_ != nullptr || renderer_window_ == nullptr) {
    return leaving_ == nullptr;
  }
  // withdrawn_: the window it holds was withdrawn since it took it (also when the same address came back).
  return !withdrawn_ && renderer_window_ == published_.window;
}

void ExternalWindowHandover::mark_stage(const char* stage) {
  const std::scoped_lock lock(mutex_);
  if (in_frame_) {
    stage_ = stage;
    stage_start_ = std::chrono::steady_clock::now();
  }
}

std::string ExternalWindowHandover::frame_in_flight() const {
  const std::scoped_lock lock(mutex_);
  if (!in_frame_) {
    return "the frame has ended since";
  }
  using std::chrono::duration_cast;
  using std::chrono::milliseconds;
  const auto now = std::chrono::steady_clock::now();
  return "ran " + std::to_string(duration_cast<milliseconds>(now - frame_start_).count()) + " ms, in '" + stage_ +
         "' for " + std::to_string(duration_cast<milliseconds>(now - stage_start_).count()) + " ms";
}

bool ExternalWindowHandover::in_frame() const {
  const std::scoped_lock lock(mutex_);
  return in_frame_;
}

std::uint64_t ExternalWindowHandover::generation() const {
  const std::scoped_lock lock(mutex_);
  return published_.generation;
}

}  // namespace ovt::app
