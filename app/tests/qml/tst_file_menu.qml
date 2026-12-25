// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.454c (chapter 11 §11.2.3, FR-GUI-027), through the real main window with a real MP4: File ▸ Open… shows the
// file chooser, which is driven as a user would (file clicked, Open pressed), and opens the chosen file; the file lands in the recent list; File ▸ Open Recent lists it and opens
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

    // Acceptance tests of WI-1.454c (#1275): the real clip is an in-tree fixture of core/tests/data/container_stream.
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

    // Drives the chooser the way a person does: the action (or button) is triggered, the FileDialog shows, the file is
    // clicked in its list and Open is pressed. A missing QtQuick.Dialogs plugin fails here (the
    // dialog never shows), it does not skip.
    function driveChooser(window, trigger, url) {
        const chooser = window.fileChooserItem
        const text = url.toString()
        chooser.currentFolder = text.substring(0, text.lastIndexOf("/") + 1)
        trigger()
        tryVerify(function () { return chooser.visible })
        const fileName = text.substring(text.lastIndexOf("/") + 1)
        // Qt 6.4 puts Qt's Qt Quick file dialog in the window's overlay; from Qt 6.8 the dialog is a Popup.Window
        // (QQuickFileDialogImpl sets popupType Window) and the platform, offscreen included, has multiple windows, so
        // it shows in a QQuickPopupWindow of its own, which testSetup.popupWindowContent() reaches.
        const overlay = window.contentItem.parent
        let list = null
        tryVerify(function () {
            list = findByName(overlay, "fileDialogListView")
            const popup = testSetup.popupWindowContent()
            if (list === null && popup !== null)
                list = findByName(popup, "fileDialogListView")
            return list !== null
        }, 5000, "Qt's file dialog shows in the window's overlay or in a popup window")
        // The list is a ListView over a FolderListModel: wait for the folder listing to hold the file, then scroll it
        // into view. Only the rows in view (plus the cache buffer) have delegates, and the fixture folder has grown past
        // what fits: hevc.mp4 is row 14 of 18 (y 560..600 at 40 px rows), right at the edge of a 280 px list with its
        // 320 px cache, so on macOS its delegate was not created and the wait ran out (#1593).
        const folder = list.model
        let row = -1
        const listing = function () {
            const names = []
            for (let i = 0; i < folder.count; ++i)
                names.push(folder.get(i, "fileName"))
            return "status " + folder.status + ", " + folder.count + " entries: " + names.join(", ")
        }
        // The failure messages are built after the wait, so that they show what the list held when it ran out.
        for (let waited = 0; waited < 10000 && row < 0; waited += 50) {
            if (folder.status === 1) {  // FolderListModel.Ready
                for (let i = 0; i < folder.count; ++i) {
                    if (folder.get(i, "fileName") === fileName)
                        row = i
                }
            }
            if (row < 0)
                wait(50)
        }
        verify(row >= 0, fileName + " is not in the dialog's folder listing (" + listing() + ")")
        list.positionViewAtIndex(row, ListView.Contain)
        let delegate = null
        for (let waited = 0; waited < 5000; waited += 50) {
            delegate = list.itemAtIndex(row)
            if (delegate !== null && findByText(delegate, fileName, true) !== null)
                break
            delegate = null
            wait(50)
        }
        verify(delegate !== null, "no delegate shows " + fileName + " (row " + row + ") after scrolling to it; " + listing())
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

        // AT2: a relaunched shell (a fresh engine with its own Project and RecentFiles over the same config
        // directory) lists the file first in File ▸ Open Recent, and triggering it opens the file.
        const path = RecentFiles.entries[0].path
        // The shell is driven through testSetup: the test engine must not hold another engine's objects.
        verify(testSetup.launchShell())
        compare(testSetup.shellFileCount(), 0)
        compare(testSetup.shellRecentTitles().join("|"), "hevc.mp4||Clear Recent Files")
        testSetup.shellTrigger(actions.recentOpenPrefix + path)
        compare(testSetup.shellFileCount(), 1)
        testSetup.closeShell()

        // Open Recent in this shell opens it again (a second file asks "Open as"; here the first is closed first).
        Project.closeAll()
        compare(Project.fileCount, 0)
        actions.trigger(actions.recentOpenPrefix + path)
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

    // On Android the desktop submenu is off (#1273): it reads "No recent files" whatever RecentFiles holds, and its
    // entries cannot be triggered; Android's own list is WI-A.453c.
    function test_noDesktopRecentsOnAndroid() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        const actions = window.menuBar.actions
        RecentFiles.add("/media/a.mp4")
        compare(recentTitles(window).join("|"), "a.mp4||Clear Recent Files")
        actions.desktopRecents = false
        compare(recentTitles(window).join("|"), "No recent files")
        verify(!actions.isEnabled(actions.recentOpenPrefix + "/media/a.mp4"))
        verify(!actions.isEnabled("file.recent.clear"))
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

    // With an openHandler (the Android shell's document picker, WI-A.452b) File ▸ Open… is enabled and runs it; the
    // desktop chooser does not open.
    function test_openHandlerTakesFileOpen() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        const actions = window.menuBar.actions
        const chooser = window.fileChooserItem
        let calls = 0
        actions.openHandler = function () { ++calls }
        verify(actions.isEnabled("file.open"))
        actions.trigger("file.open")
        compare(calls, 1)
        wait(50)
        verify(!chooser.visible)
        actions.openHandler = null
    }
}
