// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// #1459: bindings that depend on Keymap.revision / Settings.revision must re-evaluate when a key is rebound or a setting
// changes elsewhere (not only when the control itself is used).

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "RevisionBindings"
    when: windowShown
    width: 800
    height: 700

    Component {
        id: keymapComponent

        KeymapDialog {
            parent: testCase
        }
    }

    Component {
        id: preferencesComponent

        PreferencesDialog {
            parent: testCase
        }
    }

    function init() {
        Keymap.resetAll()
    }

    function cleanup() {
        Keymap.resetAll()
    }

    // First descendant of `item` for which `match(child)` holds, depth first; null when none.
    function findItem(item, match) {
        if (!item)
            return null
        const kids = item.children
        for (let i = 0; i < kids.length; ++i) {
            if (match(kids[i]))
                return kids[i]
            const deeper = findItem(kids[i], match)
            if (deeper)
                return deeper
        }
        return null
    }

    function test_keymapDialogKeyTextFollowsARebind() {
        const dialog = createTemporaryObject(keymapComponent, testCase)
        verify(dialog)
        dialog.open()
        tryVerify(() => findItem(dialog.contentItem, c => c.objectName.startsWith("keys_")) !== null)
        const label = findItem(dialog.contentItem, c => c.objectName.startsWith("keys_"))
        const id = label.objectName.substring("keys_".length)
        compare(label.text, Keymap.display(id))
        compare(Keymap.setKeys(id, ["Ctrl+Alt+Shift+F9"]), "")
        compare(label.text, Keymap.display(id))
        verify(label.text.indexOf("F9") >= 0, "the label shows the new key: " + label.text)
        Keymap.resetAction(id)
        compare(label.text, Keymap.display(id))
        dialog.close()
    }

    function test_preferencesSwitchFollowsASettingChangedElsewhere() {
        const dialog = createTemporaryObject(preferencesComponent, testCase)
        verify(dialog)
        dialog.open()
        const isBoolSwitch = c => c.objectName.startsWith("pref_") && c.checked !== undefined
        tryVerify(() => findItem(dialog.contentItem, isBoolSwitch) !== null)
        const sw = findItem(dialog.contentItem, isBoolSwitch)
        const setting = sw.parent.setting
        const before = Settings.value(setting.group, setting.key, setting.def) === true
        compare(sw.checked, before)
        verify(Settings.setValue(setting.group, setting.key, !before))
        compare(sw.checked, !before)
        verify(Settings.setValue(setting.group, setting.key, before))
        compare(sw.checked, before)
        dialog.close()
    }
}
