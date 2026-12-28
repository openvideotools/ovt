// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "file_open_relay.h"

#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QUrl>
#include <utility>

namespace ovt::app {

namespace {
QString canonical(const QString& path_or_url) {
  const QUrl url(path_or_url);
  return QDir::cleanPath(QFileInfo(url.isLocalFile() ? url.toLocalFile() : path_or_url).absoluteFilePath());
}
}  // namespace

FileOpenRelay::FileOpenRelay(QObject* parent) : QObject(parent) {}

void FileOpenRelay::setLaunchFile(const QString& path_or_url) {
  launch_file_ = path_or_url.isEmpty() ? QString() : canonical(path_or_url);
}

void FileOpenRelay::setReady() {
  ready_ = true;
  const QStringList waiting = std::exchange(waiting_, {});
  for (const QString& path : waiting) {
    Q_EMIT fileRequested(path);
  }
}

QString FileOpenRelay::pathOf(const QEvent& event) {
  if (event.type() != QEvent::FileOpen) {
    return {};
  }
  const auto& open = static_cast<const QFileOpenEvent&>(event);
  if (!open.file().isEmpty()) {
    return open.file();
  }
  return open.url().isLocalFile() ? open.url().toLocalFile() : QString();
}

bool FileOpenRelay::eventFilter(QObject* watched, QEvent* event) {
  if (event->type() != QEvent::FileOpen) {
    return QObject::eventFilter(watched, event);
  }
  const QString path = pathOf(*event);
  if (!path.isEmpty()) {
    accept(path);
  }
  return true;  // consumed, also for a URL that is no local file: there is nothing else to do with it
}

void FileOpenRelay::accept(const QString& path) {
  const QString key = canonical(path);
  if (key == launch_file_) {
    launch_file_.clear();  // the command line's file: opened already, once
    return;
  }
  if (ready_) {
    Q_EMIT fileRequested(path);
  } else {
    waiting_.append(path);
  }
}

}  // namespace ovt::app
