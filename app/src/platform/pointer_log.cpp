// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "platform/pointer_log.h"

#include <QCoreApplication>
#include <QEvent>
#include <QLoggingCategory>
#include <QMouseEvent>
#include <QObject>
#include <QPoint>
#include <QWheelEvent>

namespace ovt::app {

namespace {

#if defined(NDEBUG)
Q_LOGGING_CATEGORY(lcPointer, "ovt.pointer", QtWarningMsg)
#else
Q_LOGGING_CATEGORY(lcPointer, "ovt.pointer", QtInfoMsg)
#endif

class PointerLogger final : public QObject {
 public:
  using QObject::QObject;

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (lcPointer().isInfoEnabled()) {
      const QByteArray line = pointerLogLine(watched, event);
      if (!line.isEmpty()) {
        qCInfo(lcPointer, "%s", line.constData());
      }
    }
    return false;  // observe only
  }
};

}  // namespace

QByteArray pointerLogLine(const QObject* receiver, const QEvent* event) {
  if (receiver == nullptr || event == nullptr || !receiver->isWindowType()) {
    return {};
  }
  const QByteArray window(receiver->metaObject()->className());
  switch (event->type()) {
    case QEvent::MouseButtonPress: {
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast)
      const auto* mouse = static_cast<const QMouseEvent*>(event);
      if (mouse->button() == Qt::RightButton) {
        return "OVT: Qt context menu request (right button) to " + window;
      }
      return {};
    }
    case QEvent::ContextMenu:
      return "OVT: Qt context menu event to " + window;
    case QEvent::Wheel: {
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast)
      const auto* wheel = static_cast<const QWheelEvent*>(event);
      // A touchpad sends a stream: only its first event, and every notch of a wheel (NoScrollPhase).
      if (wheel->phase() != Qt::NoScrollPhase && wheel->phase() != Qt::ScrollBegin) {
        return {};
      }
      const QPoint delta = wheel->angleDelta();
      return "OVT: Qt wheel " + QByteArray::number(delta.x()) + "," + QByteArray::number(delta.y()) + " to " + window;
    }
    default:
      return {};
  }
}

void watchPointerInput() {
  static bool installed = false;
  if (installed || QCoreApplication::instance() == nullptr) {
    return;
  }
  installed = true;
  auto* logger = new PointerLogger(QCoreApplication::instance());  // NOLINT(cppcoreguidelines-owning-memory)
  QCoreApplication::instance()->installEventFilter(logger);
}

}  // namespace ovt::app
