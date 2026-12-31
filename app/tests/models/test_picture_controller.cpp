// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of PictureController (WI-1.456; chapter 11 §11.3.2, §11.4.4): zoom about the cursor (AT1), zoom levels and
// clamping, pan clamping, plane actions (AT3), probe pin/unpin into Selection (AT2, model half), the selection
// rectangle and Esc. The QML half (input events, crosshair) is app/tests/qml/tst_picture.qml.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <QJSEngine>
#include <QObject>
#include <QPoint>
#include <QQmlEngine>
#include <QRect>
#include <QSignalSpy>
#include <QVariantList>

#include <array>
#include <cmath>
#include <cstddef>

#include "models/qt_test_app.h"
#include "models/selection_model.h"
#include "picture_controller.h"

using Catch::Matchers::WithinAbs;
using ovt::app::PictureController;
using ovt::app::SelectionModel;

namespace {

// An 800 x 600 device-pixel viewport showing a 1920 x 1080 picture.
void setup(PictureController& c) {
  c.set_viewport_width(800);
  c.set_viewport_height(600);
  c.setPicture(1920, 1080);
}

}  // namespace

TEST_CASE("a new picture is fitted and centred like PictureHost's zoom 0", "[fast][gui][picture]") {
  ovt::app::testing::qt_app();
  PictureController c;
  setup(c);
  CHECK(c.fit());
  CHECK_THAT(c.zoom(), WithinAbs(800.0 / 1920.0, 1e-12));
  CHECK_THAT(c.pan_x(), WithinAbs(960.0, 1e-12));
  CHECK_THAT(c.pan_y(), WithinAbs(540.0, 1e-12));
  // The crop rectangle (conformance window) is what fits while shown cropped.
  c.setPicture(1920, 1088, QRect(0, 0, 1920, 1080));
  CHECK_THAT(c.pan_y(), WithinAbs(540.0, 1e-12));
  c.set_show_cropped(false);
  c.fitToView();
  CHECK_THAT(c.pan_y(), WithinAbs(544.0, 1e-12));
}

TEST_CASE("AT1: one wheel notch at device (400,300) from zoom 1 gives zoom 2 and keeps the point under the cursor",
          "[fast][gui][picture][at1]") {
  ovt::app::testing::qt_app();
  PictureController c;
  setup(c);
  c.zoomTo(1.0);
  REQUIRE(c.zoom() == 1.0);
  // Off-centre too, so the test does not pass merely because the cursor sits at the viewport centre.
  for (const QPointF at : {QPointF(400, 300), QPointF(123, 457), QPointF(799, 1)}) {
    c.zoomTo(1.0);
    const QPoint before = c.pick(at.x(), at.y());
    const QPointF before_f = c.imagePoint(at.x(), at.y());
    c.wheel(at.x(), at.y(), 120);
    CHECK(c.zoom() == 2.0);
    CHECK(c.pick(at.x(), at.y()) == before);
    const QPointF after_f = c.imagePoint(at.x(), at.y());
    CHECK_THAT(after_f.x(), WithinAbs(before_f.x(), 1e-9));
    CHECK_THAT(after_f.y(), WithinAbs(before_f.y(), 1e-9));
  }
}

TEST_CASE("smooth-scrolling deltas accumulate to x2 per notch; zoom stays within 1/32..64", "[fast][gui][picture]") {
  ovt::app::testing::qt_app();
  PictureController c;
  setup(c);
  c.zoomTo(1.0);
  for (int i = 0; i < 8; ++i) {
    c.wheel(300, 200, 15);
  }
  CHECK_THAT(c.zoom(), WithinAbs(2.0, 1e-12));
  c.wheel(300, 200, -240);
  CHECK_THAT(c.zoom(), WithinAbs(0.5, 1e-12));
  for (int i = 0; i < 20; ++i) {
    c.wheel(300, 200, 120);
  }
  CHECK(c.zoom() == PictureController::kMaxZoom);
  for (int i = 0; i < 40; ++i) {
    c.wheel(300, 200, -120);
  }
  CHECK(c.zoom() == PictureController::kMinZoom);
}

