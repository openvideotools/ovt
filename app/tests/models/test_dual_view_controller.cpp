// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of DualViewController (WI-2.489; chapter 11 §11.3.2 "Dual view", FR-GUI-021): the sync set with per-property
// locks (AT1 pan, zoom, plane, frame), independent overlay modes (AT2, model half: each surface's mode is its own
// OverlayModes; the FrameAnalysis each reads is the one of its stream's store, which the QML test checks), the
// exclusion with the compare modes (AT3), the status text of unlocked properties and panel_state.dual. The QML half and
// the end-to-end script are app/tests/scripts/test_dual_view.py.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <QJsonObject>
#include <QSignalSpy>
#include <QString>

#include "compare_controller.h"
#include "dual_view_controller.h"
#include "models/qt_test_app.h"
#include "overlay_modes.h"
#include "picture_controller.h"

using Catch::Matchers::WithinAbs;
using ovt::app::CompareController;
using ovt::app::DualViewController;
using ovt::app::OverlayModes;
using ovt::app::PictureController;

namespace {

// Two surfaces of 800 x 600 device pixels showing 1920 x 1080 pictures, wired to a controller; Dual view is on.
struct Fixture {
  PictureController a;
  PictureController b;
  CompareController compare;
  OverlayModes modes_a;
  DualViewController dual;

  Fixture() {
    ovt::app::testing::qt_app();
    for (PictureController* c : {&a, &b}) {
      c->set_viewport_width(800);
      c->set_viewport_height(600);
      c->setPicture(1920, 1080);
    }
    dual.set_controller_a(&a);
    dual.set_controller_b(&b);
    dual.set_compare(&compare);
    dual.set_modes_a(&modes_a);
    dual.set_active(true);
    a.zoomTo(2.0);  // leave fit mode so pans are free
  }
};

}  // namespace

TEST_CASE("AT1: with pan locked, panning A pans B identically; unlocked, B stays", "[fast][gui][dual]") {
  Fixture f;
  REQUIRE(f.dual.lock_pan());
  const double bx = f.b.pan_x();
  const double by = f.b.pan_y();
  f.a.panBy(100, 50);  // the left surface panned by (100, 50) device px
  CHECK_THAT(f.a.pan_x(), WithinAbs(bx - 100.0 / 2.0, 1e-9));
  CHECK_THAT(f.a.pan_y(), WithinAbs(by - 50.0 / 2.0, 1e-9));
  CHECK_THAT(f.b.pan_x(), WithinAbs(f.a.pan_x(), 1e-12));
  CHECK_THAT(f.b.pan_y(), WithinAbs(f.a.pan_y(), 1e-12));

  f.dual.set_lock_pan(false);
  const double kept_x = f.b.pan_x();
  const double kept_y = f.b.pan_y();
  f.a.panBy(100, 50);
  CHECK_THAT(f.b.pan_x(), WithinAbs(kept_x, 1e-12));
  CHECK_THAT(f.b.pan_y(), WithinAbs(kept_y, 1e-12));
  CHECK(f.a.pan_x() < kept_x);

  f.dual.set_lock_pan(true);  // locking again: B takes A's pan at once
  CHECK_THAT(f.b.pan_x(), WithinAbs(f.a.pan_x(), 1e-12));
  CHECK_THAT(f.b.pan_y(), WithinAbs(f.a.pan_y(), 1e-12));
}

TEST_CASE("input on B writes A too while locked", "[fast][gui][dual]") {
  Fixture f;
  f.b.panBy(-60, 20);
  CHECK_THAT(f.a.pan_x(), WithinAbs(f.b.pan_x(), 1e-12));
  CHECK_THAT(f.a.pan_y(), WithinAbs(f.b.pan_y(), 1e-12));
  f.b.zoomTo(4.0);
  CHECK_THAT(f.a.zoom(), WithinAbs(4.0, 1e-12));
}

TEST_CASE("zoom lock mirrors zoom and fit; an unlocked zoom diverges", "[fast][gui][dual]") {
  Fixture f;
  f.a.zoomIn();
  CHECK_THAT(f.b.zoom(), WithinAbs(f.a.zoom(), 1e-12));
  f.a.fitToView();
  CHECK(f.b.fit());
  f.dual.set_lock_zoom(false);
  f.a.zoomTo(1.0);
  CHECK_THAT(f.b.zoom(), WithinAbs(800.0 / 1920.0, 1e-12));  // still the fitted zoom
  const QString status = f.dual.status_text();
  CHECK(status.contains(QStringLiteral("zoom A 100% / B 42%")));
}

TEST_CASE("plane mode follows the plane lock", "[fast][gui][dual]") {
  Fixture f;
  f.a.set_plane_mode(2);
  CHECK(f.b.plane_mode() == 2);
  f.dual.set_lock_plane(false);
  f.a.set_plane_mode(3);
  CHECK(f.b.plane_mode() == 2);
  f.b.set_plane_mode(1);
  CHECK(f.a.plane_mode() == 3);
  f.dual.set_lock_plane(true);
  CHECK(f.b.plane_mode() == 3);
}

