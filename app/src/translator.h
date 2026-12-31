// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The UI language of OVT Studio (WI-1.476, FR-GUI-023, chapter 11 §11.6 rule 8). `Translator` follows the Settings
// value general.language ("en" or "pseudo"): it swaps one QTranslator holding the catalogue embedded as
// :/qt/qml/OvtStudio/i18n/ovt-studio_<language>.qm and asks the QML engine to retranslate, so every `qsTr()` binding
// re-evaluates without a restart. English is the source text and installs no translator.

#ifndef OVT_APP_TRANSLATOR_H
#define OVT_APP_TRANSLATOR_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTranslator>

class QJSEngine;
class QQmlEngine;

namespace ovt::app {

class Translator : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_SINGLETON
  // The language in use: "en" or "pseudo".
  Q_PROPERTY(QString language READ language NOTIFY languageChanged)

 public:
  explicit Translator(QQmlEngine* engine, QObject* parent = nullptr);

  // The engine's singleton factory: starts with the language stored in Settings and follows its changes.
  static Translator* create(QQmlEngine* engine, QJSEngine* script_engine);

  // The languages with a catalogue, "en" first.
  Q_INVOKABLE [[nodiscard]] static QStringList languages();

  [[nodiscard]] QString language() const { return language_; }

  // Installs the catalogue of `language` (removes the previous one) and retranslates the engine. False, and nothing
  // changes, for a language without a catalogue.
  Q_INVOKABLE bool setLanguage(const QString& language);

 Q_SIGNALS:
  void languageChanged();

 private:
  QQmlEngine* engine_;
  QTranslator translator_;
  bool installed_ = false;
  QString language_ = QStringLiteral("en");
};

}  // namespace ovt::app

#endif  // OVT_APP_TRANSLATOR_H
