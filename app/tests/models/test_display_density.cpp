// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.451 (chapter 11 §11.5.4): a display density that arrives after the window exists, as on Android under Qt 6.8
// (platform_android.cpp). The offscreen platform plays the Pixel Fold's inner display: 2208 x 1840 px, first at the
// default 96 dpi (device pixel ratio 1), then at 420 dpi (Android density 2.625, logical DPI 252). Afterwards the
// window, its content item and Overlay.overlay are 841 x 701 dp, and a long menu, a combo-box popup and a dialog all
// stay inside that window (Pixel Fold, 2026-12-22: Overlay.overlay stayed 2208 x 1840 and long submenus ran off the
// screen).

#include <catch2/catch_test_macros.hpp>

#include <qpa/qplatformnativeinterface.h>
#include <qpa/qwindowsysteminterface.h>
#include <QByteArray>
#include <QCoreApplication>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickView>
#include <QQuickWindow>
#include <QRect>
#include <QRectF>
#include <QScreen>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QUrl>
#include <QVariant>
#include <QWindow>
#include <QtTest/QTest>

#include <array>
#include <cmath>
#include <memory>

#include "platform/display_density.h"
#include "platform/key_input.h"

namespace {

constexpr int kWidthPx = 2208;
constexpr int kHeightPx = 1840;
constexpr qreal kBaseDpi = 96.0;
constexpr qreal kFoldDpi = 96.0 * 420.0 / 160.0;  // Android density 2.625

QGuiApplication& app() {
  static QGuiApplication* instance = [] {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QQuickWindow::setSceneGraphBackend(QStringLiteral("software"));
    // The application's style (main.cpp). Without it macOS picks the native style, whose items crash in polish
    // once the ratio changes under them on the offscreen platform (#1410 macOS run).
    QQuickStyle::setStyle(QStringLiteral("Fusion"));
    static int argc = 1;
    static std::array<char, 30> name{"ovt_tests_app_display_density"};
    static std::array<char*, 2> argv{name.data(), nullptr};
    return new QGuiApplication(argc, argv.data());  // NOLINT(cppcoreguidelines-owning-memory): lives until exit
  }();
  return *instance;
}

// The offscreen platform's screens, through its native resources (as Qt's own tst_qhighdpi does).
QPlatformNativeInterface* nativeInterface() {
  return QGuiApplication::platformNativeInterface();
}

QJsonObject offscreenConfiguration() {
  using Get = QJsonObject (*)(QPlatformNativeInterface*);
  auto get = reinterpret_cast<Get>(  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): Qt's resource API
      nativeInterface()->nativeResourceForIntegration("configuration"));
  return get(nativeInterface());
}

void setScreen(qreal logical_dpi) {
  using Set = void (*)(QJsonObject, QPlatformNativeInterface*);
  auto set = reinterpret_cast<Set>(  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): Qt's resource API
      nativeInterface()->nativeResourceForIntegration("setConfiguration"));
  QJsonObject configuration = offscreenConfiguration();
  configuration[QStringLiteral("screens")] = QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("fold")},
                                                                    {QStringLiteral("x"), 0},
                                                                    {QStringLiteral("y"), 0},
                                                                    {QStringLiteral("width"), kWidthPx},
                                                                    {QStringLiteral("height"), kHeightPx},
                                                                    {QStringLiteral("logicalDpi"), logical_dpi},
                                                                    {QStringLiteral("logicalBaseDpi"), kBaseDpi},
                                                                    {QStringLiteral("dpr"), 1}}};
  set(configuration, nativeInterface());
}

// A tall menu below a button near the bottom, a combo box with a long list and a centred dialog.
constexpr const char* kScene = R"(
import QtQuick
import QtQuick.Controls

Item {
    anchors.fill: parent

    function sceneRect(popup) {
        return popup.parent.mapToItem(null, popup.x, popup.y, popup.width, popup.height)
    }
    function openAll() {
        menu.popup(menuButton, 0, menuButton.height)
        combo.popup.open()
        dialog.open()
    }
    property alias menu: menu
    property alias comboPopup: combo.popup
    property alias dialog: dialog

    Button {
        id: menuButton
        x: 10
        y: 500
        text: "Menu"
    }
    Menu {
        id: menu
        margins: 0
        Repeater {
            model: 20
            MenuItem { text: "Item " + index; implicitHeight: 48 }
        }
    }
    ComboBox {
        id: combo
        x: 300
        y: 600
        model: 60
    }
    Dialog {
        id: dialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: 300
        height: 200
        title: "Dialog"
    }
}
)";

