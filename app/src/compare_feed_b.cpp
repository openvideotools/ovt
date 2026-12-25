// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "compare_feed_b.h"

#include <utility>

#include "compare_controller.h"
#include "models/jobs_model.h"
#include "picture_decode_feed.h"
#include "playback_controller.h"
#ifdef OVT_HAVE_PICTURE_HOST
#include "picture_host.h"
#endif

namespace ovt::app {

CompareFeedB::CompareFeedB(QObject* parent) : QObject(parent), feed_(new PictureDecodeFeed(this)) {
  feed_->setSink([this](const std::shared_ptr<const PictureFrame>& frame) { on_picture(frame); });
  connect(feed_, &PictureDecodeFeed::errorChanged, this, [this] { on_feed_state(); });
  connect(feed_, &PictureDecodeFeed::loadingChanged, this, [this] { on_feed_state(); });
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

QObject* CompareFeedB::playback() const {
  return playback_;
}

void CompareFeedB::set_playback(QObject* playback) {
  auto* controller = qobject_cast<PlaybackController*>(playback);
  if (playback_ == controller) {
    return;
  }
  if (playback_ != nullptr) {
    disconnect(playback_, nullptr, this, nullptr);
  }
  playback_ = controller;
  if (playback_ != nullptr) {
    connect(playback_, &PlaybackController::playingChanged, this, [this] { refresh(); });
  }
  Q_EMIT bindingChanged();
  refresh();
}

void CompareFeedB::set_host(QObject* host) {
  if (host_ != host) {
    host_ = host;
    Q_EMIT bindingChanged();
  }
}

// B is decoded here when it is a project file; a B that is A's own file uses the session's second decoder (WI-2.486d).
bool CompareFeedB::serves_file() const {
  return compare_ != nullptr && compare_->b_source() == QLatin1String("file") && !compare_->b_file_id().isEmpty() &&
         sessions_ != nullptr;
}

bool CompareFeedB::playing() const {
  return playback_ != nullptr && playback_->playing();
}

bool CompareFeedB::lagging() const {
  return playing() && held_ >= 0 && compare_ != nullptr && held_ != compare_->b_frame_index();
}

// B is no longer a file this feed serves (it went away or became a memory snapshot): the feed lets go of the slot.
void CompareFeedB::release() {
  if (file_.isEmpty()) {
    return;
  }
  file_.clear();
  second_ = false;
  feed_->set_sessions(nullptr);
  feed_->set_second_decoder(false);
  feed_->set_file_id(QString());
  wanted_ = -1;
  held_ = -1;
  decoding_ = -1;
  error_.clear();
}

// B's frame `want` is not in the slot. Paused or stepping: empty it (a frame that is not the pair's is never shown as
// if it were) and ask for the exact one. Playing: B follows best effort and never makes A wait: the slot keeps B's
// newest finished frame, marked "not in step" while it is not SelectionB's (`lagging`), and B's newest wanted frame is
// requested (the feed holds one request in flight and one waiting, so older ones are replaced).
// SPEC-ASSUMPTION(#1493): the lag marker and the exact frame on stop are the ruling's (8049512435).
void CompareFeedB::request_pair(int want) {
  if (!playing()) {
    put(nullptr, -1);
  }
  if (want != wanted_ || (!feed_->loading() && error_.isEmpty())) {
    wanted_ = want;
    error_.clear();
    decoding_ = playing() ? -1 : want;
    feed_->request(-1, want);
  } else {
    decoding_ = error_.isEmpty() && !playing() ? want : -1;
  }
}

void CompareFeedB::refresh() {
  if (in_refresh_) {
    return;
  }
  in_refresh_ = true;
  const int old_held = held_;
  const int old_decoding = decoding_;
  const bool old_lag = lagging();
  if (!serves_file()) {
    release();
  } else {
    const QString file = compare_->b_file_id();
    const bool shares = compare_->b_shares_a();
    if (file != file_ || shares != second_) {
      file_ = file;  // set before the sessions: the feed's own first request is dropped as not SelectionB's
      second_ = shares;
      wanted_ = -1;
      held_ = -1;
      error_.clear();
      feed_->set_second_decoder(shares);  // B is A's file: its own decoder instance, never A's
      feed_->set_file_id(file);
      feed_->set_sessions(sessions_);
    }
    const int want = compare_->b_frame_index();
    if (want < 0) {  // past B's end (or B's index not ready): the slot is empty, nothing is decoded
      put(nullptr, -1);
      decoding_ = -1;
      wanted_ = -1;
    } else if (want != held_) {
      request_pair(want);
    } else {
      decoding_ = -1;
    }
  }
  in_refresh_ = false;
  if (old_held != held_ || old_decoding != decoding_ || old_lag != lagging()) {
    Q_EMIT stateChanged();
  }
}

// A picture the feed decoded: B's frame of the pair only when SelectionB still names it.
void CompareFeedB::on_picture(const std::shared_ptr<const PictureFrame>& frame) {
  if (file_.isEmpty() || frame == nullptr || compare_ == nullptr) {
    return;  // idle (not ours), or the feed's "no source" empty state: the slot is managed by refresh()
  }
  const int display = frame->picture.id.display_index();
  const int want = compare_->b_frame_index();
  if (playing()) {
    // B lags: any frame B's newest request produced, but never one past B's end (a decode still in flight when A
    // passes B's last frame) and never an older one than the slot holds (a superseded request landing late).
    if (want < 0 || display <= held_) {
      return;
    }
  } else if (display != want) {
    return;  // a late frame of a pair that has moved on: paused, the slot never keeps it
  }
  put(frame, display);
  decoding_ = -1;
  Q_EMIT stateChanged();
}

// The feed's state changed: when it is idle and the frame being waited for did not arrive, the decode failed (or was
// cancelled). Keyed on the feed going idle, not on its error text changing, so the same message twice in a row at
// different frames still ends the "decoding" state.
void CompareFeedB::on_feed_state() {
  if (file_.isEmpty() || feed_->loading() || decoding_ < 0 || held_ == decoding_ || feed_->error().isEmpty()) {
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
    slot_(std::move(frame));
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
