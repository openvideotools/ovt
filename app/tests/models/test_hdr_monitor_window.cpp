// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.463b (chapter 11 §11.10): the HDR monitor window's state (HdrMonitorWindow) and its geometry in the layout
// (DockModel.monitorWindow). Where the acceptance tests are:
//
//   AT1: the picture following is ovt_tests_app_picture "WI-1.463b AT1: the HDR monitor window's host follows the main
//        window's picture within one frame" (it needs a real RHI); the View menu entry and the second window are
//        tst_hdr_monitor.qml; the source registration and the open/close state are here.
//   AT2: per-window HDR output (only the focused window's request changes) is here and in tst_hdr_monitor.qml; two
//        NATIVE hosts switching independently is ovt_tests_app_native_host "WI-1.463b AT2 (automated half)"; the
//        XDR + SDR run is the deferred manual record docs/acceptance/wi/WI-1.463b.md.
//   Step 3 (geometry kept across close/reopen and restarts): the DockModel cases below.

#include <catch2/catch_test_macros.hpp>

#include <QFile>
#include <QObject>
#include <QRect>
#include <QSignalSpy>
#include <QString>
#include <QTemporaryDir>

#include <chrono>
#include <memory>

#include "dock/dock_model.h"
#include "models/hdr_metadata_model.h"
#include "models/hdr_monitor_window.h"
#include "qt_test_app.h"

namespace {

using ovt::app::DisplayCapsInfo;
using ovt::app::DockModel;
using ovt::app::HdrMonitorWindow;
using ovt::app::Layout;
namespace dock = ovt::app::dock;

DisplayCapsInfo display(bool hdr) {
  DisplayCapsInfo info;
  info.hdr_capable = hdr;
  info.headroom = hdr ? 4.0F : 1.0F;
  info.source = QStringLiteral("NSScreen");
  info.reason = hdr ? QString() : QStringLiteral("display has no EDR headroom");
  return info;
}

}  // namespace

TEST_CASE("WI-1.463b: View > HDR monitor window opens and closes the window state", "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrMonitorWindow monitor;
  REQUIRE(HdrMonitorWindow::available());  // the model tests run on desktop platforms only
  const QSignalSpy opened(&monitor, &HdrMonitorWindow::openChanged);
  CHECK_FALSE(monitor.open());
  monitor.set_open(true);
  CHECK(monitor.open());
  monitor.set_open(true);
  CHECK(opened.count() == 1);

  // Closing drops the monitor's own HDR request and its focus, so a reopened window starts EMBEDDED.
  monitor.caps()->setInfo(display(true));
  monitor.toggleHdrOutput();
  REQUIRE(monitor.hdr_output());
  monitor.set_open(false);
  CHECK_FALSE(monitor.open());
  CHECK_FALSE(monitor.hdr_output());
  CHECK_FALSE(monitor.active());
  CHECK(opened.count() == 2);
}

TEST_CASE("WI-1.463b AT1 (state): the monitor follows the first main-window Picture host alive", "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrMonitorWindow monitor;
  const QSignalSpy changed(&monitor, &HdrMonitorWindow::sourceChanged);
  CHECK(monitor.source() == nullptr);

  auto first = std::make_unique<QObject>();
  QObject second;
  monitor.registerSource(first.get());
  CHECK(monitor.source() == first.get());
  // A second host (dual view) does not take the monitor over; registering twice changes nothing.
  monitor.registerSource(&second);
  monitor.registerSource(first.get());
  CHECK(monitor.source() == first.get());
  CHECK(changed.count() == 1);

  // The main window's host goes away (file closed, panel rebuilt): the next one is followed.
  first.reset();
  CHECK(monitor.source() == &second);
  CHECK(changed.count() == 2);
  monitor.unregisterSource(&second);
  CHECK(monitor.source() == nullptr);
  CHECK(changed.count() == 3);
  monitor.unregisterSource(nullptr);
  CHECK(changed.count() == 3);
}

TEST_CASE("WI-1.463b AT2 (state): Ctrl+H in the monitor window toggles only the monitor's request",
          "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrMonitorWindow monitor;
  const ovt::app::HdrViewSettings main_window;  // HdrView: the main window's request (its own Ctrl+H)
  monitor.set_open(true);

  // An SDR display under the monitor window: R-ARCH-2 keeps it EMBEDDED.
  monitor.caps()->setInfo(display(false));
  monitor.toggleHdrOutput();
  CHECK_FALSE(monitor.hdr_output());

  monitor.caps()->setInfo(display(true));
  const QSignalSpy requested(&monitor, &HdrMonitorWindow::hdrOutputChanged);
  monitor.toggleHdrOutput();
  CHECK(monitor.hdr_output());
  CHECK_FALSE(main_window.property("hdrOutput").toBool());
  monitor.toggleHdrOutput();
  CHECK_FALSE(monitor.hdr_output());
  CHECK(requested.count() == 2);

  // A closed window has no Ctrl+H.
  monitor.set_open(false);
  monitor.toggleHdrOutput();
  CHECK_FALSE(monitor.hdr_output());
}