QRectF sceneRect(QObject* scene, const char* popup_property) {
  QVariant rect;
  const QVariant popup = scene->property(popup_property);
  QMetaObject::invokeMethod(scene, "sceneRect", Q_RETURN_ARG(QVariant, rect), Q_ARG(QVariant, popup));
  return rect.toRectF();
}

bool near(qreal value, qreal expected) {
  return std::abs(value - expected) <= 1.0;
}

}  // namespace

namespace {

struct Stage {
  QQuickWindow window;
  QQmlEngine engine;
  std::unique_ptr<QObject> scene;
};

// The Fold's inner display at 96 dpi with the window and the scene, before the density arrives.
std::unique_ptr<Stage> stageAtBaseDpi() {
  app();
  setScreen(kBaseDpi);
  auto stage = std::make_unique<Stage>();
  stage->window.resize(kWidthPx, kHeightPx);
  stage->window.show();
  REQUIRE(QTest::qWaitForWindowExposed(&stage->window));
  REQUIRE(stage->window.devicePixelRatio() == 1.0);
  QQmlComponent component(&stage->engine);
  component.setData(QByteArray(kScene), QUrl());
  INFO(component.errorString().toStdString());
  stage->scene.reset(component.createWithInitialProperties(
      {{QStringLiteral("parent"), QVariant::fromValue(stage->window.contentItem())}}));
  REQUIRE(stage->scene != nullptr);
  return stage;
}

const qreal kWidthDp = kWidthPx / 2.625;
const qreal kHeightDp = kHeightPx / 2.625;

}  // namespace

// The state the Fold showed (fold-a453c-densitydiag.txt): after the platform screen reports the new DPI, the window
// is 841 x 701 dp at ratio 2.625, but no resize reached it, so its content item is still 2208 x 1840. Declared first
// (Catch2 runs in declaration order): the second case installs the watcher for the rest of the process.
TEST_CASE("Display density: without the watcher the window is in dp but its content item is not",
          "[display_density][fast]") {
  auto stage = stageAtBaseDpi();
  setScreen(kFoldDpi);  // the platform reports the density; Qt updates the ratio but sends no resize
  CHECK(QTest::qWaitFor([&] { return stage->window.devicePixelRatio() == 2.625; }));
  QTest::qWait(100);
  CHECK(near(stage->window.width(), kWidthDp));
  CHECK(near(stage->window.contentItem()->width(), kWidthPx));
  CHECK(near(stage->window.contentItem()->height(), kHeightPx));
}

TEST_CASE("Display density: a late density change resizes the window, its overlay and its popups to dp",
          "[display_density][fast]") {
  auto stage = stageAtBaseDpi();
  QQuickWindow& window = stage->window;
  // The density arrives: the platform screen reports 420 dpi and Platform (platform_android.cpp) tells Qt.
  ovt::app::watchDevicePixelRatio();
  setScreen(kFoldDpi);
  ovt::app::applyLogicalDpi(window.screen(), kFoldDpi, kFoldDpi);
  // QTest::qWaitFor, not QTRY_*: those return from the function on failure, which Catch2 would count as a pass.
  CHECK(QTest::qWaitFor([&] { return window.devicePixelRatio() == 2.625; }));
  const bool content_in_dp = QTest::qWaitFor(
      [&] { return near(window.contentItem()->width(), kWidthDp) && near(window.contentItem()->height(), kHeightDp); });
  INFO("content item " << window.contentItem()->width() << "x" << window.contentItem()->height());
  CHECK(content_in_dp);
  CHECK(near(window.width(), kWidthDp));
  CHECK(near(window.height(), kHeightDp));

  QMetaObject::invokeMethod(stage->scene.get(), "openAll");
  QTest::qWait(100);
  const QRectF window_rect(0, 0, kWidthDp, kHeightDp);
  for (const char* popup : {"menu", "comboPopup", "dialog"}) {
    const QRectF rect = sceneRect(stage->scene.get(), popup);
    INFO(popup << " at " << rect.x() << "," << rect.y() << " " << rect.width() << "x" << rect.height());
    CHECK(rect.width() > 0);
    CHECK(window_rect.adjusted(-1, -1, 1, 1).contains(rect));
  }
}