TEST_CASE("+ and - step through powers of two about the centre; Ctrl+1/2/4 and R", "[fast][gui][picture]") {
  ovt::app::testing::qt_app();
  PictureController c;
  setup(c);  // fit = 0.4166…
  const QPointF centre = c.imagePoint(400, 300);
  CHECK(c.handleAction(QStringLiteral("view.zoom.in")));
  CHECK(c.zoom() == 0.5);
  CHECK_FALSE(c.fit());
  CHECK(c.handleAction(QStringLiteral("view.zoom.in")));
  CHECK(c.zoom() == 1.0);
  CHECK(c.handleAction(QStringLiteral("view.zoom.out")));
  CHECK(c.zoom() == 0.5);
  CHECK_THAT(c.imagePoint(400, 300).x(), WithinAbs(centre.x(), 1e-9));
  CHECK(c.handleAction(QStringLiteral("view.zoom.400")));
  CHECK(c.zoom() == 4.0);
  CHECK(c.handleAction(QStringLiteral("view.zoom.200")));
  CHECK(c.zoom() == 2.0);
  CHECK(c.handleAction(QStringLiteral("view.zoom.100")));
  CHECK(c.zoom() == 1.0);
  CHECK(c.handleAction(QStringLiteral("view.zoom.fit")));
  CHECK(c.fit());
  CHECK_THAT(c.zoom(), WithinAbs(800.0 / 1920.0, 1e-12));
  CHECK_FALSE(c.handleAction(QStringLiteral("view.theme.dark")));
}

TEST_CASE("panning follows the pointer and clamps so 64 device px of picture stay visible", "[fast][gui][picture]") {
  ovt::app::testing::qt_app();
  PictureController c;
  setup(c);
  c.zoomTo(1.0);
  const double pan_x = c.pan_x();
  c.beginPan(100, 100);
  c.movePan(150, 120);
  c.endPan();
  CHECK_THAT(c.pan_x(), WithinAbs(pan_x - 50.0, 1e-9));
  // Drag the picture far to the right: its left edge stops 64 px before the viewport's right edge.
  c.panBy(100000, 0);
  CHECK_THAT(c.devicePoint(0, 0).x(), WithinAbs(800.0 - PictureController::kMinVisible, 1e-9));
  // And far up: its bottom edge stops 64 px below the viewport's top.
  c.panBy(0, -100000);
  CHECK_THAT(c.devicePoint(0, 1080).y(), WithinAbs(PictureController::kMinVisible, 1e-9));
  // A tiny picture (smaller than 64 px on screen) stays wholly visible.
  c.setPicture(16, 16);
  c.zoomTo(1.0);
  c.panBy(100000, 100000);
  CHECK(c.devicePoint(16, 16).x() <= 800.0 + 1e-9);
  CHECK(c.devicePoint(0, 0).x() >= -1e-9);
}

TEST_CASE("the same picture size keeps zoom and pan; a new size refits", "[fast][gui][picture]") {
  ovt::app::testing::qt_app();
  PictureController c;
  setup(c);
  c.zoomTo(2.0);
  c.panBy(30, 40);
  const double pan_x = c.pan_x();
  c.setPicture(1920, 1080);  // the next frame
  CHECK(c.zoom() == 2.0);
  CHECK(c.pan_x() == pan_x);
  c.setPicture(1280, 720);
  CHECK(c.fit());
  c.setPicture(0, 0);
  CHECK_FALSE(c.has_picture());
  CHECK(c.pick(400, 300) == QPoint(-1, -1));
}

TEST_CASE("AT3: plane actions 1-5 set plane_mode 0-4", "[fast][gui][picture][at3]") {
  ovt::app::testing::qt_app();
  PictureController c;
  const QSignalSpy spy(&c, &PictureController::planeChanged);
  const std::array<const char*, 5> ids = {"view.plane.yuv", "view.plane.y", "view.plane.u", "view.plane.v",
                                          "view.plane.gray"};
  for (int i = 4; i >= 0; --i) {
    CHECK(c.handleAction(QLatin1String(ids.at(static_cast<std::size_t>(i)))));
    CHECK(c.plane_mode() == i);
  }
  CHECK(spy.count() == 5);  // 0 → 4 → 3 → 2 → 1 → 0
  c.set_plane_mode(9);
  CHECK(c.plane_mode() == 4);
}

