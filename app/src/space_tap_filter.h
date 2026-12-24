// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SpaceTapFilter (chapter 11 §11.4.3 `Space`, §11.3.2 pan; WI-1.470, #1419): Space is both Play/Pause and the Picture
// panel's pan modifier. While Play/Pause is bound to a bare Space, ShortcutLayer registers no Shortcut for it and this
// filter, installed on the window, reports a TAP instead (see SpaceTap): Space held while the pointer is pressed (the
// pan) toggles nothing, and a focused text input, button, combo box or spin box keeps its Space. It never consumes an
// event. SPEC-ASSUMPTION(#1419): the ruling on that issue.

#ifndef OVT_APP_SPACE_TAP_FILTER_H
#define OVT_APP_SPACE_TAP_FILTER_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QPointer>
#include <QQuickWindow>

#include "models/space_tap.h"

class QEvent;

namespace ovt::app {

class SpaceTapFilter : public QObject {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(QQuickWindow* window READ window WRITE set_window NOTIFY windowChanged)
  // True while Play/Pause is bound to a bare Space and enabled: only then is a tap reported.
  Q_PROPERTY(bool active READ active WRITE set_active NOTIFY activeChanged)

 public:
  explicit SpaceTapFilter(QObject* parent = nullptr);

  [[nodiscard]] QQuickWindow* window() const;
  void set_window(QQuickWindow* window);
  [[nodiscard]] bool active() const { return active_; }
  void set_active(bool active);

  // The event filter of the window.
  bool eventFilter(QObject* watched, QEvent* event) override;

 Q_SIGNALS:
  void tapped();
  void windowChanged();
  void activeChanged();

 private:
  [[nodiscard]] bool focus_keeps_space() const;

  QPointer<QQuickWindow> window_;
  bool active_ = false;
  SpaceTap tap_;
};

}  // namespace ovt::app

#endif  // OVT_APP_SPACE_TAP_FILTER_H