// #1272: Qt 6.8's QtView hands QWindow::setGeometry the Android view's size in pixels. Once the process has the
// density (a relaunch after Back keeps the process; a rotation) that made the window 2208 "dp" wide on the Fold.
// setGeometryFromPixels, which qt_view_android.cpp puts in place of Qt's natives, converts first. Runs after the
// cases above, so the screen is at 420 dpi.
TEST_CASE("Display density: a view size in pixels becomes the window's size in dp", "[display_density][fast]") {
  app();
  setScreen(kFoldDpi);
  ovt::app::applyLogicalDpi(QGuiApplication::primaryScreen(), kFoldDpi, kFoldDpi);
  QQuickWindow window;
  window.resize(400, 300);
  window.show();
  REQUIRE(QTest::qWaitForWindowExposed(&window));
  REQUIRE(QTest::qWaitFor([&] { return window.devicePixelRatio() == 2.625; }));

  // What Qt's resizeWindow does with the Fold's landscape view: the pixels taken as dp.
  window.setGeometry(0, 0, kWidthPx, kHeightPx);
  CHECK(QTest::qWaitFor([&] { return near(window.contentItem()->width(), kWidthPx); }));

  ovt::app::setGeometryFromPixels(&window, QRect(0, 0, kWidthPx, kHeightPx));
  const bool in_dp = QTest::qWaitFor(
      [&] { return near(window.contentItem()->width(), kWidthDp) && near(window.contentItem()->height(), kHeightDp); });
  INFO("window " << window.width() << "x" << window.height() << ", content item " << window.contentItem()->width()
                 << "x" << window.contentItem()->height());
  CHECK(in_dp);
  CHECK(near(window.width(), kWidthDp));
  // Portrait after a rotation: 1840 x 2208 px.
  ovt::app::setGeometryFromPixels(&window, QRect(0, 0, kHeightPx, kWidthPx));
  CHECK(QTest::qWaitFor([&] { return near(window.contentItem()->width(), kHeightDp); }));
}

// #1272: QtQuickView's own createQuickView sizes its window from the view's pixels as dp; the watcher puts an embedded
// child back to its parent's size. (The watcher reacts only under a foreign parent, which offscreen cannot create, so
// this checks the fitting itself.)
TEST_CASE("Display density: an embedded child window is fitted to its parent", "[display_density][fast]") {
  app();
  QWindow parent;
  parent.resize(static_cast<int>(kWidthDp), static_cast<int>(kHeightDp));
  parent.show();
  REQUIRE(QTest::qWaitForWindowExposed(&parent));
  QQuickWindow child(&parent);
  child.setGeometry(0, 0, kWidthPx, kHeightPx);  // what createQuickView does with the Fold's view
  child.show();
  REQUIRE(QTest::qWaitFor([&] { return near(child.contentItem()->width(), kWidthPx); }));
  CHECK(ovt::app::fitToParent(&child));
  CHECK(QTest::qWaitFor([&] { return near(child.contentItem()->width(), parent.width()); }));
  CHECK(near(child.height(), parent.height()));
  CHECK_FALSE(ovt::app::fitToParent(&child));  // already fitted
}

TEST_CASE("Display density: an embedded window takes the key focus nobody has", "[display_density][fast]") {
  app();
  QWindow parent;
  parent.resize(static_cast<int>(kWidthDp), static_cast<int>(kHeightDp));
  parent.show();
  REQUIRE(QTest::qWaitForWindowExposed(&parent));
  ovt::app::setFocusWindow(nullptr);
  REQUIRE(QTest::qWaitFor([] { return QGuiApplication::focusWindow() == nullptr; }));
  QQuickWindow child(&parent);
  CHECK_FALSE(ovt::app::takeKeyFocus(&child));  // not shown yet
  child.setGeometry(0, 0, static_cast<int>(kWidthDp), static_cast<int>(kHeightDp));
  child.show();
  REQUIRE(QTest::qWaitForWindowExposed(&child));
  // The offscreen platform activates a shown window; Android's QtQuickView window waits for a touch.
  ovt::app::setFocusWindow(nullptr);
  REQUIRE(QTest::qWaitFor([] { return QGuiApplication::focusWindow() == nullptr; }));
  CHECK(ovt::app::takeKeyFocus(&child));
  CHECK(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &child; }));
  CHECK_FALSE(ovt::app::takeKeyFocus(&child));  // already has it
  QWindow other;
  other.show();
  ovt::app::setFocusWindow(&other);
  REQUIRE(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &other; }));
  CHECK_FALSE(ovt::app::takeKeyFocus(&child));  // another live window keeps it
}

