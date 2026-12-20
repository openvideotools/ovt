// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// DualViewController (chapter 11 §11.3.2 "Dual view", §11.10; FR-GUI-021; WI-2.489): the model behind the Picture
// panel's Dual view. Two surfaces (slots A and B) each have their own PictureController (ViewState and input), their
// own overlay mode (OverlayModes) and their own FrameAnalysis store; this class keeps the five properties of the sync
// set {frame, zoom, pan, plane mode, overlay mode} equal while their padlock is locked, and lets them diverge while it
// is not. Every lock is on by default. It never renders or calls the core: PictureHost items bind to the controllers,
// and PictureDecodeFeed decodes frames.
//
// Slot A is the panel's existing PictureController, OverlayModes singleton and Selection. Slot B is a second
// PictureController, an OverlayModes and an AnalysisHost owned here (B's analysis is requested from B's stream), and
// the frame SelectionB names (CompareController::selectionBFrame, §11.4.1) while the frame lock is on.
//
// Compare and Dual view are mutually exclusive (§11.3.2): turning Dual view on sets CompareController::dualView, which
// resets CompareMode to Single and disables the Compare combo.

#ifndef OVT_APP_DUAL_VIEW_CONTROLLER_H
#define OVT_APP_DUAL_VIEW_CONTROLLER_H

#include <QtQml/qqmlregistration.h>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>

#include "compare_controller.h"
#include "models/analysis_host.h"
#include "overlay_modes.h"
#include "picture_controller.h"

namespace ovt::app {

class Project;
class StreamSession;
class StreamSessions;

class DualViewController : public QObject {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(bool active READ active WRITE set_active NOTIFY activeChanged)
  // 0 Horizontal (A left, B right), 1 Vertical (A top, B bottom).
  Q_PROPERTY(int arrangement READ arrangement WRITE set_arrangement NOTIFY arrangementChanged)
  Q_PROPERTY(bool vertical READ vertical NOTIFY arrangementChanged)
  // The padlock row (all on by default). Turning one on makes B take A's value at once.
  Q_PROPERTY(bool lockFrame READ lock_frame WRITE set_lock_frame NOTIFY locksChanged)
  Q_PROPERTY(bool lockZoom READ lock_zoom WRITE set_lock_zoom NOTIFY locksChanged)
  Q_PROPERTY(bool lockPan READ lock_pan WRITE set_lock_pan NOTIFY locksChanged)
  Q_PROPERTY(bool lockPlane READ lock_plane WRITE set_lock_plane NOTIFY locksChanged)
  Q_PROPERTY(bool lockOverlay READ lock_overlay WRITE set_lock_overlay NOTIFY locksChanged)

  Q_PROPERTY(ovt::app::PictureController* controllerA READ controller_a WRITE set_controller_a NOTIFY wiringChanged)
  Q_PROPERTY(ovt::app::PictureController* controllerB READ controller_b WRITE set_controller_b NOTIFY wiringChanged)
  Q_PROPERTY(ovt::app::CompareController* compare READ compare WRITE set_compare NOTIFY wiringChanged)
  Q_PROPERTY(ovt::app::OverlayModes* modesA READ modes_a WRITE set_modes_a NOTIFY wiringChanged)
  Q_PROPERTY(ovt::app::OverlayModes* modesB READ modes_b CONSTANT)
  Q_PROPERTY(ovt::app::AnalysisHost* analysisB READ analysis_b CONSTANT)

  // Frames are display indices. frameA follows the Selection (the panel binds it); frameB is SelectionB while the
  // frame lock is on, else the frame B was stepped to.
  Q_PROPERTY(int frameA READ frame_a WRITE set_frame_a NOTIFY framesChanged)
  Q_PROPERTY(int frameB READ frame_b WRITE set_frame_b NOTIFY framesChanged)
  // The decode index of frameB in B's stream (-1 without one), for B's overlay feed.
  Q_PROPERTY(int frameBDecodeIndex READ frame_b_decode_index NOTIFY framesChanged)
  // The file shown in slot B: the first file that is not the active one, a reference/distorted file first; with one
  // file open, that file again (a second view of the same stream, B stepping on its own once the frame lock is off).
  Q_PROPERTY(QString bFileId READ b_file_id NOTIFY bFileChanged)
  // B shows the active file: it uses the application's analysis store (AnalysisHost) instead of analysisB.
  Q_PROPERTY(bool bSharesA READ b_shares_a NOTIFY bFileChanged)
  // §11.3.2: the status strip shows both values of every unlocked property ("" while everything is locked).
  Q_PROPERTY(QString statusText READ status_text NOTIFY statusChanged)

 public:
  enum Arrangement : int { Horizontal, Vertical };
  Q_ENUM(Arrangement)

  explicit DualViewController(QObject* parent = nullptr);
  ~DualViewController() override;
  DualViewController(const DualViewController&) = delete;
  DualViewController& operator=(const DualViewController&) = delete;
  DualViewController(DualViewController&&) = delete;
  DualViewController& operator=(DualViewController&&) = delete;

