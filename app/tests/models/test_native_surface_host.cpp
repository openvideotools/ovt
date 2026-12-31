// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.463 (chapter 11 §11.10): NativeSurfaceHost on the offscreen platform with a test backend (a raster child
// window and a fake native handle), so it runs on every CI platform.
//
//   AT1, automated part: during a 100-step splitter drag the child window's rect equals the PictureHost item's rect
//   +-1 px, and the NATIVE target's drawable is that rect times the devicePixelRatio. The other half of AT1
//   (Ctrl+H on an XDR Mac gives active_encoding() == ScRgbLinear16F) needs the display: render_test_macos_metal covers
//   the surface side (MetalTexture surface -> CAMetalLayer -> ScRgbLinear16F) and docs/acceptance/wi/WI-1.463.md
//   holds the deferred manual record.
//   Steps 1 and 3: child window lifecycle, EMBEDDED <-> NATIVE switching, and the popup rule.

#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QGuiApplication>
#include <QLatin1String>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRect>
#include <QSignalSpy>
#include <QString>
#include <QSurface>
#include <QWindow>
#include <QtTest/QTest>

#include <array>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
#include <vector>

#include "native_surface_host.h"
#include "platform/external_window_handover.h"

// Stands in for QtQuick.Controls' ToolTip, which this test does not link: the popup rule tells a tooltip's item by its
// QObject parent's class name (popup_rule.h), so a QObject of that name is enough.
class QQuickToolTip : public QObject {  // NOLINT(readability-identifier-naming): the name is the point
  Q_OBJECT
};

namespace {

using ovt::app::ContentLight;
using ovt::app::NativeSurfaceHost;
using ovt::app::NativeWindowBackend;

// The application, once, on the offscreen platform with the software scene graph (no GPU needed).
QGuiApplication& app() {
  static QGuiApplication* instance = [] {
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) {
      qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    qputenv("QT_SCALE_FACTOR", "1");
    QQuickWindow::setSceneGraphBackend(QStringLiteral("software"));
    static int argc = 1;
    static std::array<char, 26> name{"ovt_tests_app_native_host"};
    static std::array<char*, 2> argv{name.data(), nullptr};
    return new QGuiApplication(argc, argv.data());  // NOLINT(cppcoreguidelines-owning-memory): lives until exit
  }();
  return *instance;
}

// A raster child window and a fixed "layer" pointer; counts how often the handle was asked for.
struct TestBackend final : NativeWindowBackend {
  int* handle_calls = nullptr;
  bool fail = false;
  static int layer;  // what DisplayTarget::native points at

  [[nodiscard]] QSurface::SurfaceType surface_type() const override { return QSurface::RasterSurface; }
  [[nodiscard]] int target_kind() const override { return 1; }  // DisplayTarget::Kind::MetalLayer
  [[nodiscard]] void* native_handle(QWindow& window, QString& error) override {
    if (handle_calls != nullptr) {
      ++*handle_calls;
    }
    if (fail || window.winId() == 0) {
      error = QStringLiteral("test backend: no handle");
      return nullptr;
    }
    return &layer;
  }
};
int TestBackend::layer = 0;

// Main window 800x600 with a horizontal "SplitView": left pane | 6 px handle | right pane holding the picture item
// below a 30 px header and inside 10 px margins (the Picture panel's canvas), and an overlay item filling the window
// (Overlay.overlay).
struct Scene {
  QGuiApplication& application = app();  // before the window
  QQuickWindow window;
  QQuickItem* left = nullptr;
  QQuickItem* right = nullptr;
  QQuickItem* picture = nullptr;
  QQuickItem* overlay = nullptr;

  Scene() {
    window.setGeometry(0, 0, 800, 600);
    QQuickItem* root = window.contentItem();
    root->setSize(QSizeF(800, 600));
    left = new QQuickItem(root);      // NOLINT(cppcoreguidelines-owning-memory): owned by the item tree
    right = new QQuickItem(root);     // NOLINT(cppcoreguidelines-owning-memory)
    picture = new QQuickItem(right);  // NOLINT(cppcoreguidelines-owning-memory)
    overlay = new QQuickItem(root);   // NOLINT(cppcoreguidelines-owning-memory)
    overlay->setSize(QSizeF(800, 600));
    overlay->setZ(1000);
    drag(240.0);
    picture->setPosition(QPointF(10.0, 30.0));
  }