// #1782: after a recreation the new Activity's window showed while the old one still had the key focus (its hide is
// posted without waiting), so takeKeyFocus passed; nothing gave it the focus later, and hardware shortcuts did nothing
// until the first tap. The two embedded windows: an old one that has the focus, then a new one.
namespace {

const QWindow* goingAwayInTest = nullptr;

bool goingAwayForTest(const QWindow* window) {
  return window == goingAwayInTest;
}

std::array<const QWindow*, 2> shellWindowsInTest{nullptr, nullptr};

// The test's "Activity" windows have plain parents, not the foreign windows of Android views.
bool shellWindowForTest(const QWindow* window) {
  return window != nullptr && (window == shellWindowsInTest[0] || window == shellWindowsInTest[1]);
}

struct TwoActivities {
  QWindow old_parent;
  QQuickWindow old_child{&old_parent};
  QWindow new_parent;
  QQuickWindow new_child{&new_parent};

  TwoActivities() {
    shellWindowsInTest[0] = &old_child;
    shellWindowsInTest[1] = &new_child;
    ovt::app::setShellWindowCheck(&shellWindowForTest);
    ovt::app::watchDevicePixelRatio();  // gives a focus that becomes nobody's to a live window
    for (QWindow* parent : {&old_parent, &new_parent}) {
      parent->resize(static_cast<int>(kWidthDp), static_cast<int>(kHeightDp));
      parent->show();
    }
    for (QQuickWindow* child : {&old_child, &new_child}) {
      child->setGeometry(0, 0, static_cast<int>(kWidthDp), static_cast<int>(kHeightDp));
    }
    old_child.show();
    REQUIRE(QTest::qWaitForWindowExposed(&old_child));
    ovt::app::setFocusWindow(&old_child);
    REQUIRE(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &old_child; }));
    new_child.show();
    REQUIRE(QTest::qWaitForWindowExposed(&new_child));
    // The offscreen platform activates a shown window; Android's keeps the old one's focus.
    ovt::app::setFocusWindow(&old_child);
    REQUIRE(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &old_child; }));
  }
  TwoActivities(const TwoActivities&) = delete;
  TwoActivities& operator=(const TwoActivities&) = delete;
  TwoActivities(TwoActivities&&) = delete;
  TwoActivities& operator=(TwoActivities&&) = delete;
  ~TwoActivities() {
    ovt::app::setWindowGoingAwayCheck(nullptr);
    ovt::app::setShellWindowCheck(nullptr);
    goingAwayInTest = nullptr;
    shellWindowsInTest[0] = shellWindowsInTest[1] = nullptr;
  }
};

}  // namespace

TEST_CASE("Display density: the key focus passes from a deleted window to the live embedded one (#1782)",
          "[display_density][fast]") {
  app();
  TwoActivities windows;
  CHECK_FALSE(ovt::app::takeKeyFocus(&windows.new_child));  // the old window is live and keeps it, as before
  CHECK(ovt::app::releaseKeyFocus(&windows.old_parent));    // its deleteLater() comes due
  CHECK(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &windows.new_child; }));
}

// The emulator's relaunch (Mini run of 12-27): the new window took the focus from the hidden old one, then the old
// Activity's destroy deleted its foreign window, and Qt's Android plugin set the focus window to nullptr
// (~QAndroidPlatformWindow → QAndroidPlatformScreen::removeWindow → topVisibleWindowChanged). Every key was dropped
// until a tap. Here the test clears the focus as the plugin does, after a foreign window's deleteLater().
TEST_CASE("Display density: the key focus comes back once after a foreign window goes and Qt clears it (#1782)",
          "[display_density][fast]") {
  app();
  TwoActivities windows;
  windows.old_child.hide();  // the going-away hide
  CHECK(ovt::app::takeKeyFocus(&windows.new_child));
  REQUIRE(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &windows.new_child; }));
  auto* container = new QWindow;  // NOLINT(cppcoreguidelines-owning-memory): deleteLater() owns it
  container->setFlags(Qt::ForeignWindow);
  const QPointer<QWindow> gone(container);
  container->deleteLater();
  REQUIRE(QTest::qWaitFor([&] { return gone.isNull(); }));
  ovt::app::setFocusWindow(nullptr, true);
  REQUIRE(QGuiApplication::focusWindow() == nullptr);
  CHECK(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &windows.new_child; }));
  // Once: a later focus loss stays.
  ovt::app::setFocusWindow(nullptr, true);
  QTest::qWait(50);
  CHECK(QGuiApplication::focusWindow() == nullptr);
}

