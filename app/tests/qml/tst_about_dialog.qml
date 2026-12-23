// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// FR-GEN-010 (WI-1.515): Help ▸ About is enabled, opens the About dialog, and the dialog shows the version line, one
// third-party library and the Qt version, the same data `ovt-studio --version` prints.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "AboutDialog"
    when: windowShown
    width: 800
    height: 600

    Actions {
        id: actions
    }

    Dialogs {
        id: dialogs

        actions: actions
        overlayParent: testCase
    }

    function test_helpAboutOpensTheDialog() {
        verify(actions.isEnabled("help.about"))
        verify(!dialogs.about.opened)
        actions.trigger("help.about")
        tryVerify(function () { return dialogs.about.opened })
        verify(dialogs.anyOpen)

        const version = findChild(dialogs.about, "aboutVersion")
        verify(version !== null)
        verify(version.text.length > 0)
        verify(version.text === AboutInfo.versionLine())

        const libs = AboutInfo.thirdParty()
        verify(libs.length >= 2)  // at least one bundled or system library, then Qt
        compare(libs[libs.length - 1].name, "Qt")
        verify(findChild(dialogs.about, "aboutLib_Qt") !== null)
        verify(findChild(dialogs.about, "aboutLib_" + libs[0].name) !== null)

        // CTest puts the mock analysis plugin on OVT_PLUGIN_PATH (app/tests/CMakeLists.txt).
        const mock = findChild(dialogs.about, "aboutPlugin_mock")
        verify(mock !== null)
        compare(mock.text, "mock 1.0.0 (LGPL-2.1-or-later)")

        dialogs.about.close()
        tryVerify(function () { return !dialogs.about.opened })
    }
}