TEST_CASE("AT2 (model): Ctrl+click pins the probe in Selection, again unpins; Esc unpins",
          "[fast][gui][picture][at2]") {
  ovt::app::testing::qt_app();
  SelectionModel sel;
  PictureController c;
  c.set_selection(&sel);
  setup(c);
  c.zoomTo(1.0);
  const QSignalSpy probe_spy(&c, &PictureController::probeChanged);
  const QPoint at = c.pick(410.5, 290.5);
  c.toggleProbe(410.5, 290.5);
  CHECK(sel.probe() == at);
  CHECK(c.probe() == at);
  CHECK(sel.origin() == QStringLiteral("picture"));
  CHECK(probe_spy.count() == 1);
  // The pinned probe is in image coordinates, so it survives panning.
  c.panBy(37, -12);
  CHECK(sel.probe() == at);
  CHECK(c.devicePoint(at.x(), at.y()).x() != 410.0);
  // Probe arrows move it by one sample.
  c.moveProbe(1, 0);
  CHECK(sel.probe() == at + QPoint(1, 0));
  const QPointF dev = c.devicePoint(at.x() + 1.5, at.y() + 0.5);
  c.toggleProbe(dev.x(), dev.y());
  CHECK(sel.probe() == QPoint(-1, -1));
  c.toggleProbe(dev.x(), dev.y());
  CHECK(c.escape());
  CHECK(sel.probe() == QPoint(-1, -1));
  CHECK_FALSE(c.escape());
  // Outside the picture nothing is pinned.
  c.fitToView();
  c.toggleProbe(400, 2);  // letterbox above a 16:9 picture in a 4:3 viewport
  CHECK(sel.probe() == QPoint(-1, -1));
}

TEST_CASE("Shift+drag draws a cell-snapped rectangle that is committed to Selection; Esc clears",
          "[fast][gui][picture]") {
  ovt::app::testing::qt_app();
  SelectionModel sel;
  PictureController c;
  c.set_selection(&sel);
  setup(c);
  c.zoomTo(1.0);
  const QPointF a = c.devicePoint(13.2, 21.7);
  const QPointF b = c.devicePoint(5.1, 30.0);
  c.beginRect(a.x(), a.y());
  c.moveRect(b.x(), b.y());
  CHECK(c.drag_rect() == QRect(4, 20, 12, 12));  // x 4..16, y 20..32
  CHECK(sel.selection_rect().isNull());
  c.endRect();
  CHECK(c.drag_rect().isNull());
  CHECK(sel.selection_rect() == QRect(4, 20, 12, 12));
  // Clamped to the coded picture.
  c.beginRect(c.devicePoint(1910, 1070).x(), c.devicePoint(1910, 1070).y());
  c.moveRect(c.devicePoint(2500, 1500).x(), c.devicePoint(2500, 1500).y());
  CHECK(c.drag_rect() == QRect(1908, 1068, 12, 12));
  // Esc while drawing cancels the drawing only.
  CHECK(c.escape());
  CHECK(c.drag_rect().isNull());
  CHECK(sel.selection_rect() == QRect(4, 20, 12, 12));
  CHECK(c.escape());
  CHECK(sel.selection_rect().isNull());
}

TEST_CASE("the read-out shows position, code values, zoom and plane", "[fast][gui][picture]") {
  ovt::app::testing::qt_app();
  QJSEngine engine;
  SelectionModel sel;
  PictureController c;
  c.set_selection(&sel);
  setup(c);
  c.zoomTo(1.0);
  c.set_sample_reader(engine.evaluate(QStringLiteral("(function (x, y) { return [x % 256, 128, y % 256] })")));
  const QPointF at = c.devicePoint(300.5, 200.5);
  c.hoverAt(at.x(), at.y());
  CHECK(c.hover() == QPoint(300, 200));
  CHECK(c.readout() == QStringLiteral("x 300, y 200 · Y 44 U 128 V 200 · 100 % · YUV"));
  c.set_plane_mode(1);
  CHECK(c.readout().endsWith(QStringLiteral("· Y")));
  // Zooming moves the picture under the resting pointer: the hovered sample follows.
  c.zoomAbout(2.0, 0, 0);
  CHECK(c.hover() == c.pick(at.x(), at.y()));
  c.leave();
  c.toggleProbe(at.x(), at.y());
  CHECK(c.readout().startsWith(QStringLiteral("Probe x ")));
  c.fitToView();
  CHECK(c.readout().contains(QStringLiteral("Fit 41.7 %")) == false);  // 41.666… % rounds to a whole number
  CHECK(c.readout().contains(QStringLiteral("Fit 42 %")));
}