// Reviewer D, D2: a focus change to a window (Java's late windowFocusChanged(true) for the new window) between the
// foreign window's deletion and Qt's cleared focus must not use up the repair.
TEST_CASE("Display density: a focus given after a foreign window goes leaves the repair armed (#1782)",
          "[display_density][fast]") {
  app();
  TwoActivities windows;
  windows.old_child.hide();
  CHECK(ovt::app::takeKeyFocus(&windows.new_child));
  REQUIRE(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &windows.new_child; }));
  ovt::app::setFocusWindow(nullptr, true);  // no foreign window gone yet: stays cleared
  REQUIRE(QGuiApplication::focusWindow() == nullptr);
  auto* container = new QWindow;  // NOLINT(cppcoreguidelines-owning-memory): deleteLater() owns it
  container->setFlags(Qt::ForeignWindow);
  const QPointer<QWindow> gone(container);
  container->deleteLater();
  REQUIRE(QTest::qWaitFor([&] { return gone.isNull(); }));
  ovt::app::setFocusWindow(&windows.new_child, true);  // the late focus from Java
  REQUIRE(QGuiApplication::focusWindow() == &windows.new_child);
  ovt::app::setFocusWindow(nullptr, true);  // then Qt's removeWindow
  REQUIRE(QGuiApplication::focusWindow() == nullptr);
  CHECK(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &windows.new_child; }));
}

// The app in the background, the notification shade, a file chooser on top: Java clears the focus, and it stays so.
TEST_CASE("Display density: a focus cleared with no foreign window gone stays cleared (#1782)",
          "[display_density][fast]") {
  app();
  TwoActivities windows;
  windows.old_child.hide();
  CHECK(ovt::app::takeKeyFocus(&windows.new_child));
  REQUIRE(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &windows.new_child; }));
  ovt::app::setFocusWindow(nullptr, true);
  QTest::qWait(50);
  CHECK(QGuiApplication::focusWindow() == nullptr);
}

TEST_CASE("Display density: the focus comes back only for a cleared focus, in time, while Active (#1782)",
          "[display_density][fast]") {
  const int active = Qt::ApplicationActive;
  CHECK(ovt::app::refocusAfterForeignWindowGone(true, true, active));
  CHECK_FALSE(ovt::app::refocusAfterForeignWindowGone(false, true, active));  // a window took it
  CHECK_FALSE(ovt::app::refocusAfterForeignWindowGone(true, false, active));  // too late: another cause
  for (const Qt::ApplicationState state : {Qt::ApplicationSuspended, Qt::ApplicationHidden, Qt::ApplicationInactive}) {
    CHECK_FALSE(ovt::app::refocusAfterForeignWindowGone(true, true, static_cast<int>(state)));
  }
}

TEST_CASE("Display density: the key focus passes to a shell window, not to a newer other child window (#1782)",
          "[display_density][fast]") {
  app();
  TwoActivities windows;
  QWindow other_parent;
  other_parent.show();
  QQuickWindow other_child(&other_parent);  // newer than both shell windows, and visible
  other_child.show();
  REQUIRE(QTest::qWaitForWindowExposed(&other_child));
  ovt::app::setFocusWindow(&windows.old_child);
  REQUIRE(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &windows.old_child; }));
  CHECK(ovt::app::releaseKeyFocus(&windows.old_parent));
  CHECK(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &windows.new_child; }));
}

TEST_CASE("Display density: a window going away neither keeps nor takes the key focus (#1782)",
          "[display_density][fast]") {
  app();
  TwoActivities windows;
  goingAwayInTest = &windows.old_parent;  // the mark is on an ancestor of the focus window
  ovt::app::setWindowGoingAwayCheck(&goingAwayForTest);
  CHECK_FALSE(ovt::app::takeKeyFocus(&windows.old_child));
  CHECK(ovt::app::takeKeyFocus(&windows.new_child));  // still visible, but going away: not a live window
  CHECK(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &windows.new_child; }));
}

