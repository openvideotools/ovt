// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "platform/shell_bridge.h"

#include <QCoreApplication>
#include <QEvent>
#include <QObject>
#include <QPointer>
#include <QThread>
#include <QtGlobal>

#include <functional>
#include <utility>

namespace ovt::app::shell_bridge {

namespace {

// Touched on the Qt thread only (attach, and the queued functors).
QPointer<QObject>& root() {
  static QPointer<QObject> instance;
  return instance;
}

bool hasProperty(const QObject* object, const QByteArray& name) {
  return object->metaObject()->indexOfProperty(name.constData()) >= 0;
}

// One queued call. QCoreApplication::postEvent takes ownership and deletes it after delivery, or when the receiver
// goes away first. (Not QMetaObject::invokeMethod with a functor: that overload trips clang-analyzer's
// NewDeleteLeaks inside Qt's header.)
class CallEvent final : public QEvent {
 public:
  explicit CallEvent(std::function<void()> call) : QEvent(type()), call_(std::move(call)) {}

  static QEvent::Type type() {
    static const auto registered = static_cast<QEvent::Type>(QEvent::registerEventType());
    return registered;
  }

  void run() const { call_(); }

 private:
  std::function<void()> call_;
};

// Lives on the Qt thread and runs each CallEvent there.
class Receiver final : public QObject {
 public:
  bool event(QEvent* event) override {
    if (const auto* call = dynamic_cast<const CallEvent*>(event); call != nullptr) {
      call->run();
      return true;
    }
    return QObject::event(event);
  }
};

// Queues call to run on the Qt thread. Dropped when no QCoreApplication exists.
void queue(std::function<void()> call) {
  QCoreApplication* app = QCoreApplication::instance();
  if (app == nullptr) {
    return;
  }
  // Created once and kept for the life of the process (thread-safe static), so a write is never lost to a receiver
  // being torn down. moveToThread is allowed from the creating thread.
  static Receiver* const receiver = [app] {
    auto* created = new Receiver;
    created->moveToThread(app->thread());
    return created;
  }();
  QCoreApplication::postEvent(receiver, new CallEvent(std::move(call)));
}

}  // namespace

void attach(QObject* object) {
  root() = object;
}

void post(const QByteArray& name, const QVariant& value) {
  queue([name, value] {
    QObject* target = root().data();
    if (target == nullptr) {
      return;
    }
    if (!hasProperty(target, name)) {
      qWarning("OVT: the shell root has no property '%s'", name.constData());
      return;
    }
    target->setProperty(name.constData(), value);
  });
}

void read(const QByteArray& name, std::function<void(const QVariant&)> done) {
  if (!done) {
    return;
  }
  queue([name, done = std::move(done)] {
    const QObject* target = root().data();
    done(target != nullptr && hasProperty(target, name) ? target->property(name.constData()) : QVariant());
  });
}

void runOnQtThread(std::function<void()> call) {
  if (call) {
    queue(std::move(call));
  }
}

bool onGuiThread() {
  const QCoreApplication* app = QCoreApplication::instance();
  return app != nullptr && QThread::currentThread() == app->thread();
}

}  // namespace ovt::app::shell_bridge
