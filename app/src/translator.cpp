// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "translator.h"

#include <QtQml/qqml.h>
#include <QCoreApplication>
#include <QJSEngine>
#include <QQmlEngine>
#include <QVariant>

#include "settings.h"

namespace ovt::app {

namespace {

constexpr auto kModuleUri = "OvtStudio";

QString catalogue_path(const QString& language) {
  return QStringLiteral(":/qt/qml/OvtStudio/i18n/ovt-studio_%1.qm").arg(language);
}

}  // namespace

Translator::Translator(QQmlEngine* engine, QObject* parent) : QObject(parent), engine_(engine) {}

QStringList Translator::languages() {
  return {QStringLiteral("en"), QStringLiteral("pseudo")};
}

Translator* Translator::create(QQmlEngine* engine, QJSEngine* /*script_engine*/) {
  auto* translator = new Translator(engine);  // NOLINT(cppcoreguidelines-owning-memory): the engine owns a singleton
  const int settings_id = qmlTypeId(kModuleUri, 1, 0, "Settings");
  auto* settings = settings_id < 0 ? nullptr : engine->singletonInstance<Settings*>(settings_id);
  if (settings != nullptr) {
    static_cast<void>(translator->setLanguage(
        settings->value(QStringLiteral("general"), QStringLiteral("language"), QStringLiteral("en")).toString()));
    QObject::connect(
        settings, &Settings::valueChanged, translator,
        [translator, settings](const QString& group, const QString& key) {
          if (group == QStringLiteral("general") && key == QStringLiteral("language")) {
            static_cast<void>(translator->setLanguage(
                settings->value(QStringLiteral("general"), QStringLiteral("language"), QStringLiteral("en"))
                    .toString()));
          }
        });
  }
  return translator;
}

bool Translator::setLanguage(const QString& language) {
  if (!languages().contains(language)) {
    return false;
  }
  if (language == language_) {
    return true;
  }
  if (installed_) {
    QCoreApplication::removeTranslator(&translator_);
    installed_ = false;
  }
  if (language != QStringLiteral("en")) {
    // A build without the catalogues (no Qt LinguistTools) keeps the source text.
    installed_ = translator_.load(catalogue_path(language)) && QCoreApplication::installTranslator(&translator_);
    if (!installed_) {
      language_ = QStringLiteral("en");
      engine_->retranslate();
      Q_EMIT languageChanged();
      return false;
    }
  }
  language_ = language;
  engine_->retranslate();
  Q_EMIT languageChanged();
  return true;
}

}  // namespace ovt::app