// #1869: the window Qt made for an Activity that was already destroyed (#1742) stays visible. It must neither get a
// released key focus nor keep one from the next launch's window; here the old window is that orphan.
namespace {

const QWindow* orphanInTest = nullptr;
const QWindow* storedLateInTest = nullptr;  // unowned until the test "stores" it
bool lateStoreDone = false;

bool ownedForTest(const QWindow* window) {
  return window != orphanInTest && (window != storedLateInTest || lateStoreDone);
}

struct OwnedCheckInstalled {
  explicit OwnedCheckInstalled(const QWindow* orphan) {
    orphanInTest = orphan;
    ovt::app::setWindowOwnedCheck(&ownedForTest);
  }
  OwnedCheckInstalled(const OwnedCheckInstalled&) = delete;
  OwnedCheckInstalled& operator=(const OwnedCheckInstalled&) = delete;
  OwnedCheckInstalled(OwnedCheckInstalled&&) = delete;
  OwnedCheckInstalled& operator=(OwnedCheckInstalled&&) = delete;
  ~OwnedCheckInstalled() {
    ovt::app::setWindowOwnedCheck(nullptr);
    orphanInTest = nullptr;
    storedLateInTest = nullptr;
    lateStoreDone = false;
  }
};

}  // namespace

TEST_CASE("Display density: a window no live Activity owns gives up the key focus to a new one (#1869)",
          "[display_density][fast]") {
  app();
  TwoActivities windows;                                    // the old window, visible and not going away, has the focus
  CHECK_FALSE(ovt::app::takeKeyFocus(&windows.new_child));  // without the rule it keeps it (the CI miss)
  const OwnedCheckInstalled owned(&windows.old_child);
  CHECK(ovt::app::takeKeyFocus(&windows.new_child));
  CHECK(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &windows.new_child; }));
}

TEST_CASE("Display density: a released key focus never goes to a window no live Activity owns (#1869)",
          "[display_density][fast]") {
  app();
  TwoActivities windows;
  windows.new_child.hide();  // the next launch's window is not shown yet
  const OwnedCheckInstalled owned(&windows.old_child);
  ovt::app::setFocusWindow(nullptr, true);
  CHECK_FALSE(ovt::app::passKeyFocus(nullptr));  // the orphan is the only visible shell window: nobody gets it
  CHECK(QGuiApplication::focusWindow() == nullptr);
  windows.new_child.show();  // then the new window, once shown, takes it without a tap
  REQUIRE(QTest::qWaitForWindowExposed(&windows.new_child));
  ovt::app::setFocusWindow(nullptr, true);  // the offscreen platform activates a shown window; Android does not
  CHECK(ovt::app::takeKeyFocus(&windows.new_child));
  CHECK(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &windows.new_child; }));
}

// Reviewer D, S1: the new window is shown, but its QtView stores it only after the old window passed the focus on.
// The pass finds no owned window and gives the focus to nobody; once the window is stored, it gets the focus with no
// Show or Resize of its own.
TEST_CASE("Display density: a window stored after the focus was passed on still gets it (#1869)",
          "[display_density][fast]") {
  app();
  TwoActivities windows;  // the old window has the focus, the new one is shown
  storedLateInTest = &windows.new_child;
  goingAwayInTest = &windows.old_parent;  // the old Activity's window is going away (#1650)
  ovt::app::setWindowGoingAwayCheck(&goingAwayForTest);
  const OwnedCheckInstalled owned(nullptr);
  CHECK(ovt::app::releaseKeyFocus(&windows.old_parent));  // the old window goes before the store
  CHECK(QGuiApplication::focusWindow() == nullptr);
  QTest::qWait(150);
  CHECK(QGuiApplication::focusWindow() == nullptr);  // still unowned: nobody has it
  lateStoreDone = true;                              // the store
  CHECK(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &windows.new_child; }, 1000));
}

TEST_CASE("Display density: a focus held by a window no live Activity owns passes to a live one (#1869)",
          "[display_density][fast]") {
  app();
  TwoActivities windows;  // the orphan (old) has the focus; the live window (new) is shown
  const OwnedCheckInstalled owned(&windows.old_child);
  CHECK(ovt::app::passKeyFocus(nullptr));
  CHECK(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == &windows.new_child; }));
}

