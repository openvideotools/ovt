// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "space_tap_filter.h"

#include <QEvent>
#include <QKeyEvent>
#include <QMetaObject>
#include <QQuickItem>
#include <QQuickWindow>

#include <array>
#include <cstring>

namespace ovt::app {

SpaceTapFilter::SpaceTapFilter(QObject* parent) : QObject(parent) {}

QQuickWindow* SpaceTapFilter::window() const {
  return window_;
}

void SpaceTapFilter::set_window(QQuickWindow* window) {
  if (window_ == window) {
    return;
  }
  if (window_ != nullptr) {
    window_->removeEventFilter(this);
  }
  window_ = window;
  if (window_ != nullptr) {
    window_->installEventFilter(this);
  }
  tap_.reset();
  Q_EMIT windowChanged();
}

void SpaceTapFilter::set_active(bool active) {
  if (active_ == active) {
    return;
  }
  active_ = active;
  tap_.reset();
  Q_EMIT activeChanged();
}

bool SpaceTapFilter::focus_keeps_space() const {
  const QQuickItem* item = window_ != nullptr ? window_->activeFocusItem() : nullptr;
  if (item == nullptr) {
    return false;
  }
  if ((item->flags() & QQuickItem::ItemAcceptsInputMethod) != 0) {
    return true;  // a text input
  }
  static constexpr std::array<const char*, 3> kKeepers = {{"QQuickAbstractButton", "QQuickComboBox", "QQuickSpinBox"}};
  for (const QMetaObject* meta = item->metaObject(); meta != nullptr; meta = meta->superClass()) {
    for (const char* keeper : kKeepers) {
      if (std::strcmp(meta->className(), keeper) == 0) {
        return true;
      }
    }
  }
  return false;
}

bool SpaceTapFilter::eventFilter(QObject* watched, QEvent* event) {
  if (watched != window_ || !active_) {
    return false;
  }
  switch (event->type()) {
    case QEvent::KeyPress: {
      const auto* key = static_cast<const QKeyEvent*>(event);
      if (key->key() == Qt::Key_Space && key->modifiers() == Qt::NoModifier) {
        tap_.press(key->isAutoRepeat(), focus_keeps_space());
      }
      break;
    }
    case QEvent::KeyRelease: {
      const auto* key = static_cast<const QKeyEvent*>(event);
      if (key->key() == Qt::Key_Space && tap_.release(key->isAutoRepeat())) {
        Q_EMIT tapped();
      }
      break;
    }
    case QEvent::MouseButtonPress:
    case QEvent::TouchBegin:
      tap_.pointer_pressed();  // Space+drag (the pan) or Space+click: not a tap
      break;
    case QEvent::WindowDeactivate:
    case QEvent::FocusOut:
      tap_.reset();
      break;
    default:
      break;
  }
  return false;
}

}  // namespace ovt::app
