// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "playback_controller.h"

#include <QElapsedTimer>

#include <algorithm>
#include <chrono>
#include <utility>

#include "models/frame_table.h"
#include "models/selection_model.h"
#include "models/stream_index_model.h"
#include "ovt/cxx/model/frame_rate.hpp"
#include "stream_session.h"

namespace ovt::app {

namespace {

constexpr auto kOrigin = "playback";
// The selection feeds every panel; it is not updated more often than this (60 Hz).
constexpr std::int64_t kMinSelectIntervalNs = 16'000'000;

class SteadyClock final : public PlaybackClock {
 public:
  std::int64_t now_ns() override {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }
};

const char* stop_name(PlaybackController::Stop reason) {
  switch (reason) {
    case PlaybackController::Stop::User:
      return "paused";
    case PlaybackController::Stop::End:
      return "end of stream";
    case PlaybackController::Stop::Navigation:
      return "navigation";
    case PlaybackController::Stop::FileChanged:
      return "file changed";
  }
  return "";
}

}  // namespace

PlaybackController::PlaybackController() : clock_(std::make_shared<SteadyClock>()) {
  timer_.setSingleShot(true);
  timer_.setTimerType(Qt::PreciseTimer);
  connect(&timer_, &QTimer::timeout, this, &PlaybackController::tick);
}

PlaybackController::~PlaybackController() = default;

void PlaybackController::setClock(std::shared_ptr<PlaybackClock> clock) {
  clock_ = clock != nullptr ? std::move(clock) : std::make_shared<SteadyClock>();
}

void PlaybackController::bind(QObject* sessions, QObject* selection) {
  if (playing_) {
    stop(Stop::FileChanged);
  }
  if (sessions_ != nullptr) {
    disconnect(sessions_, nullptr, this, nullptr);
  }
  if (selection_ != nullptr) {
    disconnect(selection_, nullptr, this, nullptr);
  }
  sessions_ = qobject_cast<StreamSessions*>(sessions);
  selection_ = qobject_cast<SelectionModel*>(selection);
  if (sessions_ != nullptr) {
    connect(sessions_, &StreamSessions::activeChanged, this, &PlaybackController::on_active_changed);
  }
  if (selection_ != nullptr) {
    connect(selection_, &SelectionModel::changed, this, &PlaybackController::on_selection_changed);
  }
  on_active_changed();
}

void PlaybackController::on_active_changed() {
  if (playing_) {
    stop(Stop::FileChanged);
  }
  if (index_ != nullptr) {
    disconnect(index_, nullptr, this, nullptr);
  }
  index_ = sessions_ != nullptr ? sessions_->activeIndex() : nullptr;
  if (index_ != nullptr) {
    // A new index for the same file (the index finished building, the file reloaded): the schedule is stale.
    connect(index_, &StreamIndexModel::indexChanged, this, [this] {
      if (playing_) {
        stop(Stop::FileChanged);
      }
      Q_EMIT stateChanged();
    });
  }
  Q_EMIT stateChanged();
}

void PlaybackController::on_selection_changed(int mask) {
  if (playing_ && !selecting_ && (static_cast<unsigned>(mask) & SelectionModel::ChangeFrame) != 0) {
    stop(Stop::Navigation);
  }
}

bool PlaybackController::available() const {
  return index_ != nullptr && index_->frame_count() > 0 && selection_ != nullptr;
}

int PlaybackController::dropped_frames() const {
  return std::max(0, static_cast<int>(max_presented_slot_) - presented_count_);
}

QString PlaybackController::status_text() const {
  if (!playing_) {
    return {};
  }
  if (rate_assumed_) {
    return tr("Playing %1 fps (assumed) · %2 dropped").arg(frame_rate(), 0, 'f', 1).arg(dropped_frames());
  }
  return tr("Playing %1 fps · %2 dropped").arg(frame_rate(), 0, 'f', 1).arg(dropped_frames());
}

QString PlaybackController::rate_assumed_reason() {
  return QString::fromUtf8(model::kFrameCountBaseMessage.data(),
                           static_cast<qsizetype>(model::kFrameCountBaseMessage.size()));
}

bool PlaybackController::activate(const QString& action_id) {
  if (action_id != QLatin1String("navigate.playPause")) {
    return false;
  }
  toggle();
  return true;
}

void PlaybackController::toggle() {
  if (playing_) {
    pause();
  } else {
    play();
  }
}

void PlaybackController::play() {
  if (playing_ || !available()) {
    return;
  }
  // The shown frames in display order.
  const FrameTable& table = index_->frames();
  std::vector<PlaybackFrame> frames;
  frames.reserve(table.size());
  for (std::size_t d = 0; d < table.size(); ++d) {
    const int decode = table.decode_index_of_display(static_cast<int>(d));
    if (decode >= 0 && table.shown(decode)) {
      frames.push_back({decode, static_cast<int>(d), table.pts(decode)});
    }
  }
  if (frames.empty()) {
    return;
  }
  // From the selected frame (the first shown frame at or after it in display order, so a selected frame that is not
  // shown, display index -1 or a hidden one, starts at the first shown frame after its slot, or at the first frame
  // when it has none), or from the first when nothing is selected or the selection is at the end.
  std::size_t first = 0;
  if (const int selected = selection_->frame_decode_index(); selected >= 0) {
    const int display = table.display_index_of(selected);
    first =
        static_cast<std::size_t>(std::lower_bound(frames.begin(), frames.end(), display,
                                                  [](const PlaybackFrame& f, int d) { return f.display_index < d; }) -
                                 frames.begin());
  }
  if (first + 1 >= frames.size()) {
    first = 0;
  }
  const std::int64_t num = table.timebase_num();
  const std::int64_t den = table.timebase_den();
  schedule_ = PlaybackSchedule(
      std::vector<PlaybackFrame>(frames.begin() + static_cast<std::ptrdiff_t>(first), frames.end()), num, den);
  rate_assumed_ = table.rate_assumed();
  presented_.assign(schedule_.size(), 0);
  selected_at_.assign(schedule_.size(), 0);
  skipped_by_tick_ = 0;
  present_ns_ = 0;
  max_present_ns_ = 0;
  late_pictures_ = 0;
  presented_count_ = 0;
  max_presented_slot_ = 0;
  selects_ = 0;
  select_ns_ = 0;
  max_select_ns_ = 0;
  current_slot_ = 0;
  start_ns_ = clock_->now_ns();
  last_select_ns_ = start_ns_;
  playing_ = true;
  if (schedule_.frame(0).decode_index != selection_->frame_decode_index()) {
    select(0);  // started over from the first frame, or from the next shown one: the selection starts at slot 0
  }
  arm();
  Q_EMIT playingChanged();
  Q_EMIT statsChanged();
}

void PlaybackController::pause() {
  if (playing_) {
    stop(Stop::User);
  }
}

void PlaybackController::stop(Stop reason) {
  if (!playing_) {
    return;
  }
  timer_.stop();
  playing_ = false;
  last_stop_ = reason;
  qInfo(
      "OVT: playback stopped (%s): %d of %zu scheduled frames reached the Picture panel, %d dropped, %.0f ms; a "
      "selection took %.1f ms on average, %.1f ms at most; %d frames skipped by late ticks; a picture reached the "
      "panel %.1f ms after its selection on average, %.1f ms at most, %d later than one frame period",
      stop_name(reason), presented_count_, !schedule_.empty() ? schedule_.size() - 1 : 0, dropped_frames(),
      static_cast<double>(clock_->now_ns() - start_ns_) / 1e6,
      selects_ > 0 ? static_cast<double>(select_ns_) / 1e6 / selects_ : 0.0, static_cast<double>(max_select_ns_) / 1e6,
      skipped_by_tick_, presented_count_ > 0 ? static_cast<double>(present_ns_) / 1e6 / presented_count_ : 0.0,
      static_cast<double>(max_present_ns_) / 1e6, late_pictures_);
  Q_EMIT playingChanged();
  Q_EMIT statsChanged();
}

void PlaybackController::select(std::size_t slot) {
  const PlaybackFrame& frame = schedule_.frame(slot);
  current_slot_ = slot;
  selected_at_[slot] = clock_->now_ns();
  selecting_ = true;
  QElapsedTimer handlers;
  handlers.start();
  selection_->selectFrame(frame.decode_index, frame.display_index, QString::fromLatin1(kOrigin));
  selecting_ = false;
  const std::int64_t cost = handlers.nsecsElapsed();
  ++selects_;
  select_ns_ += cost;
  max_select_ns_ = std::max(max_select_ns_, cost);
}

// Wakes at the next frame's due time, measured from the clock as it is now: selecting a frame runs every panel's
// handler on this thread, so a time read before select() would be stale by their cost and every frame would wake that
// late.
void PlaybackController::arm() {
  const std::int64_t now_ns = clock_->now_ns();
  if (current_slot_ + 1 >= schedule_.size()) {
    return;
  }
  const std::int64_t due = start_ns_ + schedule_.due_ns(current_slot_ + 1);
  const std::int64_t earliest = last_select_ns_ + kMinSelectIntervalNs;
  const std::int64_t wait_ns = std::max(due, earliest) - now_ns;
  timer_.start(static_cast<int>(std::max<std::int64_t>(1, (wait_ns + 999'999) / 1'000'000)));
}

void PlaybackController::tick() {
  if (!playing_) {
    return;
  }
  const std::int64_t now = clock_->now_ns();
  const std::size_t slot = schedule_.slot_at(now - start_ns_);
  if (slot > current_slot_) {
    skipped_by_tick_ += static_cast<int>(slot - current_slot_ - 1);
    select(slot);
    last_select_ns_ = now;
    if (!playing_) {
      return;
    }
  }
  if (current_slot_ + 1 >= schedule_.size()) {
    stop(Stop::End);
    return;
  }
  arm();
}

void PlaybackController::framePresented(int display_index) {
  if (schedule_.empty()) {
    return;
  }
  const std::size_t slot = schedule_.slot_of_display(display_index);
  if (slot == 0 || slot >= schedule_.size() || presented_[slot] != 0) {
    return;  // not a frame of this run, the one playback started at, or one already counted
  }
  presented_[slot] = 1;
  if (selected_at_[slot] > 0) {  // 0: this slot was never selected by playback (a picture shown some other way)
    const std::int64_t took = clock_->now_ns() - selected_at_[slot];
    present_ns_ += took;
    max_present_ns_ = std::max(max_present_ns_, took);
    if (slot + 1 < schedule_.size() && took > schedule_.due_ns(slot + 1) - schedule_.due_ns(slot)) {
      ++late_pictures_;
    }
  }
  ++presented_count_;
  max_presented_slot_ = std::max(max_presented_slot_, slot);
  Q_EMIT statsChanged();
}

}  // namespace ovt::app
