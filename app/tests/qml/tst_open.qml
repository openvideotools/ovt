// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.454 acceptance test 4 and the Raw format dialog (acceptance test 3, QML part): a file passed on the command
// line opens (Main.initialFile); a second file asks "Open as"; the Raw format dialog shows GUI-RAW-0001.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "Open"
    when: windowShown

    Component {
        id: mainComponent

        Main {
            visible: true
            title: "OVT Studio"
            initialFile: Qt.resolvedUrl("tst_open.qml")
        }
    }

    Component {
        id: rawComponent

        RawFormatDialog {
            parent: Overlay.overlay
        }
    }

    Component {
        id: openAsComponent

        OpenAsDialog {
            parent: Overlay.overlay
        }
    }

    function init() {
        Project.closeAll()
    }

    function findByName(item, objectName) {
        if (item.objectName === objectName)
            return item
        const kids = item.children
        for (let i = 0; i < kids.length; ++i) {
            const found = findByName(kids[i], objectName)
            if (found)
                return found
        }
        return null
    }

    // A file given on the command line opens; a second file (drop) shows the Open-as dialog.
    function test_initialFileAndSecondFile() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        compare(Project.fileCount, 1)
        compare(Project.files[0].name, "tst_open.qml")
        compare(Project.files[0].role, "single")
        Project.openFile(Qt.resolvedUrl("tst_main.qml"))
        compare(Project.fileCount, 1)  // not added yet: the dialog decides
        const dialog = window.openAsDialogItem
        verify(dialog !== null)
        tryVerify(function () { return dialog.visible })
        findByName(dialog.contentItem.children[0], "openAsReference").clicked()
        compare(Project.fileCount, 2)
        compare(Project.files[0].role, "distorted")
        compare(Project.files[1].role, "reference")
        tryVerify(function () { return !dialog.visible })
    }

    // #1866: a file the operating system hands to the app (macOS Open With, `open -a`) opens like a dropped one. One
    // for the command line's file again is not opened twice and shows no dialog; two files in one request go one at a
    // time, the second asking "Open as" only once the first is settled.
    function test_openRequestFromTheSystem() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        const dialog = window.openAsDialogItem
        compare(Project.fileCount, 1)
        window.openFromSystem(Qt.resolvedUrl("tst_open.qml").toString())  // the command line's file again
        compare(Project.fileCount, 1)
        verify(!dialog.visible)
        window.openFromSystem(Qt.resolvedUrl("tst_main.qml").toString().replace("file://", ""))
        tryVerify(function () { return dialog.visible })  // a second file asks "Open as"
        compare(Project.fileCount, 1)
        findByName(dialog.contentItem.children[0], "openAsReference").clicked()
        compare(Project.fileCount, 2)
    }

    function test_severalSystemOpensWaitForTheDialog() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        Project.closeAll()  // the command line's file goes: the first system file now opens at once
        Project.closeAll()
        const dialog = window.openAsDialogItem
        window.openFromSystem(Qt.resolvedUrl("tst_main.qml").toString())
        window.openFromSystem(Qt.resolvedUrl("tst_file_menu.qml").toString())
        window.openFromSystem(Qt.resolvedUrl("tst_dock.qml").toString())
        compare(Project.fileCount, 1)  // the first opens at once; the second asks, the third waits
        tryVerify(function () { return dialog.visible })
        compare(window.pendingOpens.length, 1)
        findByName(dialog.contentItem.children[0], "openAsReference").clicked()
        compare(Project.fileCount, 2)
        // The dialog closes with a transition; once it has, the third file asks.
        tryVerify(function () { return window.pendingOpens.length === 0 })
        tryVerify(function () { return dialog.visible && dialog.path.endsWith("tst_dock.qml") })
        findByName(dialog.contentItem.children[0], "openAsDistorted").clicked()
        compare(Project.fileCount, 3)
    }

    function test_rawDialogDiagnostic() {
        const dialog = createTemporaryObject(rawComponent, testCase)
        verify(dialog !== null)
        dialog.path = Qt.resolvedUrl("tst_main.qml").toString().replace("file://", "")
        verify(dialog.format.diagnosticCode === "GUI-RAW-0001")
        dialog.open()
        tryVerify(function () { return dialog.visible })
        const label = findByName(dialog.contentItem.children[0], "rawDiagnostic")
        verify(label !== null)
        verify(label.visible)
        verify(label.text.indexOf("GUI-RAW-0001") === 0)
    }

    // Escape closes "Open as" without opening anything (#1468: on the Pixel Fold it stayed open, as the Keyboard map
    // did before its window shortcut), also when nothing inside the dialog was tapped first.
    function test_escapeClosesOpenAs() {
        const dialog = createTemporaryObject(openAsComponent, testCase)
        verify(dialog !== null)
        dialog.path = Qt.resolvedUrl("tst_main.qml").toString()
        dialog.open()
        tryVerify(function () { return dialog.opened })
        testCase.forceActiveFocus()
        keyClick(Qt.Key_Escape)
        tryVerify(function () { return !dialog.visible })
        compare(Project.fileCount, 0)
    }
}
