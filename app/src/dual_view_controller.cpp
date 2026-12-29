// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// See dual_view_controller.h (WI-2.489).

#include "dual_view_controller.h"

#include <QJsonValue>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <utility>

#include "project.h"
#include "stream_session.h"

namespace ovt::app {

namespace {

constexpr double kEpsilon = 1e-9;

bool same(double a, double b) {
  return std::fabs(a - b) <= kEpsilon;
}

QString percent(double zoom) {
  return QStringLiteral("%1%").arg(std::lround(zoom * 100.0));
}

}  // namespace

DualViewController::DualViewController(QObject* parent) : QObject(parent) {
  // B's overlays come from B's own store; its frame is DualViewController::frameBDecodeIndex (the feed's), so no
  // Selection and no active-stream codec is bound here.
  modes_b_.bind(&analysis_b_, nullptr, nullptr);
  connect(&modes_b_, &OverlayModes::changed, this, [this] {
    if (!syncing_ && lock_overlay_ && modes_a_ != nullptr && modes_a_->mode() != modes_b_.mode()) {
      mirror_overlay(&modes_b_, modes_a_.data());
    }
    touch_status();
  });
}

DualViewController::~DualViewController() = default;

// ---- Activation ------------------------------------------------------------------------------------------------

void DualViewController::set_active(bool on) {
  if (on == active_) {
    return;
  }
  active_ = on;
  if (compare_ != nullptr) {
    compare_->set_dual_view(on);  // Compare and Dual view are exclusive: the mode returns to Single
  }
  if (on) {
    sync_all();
    recompute_frame_b();
  }
  Q_EMIT activeChanged();
}

void DualViewController::set_arrangement(int arrangement) {
  const int clamped = arrangement == Vertical ? Vertical : Horizontal;
  if (clamped != arrangement_) {
    arrangement_ = clamped;
    Q_EMIT arrangementChanged();
  }
}

bool DualViewController::handleAction(const QString& id) {
  if (id == QLatin1String("view.dualView")) {
    set_active(!active_);
    return true;
  }
  return false;
}

// ---- Locks -----------------------------------------------------------------------------------------------------

void DualViewController::set_lock_frame(bool on) {
  if (on == lock_frame_) {
    return;
  }
  lock_frame_ = on;
  recompute_frame_b();
  Q_EMIT locksChanged();
  touch_status();
}

void DualViewController::set_lock_zoom(bool on) {
  if (on == lock_zoom_) {
    return;
  }
  lock_zoom_ = on;
  if (on) {
    mirror_view(a_, b_);
  }
  Q_EMIT locksChanged();
  touch_status();
}

void DualViewController::set_lock_pan(bool on) {
  if (on == lock_pan_) {
    return;
  }
  lock_pan_ = on;
  if (on) {
    mirror_view(a_, b_);
  }
  Q_EMIT locksChanged();
  touch_status();
}

void DualViewController::set_lock_plane(bool on) {
  if (on == lock_plane_) {
    return;
  }
  lock_plane_ = on;
  if (on) {
    on_plane_changed(a_);
  }
  Q_EMIT locksChanged();
  touch_status();
}

void DualViewController::set_lock_overlay(bool on) {
  if (on == lock_overlay_) {
    return;
  }
  lock_overlay_ = on;
  if (on && modes_a_ != nullptr) {
    mirror_overlay(modes_a_, &modes_b_);
  }
  Q_EMIT locksChanged();
  touch_status();
}

// ---- Wiring ----------------------------------------------------------------------------------------------------

void DualViewController::set_controller_a(PictureController* controller) {
  if (a_ == controller) {
    return;
  }
  if (a_ != nullptr) {
    disconnect(a_, nullptr, this, nullptr);
  }
  a_ = controller;
  if (a_ != nullptr) {
    connect(a_, &PictureController::viewChanged, this, [this] { on_view_changed(a_); });
    connect(a_, &PictureController::planeChanged, this, [this] { on_plane_changed(a_); });
  }
  Q_EMIT wiringChanged();
}

void DualViewController::set_controller_b(PictureController* controller) {
  if (b_ == controller) {
    return;
  }
  if (b_ != nullptr) {
    disconnect(b_, nullptr, this, nullptr);
  }
  b_ = controller;
  if (b_ != nullptr) {
    connect(b_, &PictureController::viewChanged, this, [this] { on_view_changed(b_); });
    connect(b_, &PictureController::planeChanged, this, [this] { on_plane_changed(b_); });
  }
  Q_EMIT wiringChanged();
}

void DualViewController::set_compare(CompareController* compare) {
  if (compare_ == compare) {
    return;
  }
  if (compare_ != nullptr) {
    disconnect(compare_, nullptr, this, nullptr);
  }
  compare_ = compare;
  if (compare_ != nullptr) {
    connect(compare_, &CompareController::selectionBChanged, this, [this] { recompute_frame_b(); });
    compare_->set_dual_view(active_);
  }
  Q_EMIT wiringChanged();
}

void DualViewController::set_modes_a(OverlayModes* modes) {
  if (modes_a_ == modes) {
    return;
  }
  if (modes_a_ != nullptr) {
    disconnect(modes_a_, nullptr, this, nullptr);
  }
  modes_a_ = modes;
  if (modes_a_ != nullptr) {
    connect(modes_a_, &OverlayModes::changed, this, [this] {
      if (!syncing_ && lock_overlay_ && modes_a_ != nullptr && modes_a_->mode() != modes_b_.mode()) {
        mirror_overlay(modes_a_, &modes_b_);
      }
      touch_status();
    });
  }
  Q_EMIT wiringChanged();
}

// ---- Sync set --------------------------------------------------------------------------------------------------

// B takes A's value of every locked property.
void DualViewController::sync_all() {
  mirror_view(a_, b_);
  on_plane_changed(a_);
  if (lock_overlay_ && modes_a_ != nullptr) {
    mirror_overlay(modes_a_, &modes_b_);
  }
}

// Copies the locked part of `from`'s ViewState to `to`. `fit` follows the zoom lock (a fitted picture stays fitted).
void DualViewController::mirror_view(PictureController* from, PictureController* to) {
  if (from == nullptr || to == nullptr || syncing_ || (!lock_zoom_ && !lock_pan_)) {
    return;
  }
  const PictureController::ViewSnapshot src = from->viewSnapshot();
  PictureController::ViewSnapshot dst = to->viewSnapshot();
  const PictureController::ViewSnapshot before = dst;
  // A fitted source fits B too, which also centres B's pan: a fit has no pan of its own, so this holds even when only
  // the zoom is locked.
  if (lock_zoom_) {
    dst.zoom = src.zoom;
    dst.fit = src.fit;
  }
  if (lock_pan_) {
    dst.pan_x = src.pan_x;
    dst.pan_y = src.pan_y;
    if (!src.fit) {
      dst.fit = false;
    }
  }
  if (dst.fit == before.fit && same(dst.zoom, before.zoom) && same(dst.pan_x, before.pan_x) &&
      same(dst.pan_y, before.pan_y)) {
    return;
  }
  syncing_ = true;
  if (dst.fit) {
    to->fitToView();
  } else {
    to->restoreView(dst);
  }
  syncing_ = false;
  touch_status();
}

void DualViewController::on_view_changed(PictureController* from) {
  if (syncing_ || !active_) {
    touch_status();
    return;
  }
  mirror_view(from, from == a_ ? b_.data() : a_.data());
  touch_status();
}

void DualViewController::on_plane_changed(PictureController* from) {
  if (!syncing_ && active_ && lock_plane_ && a_ != nullptr && b_ != nullptr && from != nullptr) {
    PictureController* to = from == a_ ? b_.data() : a_.data();
    if (to->plane_mode() != from->plane_mode() || to->stage() != from->stage()) {
      syncing_ = true;
      to->set_plane_mode(from->plane_mode());
      to->set_stage(from->stage());
      syncing_ = false;
    }
  }
  touch_status();
}

void DualViewController::mirror_overlay(OverlayModes* from, OverlayModes* to) {
  if (from == nullptr || to == nullptr || syncing_ || from->mode() == to->mode()) {
    return;
  }
  syncing_ = true;
  to->setMode(from->mode());
  syncing_ = false;
  touch_status();
}

void DualViewController::setOverlayA(int mode) {
  if (modes_a_ == nullptr) {
    return;
  }
  modes_a_->setMode(mode);  // its changed() mirrors to B while the lock is on
}

void DualViewController::setOverlayB(int mode) {
  modes_b_.setMode(mode);  // likewise to A
}

// ---- Frames ----------------------------------------------------------------------------------------------------

void DualViewController::set_frame_a(int display_index) {
  if (display_index == frame_a_) {
    return;
  }
  frame_a_ = display_index;
  recompute_frame_b();
  Q_EMIT framesChanged();
}

void DualViewController::set_frame_b(int display_index) {
  display_index = std::max(display_index, -1);
  if (lock_frame_ || display_index == frame_b_) {
    return;  // a locked B is SelectionB; step A (or unlock) to move it
  }
  frame_b_ = display_index;
  Q_EMIT framesChanged();
  if (active_ && frame_b_ >= 0) {
    Q_EMIT frameBWanted(frame_b_);
  }
  touch_status();
}

void DualViewController::stepB(int delta) {
  if (!lock_frame_) {
    set_frame_b(std::max(0, std::max(frame_b_, 0) + delta));
  }
}

void DualViewController::recompute_frame_b() {
  if (!lock_frame_) {
    return;
  }
  int next = frame_a_;
  if (compare_ != nullptr && compare_->has_b() && frame_a_ >= 0) {
    next = compare_->selectionBFrame(frame_a_);  // §11.4.1: manual offset, alignment, else the same display index
  }
  if (next == frame_b_) {
    return;
  }
  frame_b_ = next;
  Q_EMIT framesChanged();
  if (active_ && frame_b_ >= 0) {
    Q_EMIT frameBWanted(frame_b_);
  }
  touch_status();
}

int DualViewController::frame_b_decode_index() const {
  if (sessions_ == nullptr || frame_b_ < 0 || b_file_.isEmpty()) {
    return -1;
  }
  const StreamSession* session = sessions_->session(b_file_);
  if (session == nullptr || session->index() == nullptr) {
    return -1;
  }
  const auto* order = session->index()->index().display_order();  // display slot -> decode index
  if (order == nullptr || std::cmp_greater_equal(frame_b_, order->size())) {
    return -1;
  }
  return order->Get(static_cast<flatbuffers::uoffset_t>(frame_b_));
}

// ---- B's file and stream -----------------------------------------------------------------------------------------

void DualViewController::bindProject(QObject* project) {
  auto* p = qobject_cast<Project*>(project);
  if (project_ == p) {
    return;
  }
  if (project_ != nullptr) {
    disconnect(project_, nullptr, this, nullptr);
  }
  project_ = p;
  if (project_ != nullptr) {
    connect(project_, &Project::filesChanged, this, [this] { choose_b_file(); });
  }
  choose_b_file();
}

void DualViewController::bindSessions(QObject* sessions) {
  auto* s = qobject_cast<StreamSessions*>(sessions);
  if (sessions_ == s) {
    return;
  }
  if (sessions_ != nullptr) {
    disconnect(sessions_, nullptr, this, nullptr);
  }
  sessions_ = s;
  if (sessions_ != nullptr) {
    connect(sessions_, &StreamSessions::indexReady, this, [this] { attach_b(); });
    connect(sessions_, &StreamSessions::activeChanged, this, [this] { attach_b(); });
    connect(sessions_, &StreamSessions::analysisAvailabilityChanged, this, [this] { attach_b(); });  // #1876
  }
  attach_b();
}

// B is a file other than the active one, a reference/distorted file first (the pair of FR-PLN-007). With one file open
// B is that file again, so the two surfaces can show two frames of one stream.
void DualViewController::choose_b_file() {
  QString chosen;
  bool shares = false;
  if (project_ != nullptr) {
    const QString active = project_->activeFile();
    for (const ProjectFile& f : project_->files()) {
      if (f.id == active || f.raw_format.has_value()) {
        continue;
      }
      if (f.role != FileRole::Single) {
        chosen = f.id;
        break;
      }
      if (chosen.isEmpty()) {
        chosen = f.id;
      }
    }
    if (chosen.isEmpty()) {
      chosen = active;
      shares = !active.isEmpty();
    }
  }
  if (chosen != b_file_ || shares != b_shares_a_) {
    b_file_ = chosen;
    b_shares_a_ = shares;
    Q_EMIT bFileChanged();
    Q_EMIT framesChanged();
  }
  attach_b();
  if (active_ && frame_b_ >= 0) {
    Q_EMIT frameBWanted(frame_b_);
  }
}

// Gives B's AnalysisHost the analysis session of B's stream and keeps that in step with B's file: the session B is
// attached to is remembered, so when B moves to another file (or shares the active one, or has none) the old session
// forgets the host and the host drops its store. StreamSession::close() detaches whatever host it points at, so a stale
// pointer would drop the store of B's new stream when the old one closes. The active file's session keeps the
// application's AnalysisHost (StreamSessions::update_active), so B never attaches to it.
void DualViewController::attach_b() {
  StreamSession* session = sessions_ != nullptr && !b_file_.isEmpty() ? sessions_->session(b_file_) : nullptr;
  const bool separate = session != nullptr && session != sessions_->activeSession();
  // #1876: a session whose analysis was turned off (OVT_E_PLUGIN) gives up B's store as well.
  if (b_session_ != nullptr && (!separate || b_session_ != session || !b_session_->hasAnalysis())) {
    b_session_->releaseAnalysis(&analysis_b_);
    b_session_ = nullptr;
    analysis_b_.detach();
  } else if (b_session_ == nullptr && !separate) {
    analysis_b_.detach();  // nothing of B's own: a store left over from an earlier attach must not survive
  }
  if (session == nullptr) {
    return;
  }
  if (separate && b_session_ == nullptr) {
    session->attachAnalysis(&analysis_b_);  // a no-op until the session is Ready (indexReady calls this again)
    if (session->analysisAttached()) {
      b_session_ = session;
      sessions_->watchAnalysis(analysis_b_.store(), session->fileId());  // B's failures reach Diagnostics (#1876)
    }
  }
  // B's modes read "n/a (plugin)" like A's when B's stream has no usable analysis (#1623, #1876).
  modes_b_.setAnalysisUnavailableReason(separate ? session->analysisUnavailableReason() : QString());
  switch (session->codec()) {  // ovt.fb.Codec
    case 1:
      modes_b_.setCodec(QStringLiteral("h264"));
      break;
    case 2:
      modes_b_.setCodec(QStringLiteral("h265"));
      break;
    case 3:
      modes_b_.setCodec(QStringLiteral("av1"));
      break;
    default:
      break;
  }
  Q_EMIT framesChanged();  // frameBDecodeIndex may be known now
}

// ---- Status strip ----------------------------------------------------------------------------------------------

QString DualViewController::status_text() const {
  QStringList parts;
  if (a_ != nullptr && b_ != nullptr) {
    if (!lock_zoom_) {
      parts << QStringLiteral("zoom A %1 / B %2").arg(percent(a_->zoom()), percent(b_->zoom()));
    }
    if (!lock_pan_) {
      parts << QStringLiteral("pan A (%1, %2) / B (%3, %4)")
                   .arg(std::lround(a_->pan_x()))
                   .arg(std::lround(a_->pan_y()))
                   .arg(std::lround(b_->pan_x()))
                   .arg(std::lround(b_->pan_y()));
    }
    if (!lock_plane_) {
      parts << QStringLiteral("plane A %1 / B %2").arg(a_->plane_mode()).arg(b_->plane_mode());
    }
  }
  if (!lock_frame_) {
    parts << QStringLiteral("frame A %1 / B %2").arg(frame_a_).arg(frame_b_);
  }
  if (!lock_overlay_ && modes_a_ != nullptr) {
    parts << QStringLiteral("overlay A F%1 / B F%2").arg(modes_a_->mode()).arg(modes_b_.mode());
  }
  return parts.join(QStringLiteral("   "));
}

// ---- panel_state.dual ------------------------------------------------------------------------------------------

QJsonObject DualViewController::toJson() const {
  QJsonObject locks;
  locks.insert(QStringLiteral("frame"), lock_frame_);
  locks.insert(QStringLiteral("zoom"), lock_zoom_);
  locks.insert(QStringLiteral("pan"), lock_pan_);
  locks.insert(QStringLiteral("plane"), lock_plane_);
  locks.insert(QStringLiteral("overlay"), lock_overlay_);
  QJsonObject obj;
  obj.insert(QStringLiteral("arrangement"), vertical() ? QStringLiteral("vertical") : QStringLiteral("horizontal"));
  obj.insert(QStringLiteral("locks"), locks);
  return obj;
}

void DualViewController::fromJson(const QJsonObject& obj) {
  set_arrangement(obj.value(QStringLiteral("arrangement")).toString() == QLatin1String("vertical") ? Vertical
                                                                                                   : Horizontal);
  const QJsonObject locks = obj.value(QStringLiteral("locks")).toObject();
  set_lock_frame(locks.value(QStringLiteral("frame")).toBool(true));
  set_lock_zoom(locks.value(QStringLiteral("zoom")).toBool(true));
  set_lock_pan(locks.value(QStringLiteral("pan")).toBool(true));
  set_lock_plane(locks.value(QStringLiteral("plane")).toBool(true));
  set_lock_overlay(locks.value(QStringLiteral("overlay")).toBool(true));
}

}  // namespace ovt::app