TEST_CASE("AT2: with overlay unlocked A and B hold different overlay modes", "[fast][gui][dual]") {
  Fixture f;
  f.dual.set_lock_overlay(false);
  f.dual.setOverlayA(3);  // F3
  f.dual.setOverlayB(5);  // F5
  CHECK(f.modes_a.mode() == 3);
  CHECK(f.dual.modes_b()->mode() == 5);
  CHECK(f.dual.status_text().contains(QStringLiteral("overlay A F3 / B F5")));

  f.dual.set_lock_overlay(true);  // B takes A's mode
  CHECK(f.dual.modes_b()->mode() == 3);
  f.dual.setOverlayB(7);  // locked: input on either surface writes both
  CHECK(f.modes_a.mode() == 7);
  f.dual.setOverlayA(2);
  CHECK(f.dual.modes_b()->mode() == 2);
}

TEST_CASE("AT3: Dual view sets CompareMode::Single and disables the Compare combo", "[fast][gui][dual]") {
  ovt::app::testing::qt_app();
  PictureController a;
  PictureController b;
  CompareController compare;
  DualViewController dual;
  dual.set_controller_a(&a);
  dual.set_controller_b(&b);
  dual.set_compare(&compare);
  compare.setFileB(10);
  compare.set_mode(CompareController::SplitVertical);
  REQUIRE(compare.mode() == CompareController::SplitVertical);
  REQUIRE(compare.handleAction(QStringLiteral("compare.nextMode")));

  CHECK(dual.handleAction(QStringLiteral("view.dualView")));  // Ctrl+D
  CHECK(dual.active());
  CHECK(compare.mode() == CompareController::Single);
  CHECK_FALSE(compare.enabled());
  compare.set_mode(CompareController::Difference);  // ignored while Dual view is on
  CHECK(compare.mode() == CompareController::Single);

  CHECK(dual.handleAction(QStringLiteral("view.dualView")));
  CHECK_FALSE(dual.active());
  CHECK(compare.enabled());
  CHECK_FALSE(dual.handleAction(QStringLiteral("compare.swap")));
}

TEST_CASE("B's frame follows SelectionB while locked and steps on its own when unlocked", "[fast][gui][dual]") {
  Fixture f;
  f.compare.setFileB(100);
  f.compare.set_a_frame_count(100);
  f.compare.set_b_frame_count(100);
  f.compare.set_frame_offset(3);  // a manual offset: SelectionB = A + 3
  QSignalSpy wanted(&f.dual, &DualViewController::frameBWanted);

  f.dual.set_frame_a(10);
  CHECK(f.dual.frame_b() == 13);
  REQUIRE(wanted.count() >= 1);
  CHECK(wanted.last().at(0).toInt() == 13);

  f.dual.set_lock_frame(false);
  f.dual.set_frame_a(20);
  CHECK(f.dual.frame_b() == 13);  // unlocked: A moved, B did not
  f.dual.stepB(2);
  CHECK(f.dual.frame_b() == 15);
  CHECK(wanted.last().at(0).toInt() == 15);
  CHECK(f.dual.status_text().contains(QStringLiteral("frame A 20 / B 15")));

  f.dual.set_lock_frame(true);  // locking again returns B to SelectionB of A
  CHECK(f.dual.frame_b() == 23);
  f.dual.stepB(5);  // ignored while locked
  CHECK(f.dual.frame_b() == 23);
}

TEST_CASE("without a B file SelectionB falls back to A's frame", "[fast][gui][dual]") {
  Fixture f;
  f.dual.set_frame_a(7);
  CHECK(f.dual.frame_b() == 7);
}

TEST_CASE("everything locked leaves the status text empty", "[fast][gui][dual]") {
  Fixture f;
  CHECK(f.dual.status_text().isEmpty());
  f.dual.set_lock_pan(false);
  CHECK_FALSE(f.dual.status_text().isEmpty());
}

TEST_CASE("panel_state.dual round-trips the arrangement and the locks", "[fast][gui][dual]") {
  Fixture f;
  CHECK_FALSE(f.dual.vertical());
  f.dual.set_arrangement(DualViewController::Vertical);
  f.dual.set_lock_pan(false);
  f.dual.set_lock_overlay(false);
  const QJsonObject saved = f.dual.toJson();
  CHECK(saved.value(QStringLiteral("arrangement")).toString() == QStringLiteral("vertical"));
  CHECK_FALSE(saved.value(QStringLiteral("locks")).toObject().value(QStringLiteral("pan")).toBool(true));

  DualViewController other;
  other.fromJson(saved);
  CHECK(other.vertical());
  CHECK_FALSE(other.lock_pan());
  CHECK_FALSE(other.lock_overlay());
  CHECK(other.lock_frame());
  CHECK(other.lock_zoom());
  CHECK(other.lock_plane());

  DualViewController defaults;  // an empty object means the defaults: horizontal, everything locked
  defaults.fromJson(QJsonObject());
  CHECK_FALSE(defaults.vertical());
  CHECK(defaults.lock_pan());
}