TEST_CASE("the cursor text of the status bar follows the H / D toggle", "[fast][gui][picture]") {
  ovt::app::testing::qt_app();
  QJSEngine engine;
  SelectionModel sel;
  PictureController c;
  c.set_selection(&sel);
  setup(c);
  c.zoomTo(1.0);
  CHECK(c.cursor_text().isEmpty());
  c.set_sample_reader(engine.evaluate(QStringLiteral("(function (x, y) { return [723, 512, 1023] })")));
  const QPointF at = c.devicePoint(300.5, 200.5);
  c.hoverAt(at.x(), at.y());
  CHECK(c.cursor_text() == QStringLiteral("x 300 y 200 · Y 723 U 512 V 1023"));
  c.set_hex_values(true);
  CHECK(c.cursor_text() == QStringLiteral("x 300 y 200 · Y 0x2D3 U 0x200 V 0x3FF"));
  CHECK(c.readout().startsWith(QStringLiteral("x 300, y 200 · Y 0x2D3 ")));
  c.set_hex_values(false);
  c.leave();
  CHECK(c.cursor_text().isEmpty());
  c.toggleProbe(at.x(), at.y());
  CHECK(c.cursor_text() == QStringLiteral("Probe x 300 y 200 · Y 723 U 512 V 1023"));
  c.zoomTo(4.0);
  CHECK(c.zoom_text() == QStringLiteral("400 %"));
  c.zoomTo(1.0 / 32.0);
  CHECK(c.zoom_text() == QStringLiteral("3.1 %"));
}

// WI-1.474b (§11.2.4): the cursor read-out ends with the pick's nits_luminance, rounded, and has no tail while it is
// below 0 or unknown; the pinned probe's read-out too.
// Catch2's CHECK expands to branches; the test itself is straight-line.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.474b: the cursor read-out ends with the nit value of the pick", "[fast][gui][picture]") {
  ovt::app::testing::qt_app();
  QJSEngine engine;
  SelectionModel sel;
  PictureController c;
  c.set_selection(&sel);
  setup(c);
  c.zoomTo(1.0);
  c.set_sample_reader(engine.evaluate(QStringLiteral("(function (x, y) { return [723, 512, 512] })")));
  engine.globalObject().setProperty(QStringLiteral("nits"), 1000.4);
  c.set_luminance_reader(
      engine.evaluate(QStringLiteral("(function (x, y) { return x === 300 && y === 200 ? nits : -1 })")));
  const QPointF at = c.devicePoint(300.5, 200.5);
  c.hoverAt(at.x(), at.y());
  CHECK(c.cursor_text() == QStringLiteral("x 300 y 200 · Y 723 U 512 V 512 · 1000 nit"));
  c.set_hex_values(true);
  CHECK(c.cursor_text() ==
        QStringLiteral("x 300 y 200 · Y 0x2D3 U 0x200 V 0x200 · 1000 nit"));  // the nits stay decimal
  c.set_hex_values(false);
  // Another sample, where the reader answers -1: no tail.
  const QPointF other = c.devicePoint(301.5, 200.5);
  c.hoverAt(other.x(), other.y());
  CHECK(c.cursor_text() == QStringLiteral("x 301 y 200 · Y 723 U 512 V 512"));
  // The answer changes (the renderer's pick arrived): refreshReadout() builds the text again.
  c.hoverAt(at.x(), at.y());
  engine.globalObject().setProperty(QStringLiteral("nits"), 0.49);
  c.refreshReadout();
  CHECK(c.cursor_text() == QStringLiteral("x 300 y 200 · Y 723 U 512 V 512 · 0 nit"));
  engine.globalObject().setProperty(QStringLiteral("nits"), -1);
  c.refreshReadout();
  CHECK(c.cursor_text() == QStringLiteral("x 300 y 200 · Y 723 U 512 V 512"));
  // The pinned probe's read-out carries it as well.
  engine.globalObject().setProperty(QStringLiteral("nits"), 203.0);
  c.leave();
  c.toggleProbe(at.x(), at.y());
  CHECK(c.cursor_text() == QStringLiteral("Probe x 300 y 200 · Y 723 U 512 V 512 · 203 nit"));
}

namespace {

// A stand-in for PictureHost's codeValues() and luminanceAt(): a Q_INVOKABLE that returns a QVariantList, as the
// Picture panel's sampleReader calls it, rather than a JavaScript array (the gui job's AT1 on Qt 6.8 found the read-out
// without code values when only an Array counted, WI-1.474b).
class FakeSampleHost : public QObject {
  Q_OBJECT