  // The splitter handle at `x`: the panes and the picture inside the right one follow.
  void drag(double x) const {
    left->setSize(QSizeF(x, 600.0));
    right->setPosition(QPointF(x + 6.0, 0.0));
    right->setSize(QSizeF(800.0 - x - 6.0, 600.0));
    picture->setSize(QSizeF(right->width() - 20.0, 600.0 - 30.0 - 24.0));
  }

  void show() {
    window.show();
    REQUIRE(QTest::qWaitForWindowExposed(&window));
  }

  // The picture's rect in the window, computed independently of the host.
  [[nodiscard]] QRectF expected() const {
    return {right->x() + picture->x(), right->y() + picture->y(), picture->width(), picture->height()};
  }
};

bool within_one(const QRect& got, const QRectF& want) {
  return std::abs(got.x() - want.x()) <= 1.0 && std::abs(got.y() - want.y()) <= 1.0 &&
         std::abs(got.right() + 1 - want.right()) <= 1.0 && std::abs(got.bottom() + 1 - want.bottom()) <= 1.0;
}

std::unique_ptr<NativeSurfaceHost> make_host(Scene& scene, int* handle_calls = nullptr, bool fail = false) {
  auto backend = std::make_unique<TestBackend>();
  backend->handle_calls = handle_calls;
  backend->fail = fail;
  auto host = std::make_unique<NativeSurfaceHost>(std::move(backend), nullptr);
  host->set_item(scene.picture);
  host->set_overlay(scene.overlay);
  host->set_hdr_capable(true);
  host->set_headroom(4.0);
  return host;
}

}  // namespace

TEST_CASE("WI-1.463 AT1 (geometry): the child window follows the item +-1 px during a 100-step splitter drag",
          "[fast][gui][native]") {
  Scene scene;
  scene.show();
  auto host = make_host(scene);
  host->set_requested(true);  // Ctrl+H
  REQUIRE(host->native());
  QWindow* child = host->childWindow();
  REQUIRE(child != nullptr);
  CHECK(child->parent() == &scene.window);
  CHECK(child->isVisible());
  const double dpr = scene.window.devicePixelRatio();
  for (int step = 0; step < 100; ++step) {
    // Fractional positions as a pointer drag produces them.
    scene.drag(240.0 + (step * 3.37));
    const QRectF want = scene.expected();
    INFO("step " << step);
    CHECK(within_one(child->geometry(), want));
    CHECK(within_one(host->geometry(), want));
    CHECK(host->target().native);
    CHECK(host->target().width == static_cast<int>(std::lround(host->geometry().width() * dpr)));
    CHECK(host->target().height == static_cast<int>(std::lround(host->geometry().height() * dpr)));
  }
  // The picture item moved inside its pane (a header appearing) is followed too.
  scene.picture->setY(60.0);
  CHECK(within_one(child->geometry(), scene.expected()));
}

TEST_CASE("WI-1.463 step 1: EMBEDDED until requested on an HDR-capable display; one child window, reused",
          "[fast][gui][native]") {
  Scene scene;
  scene.show();
  int handle_calls = 0;
  auto host = make_host(scene, &handle_calls);
  CHECK(host->available());
  CHECK_FALSE(host->native());
  CHECK(host->childWindow() == nullptr);  // nothing created while EMBEDDED
  CHECK_FALSE(host->target().native);

  const QSignalSpy targets(host.get(), &NativeSurfaceHost::targetChanged);
  host->set_requested(true);
  REQUIRE(host->native());
  CHECK(targets.count() == 1);
  const ovt::app::NativeTargetDesc native = host->target();
  CHECK(native.handle == &TestBackend::layer);
  CHECK(native.kind == 1);
  CHECK(native.hdr_capable);
  CHECK(native.headroom == 4.0);
  CHECK(native.encoding == 0);  // ScRgbLinear16F, the macOS default (§10.4.1)
  QWindow* child = host->childWindow();
  CHECK((child->flags() & Qt::WindowTransparentForInput) != 0);  // the panel's MouseArea keeps the input

  host->set_encoding(1);  // "System PQ pass-through"
  CHECK(host->target().encoding == 1);
  CHECK(host->target().generation > native.generation);

  host->set_requested(false);
  CHECK_FALSE(host->native());
  CHECK_FALSE(host->target().native);
  CHECK(host->childWindow() == child);  // hidden, not destroyed
  CHECK_FALSE(child->isVisible());

  host->set_requested(true);
  CHECK(host->native());
  CHECK(host->childWindow() == child);
  CHECK(child->isVisible());
  CHECK(handle_calls == 1);

  // An SDR display (DisplayCaps.hdr_capable false): EMBEDDED whatever is requested (R-ARCH-2).
  host->set_hdr_capable(false);
  CHECK_FALSE(host->native());
  CHECK_FALSE(child->isVisible());
}

