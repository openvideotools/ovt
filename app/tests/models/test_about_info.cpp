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

TEST_CASE("AboutInfo: third-party list names the six libraries and Qt", "[fast][gui][about]") {
  QStringList names;
  for (const QVariant& v : AboutInfo::thirdParty()) {
    const QVariantMap m = v.toMap();
    CHECK_FALSE(m.value(QStringLiteral("version")).toString().isEmpty());
    names.append(m.value(QStringLiteral("name")).toString());
  }
  const QStringList expected{QStringLiteral("ffmpeg"),   QStringLiteral("libaom"),  QStringLiteral("dav1d"),
                             QStringLiteral("libde265"), QStringLiteral("libvmaf"), QStringLiteral("libplacebo"),
                             QStringLiteral("Qt")};
  CHECK(names == expected);
}

TEST_CASE("AboutInfo: the --version text has the version line, the third-party and the plugin sections",
          "[fast][gui][about]") {
  const QString text = AboutInfo::versionText();
  CHECK(text.startsWith(AboutInfo::versionLine()));
  CHECK(text.contains(QStringLiteral("\nthird-party:\n  ffmpeg ")));
  CHECK(text.contains(QStringLiteral("\nplugins:\n")));
  for (const QVariant& v : AboutInfo::plugins()) {
    const QVariantMap m = v.toMap();
    CHECK_FALSE(m.value(QStringLiteral("id")).toString().isEmpty());
  }
}
