// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Files the operating system hands to the running app (#1866, FR-MAC-008, FR-GUI-027): macOS sends a QFileOpenEvent for
// Finder's Open With, a drop on the dock icon, a double-click and `open -a "OVT Studio.app" file.mp4`, one event per
// file. main.cpp installs the relay on the QGuiApplication before the engine loads; events that arrive before the
// window is ready wait in order, and setReady() releases them. The command line's file (setLaunchFile) is not
// delivered a second time.
#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

class QEvent;

namespace ovt::app {

// Whether two file paths or file URLs name the same file: std::filesystem::equivalent, so /tmp and /private/tmp (a
// symlink) and case variants on a case-insensitive volume match; a file that is missing, and anything that is not a
// local file (an Android content:// URI), compares as a cleaned string.
[[nodiscard]] bool sameFile(const QString& a, const QString& b);

class FileOpenRelay : public QObject {
  Q_OBJECT

 public:
  explicit FileOpenRelay(QObject* parent = nullptr);

  // The file the command line already opened: an open event for the same file is dropped.
  void setLaunchFile(const QString& path_or_url);
  // From now on requests are emitted at once; those that waited are emitted first, in arrival order.
  void setReady();
  [[nodiscard]] bool ready() const { return ready_; }

  // The local path of a QFileOpenEvent, or an empty string for a URL that is not a local file.
  [[nodiscard]] static QString pathOf(const QEvent& event);

  bool eventFilter(QObject* watched, QEvent* event) override;

 Q_SIGNALS:
  void fileRequested(const QString& path);

 private:
  void accept(const QString& path);

  bool ready_ = false;
  QString launch_file_;  // as given; compared with sameFile()
  QStringList waiting_;
};

}  // namespace ovt::app