TEST_CASE("WI-1.463 step 1: no backend (Linux in phase 1) stays EMBEDDED", "[fast][gui][native]") {
  Scene scene;
  scene.show();
  NativeSurfaceHost host(nullptr, nullptr);
  host.set_item(scene.picture);
  host.set_hdr_capable(true);
  host.set_requested(true);
  CHECK_FALSE(host.available());
  CHECK_FALSE(host.native());
  CHECK(host.childWindow() == nullptr);
  CHECK(host.target().generation == 0);
}

TEST_CASE("WI-1.463 step 1: the child window is created only once the parent window is exposed",
          "[fast][gui][native]") {
  Scene scene;  // not shown yet
  auto host = make_host(scene);
  host->set_requested(true);
  CHECK_FALSE(host->native());
  CHECK(host->childWindow() == nullptr);
  scene.show();
  host->retarget();
  CHECK(host->native());
  CHECK(host->childWindow() != nullptr);
}

TEST_CASE("WI-1.463 step 1: a failed native handle or retarget goes back to EMBEDDED until the request changes",
          "[fast][gui][native]") {
  Scene scene;
  scene.show();
  SECTION("the platform gives no handle") {
    auto host = make_host(scene, nullptr, /*fail=*/true);
    host->set_requested(true);
    CHECK_FALSE(host->native());
    CHECK(host->error() == QStringLiteral("test backend: no handle"));
  }
  SECTION("VideoSurface::retarget() reported RND-0002") {
    auto host = make_host(scene);
    host->set_requested(true);
    REQUIRE(host->native());
    host->reportNativeFailure(QStringLiteral("RND-0002 renderer init failed: swapchain: test"));
    CHECK_FALSE(host->native());
    CHECK_FALSE(host->childWindow()->isVisible());
    CHECK(host->error().startsWith(QStringLiteral("RND-0002")));
    scene.drag(300.0);  // a geometry change does not retry
    CHECK_FALSE(host->native());
    host->set_requested(false);
    host->set_requested(true);  // Ctrl+H twice retries
    CHECK(host->native());
    CHECK(host->error().isEmpty());
  }
}

TEST_CASE("WI-1.463 step 3: the popup rule hides the child window while a popup covers the picture",
          "[fast][gui][native]") {
  Scene scene;
  scene.show();
  auto host = make_host(scene);
  host->set_requested(true);
  REQUIRE(host->native());
  QWindow* child = host->childWindow();

  // A menu dropped over the picture (a popup item in Overlay.overlay).
  auto* menu = new QQuickItem(scene.overlay);  // NOLINT(cppcoreguidelines-owning-memory): owned by the overlay
  menu->setPosition(QPointF(400.0, 100.0));
  menu->setSize(QSizeF(160.0, 200.0));
  CHECK(host->popup_open());
  CHECK(host->suppressed());
  CHECK_FALSE(host->native());
  CHECK_FALSE(child->isVisible());
  CHECK_FALSE(host->target().native);

  menu->setVisible(false);  // closed
  CHECK_FALSE(host->popup_open());
  CHECK(host->native());
  CHECK(child->isVisible());

  // A tooltip over the toolbar, outside the picture, leaves it alone.
  menu->setVisible(true);
  menu->setPosition(QPointF(400.0, 0.0));
  menu->setSize(QSizeF(80.0, 20.0));
  CHECK_FALSE(host->popup_open());
  CHECK(host->native());

  // A modal dialog's dimmer covers the whole window.
  auto* dimmer = new QQuickItem(scene.overlay);  // NOLINT(cppcoreguidelines-owning-memory)
  dimmer->setSize(QSizeF(800.0, 600.0));
  CHECK(host->popup_open());
  CHECK_FALSE(host->native());
  delete dimmer;  // NOLINT(cppcoreguidelines-owning-memory): the dialog closed and its dimmer went
  CHECK_FALSE(host->popup_open());
  CHECK(host->native());
}

