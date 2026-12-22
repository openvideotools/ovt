// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "platform/shell_bridge.h"

#include <QCoreApplication>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QThread>
#include <QtGlobal>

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

}  // namespace

void attach(QObject* object) {
  root() = object;
}

void post(const QByteArray& name, const QVariant& value) {
  QCoreApplication* app = QCoreApplication::instance();
  if (app == nullptr) {
    return;
  }
  QMetaObject::invokeMethod(
      app,
      [name, value] {
        QObject* target = root().data();
        if (target == nullptr) {
          return;
        }
        if (!hasProperty(target, name)) {
          qWarning("OVT: the shell root has no property '%s'", name.constData());
          return;
        }
        target->setProperty(name.constData(), value);
      },
      Qt::QueuedConnection);
}

void read(const QByteArray& name, std::function<void(const QVariant&)> done) {
  QCoreApplication* app = QCoreApplication::instance();
  if (app == nullptr || !done) {
    return;
  }
  QMetaObject::invokeMethod(
      app,
      [name, done = std::move(done)] {
        const QObject* target = root().data();
        done(target != nullptr && hasProperty(target, name) ? target->property(name.constData()) : QVariant());
      },
      Qt::QueuedConnection);
}

bool onGuiThread() {
  const QCoreApplication* app = QCoreApplication::instance();
  return app != nullptr && QThread::currentThread() == app->thread();
}

}  // namespace ovt::app::shell_bridge