TEST_CASE("WI-1.463b step 2: the monitor's display is probed when its window becomes active or changes screen",
          "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrMonitorWindow monitor;
  int probes = 0;
  bool xdr = false;
  monitor.caps()->setProber([&probes, &xdr] {
    ++probes;
    return display(xdr);
  });
  monitor.set_open(true);

  // The window is dragged to the XDR display while it has focus: activation and the screen change re-probe.
  xdr = true;
  monitor.set_active(true);
  REQUIRE(ovt::app::testing::spin_until([&monitor] { return !monitor.caps()->probing(); }, std::chrono::seconds(5)));
  CHECK(probes == 1);
  CHECK(monitor.caps()->hdr_capable());
  CHECK(monitor.caps()->headroom() == 4.0);

  xdr = false;
  monitor.screenChanged();
  REQUIRE(ovt::app::testing::spin_until([&monitor] { return !monitor.caps()->probing(); }, std::chrono::seconds(5)));
  CHECK(probes == 2);
  CHECK_FALSE(monitor.caps()->hdr_capable());

  // Not the active window: another window's screen would be probed, so nothing happens.
  monitor.set_active(false);
  monitor.screenChanged();
  CHECK_FALSE(monitor.caps()->probing());
  CHECK(probes == 2);
}

TEST_CASE("WI-1.463b step 3: the monitor window's geometry is kept in the layout", "[fast][gui][hdr][dock]") {
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QString path = dir.filePath(QStringLiteral("layouts.json"));
  const QRect placed(2600, 120, 1280, 720);
  {
    DockModel model(path, nullptr);
    CHECK(model.monitorWindow().isNull());
    const QSignalSpy moved(&model, &DockModel::monitorWindowChanged);
    const QSignalSpy relaid(&model, &DockModel::layoutChanged);
    model.setMonitorWindow(placed);
    model.setMonitorWindow(placed);
    CHECK(model.monitorWindow() == placed);
    CHECK(moved.count() == 1);
    CHECK(relaid.count() == 0);  // moving the window does not rebuild the docks
    // A preset arranges the docks, not the window.
    REQUIRE(model.applyPreset(QStringLiteral("HDR")));
    CHECK(model.monitorWindow() == placed);
    model.resetLayout();
    CHECK(model.monitorWindow() == placed);
    // An empty or negative rect means "never placed".
    model.setMonitorWindow(QRect(0, 0, -5, 10));
    CHECK(model.monitorWindow().isNull());
    model.setMonitorWindow(placed);
    REQUIRE(model.save());
  }
  QFile file(path);
  REQUIRE(file.open(QIODevice::ReadOnly));
  CHECK(file.readAll().contains("\"monitorWindow\":[2600,120,1280,720]"));
  // A restart puts the window back.
  const DockModel restored(path, nullptr);
  CHECK(restored.monitorWindow() == placed);
}

TEST_CASE("WI-1.463b step 3: layouts without the monitor window keep their bytes", "[fast][gui][hdr][dock]") {
  const Layout analyze = dock::preset(u"Analyze").value_or(Layout{});
  const QByteArray bytes = dock::toJson(analyze);
  CHECK_FALSE(bytes.contains("monitorWindow"));
  Layout placed = analyze;
  placed.monitorWindow = QRect(-1920, 0, 800, 450);  // a display left of the primary one
  const QByteArray json = dock::toJson(placed);
  CHECK(json.endsWith(",\"monitorWindow\":[-1920,0,800,450]}"));
  const std::optional<Layout> back = dock::fromJson(json, nullptr);
  REQUIRE(back.has_value());
  const Layout restored = back.value_or(Layout{});
  CHECK(restored == placed);
  CHECK(dock::toJson(restored) == json);

  // restoreJson of a layout that never placed the window keeps the window where it is.
  DockModel model(QString(), nullptr);
  model.setMonitorWindow(placed.monitorWindow);
  REQUIRE(model.restoreJson(QString::fromUtf8(dock::toJson(dock::preset(u"Syntax").value_or(Layout{})))));
  CHECK(model.layoutName() == QStringLiteral("Syntax"));
  CHECK(model.monitorWindow() == placed.monitorWindow);
}
