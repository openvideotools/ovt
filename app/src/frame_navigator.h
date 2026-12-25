// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// FrameNavigator (chapter 11 §11.2.3 Navigate menu and toolbar, §11.4.3 keys; FR-DEC-009, FR-GUI-005; WI-1.469): the
// QML singleton `FrameNavigator` that carries out the Navigate actions on the active file. A move changes
// SelectionModel (origin "navigator") to the frame navigation_target() names for the active StreamIndexModel in its
// current order; the Timeline, Picture, Syntax and the other panels follow Selection as they do for a click.
//
// Menu, shortcuts and toolbar all come here through `navigate(id)`, so one key press moves one frame whichever panel
// has the focus (the Timeline no longer steps on its own arrow keys).

#ifndef OVT_APP_FRAME_NAVIGATOR_H
#define OVT_APP_FRAME_NAVIGATOR_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QPointer>
#include <QString>

#include "models/stream_index_model.h"

namespace ovt::app {

class SelectionModel;
class StreamSessions;

class FrameNavigator : public QObject {
  Q_OBJECT
  QML_NAMED_ELEMENT(FrameNavigator)
  QML_SINGLETON
  // True while the active file has an index with frames: the moves are enabled.
  Q_PROPERTY(bool available READ available NOTIFY stateChanged)
  Q_PROPERTY(int frameCount READ frame_count NOTIFY stateChanged)
  // The selected frame's position in the current order, or -1 (nothing selected).
  Q_PROPERTY(int position READ position NOTIFY stateChanged)
  // Whether ← / → would move the selection now (the Step buttons' enabled state): false at either end, and in display
  // order when only hidden frames remain in that direction.
  // The x-axis order of the active file: false = decode order, true = display order. The Timeline's combo, the O key
  // and the toolbar's Dec/Disp button all read and set it here (StreamIndexModel::displayOrder), and Selection's
  // displayOrder follows it (FR-GUI-005).
  Q_PROPERTY(bool displayOrder READ display_order WRITE set_display_order NOTIFY stateChanged)
  Q_PROPERTY(bool canStepBack READ can_step_back NOTIFY stateChanged)
  Q_PROPERTY(bool canStepForward READ can_step_forward NOTIFY stateChanged)

 public:
  FrameNavigator();
  ~FrameNavigator() override;
  FrameNavigator(const FrameNavigator&) = delete;
  FrameNavigator& operator=(const FrameNavigator&) = delete;
  FrameNavigator(FrameNavigator&&) = delete;
  FrameNavigator& operator=(FrameNavigator&&) = delete;

  // Connects to the application's singletons (Main.qml, AndroidShell.qml). Arguments are QObject* so QML can pass
  // the singletons; either may be null.
  Q_INVOKABLE void bind(QObject* sessions, QObject* selection);

  // True for an action id this class carries out (the moves of navigation_target(), not play/pause).
  Q_INVOKABLE [[nodiscard]] static bool handles(const QString& action_id);
  // Carries out the action; true when the selection moved.
  Q_INVOKABLE bool navigate(const QString& action_id);
  // The decode index the action leads to from `current` in `model`'s current order, or -1: navigation_target() for
  // callers that select the frame themselves (the Timeline's own ← / →, which names itself as the origin).
  Q_INVOKABLE [[nodiscard]] static int targetFor(StreamIndexModel* model, int current, const QString& action_id);
  // Selects the frame at `position` of the current order (the toolbar's frame box); true when it moved.
  Q_INVOKABLE bool goToPosition(int position);
  // View ▸ Decode order / Display order (O): the other order; the selected frame stays selected.
  Q_INVOKABLE void toggleOrder();

  [[nodiscard]] bool available() const;
  [[nodiscard]] int frame_count() const;
  [[nodiscard]] int position() const;
  [[nodiscard]] bool display_order() const;
  void set_display_order(bool display);
  [[nodiscard]] bool can_step_back() const;
  [[nodiscard]] bool can_step_forward() const;

 Q_SIGNALS:
  void stateChanged();

 private:
  void on_active_changed();
  void select(int decode_index);
  void sync_order();
  void select_first_frame_if_none();
  [[nodiscard]] bool can_move(const char* action_id) const;

  QPointer<StreamSessions> sessions_;
  QPointer<SelectionModel> selection_;
  QPointer<StreamIndexModel> index_;
};

}  // namespace ovt::app

#endif  // OVT_APP_FRAME_NAVIGATOR_H
