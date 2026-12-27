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

    // The delegates of a Repeater are visual children of the layout, which findChild() does not reach from a Popup.
    function findVisual(item, name) {
        if (!item)
            return null
        if (item.objectName === name)
            return item
        for (let i = 0; i < item.children.length; ++i) {
            const found = findVisual(item.children[i], name)
            if (found)
                return found
        }
        return null
    }

    function test_helpAboutOpensTheDialog() {
        verify(actions.isEnabled("help.about"))
        verify(!dialogs.about.opened)
        actions.trigger("help.about")
        tryVerify(function () { return dialogs.about.opened })
        verify(dialogs.anyOpen)

        const version = findVisual(dialogs.about.contentItem, "aboutVersion")
        verify(version !== null)
        verify(version.text.length > 0)
        verify(version.text === AboutInfo.versionLine())

        const libs = AboutInfo.thirdParty()
        verify(libs.length >= 2)  // at least one bundled or system library, then Qt
        compare(libs[libs.length - 1].name, "Qt")
        verify(findVisual(dialogs.about.contentItem, "aboutLib_Qt") !== null)
        verify(findVisual(dialogs.about.contentItem, "aboutLib_" + libs[0].name) !== null)

        // CTest puts the mock analysis plugin on OVT_PLUGIN_PATH (app/tests/CMakeLists.txt).
        const mock = findVisual(dialogs.about.contentItem, "aboutPlugin_mock")
        verify(mock !== null)
        compare(mock.text, "mock 1.0.0 (LGPL-2.1-or-later)")

        dialogs.about.close()
        tryVerify(function () { return !dialogs.about.opened })
    }
}