// Qt 6.8.3's Android plugin exposes a window shown while the application is Suspended never, if the window is a child
// (the screen re-exposes only its top-level windows when the application is Active again), and an unexposed window
// never renders, so Qt never creates its surface: no Qt UI after the screen went off right after a cold start (#1583).
// The offscreen platform exposes every shown window itself, so the decision is tested from the window's facts.
TEST_CASE("Display density: only a visible, unexposed child of an Active application is hidden and shown, once",
          "[display_density][fast]") {
  const int active = Qt::ApplicationActive;
  CHECK(ovt::app::childNeedsReexposure(true, true, false, active, false));
  CHECK_FALSE(ovt::app::childNeedsReexposure(true, true, true, active, false));    // exposed: the normal start
  CHECK_FALSE(ovt::app::childNeedsReexposure(true, false, false, active, false));  // hidden
  CHECK_FALSE(ovt::app::childNeedsReexposure(false, true, false, active, false));  // top level: the screen's job
  CHECK_FALSE(ovt::app::childNeedsReexposure(true, true, false, active, true));    // once
  for (const Qt::ApplicationState state : {Qt::ApplicationSuspended, Qt::ApplicationHidden, Qt::ApplicationInactive}) {
    CHECK_FALSE(ovt::app::childNeedsReexposure(true, true, false, static_cast<int>(state), false));
  }
}

TEST_CASE("Display density: an exposed child window and a top-level window are left alone", "[display_density][fast]") {
  app();
  QWindow parent;
  parent.resize(static_cast<int>(kWidthDp), static_cast<int>(kHeightDp));
  parent.show();
  REQUIRE(QTest::qWaitForWindowExposed(&parent));
  QQuickWindow child(&parent);
  child.setGeometry(0, 0, static_cast<int>(kWidthDp), static_cast<int>(kHeightDp));
  child.show();
  REQUIRE(QTest::qWaitForWindowExposed(&child));
  CHECK_FALSE(ovt::app::reexposeChildWindow(&child));
  CHECK_FALSE(ovt::app::reexposeChildWindow(&parent));
  CHECK_FALSE(ovt::app::reexposeChildWindow(nullptr));
  CHECK(child.isVisible());
  CHECK(child.isExposed());
  child.hide();
  CHECK_FALSE(ovt::app::reexposeChildWindow(&child));
}

namespace {

// Sets `destroying` when its destructor starts; ~QQuickWindow then deletes its items, whose focus changes a focus
// window reports to QGuiApplication (and Qt's Android input context, which queried the half-destroyed item: #1366).
class DyingWindow final : public QQuickView {
 public:
  DyingWindow(QWindow* parent, bool* destroying) : QQuickView(parent), destroying_(destroying) {}
  DyingWindow(const DyingWindow&) = delete;
  DyingWindow& operator=(const DyingWindow&) = delete;
  DyingWindow(DyingWindow&&) = delete;
  DyingWindow& operator=(DyingWindow&&) = delete;
  ~DyingWindow() override { *destroying_ = true; }

 private:
  bool* destroying_;
};

}  // namespace

TEST_CASE("Display density: a deleted view window no longer reports focus changes to the application",
          "[display_density][fast]") {
  app();
  ovt::app::watchDevicePixelRatio();
  auto* parent = new QWindow;  // NOLINT(cppcoreguidelines-owning-memory): deleteLater() below
  parent->resize(static_cast<int>(kWidthDp), static_cast<int>(kHeightDp));
  parent->show();
  REQUIRE(QTest::qWaitForWindowExposed(parent));
  bool destroying = false;
  QPointer<QQuickView> child(new DyingWindow(parent, &destroying));
  child->setGeometry(0, 0, static_cast<int>(kWidthDp), static_cast<int>(kHeightDp));
  // A popup with the focus, as in SafFlowsTest's crash (~QQuickPopup cleared the focus in its scope).
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QString qml = dir.filePath("Popup.qml");
  {
    QFile file(qml);
    REQUIRE(file.open(QIODevice::WriteOnly));
    file.write(
        "import QtQuick\nimport QtQuick.Controls\nItem {\n  Popup { visible: true; focus: true;\n"
        "    TextField { focus: true } }\n}\n");
  }
  child->setSource(QUrl::fromLocalFile(qml));
  REQUIRE(child->status() == QQuickView::Ready);
  child->show();
  REQUIRE(QTest::qWaitForWindowExposed(child.data()));
  ovt::app::setFocusWindow(child.data());
  REQUIRE(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == child.data(); }));
  REQUIRE(QTest::qWaitFor([&] { return child->activeFocusItem() != nullptr; }));
  int reports_while_destroying = 0;
  const auto connection = QObject::connect(qApp, &QGuiApplication::focusObjectChanged, [&] {
    if (destroying) {
      ++reports_while_destroying;
    }
  });
  parent->deleteLater();  // what QtView's deleteWindow does with the view's foreign window
  REQUIRE(QTest::qWaitFor([&] { return child.isNull(); }));
  QObject::disconnect(connection);
  CHECK(reports_while_destroying == 0);
  CHECK(QGuiApplication::focusWindow() == nullptr);
}

