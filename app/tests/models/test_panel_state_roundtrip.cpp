// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of the `panel_state` round trip through Project (WI-2.491; chapter 11 §11.2.6, §11.3.2, §11.4.2).
//   AT1: Dual view vertical, pan unlocked and F3 modified by two letter toggles survive save and reopen.
//   AT2: an unknown `panel_state` section is kept and written back unchanged.

#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#include <memory>

#include "dual_view_controller.h"
#include "overlay_modes.h"
#include "project.h"
#include "qt_test_app.h"

namespace {

using ovt::app::DualViewController;
using ovt::app::OverlayModes;
using ovt::app::Project;

QJsonObject panel_state_of(const QString& path) {
  QFile file(path);
  REQUIRE(file.open(QIODevice::ReadOnly));
  return QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("panel_state")).toObject();
}

}  // namespace

TEST_CASE("panel_state: AT1 Dual view and per-mode overlay changes round-trip through the project",
          "[fast][gui][project][dual][overlay]") {
  ovt::app::testing::qt_app();
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QString path = dir.filePath(QStringLiteral("p.ovtproj"));

  {
    Project project(dir.filePath(QStringLiteral("cfg")));
    OverlayModes modes;
    DualViewController dual;
    project.attachOverlayModes(&modes);
    project.attachDualView(&dual);
    CHECK_FALSE(project.dirty());

    dual.set_arrangement(DualViewController::Vertical);
    dual.set_lock_pan(false);
    CHECK(project.dirty());
    modes.setHasAnalysis(true);
    REQUIRE(modes.activate(QStringLiteral("overlays.mode.f3")));
    REQUIRE(modes.toggleMotionVectors());
    REQUIRE(modes.toggleLabels());
    REQUIRE(project.saveAs(path));
    CHECK_FALSE(project.dirty());
  }

  const QJsonObject written = panel_state_of(path);
  CHECK(written.contains(QStringLiteral("dual")));
  CHECK(written.contains(QStringLiteral("overlay_modes")));

  Project reopened(dir.filePath(QStringLiteral("cfg2")));
  OverlayModes modes;
  DualViewController dual;
  reopened.attachOverlayModes(&modes);
  reopened.attachDualView(&dual);
  REQUIRE(reopened.load(path));
  CHECK_FALSE(reopened.dirty());
  CHECK(dual.vertical());
  CHECK_FALSE(dual.lock_pan());
  CHECK(dual.lock_zoom());
  CHECK(modes.toJson() == written.value(QStringLiteral("overlay_modes")).toObject());
  CHECK(modes.mode() == 3);
  CHECK(written.value(QStringLiteral("overlay_modes")).toObject().contains(QStringLiteral("modes")));
}

TEST_CASE("panel_state: AT2 an unknown section is kept and written back unchanged", "[fast][gui][project]") {
  ovt::app::testing::qt_app();
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QString in = dir.filePath(QStringLiteral("in.ovtproj"));
  const QString out = dir.filePath(QStringLiteral("out.ovtproj"));
  {
    QFile file(in);
    REQUIRE(file.open(QIODevice::WriteOnly));
    file.write(
        R"({"ovtproj_version":1,"files":[],"panel_state":{"future_panel":{"a":[1,2],"b":"x"},"dual":{"arrangement":"vertical"}}})");
  }
  Project project(dir.filePath(QStringLiteral("cfg")));
  DualViewController dual;
  project.attachDualView(&dual);
  REQUIRE(project.load(in));
  CHECK(dual.vertical());
  REQUIRE(project.saveAs(out));
  const QJsonObject written = panel_state_of(out);
  CHECK(written.value(QStringLiteral("future_panel")).toObject() ==
        QJsonObject{{QStringLiteral("a"), QJsonArray{1, 2}}, {QStringLiteral("b"), QStringLiteral("x")}});
  CHECK(written.value(QStringLiteral("dual")).toObject().value(QStringLiteral("arrangement")).toString() ==
        QStringLiteral("vertical"));
}

TEST_CASE("panel_state: loading or closing does not leave the project dirty after a non-persisted change",
          "[fast][gui][project][overlay]") {
  ovt::app::testing::qt_app();
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QString in = dir.filePath(QStringLiteral("old.ovtproj"));
  {
    QFile file(in);
    REQUIRE(file.open(QIODevice::WriteOnly));
    file.write(R"({"ovtproj_version":1,"files":[]})");
  }
  Project project(dir.filePath(QStringLiteral("cfg")));
  OverlayModes modes;
  DualViewController dual;
  project.attachOverlayModes(&modes);
  project.attachDualView(&dual);

  REQUIRE(project.load(in));  // a file written before panel_state existed
  modes.setHasAnalysis(true);
  modes.setCodec(QStringLiteral("h265"));
  CHECK_FALSE(project.dirty());

  project.closeAll();
  modes.setHasAnalysis(false);
  modes.setHasAnalysis(true);
  CHECK_FALSE(project.dirty());

  // A persisted change still dirties it.
  dual.set_arrangement(DualViewController::Vertical);
  CHECK(project.dirty());
}

TEST_CASE("panel_state: a destroyed old panel does not unregister the newer one", "[fast][gui][project][dual]") {
  ovt::app::testing::qt_app();
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  Project project(dir.filePath(QStringLiteral("cfg")));
  auto a = std::make_unique<DualViewController>();
  DualViewController b;
  project.attachDualView(a.get());
  project.attachDualView(&b);
  b.set_arrangement(DualViewController::Vertical);
  a.reset();  // the old panel goes away after the new one attached
  const QString path = dir.filePath(QStringLiteral("p.ovtproj"));
  REQUIRE(project.saveAs(path));
  CHECK(panel_state_of(path).value(QStringLiteral("dual")).toObject().value(QStringLiteral("arrangement")).toString() ==
        QStringLiteral("vertical"));
}