  [[nodiscard]] bool active() const noexcept { return active_; }
  void set_active(bool on);
  [[nodiscard]] int arrangement() const noexcept { return arrangement_; }
  void set_arrangement(int arrangement);
  [[nodiscard]] bool vertical() const noexcept { return arrangement_ == Vertical; }

  [[nodiscard]] bool lock_frame() const noexcept { return lock_frame_; }
  void set_lock_frame(bool on);
  [[nodiscard]] bool lock_zoom() const noexcept { return lock_zoom_; }
  void set_lock_zoom(bool on);
  [[nodiscard]] bool lock_pan() const noexcept { return lock_pan_; }
  void set_lock_pan(bool on);
  [[nodiscard]] bool lock_plane() const noexcept { return lock_plane_; }
  void set_lock_plane(bool on);
  [[nodiscard]] bool lock_overlay() const noexcept { return lock_overlay_; }
  void set_lock_overlay(bool on);

  [[nodiscard]] PictureController* controller_a() const { return a_.data(); }
  void set_controller_a(PictureController* controller);
  [[nodiscard]] PictureController* controller_b() const { return b_.data(); }
  void set_controller_b(PictureController* controller);
  [[nodiscard]] CompareController* compare() const { return compare_.data(); }
  void set_compare(CompareController* compare);
  [[nodiscard]] OverlayModes* modes_a() const { return modes_a_.data(); }
  void set_modes_a(OverlayModes* modes);
  [[nodiscard]] OverlayModes* modes_b() { return &modes_b_; }
  [[nodiscard]] AnalysisHost* analysis_b() { return &analysis_b_; }

  [[nodiscard]] int frame_a() const noexcept { return frame_a_; }
  void set_frame_a(int display_index);
  [[nodiscard]] int frame_b() const noexcept { return frame_b_; }
  void set_frame_b(int display_index);
  // Steps B by `delta` frames (the B-side stepper, for an unlocked frame); clamped at 0.
  Q_INVOKABLE void stepB(int delta);
  [[nodiscard]] int frame_b_decode_index() const;
  [[nodiscard]] QString b_file_id() const { return b_file_; }
  [[nodiscard]] bool b_shares_a() const { return b_shares_a_; }
  [[nodiscard]] QString status_text() const;

  // The overlay mode (1..12 = F1..F12) of a surface; with the overlay lock on it applies to both (input on either
  // surface writes both, §11.3.2).
  Q_INVOKABLE void setOverlayA(int mode);
  Q_INVOKABLE void setOverlayB(int mode);

  // Connects the file source: B is chosen from `project`'s files; `sessions` supplies B's stream and analysis.
  Q_INVOKABLE void bindProject(QObject* project);
  Q_INVOKABLE void bindSessions(QObject* sessions);

  // View ▸ Dual view (`Ctrl+D`, "view.dualView"): toggles. Returns true when the id is that action.
  Q_INVOKABLE bool handleAction(const QString& id);

  // panel_state.dual (§11.2.5): the arrangement and the locks. SPEC-ASSUMPTION(#1121): writing them to the project's
  // panel_state waits for the other panels' persistence.
  [[nodiscard]] QJsonObject toJson() const;
  void fromJson(const QJsonObject& obj);

 Q_SIGNALS:
  void activeChanged();
  void arrangementChanged();
  void locksChanged();
  void wiringChanged();
  void framesChanged();
  void bFileChanged();
  void statusChanged();
  // B's picture is wanted: decode `display_index` of B's stream (the QML connects it to B's PictureDecodeFeed).
  void frameBWanted(int display_index);

 private:
  void sync_all();
  void mirror_view(PictureController* from, PictureController* to);
  void on_view_changed(PictureController* from);
  void on_plane_changed(PictureController* from);
  void mirror_overlay(OverlayModes* from, OverlayModes* to);
  void recompute_frame_b();
  void choose_b_file();
  void attach_b();
  void touch_status() { Q_EMIT statusChanged(); }

  bool active_ = false;
  int arrangement_ = Horizontal;
  bool lock_frame_ = true;
  bool lock_zoom_ = true;
  bool lock_pan_ = true;
  bool lock_plane_ = true;
  bool lock_overlay_ = true;
  bool syncing_ = false;  // a mirrored write is in progress: its change signals are not mirrored back
  int frame_a_ = -1;
  int frame_b_ = -1;
  QString b_file_;
  bool b_shares_a_ = false;
  QPointer<PictureController> a_;
  QPointer<PictureController> b_;
  QPointer<CompareController> compare_;
  QPointer<OverlayModes> modes_a_;
  OverlayModes modes_b_;
  AnalysisHost analysis_b_;
  QPointer<Project> project_;
  QPointer<StreamSessions> sessions_;
  QPointer<StreamSession> b_session_;  // the session analysis_b_ is attached to; null = none
};

}  // namespace ovt::app

#endif  // OVT_APP_DUAL_VIEW_CONTROLLER_H