TEST_CASE("WI-1.463 step 3: hidden panel or setVisible(false) hides the child window", "[fast][gui][native]") {
  Scene scene;
  scene.show();
  auto host = make_host(scene);
  host->set_requested(true);
  REQUIRE(host->native());
  QWindow* child = host->childWindow();

  scene.right->setVisible(false);  // the Picture's tab is not current
  CHECK_FALSE(host->native());
  CHECK_FALSE(child->isVisible());
  scene.right->setVisible(true);
  CHECK(host->native());

  host->setVisible(false);
  CHECK_FALSE(host->native());
  CHECK(host->suppressed());
  host->setVisible(true);
  CHECK(host->native());
}

TEST_CASE("WI-1.463: NATIVE mode asks for a render every 500 ms (EDR headroom poll, §10.4.1)", "[fast][gui][native]") {
  Scene scene;
  scene.show();
  auto host = make_host(scene);
  QSignalSpy refresh(host.get(), &NativeSurfaceHost::refreshRequested);
  host->set_requested(true);
  REQUIRE(host->native());
  CHECK(refresh.wait(2000));
  host->set_requested(false);
  refresh.clear();
  QTest::qWait(700);
  CHECK(refresh.count() == 0);
}

// WI-1.463b AT2, automated half: the main window and the HDR monitor window each have a Picture panel with its own
// NativeSurfaceHost. The monitor window on an XDR display gets Ctrl+H: only its host goes NATIVE (its child window, on
// its own window); the main window, on an SDR display, stays EMBEDDED and keeps the tone-mapped picture. The
// ScRgbLinear16F encoding on a real XDR display is the deferred manual record docs/acceptance/wi/WI-1.463b.md.
TEST_CASE("WI-1.463b AT2 (automated half): only the focused monitor window's host goes NATIVE", "[fast][gui][native]") {
  Scene main_window;
  Scene monitor_window;
  main_window.show();
  monitor_window.window.setPosition(820, 0);  // "dragged to the HDR display"
  monitor_window.show();
  auto main_host = make_host(main_window);
  auto monitor_host = make_host(monitor_window);
  main_host->set_hdr_capable(false);  // HdrView / DisplayCaps of the main window: SDR display
  monitor_host->set_hdr_capable(true);
  const QSignalSpy main_targets(main_host.get(), &NativeSurfaceHost::targetChanged);

  monitor_host->set_requested(true);  // Ctrl+H with the monitor window focused (HdrMonitor.hdrOutput)
  REQUIRE(monitor_host->native());
  REQUIRE(monitor_host->childWindow() != nullptr);
  CHECK(monitor_host->childWindow()->parent() == &monitor_window.window);
  CHECK(monitor_host->target().encoding == 0);  // ScRgbLinear16F
  CHECK_FALSE(main_host->native());
  CHECK(main_host->childWindow() == nullptr);
  CHECK_FALSE(main_host->target().native);
  CHECK(main_targets.count() == 0);

  // Ctrl+H again in the monitor window: back to EMBEDDED there, the main window still untouched.
  monitor_host->set_requested(false);
  CHECK_FALSE(monitor_host->native());
  CHECK(main_targets.count() == 0);
}

// ---- WI-4.450b: the backend hooks of the Linux host, and the Linux backend itself
// ------------------------------------
namespace {

// A backend with a second handle (Linux: the VkInstance) that records the prepare() call before create().
struct TwoHandleBackend final : NativeWindowBackend {
  static int surface;
  static int instance;
  QWindow* prepared_child = nullptr;
  QWindow* prepared_parent = nullptr;
  bool created_at_prepare = true;

