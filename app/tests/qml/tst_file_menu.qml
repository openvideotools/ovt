// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.454c (chapter 11 §11.2.3, FR-GUI-027), through the real main window with a real MP4: File ▸ Open… shows the
// file chooser, which is driven as a user would (file clicked, Open pressed), and opens the chosen file; the file lands in the recent list; File ▸ Open Recent lists it and opens
// it again; Open Reference… adds compare slot B; Clear Recent Files empties the list; the Welcome page's Open
// button is enabled and shows the chooser.

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "FileMenu"
    when: windowShown

    // SPEC-ASSUMPTION(#1275): acceptance tests of WI-1.454c; the real clip is the in-tree fixtures of core/tests/data/container_stream (ruling on #1275).
    readonly property url clip: Qt.resolvedUrl("../../../core/tests/data/container_stream/hevc.mp4")
    readonly property url other: Qt.resolvedUrl("../../../core/tests/data/container_stream/h264.mp4")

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

    function findByText(item, text, anyItem) {
        if (item.text === text && (anyItem === true || item.clicked !== undefined))
            return item
        const kids = item.children
        for (let i = 0; i < kids.length; ++i) {
            const found = findByText(kids[i], text, anyItem)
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

    // Drives the chooser the way a person does: the action (or button) is triggered, the FileDialog shows, the file's
    // file is clicked in its list and Open is pressed. A missing QtQuick.Dialogs plugin fails here (the
    // dialog never shows), it does not skip.
    function driveChooser(window, trigger, url) {
        const chooser = window.fileChooserItem
        const text = url.toString()
        // Qt's own (Qt Quick) dialog, whatever native dialog the platform theme offers.
        chooser.options = FileDialog.DontUseNativeDialog
        chooser.currentFolder = text.substring(0, text.lastIndexOf("/") + 1)
        trigger()
        tryVerify(function () { return chooser.visible })
        const overlay = window.contentItem.parent
        // The folder lists on a model thread; click the delegate of the file (its text is the file name).
        const fileName = text.substring(text.lastIndexOf("/") + 1)
        // The popup is created after `visible` turns true.
        let list = null
        for (let waited = 0; list === null && waited < 5000; waited += 100) {
            list = findByName(overlay, "fileDialogListView")
            if (list === null)
                wait(100)
        }
        if (list === null) {
            const names = []
            const walk = function (it, d) {
                names.push(" ".repeat(d) + it + " " + it.objectName)
                if (d < 4)
                    for (let i = 0; i < it.children.length; ++i)
                        walk(it.children[i], d + 1)
            }
            walk(overlay, 0)
            console.warn("platform " + Qt.platform.pluginName + " options " + chooser.options + " parentWindow "
                         + chooser.parentWindow + " window " + window + " visible " + chooser.visible
                         + " overlay children " + overlay.children.length + " last " + overlay.children[overlay.children.length - 1]
                         + " transientChildren? " + (window.transientChildren ? window.transientChildren.length : "n/a"))
            console.warn("file dialog list not found; items:\n" + names.join("\n"))
        }
        verify(list !== null)
        let delegate = null
        tryVerify(function () {
            delegate = null
            for (let i = 0; i < list.contentItem.children.length; ++i) {
                const d = list.contentItem.children[i]
                if (d.objectName.indexOf("fileDialogDelegate") === 0 && findByText(d, fileName, true) !== null)
                    delegate = d
            }
            return delegate !== null
        })
        // The controls are Qt's own: the test emits what a click on them emits (the TestCase's mouse events go to
        // the test window, not to the Main window under test).
        delegate.clicked()
        const open = findByText(list.parent.parent, "Open")
        verify(open !== null)
        tryVerify(function () { return open.enabled })
        open.clicked()
        tryVerify(function () { return !chooser.visible })
    }

    function chooseThrough(window, id, url) {
        driveChooser(window, function () { window.menuBar.actions.trigger(id) }, url)
    }

    function recentJson() {
        const request = new XMLHttpRequest()
        request.open("GET", "file://" + Platform.configDir + "/recent_files.json", false)
        request.send()
        return JSON.parse(request.responseText).recent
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
        compare(Project.files[0].name, "hevc.mp4")
        // The session reaches Ready with frames.
        tryVerify(function () { return StreamSessions.activeIndex !== null && StreamSessions.activeIndex.frameCount > 0 }, 20000)
        compare(RecentFiles.entries[0].name, "hevc.mp4")
        compare(recentJson().length, 1)
        verify(recentJson()[0].path.endsWith("/hevc.mp4"))
        compare(recentTitles(window).join("|"), "hevc.mp4||Clear Recent Files")

        // Open Recent opens it again (a second file asks "Open as"; here the first is closed first).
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
        compare(recentJson().length, 0)
        compare(recentTitles(window).join("|"), "No recent files")
    }

    // The submenu shows the newest recent_files_count entries.
    function test_recentCountLimit() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        Settings.setValue("general", "recent_files_count", 2)
        RecentFiles.add("/media/a.mp4")
        RecentFiles.add("/media/b.mp4")
        RecentFiles.add("/media/c.mp4")
        compare(recentTitles(window).join("|"), "c.mp4|b.mp4||Clear Recent Files")
        Settings.setValue("general", "recent_files_count", 10)
    }

    function test_welcomeAndToolbarOpen() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        const button = findByName(window.contentItem, "welcomeOpenFile")
        verify(button !== null)
        verify(button.enabled)
        const chooser = window.fileChooserItem
        driveChooser(window, function () { button.clicked() }, clip)
        compare(Project.fileCount, 1)
        // The toolbar's Open and Open Reference buttons are enabled on the desktop and show the chooser.
        const toolbarOpen = findByName(window.header, "toolbarOpenReference")
        verify(toolbarOpen !== null)
        verify(toolbarOpen.enabled)
        driveChooser(window, function () { toolbarOpen.clicked() }, other)
        compare(Project.fileCount, 2)
    }
}
