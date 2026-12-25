// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.452b, issue #1255: MainActivity's writes and reads of the shell root's properties run on the Qt thread, in
// the order they were posted, whatever thread posts them (the Android UI thread in the app). shell_bridge.cpp is
// portable; ShellBridge.kt and shell_bridge_android.cpp are its JNI half, which SafFlowsTest covers on a device.

#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QCoreApplication>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QVariant>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

#include "platform/shell_bridge.h"
#include "qt_test_app.h"

namespace {

using namespace std::chrono_literals;
namespace bridge = ovt::app::shell_bridge;
using ovt::app::testing::spin_until;

}  // namespace

TEST_CASE("ShellBridge: writes from another thread reach the root on the Qt thread, in order", "[shell_bridge][fast]") {
  ovt::app::testing::qt_app();
  QObject root;
  bridge::attach(&root);
  QStringList seen;
  bool all_on_qt_thread = true;
  QObject::connect(
      &root, &QObject::objectNameChanged, &root,
      [&](const QString& name) {
        seen << name;
        all_on_qt_thread = all_on_qt_thread && bridge::onGuiThread();
      },
      Qt::DirectConnection);

  std::thread android_ui([] {
    CHECK_FALSE(bridge::onGuiThread());
    for (int i = 0; i < 50; ++i) {
      bridge::post("objectName", QStringLiteral("doc-%1").arg(i));
    }
  });
  android_ui.join();
  CHECK(seen.isEmpty());  // queued: nothing ran on the posting thread
  REQUIRE(spin_until([&] { return seen.size() == 50; }, 2000ms));
  CHECK(all_on_qt_thread);
  for (int i = 0; i < 50; ++i) {
    CHECK(seen.at(i) == QStringLiteral("doc-%1").arg(i));
  }
  bridge::attach(nullptr);
}

TEST_CASE("ShellBridge: reads run on the Qt thread and never block the caller", "[shell_bridge][fast]") {
  ovt::app::testing::qt_app();
  QObject root;
  root.setObjectName(QStringLiteral("AndroidShell"));
  bridge::attach(&root);
  std::atomic<bool> done{false};
  QVariant value;
  bool on_qt_thread = false;
  std::thread android_ui([&] {
    bridge::read("objectName", [&](const QVariant& v) {
      value = v;
      on_qt_thread = bridge::onGuiThread();
      done = true;
    });
  });
  android_ui.join();  // returned without the Qt thread running anything
  CHECK_FALSE(done);
  REQUIRE(spin_until([&] { return done.load(); }, 2000ms));
  CHECK(on_qt_thread);
  CHECK(value.toString() == QStringLiteral("AndroidShell"));

  done = false;
  bridge::read("noSuchProperty", [&](const QVariant& v) {
    value = v;
    done = true;
  });
  REQUIRE(spin_until([&] { return done.load(); }, 2000ms));
  CHECK_FALSE(value.isValid());
  bridge::attach(nullptr);
}

TEST_CASE("ShellBridge: writes pending for a destroyed root are dropped", "[shell_bridge][fast]") {
  ovt::app::testing::qt_app();
  auto old_root = std::make_unique<QObject>();
  bridge::attach(old_root.get());
  bridge::post("objectName", QStringLiteral("late"));
  old_root.reset();  // the Activity's view went away before the Qt thread got to the write
  QCoreApplication::processEvents();
  QObject next_root;
  bridge::attach(&next_root);
  bridge::post("objectName", QStringLiteral("next"));
  REQUIRE(spin_until([&] { return next_root.objectName() == QStringLiteral("next"); }, 2000ms));
  bridge::attach(nullptr);
}

TEST_CASE("ShellBridge: queued calls that Qt discards are freed and never run", "[shell_bridge][fast]") {
  ovt::app::testing::qt_app();
  QObject root;
  bridge::attach(&root);
  auto token = std::make_shared<int>(0);
  bool ran = false;
  bridge::read("objectName", [&ran, token](const QVariant&) { ran = true; });
  bridge::post("objectName", QStringLiteral("discarded"));
  CHECK(token.use_count() == 2);  // the queued read holds its callback
  // What Qt does with posted events when their receiver or thread goes away: it deletes them undelivered.
  QCoreApplication::removePostedEvents(nullptr);
  CHECK(token.use_count() == 1);  // the event, and the closure it owned, were deleted
  QCoreApplication::processEvents();
  CHECK_FALSE(ran);
  CHECK(root.objectName().isEmpty());
  bridge::attach(nullptr);
}

TEST_CASE("ShellBridge: a read pending for a destroyed root gets no value", "[shell_bridge][fast]") {
  ovt::app::testing::qt_app();
  auto old_root = std::make_unique<QObject>();
  old_root->setObjectName(QStringLiteral("old"));
  bridge::attach(old_root.get());
  std::atomic<bool> done{false};
  QVariant value{QStringLiteral("unset")};
  bridge::read("objectName", [&](const QVariant& v) {
    value = v;
    done = true;
  });
  old_root.reset();  // the root dies with the read still queued
  REQUIRE(spin_until([&] { return done.load(); }, 2000ms));
  CHECK_FALSE(value.isValid());
  bridge::attach(nullptr);
}