  [[nodiscard]] QSurface::SurfaceType surface_type() const override { return QSurface::RasterSurface; }
  [[nodiscard]] int target_kind() const override { return 4; }  // DisplayTarget::Kind::VulkanSurface
  void prepare(QWindow& child, QWindow& parent) override {
    prepared_child = &child;
    prepared_parent = &parent;
    created_at_prepare = child.handle() != nullptr;
  }
  [[nodiscard]] void* native_handle(QWindow& /*window*/, QString& /*error*/) override { return &surface; }
  [[nodiscard]] void* native_handle2(QWindow& /*window*/) override { return &instance; }
};
int TwoHandleBackend::surface = 0;
int TwoHandleBackend::instance = 0;

}  // namespace

TEST_CASE("WI-4.450b: the child window is prepared before it is created and the target carries native2",
          "[fast][gui][native]") {
  Scene scene;
  scene.show();
  auto owned = std::make_unique<TwoHandleBackend>();
  TwoHandleBackend* backend = owned.get();
  NativeSurfaceHost host(std::move(owned), nullptr);
  host.set_item(scene.picture);
  host.set_overlay(scene.overlay);
  host.set_hdr_capable(true);
  host.set_requested(true);
  REQUIRE(host.native());
  CHECK(backend->prepared_child == host.childWindow());
  CHECK(backend->prepared_parent == &scene.window);
  CHECK_FALSE(backend->created_at_prepare);  // QWindow::setVulkanInstance must come before create()
  CHECK(host.target().kind == 4);
  CHECK(host.target().handle == &TwoHandleBackend::surface);
  CHECK(host.target().handle2 == &TwoHandleBackend::instance);
}

#if defined(OVT_LINUX_NATIVE_HOST)
TEST_CASE("WI-4.450b: the Linux backend makes VulkanSurface windows and needs a Wayland session",
          "[fast][gui][native]") {
  static_cast<void>(app());
  auto backend = ovt::app::make_platform_native_backend();
  REQUIRE(backend != nullptr);
  CHECK(backend->surface_type() == QSurface::VulkanSurface);
  CHECK(backend->target_kind() == 4);  // DisplayTarget::Kind::VulkanSurface
  // The test platform (offscreen, or xcb under xvfb) is not Wayland: no handle, and the reason says why.
  QWindow window;
  QString error;
  CHECK(backend->native_handle(window, error) == nullptr);
  if (QGuiApplication::platformName() == QLatin1String("xcb")) {
    CHECK(error == QStringLiteral("X11 session"));  // WI-4.450 AT2, app side
  } else {
    CHECK(error.contains(QStringLiteral("Wayland")));
  }
}
#endif

// ---- WI-A.454: the Android external backend (the HDR sibling's window) -------------------------------------------

namespace {

void fake_acquire(void* /*window*/) {}
void fake_release(void* /*window*/) {}

// What platform/android_native_host.cpp does, without JNI: a claim flag, a window that comes and goes, the display.
struct ExternalBackend final : NativeWindowBackend {
  ovt::app::ExternalWindowHandover handover_{&fake_acquire, &fake_release};
  bool claimed = false;
  int claims = 0;  // set_claimed(true) calls that changed the claim
  bool ready = false;
  int width = 0;
  int height = 0;
  bool hdr = true;
  int encoding = 2;  // Hlg10
  std::function<void()> listener;
  ovt::app::ExternalWindowHandover* shared = nullptr;  // two hosts on the one sibling: the same handover
  std::function<void()> on_release;                    // the Android backend tells every host when a claim ends
  static int window;

