// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "render_error.h"

#include <QRegularExpression>

#include <array>
#include <cstddef>

namespace ovt::app {
namespace {

// The Warning rows of the RND registry (chapter 10 §10.8); RND-0080 is the overlay-pass row of #1530 (WI-A.408a).
constexpr std::array<const char*, 6> kWarningCodes = {"RND-0020", "RND-0021", "RND-0030",
                                                      "RND-0040", "RND-0050", "RND-0080"};

}  // namespace

RenderErrorView render_error_view(const QString& error, bool init_failed) {
  RenderErrorView view;
  const QString text = error.trimmed();
  if (text.isEmpty()) {
    return view;
  }
  if (init_failed) {
    view.state = text;
  } else {
    view.badge = text.section(QLatin1Char('\n'), 0, 0);  // one line
  }
  // D2 codes: a family of capitals, optional sub-families, four digits ("RND-0002", "SYN-H265-0007").
  static const QRegularExpression code(QStringLiteral(R"(^([A-Z]+(?:-[A-Z0-9]+)*-[0-9]{4})(?:\s+|$))"));
  const QRegularExpressionMatch m = code.match(text);
  view.code = m.hasMatch() ? m.captured(1) : QString();
  view.message = m.hasMatch() ? text.mid(m.capturedLength(0)) : text;
  for (const char* warning : kWarningCodes) {
    if (view.code == QLatin1String(warning)) {
      view.severity = 1;
    }
  }
  return view;
}

}  // namespace ovt::app
