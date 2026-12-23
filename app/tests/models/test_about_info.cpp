// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// FR-GEN-010: the About data lists the six third-party libraries and Qt, and the `--version` text carries them.

#include <catch2/catch_test_macros.hpp>

#include <QString>
#include <QStringList>
#include <QVariantMap>

#include "about_info.h"

using ovt::app::AboutInfo;

TEST_CASE("AboutInfo: third-party list is the build's libraries in order, then Qt", "[fast][gui][about]") {
  // A library the build does not contain is left out, so the names are an ordered subset of the six.
  const QStringList all{QStringLiteral("ffmpeg"),   QStringLiteral("libaom"),  QStringLiteral("dav1d"),
                        QStringLiteral("libde265"), QStringLiteral("libvmaf"), QStringLiteral("libplacebo")};
  const QVariantList libs = AboutInfo::thirdParty();
  REQUIRE(libs.size() >= 2);
  qsizetype next = 0;
  for (qsizetype i = 0; i + 1 < libs.size(); ++i) {
    const QVariantMap m = libs[i].toMap();
    CHECK_FALSE(m.value(QStringLiteral("version")).toString().isEmpty());
    next = all.indexOf(m.value(QStringLiteral("name")).toString(), next);
    CHECK(next >= 0);
  }
  CHECK(libs.last().toMap().value(QStringLiteral("name")).toString() == QStringLiteral("Qt"));
}

TEST_CASE("AboutInfo: the --version text has the version line, the third-party and the plugin sections",
          "[fast][gui][about]") {
  const QString text = AboutInfo::versionText();
  CHECK(text.startsWith(AboutInfo::versionLine()));
  CHECK(text.contains(QStringLiteral("\nQt ")));
  CHECK(text.contains(QStringLiteral("\nthird-party:\n")));
  CHECK(text.contains(QStringLiteral("\nplugins:\n")));
}

#if defined(OVT_HAVE_MOCK_PLUGIN)
// CTest puts the mock analysis plugin directory on OVT_PLUGIN_PATH (app/tests/CMakeLists.txt).
TEST_CASE("AboutInfo: the mock plugin is listed with its id, version and licence", "[fast][gui][about]") {
  QVariantMap mock;
  for (const QVariant& v : AboutInfo::plugins()) {
    if (v.toMap().value(QStringLiteral("id")).toString() == QStringLiteral("mock")) {
      mock = v.toMap();
    }
  }
  REQUIRE_FALSE(mock.isEmpty());
  CHECK(mock.value(QStringLiteral("version")).toString() == QStringLiteral("1.0.0"));
  CHECK(mock.value(QStringLiteral("license")).toString() == QStringLiteral("LGPL-2.1-or-later"));
  CHECK(
      AboutInfo::versionText().contains(QStringLiteral("\n  mock 1.0.0 (LGPL-2.1-or-later)\n")));  // others may precede
}
#endif