  [[nodiscard]] QSurface::SurfaceType surface_type() const override { return QSurface::RasterSurface; }
  [[nodiscard]] int target_kind() const override { return 2; }  // DisplayTarget::Kind::AndroidWindow
  [[nodiscard]] void* native_handle(QWindow& /*window*/, QString& error) override {
    error = QStringLiteral("external");
    return nullptr;
  }
  [[nodiscard]] bool external() const override { return true; }
  void set_claimed(bool claim) override {
    if (claim && !claimed) {
      ++claims;
    }
    const bool released = claimed && !claim;
    claimed = claim;
    if (released && on_release) {
      on_release();
    }
  }
  [[nodiscard]] ovt::app::ExternalWindowHandover* handover() override {
    return shared != nullptr ? shared : &handover_;
  }
  [[nodiscard]] bool window_ready() const override { return ready; }
  [[nodiscard]] int window_width() const override { return width; }
  [[nodiscard]] int window_height() const override { return height; }
  [[nodiscard]] bool display_hdr_capable() const override { return hdr; }
  [[nodiscard]] int display_encoding() const override { return encoding; }
  void set_listener(std::function<void()> changed) override { listener = std::move(changed); }
  std::vector<ContentLight> lights;  // every set_content_light() (WI-A.404b)
  void set_content_light(bool hdr_shown, float peak_nits) override { lights.push_back({hdr_shown, peak_nits}); }

  // The UI thread handed the window over (or took it back): the host hears it on the GUI thread.
  void window_changed(bool now_ready, int w, int h) {
    ready = now_ready;
    width = w;
    height = h;
    if (now_ready) {
      handover()->publish(&window, w, h);
    } else {
      static_cast<void>(handover()->withdraw());
    }
    if (listener) {
      listener();
    }
  }
};
int ExternalBackend::window = 0;

}  // namespace

TEST_CASE("WI-A.454: an external backend is claimed while NATIVE is wanted and goes NATIVE once the window is there",
          "[fast][gui][native]") {
  Scene scene;
  scene.show();
  auto owned = std::make_unique<ExternalBackend>();
  ExternalBackend* backend = owned.get();
  NativeSurfaceHost host(std::move(owned), nullptr);
  host.set_item(scene.picture);
  host.set_overlay(scene.overlay);
  CHECK_FALSE(backend->claimed);
  CHECK(backend->listener != nullptr);

  // The display description comes from the backend (Kotlin DisplayCaps), not from hdrCapable.
  host.set_requested(true);
  CHECK(backend->claimed);
  CHECK_FALSE(host.native());  // no window yet
  CHECK(host.childWindow() == nullptr);

  backend->window_changed(true, 953, 537);
  REQUIRE(host.native());
  CHECK(host.target().kind == 2);
  CHECK(host.target().handover == backend->handover());
  CHECK(host.target().width == 953);
  CHECK(host.target().height == 537);
  CHECK(host.target().encoding == 2);
  CHECK(host.childWindow() == nullptr);  // never a child QWindow

  // surfaceChanged: a new size is a new target.
  const auto before = host.target().generation;
  backend->window_changed(true, 640, 360);
  CHECK(host.target().generation > before);
  CHECK(host.target().width == 640);

  // surfaceDestroyed: EMBEDDED, the claim stays (the window comes back with the next surfaceCreated).
  backend->window_changed(false, 0, 0);
  CHECK_FALSE(host.native());
  CHECK(backend->claimed);

  // An SDR display: no claim, no NATIVE.
  backend->window_changed(true, 640, 360);
  REQUIRE(host.native());
  backend->hdr = false;
  backend->listener();
  CHECK_FALSE(host.native());
  CHECK_FALSE(backend->claimed);

  // The request dropped: the claim goes too.
  backend->hdr = true;
  backend->listener();
  REQUIRE(host.native());
  host.set_requested(false);
  CHECK_FALSE(host.native());
  CHECK_FALSE(backend->claimed);
}

