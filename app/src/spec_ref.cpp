// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "spec_ref.h"

#include <QStringList>

#include <array>

namespace ovt::app {

namespace {

struct Landing {
  const char* standard;  // compared case-insensitively
  const char* url;
};

// Code data, not spec text: landing pages only. A standard that is not here has no Open link.
constexpr std::array<Landing, 5> kLandingPages = {{
    {"H.264", "https://www.itu.int/rec/T-REC-H.264"},
    {"H.265", "https://www.itu.int/rec/T-REC-H.265"},
    {"H.266", "https://www.itu.int/rec/T-REC-H.266"},
    {"H.274", "https://www.itu.int/rec/T-REC-H.274"},
    {"AV1", "https://aomediacodec.github.io/av1-spec/"},
}};

bool starts_with_digit(const QString& token) {
  return !token.isEmpty() && token.at(0).isDigit();
}

}  // namespace

SpecRef SpecRef::parse(const QString& text) {
  const QStringList tokens = text.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
  SpecRef ref;
  if (tokens.isEmpty()) {
    return ref;
  }
  qsizetype clause_tokens = 0;
  if (starts_with_digit(tokens.back())) {
    clause_tokens = 1;
  } else if (tokens.size() >= 2 &&
             tokens.at(tokens.size() - 2).compare(QLatin1String("Annex"), Qt::CaseInsensitive) == 0) {
    clause_tokens = 2;
  }
  const qsizetype split = tokens.size() - clause_tokens;
  ref.standard = QStringList(tokens.first(split)).join(QLatin1Char(' '));
  ref.clause = QStringList(tokens.last(clause_tokens)).join(QLatin1Char(' '));
  return ref;
}

QString SpecRef::url() const {
  for (const Landing& landing : kLandingPages) {
    if (standard.compare(QLatin1String(landing.standard), Qt::CaseInsensitive) == 0) {
      return QString::fromLatin1(landing.url);
    }
  }
  return {};
}

QVariantMap SpecRefs::parse(const QString& text) {
  const SpecRef ref = SpecRef::parse(text);
  return {{QStringLiteral("standard"), ref.standard},
          {QStringLiteral("clause"), ref.clause},
          {QStringLiteral("url"), ref.url()},
          {QStringLiteral("text"), text.simplified()}};
}

}  // namespace ovt::app
