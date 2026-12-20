// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Qt Quick Test runner of app/tests/a11y (chapter 11 §11.6, WI-A.453b): runs tst_a11y.qml, the 48 dp scan of every dock
// panel at 900 dp width with the touch layout. It uses the module of ovt-studio, with the settings directory redirected
// to a temporary one so the test never touches the user's settings.json. The Picture panel's half of the rule is
// tst_touch.qml (WI-A.453a); the contrast check (test_contrast.cpp) is a separate WI.

#include <QtQuickTest/quicktest.h>
#include <QObject>
#include <QQuickStyle>
#include <QTemporaryDir>
#include <QtGlobal>

#include "platform/platform.h"

class Setup : public QObject {
  Q_OBJECT

 public Q_SLOTS:
  void applicationAvailable() {
    if (config_dir_.isValid()) {
      qputenv("OVT_CONFIG_DIR", config_dir_.path().toLocal8Bit());
    }
    static_cast<void>(ovt::app::Platform::isFirstRun());
    ovt::app::Platform::selectGraphicsApi();
    // As in main.cpp: the style the application runs with.
    QQuickStyle::setStyle(QStringLiteral("Fusion"));
  }

 private:
  QTemporaryDir config_dir_;
};

QUICK_TEST_MAIN_WITH_SETUP(tst_a11y, Setup)

#include "test_a11y.moc"