TEST_CASE("WI-A.454 part b1: with an external backend a NATIVE failure holds until the user turns HDR output on again",
          "[fast][gui][native]") {
  Scene scene;
  scene.show();
  auto owned = std::make_unique<ExternalBackend>();
  ExternalBackend* backend = owned.get();
  NativeSurfaceHost host(std::move(owned), nullptr);
  host.set_item(scene.picture);
  host.set_overlay(scene.overlay);
  host.set_hdr_capable(true);
  host.set_requested(true);
  backend->window_changed(true, 500, 300);
  REQUIRE(host.native());
  const int claims = backend->claims;

  host.reportNativeFailure(QStringLiteral("RND-0002 renderer init failed: test"));
  CHECK_FALSE(host.native());
  CHECK_FALSE(backend->claimed);

  // §10.4.3 and the RND-0002 row (#1844): the Picture panel's re-probe after the fallback changes the app's DisplayCaps
  // value (on the emulator a forced HDR display reads as the real SDR one, and back). That is no new display for an
  // external backend, so the failure holds: no new claim.
  host.set_hdr_capable(false);
  host.set_hdr_capable(true);
  CHECK_FALSE(host.native());
  CHECK_FALSE(backend->claimed);
  // Nor a window event (a resize, the surface back).
  backend->window_changed(true, 640, 360);
  CHECK_FALSE(host.native());
  CHECK(backend->claims == claims);

  // The user turns HDR output off and on: a new attempt.
  host.set_requested(false);
  host.set_requested(true);
  CHECK(host.native());
  CHECK(backend->claims == claims + 1);
}

TEST_CASE("WI-A.454 (§11.5.5 item 3): with an external backend any popup drops NATIVE; a tooltip only over the picture",
          "[fast][gui][native]") {
  Scene scene;
  scene.show();
  auto owned = std::make_unique<ExternalBackend>();
  ExternalBackend* backend = owned.get();
  NativeSurfaceHost host(std::move(owned), nullptr);
  host.set_item(scene.picture);
  host.set_overlay(scene.overlay);
  host.set_requested(true);
  backend->window_changed(true, 500, 300);
  REQUIRE(host.native());

  // A menu over the toolbar, away from the picture: the desktop rule ignores it, Android's does not.
  auto* menu = new QQuickItem(scene.overlay);  // NOLINT(cppcoreguidelines-owning-memory): owned by the overlay
  menu->setPosition(QPointF(400.0, 0.0));
  menu->setSize(QSizeF(80.0, 20.0));
  CHECK(host.popup_open());
  CHECK_FALSE(host.native());
  CHECK_FALSE(backend->claimed);
  menu->setVisible(false);
  CHECK_FALSE(host.popup_open());
  CHECK(host.native());

  // §11.5.5 item 3: a tooltip away from the picture keeps NATIVE; over the picture it does not.
  QQuickToolTip tip_popup;
  auto* tip = new QQuickItem(scene.overlay);  // NOLINT(cppcoreguidelines-owning-memory)
  tip->setParent(&tip_popup);                 // as QQuickPopupItem's QObject parent is its popup
  tip->setPosition(QPointF(400.0, 0.0));
  tip->setSize(QSizeF(80.0, 20.0));
  CHECK_FALSE(host.popup_open());
  CHECK(host.native());
  tip->setPosition(QPointF(400.0, 200.0));
  CHECK(host.popup_open());
  CHECK_FALSE(host.native());
  tip->setVisible(false);
  CHECK(host.native());
  tip->setParent(nullptr);
  delete tip;  // NOLINT(cppcoreguidelines-owning-memory)
}