 public:
  Q_INVOKABLE [[nodiscard]] static QVariantList codeValues(int /*x*/, int /*y*/) { return {723, 512, 512}; }
  Q_INVOKABLE [[nodiscard]] static double luminanceAt(int /*x*/, int /*y*/) { return 1000.0; }
};

}  // namespace

TEST_CASE("WI-1.474b: the read-out takes code values a Q_INVOKABLE returns as a QVariantList", "[fast][gui][picture]") {
  ovt::app::testing::qt_app();
  QJSEngine engine;
  FakeSampleHost host;
  engine.globalObject().setProperty(QStringLiteral("host"), engine.newQObject(&host));
  QQmlEngine::setObjectOwnership(&host, QQmlEngine::CppOwnership);
  SelectionModel sel;
  PictureController c;
  c.set_selection(&sel);
  setup(c);
  c.zoomTo(1.0);
  c.set_sample_reader(engine.evaluate(QStringLiteral("(function (x, y) { return host.codeValues(x, y) })")));
  c.set_luminance_reader(engine.evaluate(QStringLiteral("(function (x, y) { return host.luminanceAt(x, y) })")));
  const QPointF at = c.devicePoint(300.5, 200.5);
  c.hoverAt(at.x(), at.y());
  CHECK(c.cursor_text() == QStringLiteral("x 300 y 200 · Y 723 U 512 V 512 · 1000 nit"));
}

TEST_CASE("a frame change in Selection asks for that frame", "[fast][gui][picture]") {
  ovt::app::testing::qt_app();
  SelectionModel sel;
  PictureController c;
  c.set_selection(&sel);
  const QSignalSpy spy(&c, &PictureController::frameWanted);
  sel.selectFrame(7, -1, QStringLiteral("timeline"));
  REQUIRE(spy.count() == 1);
  CHECK(spy.at(0).at(0).toInt() == 7);
}

// WI-1.475 (FR-PLN-004): the pinned probe's previous-frame values and the signed difference.
// Catch2's REQUIRE/CHECK expand to branches; the test itself is straight-line.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("the pinned probe shows the previous frame's values and the signed difference", "[fast][gui][picture]") {
  ovt::app::testing::qt_app();
  QJSEngine engine;
  SelectionModel sel;
  PictureController c;
  c.set_selection(&sel);
  setup(c);
  c.set_sample_reader(engine.evaluate(QStringLiteral("(function (x, y) { return [x % 256, 128, y % 256] })")));
  const QSignalSpy spy(&c, &PictureController::probeDeltaChanged);

  // No previous reader, or no pinned probe: nothing.
  const QPointF at = c.devicePoint(100.5, 100.5);
  c.toggleProbe(at.x(), at.y());
  REQUIRE(c.probe() == QPoint(100, 100));
  CHECK(c.probe_previous().isEmpty());
  CHECK(c.probe_delta().isEmpty());

  // The previous frame had Y 97 U 128 V 105: Δ = +3, 0, -5.
  c.set_previous_sample_reader(engine.evaluate(QStringLiteral("(function (x, y) { return [97, 128, 105] })")));
  CHECK(c.probe_previous() == QStringLiteral("Y 97 U 128 V 105"));
  CHECK(c.probe_delta() == QStringLiteral("Y +3 U 0 V -5"));
  CHECK(spy.count() >= 1);

  // A pan moves neither the pinned position nor the values (AT2).
  c.zoomTo(4.0);
  c.panBy(30.0, -20.0);
  CHECK(c.probe() == QPoint(100, 100));
  CHECK(c.probe_delta() == QStringLiteral("Y +3 U 0 V -5"));

  // A previous frame that is not kept ([]) or an unpinned probe: the rows go away.
  c.set_previous_sample_reader(engine.evaluate(QStringLiteral("(function (x, y) { return [] })")));
  CHECK(c.probe_previous().isEmpty());
  CHECK(c.probe_delta().isEmpty());
  c.set_previous_sample_reader(engine.evaluate(QStringLiteral("(function (x, y) { return [97, 128, 105] })")));
  CHECK_FALSE(c.probe_delta().isEmpty());
  sel.setProbe(QPoint(-1, -1), QStringLiteral("test"));
  CHECK(c.probe_delta().isEmpty());
}

#include "test_picture_controller.moc"
