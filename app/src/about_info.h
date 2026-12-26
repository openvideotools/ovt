// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The data of Help ▸ About and of `ovt-studio --version` (FR-GEN-010, chapter 13 §13.3.7): the product version, the
// plugins ovt_plugins_list() reports (id, version, licence) and the third-party versions of ovt_build_info_json(),
// the same sources `ovt --version` reads. SPEC-ASSUMPTION(#1369): the GUI appends the Qt version it runs on to the
// third-party list, because core does not link Qt.

#ifndef OVT_APP_ABOUT_INFO_H
#define OVT_APP_ABOUT_INFO_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QString>
#include <QVariantList>

namespace ovt::app {

class AboutInfo : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_SINGLETON

 public:
  // {name, version} per component, in the order of the build info, then Qt.
  Q_INVOKABLE [[nodiscard]] static QVariantList thirdParty();
  // {id, version, license} per registered plugin, in ovt_plugins_list() order.
  Q_INVOKABLE [[nodiscard]] static QVariantList plugins();
  // "<product> <version+sha>" as `--version` prints it.
  Q_INVOKABLE [[nodiscard]] static QString versionLine();
  // The whole `--version` text: the line, then the third-party and plugin lists.
  [[nodiscard]] static QString versionText();
};

}  // namespace ovt::app

#endif  // OVT_APP_ABOUT_INFO_H
