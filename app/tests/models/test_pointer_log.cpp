// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-0.054 (chapter 13 §13.4.7 "Input"): the pointer lines a Qt window logs, on the offscreen platform. Acceptance
// test 2 on a Googlebook or Chromebook reads the same "context menu request" line from logcat after a right-click.

#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QGuiApplication>
#include <QLoggingCategory>
#include <QMouseEvent>
#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QString>
#include <QStringList>
#include <QWheelEvent>
#include <QWindow>
#include <QtTest/QTest>

#include <array>

#include "platform/pointer_log.h"

namespace {

QGuiApplication& app() {
  static QGuiApplication* instance = [] {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    static int argc = 1;
    static std::array<char, 26> name{"ovt_tests_app_pointer_log"};
    static std::array<char*, 2> argv{name.data(), nullptr};
    return new QGuiApplication(argc, argv.data());  // NOLINT(cppcoreguidelines-owning-memory)
  }();
  return *instance;
}

QStringList& captured() {
  static QStringList lines;
  return lines;
}

void capture(QtMsgType /*type*/, const QMessageLogContext& context, const QString& message) {
  if (context.category != nullptr && QByteArray(context.category) == "ovt.pointer") {
    captured().append(message);
  }
}

QWheelEvent wheel(QPoint delta, Qt::ScrollPhase phase) {
  return {QPointF(10, 10), QPointF(10, 10), QPoint(), delta, Qt::NoButton, Qt::NoModifier, phase, false};
}

}  // namespace

TEST_CASE("pointer log: the lines a window logs", "[WI-0.054][fast]") {
  app();
  QWindow window;
  const QObject item;  // not a window: never logs, as a Qt Quick item that gets the same event after its window

  QMouseEvent right(QEvent::MouseButtonPress, QPointF(5, 5), QPointF(5, 5), Qt::RightButton, Qt::RightButton,
                    Qt::NoModifier);
  QMouseEvent left(QEvent::MouseButtonPress, QPointF(5, 5), QPointF(5, 5), Qt::LeftButton, Qt::LeftButton,
                   Qt::NoModifier);
  CHECK(ovt::app::pointerLogLine(&window, &right) == "OVT: Qt context menu request (right button) to QWindow");
  CHECK(ovt::app::pointerLogLine(&item, &right).isEmpty());
  CHECK(ovt::app::pointerLogLine(&window, &left).isEmpty());

  const QWheelEvent notch = wheel(QPoint(0, -120), Qt::NoScrollPhase);
  const QWheelEvent begin = wheel(QPoint(3, 7), Qt::ScrollBegin);
  const QWheelEvent update = wheel(QPoint(3, 7), Qt::ScrollUpdate);
  CHECK(ovt::app::pointerLogLine(&window, &notch) == "OVT: Qt wheel 0,-120 to QWindow");
  CHECK(ovt::app::pointerLogLine(&window, &begin) == "OVT: Qt wheel 3,7 to QWindow");
  CHECK(ovt::app::pointerLogLine(&window, &update).isEmpty());  // a touchpad stream logs its first event only

  const QEvent context_menu(QEvent::ContextMenu);
  CHECK(ovt::app::pointerLogLine(&window, &context_menu) == "OVT: Qt context menu event to QWindow");
  CHECK(ovt::app::pointerLogLine(nullptr, &right).isEmpty());
}

TEST_CASE("pointer log: a right-click on a window is logged, a left click is not", "[WI-0.054][fast]") {
  app();
  QLoggingCategory::setFilterRules(QStringLiteral("ovt.pointer.info=true"));
  ovt::app::watchPointerInput();
  ovt::app::watchPointerInput();  // idempotent: still one line per event
  captured().clear();
  const QtMessageHandler previous = qInstallMessageHandler(capture);

  QWindow window;
  window.resize(200, 100);
  window.show();
  REQUIRE(QTest::qWaitForWindowExposed(&window));
  QTest::mousePress(&window, Qt::RightButton, Qt::NoModifier, QPoint(50, 50));
  QTest::mouseRelease(&window, Qt::RightButton, Qt::NoModifier, QPoint(50, 50));
  QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, QPoint(50, 50));

  qInstallMessageHandler(previous);
  QLoggingCategory::setFilterRules(QString());
  // The press, then (Qt answers a press the window did not accept with a QContextMenuEvent) the context menu event.
  INFO(captured().join(QStringLiteral(" | ")).toStdString());
  REQUIRE(!captured().isEmpty());
  REQUIRE(captured().size() <= 2);
  CHECK(captured().front() == QStringLiteral("OVT: Qt context menu request (right button) to QWindow"));
  if (captured().size() == 2) {
    CHECK(captured().back() == QStringLiteral("OVT: Qt context menu event to QWindow"));
  }
}
