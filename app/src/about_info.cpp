// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "about_info.h"

#include <flatbuffers/flatbuffers.h>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QVariantMap>
#include <QtGlobal>

#include "ovt/plugins.h"
#include "ovt/status.h"
#include "ovt/version.h"
#include "ovt_model_generated.h"
#include "ovt_version_full.h"  // generated: OVT_VERSION_FULL = <VERSION>+<git sha>

namespace ovt::app {

namespace {

QString text(const flatbuffers::String* s) {
  return s == nullptr ? QString() : QString::fromUtf8(s->c_str(), static_cast<qsizetype>(s->size()));
}

QVariantMap entry(const QString& name, const QString& version) {
  return {{QStringLiteral("name"), name}, {QStringLiteral("version"), version}};
}

}  // namespace

QVariantList AboutInfo::thirdParty() {
  QVariantList out;
  const QJsonObject build = QJsonDocument::fromJson(QByteArray(ovt_build_info_json())).object();
  const QJsonArray libs = build.value(QStringLiteral("third_party")).toArray();
  for (qsizetype i = 0; i < libs.size(); ++i) {  // QJsonArray's iterators yield proxies, which a const& cannot bind
    const QJsonObject o = libs.at(i).toObject();
    out.append(entry(o.value(QStringLiteral("name")).toString(), o.value(QStringLiteral("version")).toString()));
  }
  out.append(entry(QStringLiteral("Qt"), QString::fromLatin1(qVersion())));
  return out;
}

QVariantList AboutInfo::plugins() {
  QVariantList out;
  ovt_Buffer buf{};
  if (ovt_plugins_list(&buf) != OVT_OK) {
    return out;
  }
  const auto* list = flatbuffers::GetRoot<fb::PluginList>(buf.data);
  if (list != nullptr && list->plugins() != nullptr) {
    for (const fb::PluginInfo* p : *list->plugins()) {
      out.append(QVariantMap{{QStringLiteral("id"), text(p->id())},
                             {QStringLiteral("version"), text(p->version())},
                             {QStringLiteral("license"), text(p->license())}});
    }
  }
  ovt_buffer_free(&buf);
  return out;
}

QString AboutInfo::versionLine() {
  return QString::fromLatin1(OVT_PRODUCT_NAME_VALUE " " OVT_VERSION_FULL);
}

QString AboutInfo::versionText() {
  // WI-1.450 (ovt_studio_version): "core <v>" and "Qt <v> (built with <v>)" stay the second and third lines; the Qt row
  // is not repeated in the third-party list of the text.
  QString out = versionLine() + QStringLiteral("\ncore ") + QString::fromLatin1(ovt_version_string()) +
                QStringLiteral("\nQt ") + QString::fromLatin1(qVersion()) +
                QString::fromLatin1(" (built with " QT_VERSION_STR ")\nthird-party:\n");
  for (const QVariant& v : thirdParty()) {
    const QVariantMap m = v.toMap();
    if (m.value(QStringLiteral("name")).toString() == QStringLiteral("Qt")) {
      continue;
    }
    out += QStringLiteral("  %1 %2\n")
               .arg(m.value(QStringLiteral("name")).toString(), m.value(QStringLiteral("version")).toString());
  }
  out += QStringLiteral("plugins:\n");
  for (const QVariant& v : plugins()) {
    const QVariantMap m = v.toMap();
    out += QStringLiteral("  %1 %2 (%3)\n")
               .arg(m.value(QStringLiteral("id")).toString(), m.value(QStringLiteral("version")).toString(),
                    m.value(QStringLiteral("license")).toString());
  }
  return out;
}

}  // namespace ovt::app
