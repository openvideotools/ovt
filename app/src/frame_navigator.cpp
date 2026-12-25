// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "frame_navigator.h"

#include "models/frame_navigation.h"
#include "models/selection_model.h"
#include "models/stream_index_model.h"
#include "stream_session.h"

namespace ovt::app {

namespace {
constexpr auto kOrigin = "navigator";
constexpr auto kOpenOrigin = "open";
}  // namespace

FrameNavigator::FrameNavigator() = default;
FrameNavigator::~FrameNavigator() = default;

void FrameNavigator::bind(QObject* sessions, QObject* selection) {
  if (sessions_ != nullptr) {
    disconnect(sessions_, nullptr, this, nullptr);
  }
  if (selection_ != nullptr) {
    disconnect(selection_, nullptr, this, nullptr);
  }
  sessions_ = qobject_cast<StreamSessions*>(sessions);
  selection_ = qobject_cast<SelectionModel*>(selection);
  if (sessions_ != nullptr) {
    connect(sessions_, &StreamSessions::activeChanged, this, [this] { on_active_changed(); });
  }
  if (selection_ != nullptr) {
    connect(selection_, &SelectionModel::changed, this, [this](int mask) {
      if ((static_cast<unsigned>(mask) & (SelectionModel::ChangeFrame | SelectionModel::ChangeOrder)) != 0) {
        Q_EMIT stateChanged();
      }
    });
  }
  on_active_changed();
}

void FrameNavigator::on_active_changed() {
  if (index_ != nullptr) {
    disconnect(index_, nullptr, this, nullptr);
  }
  index_ = sessions_ != nullptr ? sessions_->activeIndex() : nullptr;
  if (index_ != nullptr) {
    connect(index_, &StreamIndexModel::indexChanged, this, [this] {
      select_first_frame_if_none();
      Q_EMIT stateChanged();
    });
    connect(index_, &StreamIndexModel::orderChanged, this, [this] { sync_order(); });
  }
  sync_order();
  select_first_frame_if_none();
}

// SPEC-ASSUMPTION(#1493): initial selection per the ruling on #1493 (8049512435), not yet in §11.4.1.
// WI-2.486c (§11.4.1): a file whose index is ready and that has no selected frame shows its first frame in display
// order, origin "open". It is a plain Selection change: it does not touch PlaybackController (nothing plays yet, or
// the selection it makes is the one playback would start from) and does not mark the project modified.
void FrameNavigator::select_first_frame_if_none() {
  if (index_ == nullptr || selection_ == nullptr || index_->frame_count() <= 0 ||
      selection_->frame_decode_index() >= 0) {
    return;
  }
  const int decode = index_->frames().decode_index_of_display(0);
  if (decode < 0) {
    return;
  }
  selection_->selectFrame(decode, index_->displayIndexOf(decode), QString::fromLatin1(kOpenOrigin));
}

void FrameNavigator::sync_order() {
  if (index_ != nullptr && selection_ != nullptr) {
    selection_->setDisplayOrder(index_->display_order(), QString::fromLatin1(kOrigin));
  }
  Q_EMIT stateChanged();
}

bool FrameNavigator::display_order() const {
  return index_ != nullptr && index_->display_order();
}

void FrameNavigator::set_display_order(bool display) {
  if (index_ != nullptr && index_->display_order() != display) {
    index_->set_display_order(display);  // orderChanged -> sync_order()
  }
}

void FrameNavigator::toggleOrder() {
  set_display_order(!display_order());
}

bool FrameNavigator::handles(const QString& action_id) {
  return parse_move(action_id.toStdString()).has_value();
}

bool FrameNavigator::available() const {
  return index_ != nullptr && index_->frame_count() > 0;
}

int FrameNavigator::frame_count() const {
  return index_ != nullptr ? index_->frame_count() : 0;
}

int FrameNavigator::position() const {
  if (index_ == nullptr || selection_ == nullptr) {
    return -1;
  }
  return index_->positionOf(selection_->frame_decode_index());
}

bool FrameNavigator::can_move(const char* action_id) const {
  if (!available() || selection_ == nullptr) {
    return false;
  }
  const auto move = parse_move(action_id);
  return move && navigation_target(index_->frames(), selection_->frame_decode_index(), *move).has_value();
}

bool FrameNavigator::can_step_back() const {
  return can_move("navigate.previous");
}

bool FrameNavigator::can_step_forward() const {
  return can_move("navigate.next");
}

void FrameNavigator::select(int decode_index) {
  selection_->selectFrame(decode_index, index_->displayIndexOf(decode_index), QString::fromLatin1(kOrigin));
}

int FrameNavigator::targetFor(StreamIndexModel* model, int current, const QString& action_id) {
  const auto move = parse_move(action_id.toStdString());
  if (!move || model == nullptr) {
    return -1;
  }
  return navigation_target(model->frames(), current, *move).value_or(-1);
}

bool FrameNavigator::navigate(const QString& action_id) {
  const auto move = parse_move(action_id.toStdString());
  if (!move || !available() || selection_ == nullptr) {
    return false;
  }
  const auto target = navigation_target(index_->frames(), selection_->frame_decode_index(), *move);
  if (!target) {
    return false;
  }
  select(*target);
  return true;
}

bool FrameNavigator::goToPosition(int position) {
  if (!available() || selection_ == nullptr || position < 0 || position >= index_->frame_count()) {
    return false;
  }
  const int decode = index_->decodeIndexAt(position);
  if (decode < 0 || decode == selection_->frame_decode_index()) {
    return false;
  }
  select(decode);
  return true;
}

}  // namespace ovt::app
