// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Spec references of the Syntax and Diagnostics panels (chapter 11 §11.3.4, §11.3.16, WI-1.467): the `spec_ref`
// strings of chapter 06 ("H.265 7.3.2.2.1", "AV1 5.9.2", "ISO/IEC 14496-12 8.6.1.2") split into the standard and the
// clause, and the public landing page of the standard where one is known. The standards' texts are never embedded or
// fetched (licensing), and only landing pages are returned, never clause-level URLs, so a wrong deep link cannot be
// shown.

#ifndef OVT_APP_SPEC_REF_H
#define OVT_APP_SPEC_REF_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QString>
#include <QVariantMap>

namespace ovt::app {

struct SpecRef {
  QString standard;  // "H.264", "AV1", "ISO/IEC 14496-12"; empty for a bare clause such as "9.4.6"
  QString clause;    // "7.4.2.1.1"; empty when the text has no clause

  // The clause is the last blank-separated token when it starts with a digit (or the last two for "Annex B"); the
  // rest is the standard, so a digit inside the standard's own name ("H.264", "14496-12") is not mistaken for it.
  [[nodiscard]] static SpecRef parse(const QString& text);

  // The landing page of the standard, or an empty URL for a standard that is not in the table.
  [[nodiscard]] QString url() const;
};

// QML view: SpecRefs.parse("AV1 5.9.2") -> {standard, clause, url, text}; `text` is the trimmed input.
class SpecRefs : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_SINGLETON

 public:
  Q_INVOKABLE [[nodiscard]] static QVariantMap parse(const QString& text);
};

}  // namespace ovt::app

#endif  // OVT_APP_SPEC_REF_H
