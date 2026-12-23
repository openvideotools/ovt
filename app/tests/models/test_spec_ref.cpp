// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.467 acceptance test 1: spec_ref strings split into standard and clause; an unknown standard has no URL.

#include <catch2/catch_test_macros.hpp>

#include <QString>
#include <QVariantMap>

#include "spec_ref.h"

namespace {

using ovt::app::SpecRef;
using ovt::app::SpecRefs;

SpecRef parsed(const char* text) {
  return SpecRef::parse(QString::fromLatin1(text));
}

}  // namespace

TEST_CASE("SpecRef: the standard and the clause are split at the clause token", "[fast][gui][spec_ref]") {
  const SpecRef h264 = parsed("H.264 7.4.2.1.1");
  CHECK(h264.standard == QStringLiteral("H.264"));
  CHECK(h264.clause == QStringLiteral("7.4.2.1.1"));
  CHECK_FALSE(h264.url().isEmpty());

  const SpecRef av1 = parsed("AV1 5.9.2");
  CHECK(av1.standard == QStringLiteral("AV1"));
  CHECK(av1.clause == QStringLiteral("5.9.2"));
  CHECK_FALSE(av1.url().isEmpty());

  // Digits inside the standard's own name are not the clause.
  const SpecRef iso = parsed("ISO/IEC 14496-12 8.6.1.2");
  CHECK(iso.standard == QStringLiteral("ISO/IEC 14496-12"));
  CHECK(iso.clause == QStringLiteral("8.6.1.2"));

  const SpecRef unknown = parsed("Foo 1.2");
  CHECK(unknown.standard == QStringLiteral("Foo"));
  CHECK(unknown.clause == QStringLiteral("1.2"));
  CHECK(unknown.url().isEmpty());
}

TEST_CASE("SpecRef: annexes, bare clauses and empty text", "[fast][gui][spec_ref]") {
  const SpecRef annex = parsed("H.265 Annex E");
  CHECK(annex.standard == QStringLiteral("H.265"));
  CHECK(annex.clause == QStringLiteral("Annex E"));

  const SpecRef bare = parsed("9.4.6");
  CHECK(bare.standard.isEmpty());
  CHECK(bare.clause == QStringLiteral("9.4.6"));
  CHECK(bare.url().isEmpty());

  const SpecRef spaced = parsed("  h.264   7.3.2.1.1 ");
  CHECK(spaced.standard == QStringLiteral("h.264"));
  CHECK(spaced.clause == QStringLiteral("7.3.2.1.1"));
  CHECK_FALSE(spaced.url().isEmpty());  // the table lookup ignores case

  const SpecRef empty = parsed("");
  CHECK(empty.standard.isEmpty());
  CHECK(empty.clause.isEmpty());
  CHECK(empty.url().isEmpty());
}

TEST_CASE("SpecRefs: the QML view carries the same fields", "[fast][gui][spec_ref]") {
  const QVariantMap map = SpecRefs::parse(QStringLiteral(" AV1  5.9.2 "));
  CHECK(map.value(QStringLiteral("standard")).toString() == QStringLiteral("AV1"));
  CHECK(map.value(QStringLiteral("clause")).toString() == QStringLiteral("5.9.2"));
  CHECK(map.value(QStringLiteral("text")).toString() == QStringLiteral("AV1 5.9.2"));
  CHECK_FALSE(map.value(QStringLiteral("url")).toString().isEmpty());
}
