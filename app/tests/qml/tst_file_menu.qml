// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.454c (chapter 11 §11.2.3, FR-GUI-027), through the real main window with a real MP4: File ▸ Open… shows the
// file chooser and opens the chosen file; the file lands in the recent list; File ▸ Open Recent lists it and opens
// it again; Open Reference… adds compare slot B; Clear Recent Files empties the list; the Welcome page's Open
// button is enabled and shows the chooser.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "FileMenu"
    when: windowShown

    // SPEC-ASSUMPTION(#1275): acceptance tests of WI-1.454c; the real clip is the HDR10 fixture of core/tests/data/hdr.
    readonly property url clip: Qt.resolvedUrl("../../../core/tests/data/hdr/hdr_pq.mp4")
    readonly property url other: Qt.resolvedUrl("../../../core/tests/data/hdr/hdr_pq.265")

    Component {
        id: mainComponent

        Main {
            visible: true
            title: "OVT Studio"
        }
    }

    function init() {
        Project.closeAll()
        RecentFiles.clear()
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

    function fileMenu(window) {
        return window.menuBar.menuAt(0)
    }

    // The titles of the items of the Open Recent submenu once the File menu is opened.
    function recentTitles(window) {
        const file = fileMenu(window)
        let recent = null
        for (let i = 0; i < file.count; ++i) {
            const m = file.menuAt(i)
            if (m !== null && m.title === "Open Recent")
                recent = m
        }
        verify(recent !== null)
        recent.aboutToShow()
        const titles = []
        for (let i = 0; i < recent.count; ++i)
            titles.push(recent.itemAt(i).text)
        return titles
    }

    function chooseThrough(window, id, url) {
        const chooser = window.fileChooserItem
        window.menuBar.actions.trigger(id)
        tryVerify(function () { return chooser.visible })
        // The dialog's own list (a native dialog in the app) cannot be clicked in a test: hand the chosen file to the
        // chooser's accepted handler, which is what a click on Open runs.
        chooser.choose(url)
        chooser.close()
        tryVerify(function () { return !chooser.visible })
    }

    function test_openRecentCloseThroughMenu() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        const actions = window.menuBar.actions
        verify(actions.isEnabled("file.open"))
        verify(actions.isEnabled("file.openReference"))
        compare(recentTitles(window).join("|"), "No recent files")

        chooseThrough(window, "file.open", clip)
        compare(Project.fileCount, 1)
        compare(Project.files[0].name, "hdr_pq.mp4")
        compare(RecentFiles.entries.length, 1)
        compare(RecentFiles.entries[0].name, "hdr_pq.mp4")
        compare(recentTitles(window).join("|"), "hdr_pq.mp4||Clear Recent Files")

        // Open Recent opens it again (a second file asks "Open as"; here the first is closed, as after Close File).
        Project.closeAll()
        compare(Project.fileCount, 0)
        actions.trigger(actions.recentOpenPrefix + RecentFiles.entries[0].path)
        compare(Project.fileCount, 1)

        // Open Reference… adds compare slot B.
        chooseThrough(window, "file.openReference", other)
        compare(Project.fileCount, 2)
        compare(Project.files[1].role, "reference")
        compare(RecentFiles.entries.length, 2)

        actions.trigger("file.recent.clear")
        compare(RecentFiles.entries.length, 0)
        compare(recentTitles(window).join("|"), "No recent files")
    }

    function test_welcomeOpenButton() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        const button = findByName(window.contentItem, "welcomeOpenFile")
        verify(button !== null)
        verify(button.enabled)
        button.clicked()
        tryVerify(function () { return window.fileChooserItem.visible })
        window.fileChooserItem.close()
    }
}
