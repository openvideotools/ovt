// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "file_open_relay.h"

#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QUrl>
#include <filesystem>
#include <system_error>
#include <utility>

namespace ovt::app {

namespace {
// A local path for a path or a file URL; a URI with another scheme (content://) is returned unchanged and `local` is
// false.
QString localPath(const QString& path_or_url, bool* local) {
  const QUrl url(path_or_url);
  *local = url.isLocalFile() || url.scheme().size() < 2;  // "C:/x" parses as scheme "c"
  return url.isLocalFile() ? url.toLocalFile() : path_or_url;
}
}  // namespace

bool sameFile(const QString& a, const QString& b) {
  bool a_local = false;
  bool b_local = false;
  const QString pa = localPath(a, &a_local);
  const QString pb = localPath(b, &b_local);
  if (!a_local || !b_local) {
    return a == b;
  }
  const QString ca = QDir::cleanPath(QFileInfo(pa).absoluteFilePath());
  const QString cb = QDir::cleanPath(QFileInfo(pb).absoluteFilePath());
  if (ca == cb) {
    return true;
  }
  std::error_code error;
  const bool same = std::filesystem::equivalent(ca.toStdString(), cb.toStdString(), error);  // false for a missing file
  return !error && same;
}

FileOpenRelay::FileOpenRelay(QObject* parent) : QObject(parent) {}

void FileOpenRelay::setLaunchFile(const QString& path_or_url) {
  launch_file_ = path_or_url;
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
  if (!launch_file_.isEmpty() && sameFile(path, launch_file_)) {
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