TEST_CASE("WI-A.454 (D's M2): two hosts on the one sibling: the first that wants NATIVE owns it, the other waits",
          "[fast][gui][native]") {
  Scene scene;
  scene.show();
  ovt::app::ExternalWindowHandover sibling(&fake_acquire, &fake_release);
  auto owned_a = std::make_unique<ExternalBackend>();
  auto owned_b = std::make_unique<ExternalBackend>();
  ExternalBackend* a = owned_a.get();
  ExternalBackend* b = owned_b.get();
  a->shared = &sibling;
  b->shared = &sibling;
  NativeSurfaceHost host_a(std::move(owned_a), nullptr);
  NativeSurfaceHost host_b(std::move(owned_b), nullptr);
  // The window's state is the sibling's: both backends see it, and both hosts hear every change.
  const auto window_changed = [&](bool ready, int w, int h) {
    for (ExternalBackend* backend : {a, b}) {
      backend->ready = ready;
      backend->width = w;
      backend->height = h;
    }
    if (ready) {
      sibling.publish(&ExternalBackend::window, w, h);
    } else {
      static_cast<void>(sibling.withdraw());
    }
    a->listener();
    b->listener();
  };
  a->on_release = [&] {
    for (ExternalBackend* backend : {a, b}) {
      if (backend->listener) {  // a host being destroyed has removed its listener
        backend->listener();
      }
    }
  };
  b->on_release = a->on_release;
  host_a.set_item(scene.picture);
  host_a.set_overlay(scene.overlay);
  host_b.set_item(scene.picture);
  host_b.set_overlay(scene.overlay);
  window_changed(true, 953, 537);

  host_a.set_requested(true);
  REQUIRE(host_a.native());
  CHECK(sibling.owner() == &host_a);
  host_b.set_requested(true);
  CHECK_FALSE(host_b.native());  // never two renderers on one window
  CHECK_FALSE(b->claimed);
  CHECK(a->claimed);
  CHECK(a->claims == 1);

  // A size change reaches both hosts: the owner keeps the claim (no flap), the other stays EMBEDDED.
  window_changed(true, 640, 360);
  CHECK(host_a.native());
  CHECK(a->claims == 1);
  CHECK(a->claimed);
  CHECK_FALSE(host_b.native());

  // The owner lets go: the waiting host takes the window.
  host_a.set_requested(false);
  CHECK_FALSE(host_a.native());
  CHECK_FALSE(a->claimed);
  CHECK(host_b.native());
  CHECK(b->claimed);
  CHECK(sibling.owner() == &host_b);
  // And the first host asking again waits in turn.
  host_a.set_requested(true);
  CHECK_FALSE(host_a.native());
  CHECK(host_b.native());
}

#include "test_native_surface_host.moc"

// ---- WI-A.404b: the content light of the shown picture, for the Android desired headroom -------------------------

TEST_CASE("WI-A.404b step 1: content light is MaxCLL, else the mastering maximum, else unknown; HDR = PQ or HLG",
          "[fast][native]") {
  CHECK(ovt::app::content_light_of(16, 1000, 10000000) == ContentLight{true, 1000.0F});  // syn_h265_main10_pq_hdr
  CHECK(ovt::app::content_light_of(16, 0, 10000000) == ContentLight{true, 1000.0F});     // ST 2086 only
  CHECK(ovt::app::content_light_of(16, 0, 40000000) == ContentLight{true, 4000.0F});
  CHECK(ovt::app::content_light_of(18, 0, 0) == ContentLight{true, 0.0F});  // HLG, no metadata: unknown peak
  CHECK(ovt::app::content_light_of(1, 1000, 10000000) == ContentLight{});   // BT.709: no HDR content
  CHECK(ovt::app::content_light_of(0, 0, 0) == ContentLight{});
}

TEST_CASE("WI-A.404b step 1: only the host presenting NATIVE forwards its content light, and {} once when it leaves",
          "[fast][gui][native]") {
  Scene scene;
  scene.show();
  auto owned = std::make_unique<ExternalBackend>();
  ExternalBackend* backend = owned.get();
  NativeSurfaceHost host(std::move(owned), nullptr);
  host.set_item(scene.picture);
  host.set_overlay(scene.overlay);
  const ContentLight pq{true, 1000.0F};

  // EMBEDDED: the picture is tone-mapped in Qt, nothing is forwarded.
  host.set_content_light(pq);
  CHECK(backend->lights.empty());

  host.set_requested(true);
  backend->window_changed(true, 953, 537);
  REQUIRE(host.native());
  REQUIRE(backend->lights.size() == 1);
  CHECK(backend->lights.back() == pq);

  // A resize is a new target but the same content: nothing new.
  backend->window_changed(true, 640, 360);
  CHECK(backend->lights.size() == 1);

  // Another picture: its light goes at once.
  host.set_content_light(ContentLight{true, 0.0F});
  REQUIRE(backend->lights.size() == 2);
  CHECK(backend->lights.back() == ContentLight{true, 0.0F});

  // Leaving NATIVE says "no HDR content" once; changes while EMBEDDED stay here.
  host.set_requested(false);
  REQUIRE(backend->lights.size() == 3);
  CHECK(backend->lights.back() == ContentLight{});
  host.set_content_light(pq);
  CHECK(backend->lights.size() == 3);

  // NATIVE again: the current light.
  host.set_requested(true);
  REQUIRE(host.native());
  REQUIRE(backend->lights.size() == 4);
  CHECK(backend->lights.back() == pq);
}