TEST_CASE("Display density: a shifted symbol reaches a shortcut of that symbol", "[display_density][fast]") {
  app();
  QQmlEngine engine;
  QQmlComponent component(&engine);
  component.setData(R"(
    import QtQuick
    Window {
      width: 200; height: 200; visible: true
      property int keyboardMap: 0
      Shortcut { sequence: "?"; context: Qt.ApplicationShortcut; onActivated: keyboardMap += 1 }
    }
  )",
                    QUrl());
  std::unique_ptr<QObject> root(component.create());
  REQUIRE(root != nullptr);
  auto* window = qobject_cast<QQuickWindow*>(root.get());
  REQUIRE(QTest::qWaitForWindowExposed(window));
  ovt::app::setFocusWindow(window);
  REQUIRE(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == window; }));
  // What Qt's Android plugin reports for Shift+/ matches no "?" shortcut (offscreen has no possibleKeys either).
  QWindowSystemInterface::handleKeyEvent(nullptr, QEvent::KeyPress, Qt::Key_Slash, Qt::ShiftModifier, "?");
  QWindowSystemInterface::handleKeyEvent(nullptr, QEvent::KeyRelease, Qt::Key_Slash, Qt::ShiftModifier, "?");
  QWindowSystemInterface::flushWindowSystemEvents();
  QCoreApplication::processEvents();
  CHECK(root->property("keyboardMap").toInt() == 0);
  ovt::app::deliverSymbolKey(true, u'?', Qt::ShiftModifier, false);
  ovt::app::deliverSymbolKey(false, u'?', Qt::ShiftModifier, false);
  CHECK(QTest::qWaitFor([&] { return root->property("keyboardMap").toInt() == 1; }));
}

// Reviewer D on #1472: the debug key log names a code only where the key types nothing; what decides is the event's
// text, not the modifiers (AltGr+Q types "@" on a German keyboard, and Qt reports AltGr as Alt there).
TEST_CASE("Display density: the key log names only keys that type nothing", "[display_density][fast]") {
  using ovt::app::keyCodeIsLoggable;
  CHECK_FALSE(keyCodeIsLoggable(Qt::Key_A, QStringLiteral("a")));
  CHECK_FALSE(keyCodeIsLoggable(Qt::Key_Question, QStringLiteral("?")));  // Shift+/
  CHECK_FALSE(keyCodeIsLoggable(Qt::Key_At, QStringLiteral("@")));        // AltGr+Q
  CHECK_FALSE(keyCodeIsLoggable(Qt::Key_Q, QStringLiteral("@")));         // AltGr+Q, reported by its key
  CHECK_FALSE(keyCodeIsLoggable(Qt::Key_BraceLeft, QStringLiteral("{")));
  CHECK_FALSE(keyCodeIsLoggable(Qt::Key_Space, QStringLiteral(" ")));
  CHECK_FALSE(keyCodeIsLoggable(0x20ac, QString(QChar(0x20ac))));  // €
  CHECK(keyCodeIsLoggable(Qt::Key_O, QString(QChar(0x0f))));       // Ctrl+O
  CHECK(keyCodeIsLoggable(Qt::Key_A, QString()));
  CHECK(keyCodeIsLoggable(Qt::Key_Escape, QString(QChar(0x1b))));
  CHECK(keyCodeIsLoggable(Qt::Key_Left, QString()));
  CHECK(keyCodeIsLoggable(Qt::Key_F5, QString()));
  CHECK(keyCodeIsLoggable(Qt::Key_Shift, QString()));
  // A dead key types an accent: no code, as on the Android side (getUnicodeChar has COMBINING_ACCENT set).
  CHECK_FALSE(keyCodeIsLoggable(Qt::Key_Dead_Acute, QString()));
  CHECK_FALSE(keyCodeIsLoggable(Qt::Key_Dead_Circumflex, QString()));
}
