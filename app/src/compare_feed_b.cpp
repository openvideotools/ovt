// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "compare_feed_b.h"

#include <utility>

#include "compare_controller.h"
#include "models/jobs_model.h"
#include "picture_decode_feed.h"
#ifdef OVT_HAVE_PICTURE_HOST
#include "picture_host.h"
#endif

namespace ovt::app {

CompareFeedB::CompareFeedB(QObject* parent) : QObject(parent), feed_(new PictureDecodeFeed(this)) {
  feed_->setSink([this](const std::shared_ptr<const PictureFrame>& frame) { on_picture(frame); });
  connect(feed_, &PictureDecodeFeed::errorChanged, this, [this] { on_feed_error(); });
}

CompareFeedB::~CompareFeedB() = default;

QObject* CompareFeedB::compare() const {
  return compare_;
}

QObject* CompareFeedB::sessions() const {
  return sessions_;
}

QObject* CompareFeedB::jobs() const {
  return feed_->jobs();
}

void CompareFeedB::set_compare(QObject* compare) {
  auto* controller = qobject_cast<CompareController*>(compare);
  if (compare_ == controller) {
    return;
  }
  if (compare_ != nullptr) {
    disconnect(compare_, nullptr, this, nullptr);
  }
  compare_ = controller;
  if (compare_ != nullptr) {
    connect(compare_, &CompareController::bChanged, this, [this] { refresh(); });
    connect(compare_, &CompareController::selectionBChanged, this, [this] { refresh(); });
  }
  Q_EMIT bindingChanged();
  refresh();
}

void CompareFeedB::set_sessions(QObject* sessions) {
  if (sessions_ == sessions) {
    return;
  }
  sessions_ = sessions;
  Q_EMIT bindingChanged();
  refresh();
}

void CompareFeedB::set_jobs(QObject* jobs) {
  feed_->set_jobs(jobs);
  Q_EMIT bindingChanged();
}

void CompareFeedB::set_host(QObject* host) {
  if (host_ != host) {
    host_ = host;
    Q_EMIT bindingChanged();
  }
}

// B is decoded here when it is a file other than A's (a B that shares A's file waits for WI-2.486d's second decoder).
bool CompareFeedB::serves_file() const {
  return compare_ != nullptr && compare_->b_source() == QLatin1String("file") && !compare_->b_file_id().isEmpty() &&
         !compare_->b_shares_a() && sessions_ != nullptr;
}

void CompareFeedB::refresh() {
  if (in_refresh_) {
    return;
  }
  in_refresh_ = true;
  const int old_held = held_;
  const int old_decoding = decoding_;
  if (!serves_file()) {
    if (!file_.isEmpty()) {  // B went away or became a memory snapshot: the feed lets go of the slot
      file_.clear();
      feed_->set_sessions(nullptr);
      feed_->set_file_id(QString());
      wanted_ = -1;
      held_ = -1;
      decoding_ = -1;
      if (!error_.isEmpty()) {
        error_.clear();
      }
    }
  } else {
    const QString file = compare_->b_file_id();
    if (file != file_) {
      file_ = file;  // set before the sessions: the feed's own first request is dropped as not SelectionB's
      wanted_ = -1;
      held_ = -1;
      error_.clear();
      feed_->set_file_id(file);
      feed_->set_sessions(sessions_);
    }
    const int want = compare_->b_frame_index();
    if (want < 0) {  // past B's end (or B's index not ready): the slot is empty, nothing is decoded
      put(nullptr, -1);
      decoding_ = -1;
      wanted_ = -1;
    } else if (want != held_) {
      put(nullptr, -1);  // not B's frame of the pair: never shown as if it were
      if (want != wanted_ || (!feed_->loading() && error_.isEmpty())) {
        wanted_ = want;
        error_.clear();
        decoding_ = want;
        feed_->request(-1, want);
      } else {
        decoding_ = error_.isEmpty() ? want : -1;
      }
    } else {
      decoding_ = -1;
    }
  }
  in_refresh_ = false;
  if (old_held != held_ || old_decoding != decoding_) {
    Q_EMIT stateChanged();
  }
}

// A picture the feed decoded: B's frame of the pair only when SelectionB still names it.
void CompareFeedB::on_picture(const std::shared_ptr<const PictureFrame>& frame) {
  if (file_.isEmpty() || frame == nullptr || compare_ == nullptr) {
    return;  // idle (not ours), or the feed's "no source" empty state: the slot is managed by refresh()
  }
  const int display = frame->picture.id.display_index();
  if (display != compare_->b_frame_index()) {
    return;  // a late frame of a pair that has moved on
  }
  put(frame, display);
  decoding_ = -1;
  Q_EMIT stateChanged();
}

void CompareFeedB::on_feed_error() {
  if (file_.isEmpty() || feed_->error().isEmpty()) {
    return;
  }
  // A failed decode empties the slot (no last picture is kept) and the message stays until the next success.
  error_ = feed_->error();
  put(nullptr, -1);
  decoding_ = -1;
  Q_EMIT stateChanged();
}

void CompareFeedB::put(std::shared_ptr<const PictureFrame> frame, int display_index) {
  const bool changed = held_ != display_index;
  held_ = display_index;
  if (slot_) {
    slot_(frame);
  }
#ifdef OVT_HAVE_PICTURE_HOST
  else if (auto* picture_host = qobject_cast<PictureHost*>(host_); picture_host != nullptr) {
    picture_host->set_picture_b(std::move(frame));
  }
#endif
  if (compare_ != nullptr && (changed || display_index < 0)) {
    compare_->setHeldB(display_index);
  }
}

}  // namespace ovt::app
