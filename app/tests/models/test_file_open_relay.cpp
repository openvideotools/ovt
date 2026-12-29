// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// #1866 (FR-GUI-027): files the operating system hands to the running app (macOS QFileOpenEvent, one per file) reach
// the shell in arrival order whether they come before or after the window is ready, and a file the command line
// already opened is not opened twice.

#include <catch2/catch_test_macros.hpp>

#include <QFile>
#include <QFileOpenEvent>
#include <QStringList>
#include <QTemporaryDir>
#include <QUrl>

#include "file_open_relay.h"

namespace {

using ovt::app::FileOpenRelay;

// Sends one QFileOpenEvent through the filter, as the QGuiApplication does; returns whether it was consumed.
bool sendFile(FileOpenRelay& relay, const QString& path) {
  QFileOpenEvent event(path);
  return relay.eventFilter(nullptr, &event);
}

void collect(FileOpenRelay& relay, QStringList& seen) {
  QObject::connect(&relay, &FileOpenRelay::fileRequested, &relay, [&seen](const QString& p) { seen.append(p); });
}

}  // namespace

TEST_CASE("file open: a file before the window is ready waits, then arrives", "[fast][gui][fileopen]") {
  FileOpenRelay relay;
  QStringList seen;
  collect(relay, seen);
  CHECK(sendFile(relay, QStringLiteral("/data/a.mp4")));
  CHECK(seen.isEmpty());
  CHECK_FALSE(relay.ready());
  relay.setReady();
  CHECK(seen == QStringList{QStringLiteral("/data/a.mp4")});
  relay.setReady();  // a second call releases nothing again
  CHECK(seen.size() == 1);
}

TEST_CASE("file open: a file after the window is ready arrives at once", "[fast][gui][fileopen]") {
  FileOpenRelay relay;
  QStringList seen;
  collect(relay, seen);
  relay.setReady();
  CHECK(sendFile(relay, QStringLiteral("/data/b.mp4")));
  CHECK(seen == QStringList{QStringLiteral("/data/b.mp4")});
}

TEST_CASE("file open: several files in one request keep their order, before and after ready", "[fast][gui][fileopen]") {
  FileOpenRelay relay;
  QStringList seen;
  collect(relay, seen);
  sendFile(relay, QStringLiteral("/data/1.mp4"));
  sendFile(relay, QStringLiteral("/data/2.mp4"));
  relay.setReady();
  sendFile(relay, QStringLiteral("/data/3.mp4"));
  sendFile(relay, QStringLiteral("/data/4.mp4"));
  CHECK(seen == QStringList{QStringLiteral("/data/1.mp4"), QStringLiteral("/data/2.mp4"), QStringLiteral("/data/3.mp4"),
                            QStringLiteral("/data/4.mp4")});
}

TEST_CASE("file open: the command line's file is not opened a second time", "[fast][gui][fileopen]") {
  for (const bool ready_first : {false, true}) {
    CAPTURE(ready_first);
    FileOpenRelay relay;
    QStringList seen;
    collect(relay, seen);
    relay.setLaunchFile(QStringLiteral("/data/../data/a.mp4"));  // the same file, spelled differently
    if (ready_first) {
      relay.setReady();
    }
    sendFile(relay, QStringLiteral("/data/a.mp4"));
    relay.setReady();
    CHECK(seen.isEmpty());
    sendFile(relay, QStringLiteral("/data/a.mp4"));  // a later request for it is the user's: delivered
    CHECK(seen == QStringList{QStringLiteral("/data/a.mp4")});
  }
}

TEST_CASE("file open: a file URL is a local path; other URLs are consumed and ignored", "[fast][gui][fileopen]") {
  FileOpenRelay relay;
  QStringList seen;
  collect(relay, seen);
  relay.setReady();
  QFileOpenEvent file_url(QUrl(QStringLiteral("file:///data/c%20d.mp4")));
  CHECK(relay.eventFilter(nullptr, &file_url));
  QFileOpenEvent web_url(QUrl(QStringLiteral("https://example.com/c.mp4")));
  CHECK(relay.eventFilter(nullptr, &web_url));
  CHECK(seen == QStringList{QStringLiteral("/data/c d.mp4")});
}

TEST_CASE("file open: other events pass through the filter", "[fast][gui][fileopen]") {
  FileOpenRelay relay;
  QEvent other(QEvent::User);
  CHECK_FALSE(relay.eventFilter(nullptr, &other));
}

// std::filesystem::equivalent: a symlinked spelling is the same file (macOS: /tmp is /private/tmp), a missing file is
// not.
TEST_CASE("file open: sameFile sees through symlinks; missing files and URIs compare as strings",
          "[fast][gui][fileopen]") {
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QString clip = dir.filePath(QStringLiteral("clip.mp4"));
  QFile file(clip);
  REQUIRE(file.open(QIODevice::WriteOnly));
  file.close();
  const QString link = dir.filePath(QStringLiteral("link.mp4"));
  if (!QFile::link(clip, link)) {
    SKIP("the volume cannot make symlinks");
  }
  CHECK(ovt::app::sameFile(clip, link));
  CHECK(ovt::app::sameFile(QUrl::fromLocalFile(link).toString(), clip));
  CHECK_FALSE(ovt::app::sameFile(clip, dir.filePath(QStringLiteral("other.mp4"))));
  CHECK(ovt::app::sameFile(dir.filePath(QStringLiteral("gone.mp4")), dir.filePath(QStringLiteral("gone.mp4"))));
  CHECK_FALSE(ovt::app::sameFile(dir.filePath(QStringLiteral("gone.mp4")), dir.filePath(QStringLiteral("other.mp4"))));
  CHECK(ovt::app::sameFile(QStringLiteral("content://media/1"), QStringLiteral("content://media/1")));
  CHECK_FALSE(ovt::app::sameFile(QStringLiteral("content://media/1"), QStringLiteral("content://media/2")));

  // The command line's file reached through a symlink is the same file: not delivered a second time.
  ovt::app::FileOpenRelay relay;
  QStringList seen;
  QObject::connect(&relay, &ovt::app::FileOpenRelay::fileRequested, &relay,
                   [&seen](const QString& p) { seen.append(p); });
  relay.setLaunchFile(clip);
  relay.setReady();
  QFileOpenEvent event(link);
  relay.eventFilter(nullptr, &event);
  CHECK(seen.isEmpty());
}
