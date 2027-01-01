// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.450: the Android root item (AndroidShell.qml, which MainActivity's QtQuickView loads) hosts the desktop shell.
// Desktop half of acceptance test 1: on a fresh profile the Item root shows the Welcome page, the 8 menus, the toolbar
// and the status bar, as the desktop window does (tst_main.qml, tst_welcome.qml). The emulator half (the APK shows the
// Welcome page) is the manual record docs/acceptance/wi/WI-A.450.md.

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "AndroidShell"
    when: windowShown

    // QtQuickView's QQuickView plays this window's part on Android. The shell is created inside it, not under the
    // TestCase and reparented, so that its popups use this window's overlay from the start.
    Window {
        id: host

        width: 1280
        height: 800
        visible: true
    }

    // A popup over the middle of the window, where the Picture panel sits (WI-A.400 popup rule).
    Component {
        id: popupComponent

        Popup {
            x: 400
            y: 300
            width: 200
            height: 150
        }
    }

    // A tooltip (a Popup too) whose position the test sets (WI-A.454, §11.5.5 item 3).
    Component {
        id: toolTipComponent

        ToolTip {
            text: "tip"
            delay: 0
            timeout: -1
        }
    }

    Component {
        id: shellComponent

        AndroidShell {
            width: 1280
            height: 800
            insetsKnown: true // MainActivity's first insets
        }
    }

    // These cases check the panel layout of the compact classes (§11.5.2); the player layout below 1200 dp, the
    // default, is tst_player_shell.qml's (WI-A.460).
    function init() {
        Project.closeAll()
        Settings.setValue("android", "layout", "panels")
    }

    function cleanup() {
        Settings.setValue("android", "layout", "player")
    }

    function visibleOnScreen(item) {
        return item !== null && item.visible && item.width > 0 && item.height > 0
    }

    // Every dock placeholder carries a WelcomePage that only the Picture panel shows, so findChild's first match may be
    // a hidden one: walk the visual tree for one that is on screen.
    function findShown(item, objectName) {
        if (item === null)
            return null
        if (item.objectName === objectName && visibleOnScreen(item))
            return item
        for (const kid of Array.from(item.children ?? [])) {
            const found = findShown(kid, objectName)
            if (found !== null)
                return found
        }
        return null
    }

    function createShell(properties) {
        const shell = createTemporaryObject(shellComponent, host.contentItem, properties || {})
        verify(shell !== null)
        // AndroidShell is an Item, not a Window: QtQuickView accepts nothing else.
        verify(shell instanceof Item)
        return shell
    }

    function test_welcomePageShows() {
        const shell = createShell()
        tryVerify(function () { return findShown(shell, "welcomePage") !== null })
        compare(findChild(shell, "statusFile").text, "No file open")
    }

    function test_menusToolBarAndStatusBar() {
        const shell = createShell()
        const menuBar = findChild(shell, "menuBar")
        verify(menuBar !== null)
        const titles = ["File", "Edit", "View", "Overlays", "Navigate", "Analysis", "Compare", "Help"]
        compare(menuBar.count, 8)
        for (let i = 0; i < titles.length; ++i)
            compare(menuBar.menuAt(i).title, titles[i])
        tryVerify(function () { return visibleOnScreen(findChild(shell, "toolBar")) })
        compare(shell.footer.objectName, "statusBar")
        verify(visibleOnScreen(shell.footer))
    }

    // #1524: the shell is an Item in a plain window, so its menus don't inherit the shell's font.pixelSize; they take
    // the application font, which main() sets to OvtStyle.fontSize. Without it the View menu's text came out about
    // three times too large on an emulator phone image and ran over the shortcuts.
    function test_menuTextUsesTheAppFontSize() {
        compare(Platform.fontPixelSize, OvtStyle.fontSize)
        const shell = createShell()
        const view = findChild(shell, "menuBar").menuAt(2)
        compare(view.title, "View")
        view.open()
        tryVerify(function () { return view.opened })
        try {
            compare(view.font.pixelSize, OvtStyle.fontSize)
            let labels = 0
            for (let i = 0; i < view.count; ++i) {
                const item = view.itemAt(i)
                if (!item || !item.text)
                    continue
                compare(item.font.pixelSize, OvtStyle.fontSize, item.text)
                labels += 1
            }
            verify(labels > 5, "menu items checked: " + labels)
        } finally {
            view.close()
        }
    }

    // The toolbar's Jobs indicator opens the shell's Jobs popover below the toolbar, as on the desktop.
    function test_jobsPopover() {
        const shell = createShell()
        const popover = shell.shellItem.jobsPopoverItem
        verify(!popover.opened)
        findChild(shell, "jobsButton").clicked()
        tryVerify(function () { return popover.opened })
        verify(popover.parent.Window.window === host)
        const toolBarBottom = shell.header.mapToItem(popover.parent, 0, shell.header.height).y
        verify(popover.y >= toolBarBottom, "popover y " + popover.y + " above the toolbar bottom " + toolBarBottom)
        popover.close()
    }

    // WI-A.451: MainActivity.onConfigurationChanged sets `configurationWidthDp` on the root (QtQuickView.setProperty)
    // on every resize; that width becomes Platform.widthDp, which the shell's breakpoint layouts follow. The shell
    // is put into its compact (Android) mode so that the class switches as it does in the APK.
    function test_configurationWidthDrivesTheLayout() {
        const shell = createShell()
        shell.shellItem.compactEnabled = true
        try {
            for (const [width, layout] of [[1300, "three"], [900, "two"], [700, "vertical"], [1300, "three"]]) {
                shell.configurationWidthDp = width
                compare(Platform.widthDp, width)
                compare(shell.shellItem.layoutClass, layout)
            }
            // 0 is "no change pushed yet" and leaves the width alone.
            shell.configurationWidthDp = 0
            compare(Platform.widthDp, 1300)
        } finally {
            Platform.widthDp = 1280
        }
    }

    // WI-A.400 AT1, desktop half: the report follows the picture area and a resize, and hides the sibling under a
    // popup. The emulator half is HdrSurfaceGeometryTest.
    function expectedGeometry(shell) {
        const panel = shell.picturePanel()
        verify(panel !== null, "the Picture panel exists")
        const area = panel.pictureArea
        const dpr = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
        const p = area.mapToItem(null, 0, 0)
        const x = Math.round(p.x * dpr)
        const y = Math.round(p.y * dpr)
        return [x, y, Math.round((p.x + area.width) * dpr) - x, Math.round((p.y + area.height) * dpr) - y]
    }

    function reported(shell) {
        return shell.pictureGeometry.split(",").map(Number)
    }

    function test_pictureSurfaceFollowsThePanel() {
        const shell = createShell()
        const spy = createTemporaryObject(signalSpyComponent, testCase, {"target": shell})
        tryVerify(function () { return shell.pictureGeometry !== "" && reported(shell)[4] === 1 },
                  5000, "the sibling is reported visible")
        verify(spy.count > 0)
        compare(spy.signalArguments[spy.count - 1][0], shell.pictureGeometry)
        let r = reported(shell)
        compare(r.slice(0, 4), expectedGeometry(shell))
        verify(r[2] > 0 && r[3] > 0)
        // The area lies inside the window.
        verify(r[0] >= 0 && r[1] >= 0 && r[0] + r[2] <= shell.width && r[1] + r[3] <= shell.height)

        // A narrower root moves or shrinks the panel; the report follows.
        const before = shell.pictureGeometry
        shell.width = 1000
        tryVerify(function () { return shell.pictureGeometry !== before }, 5000, "a new geometry after the resize")
        tryVerify(function () {
            const now = reported(shell)
            return JSON.stringify(now.slice(0, 4)) === JSON.stringify(expectedGeometry(shell))
        }, 5000, "the reported rect equals the panel's")
        verify(reported(shell)[0] + reported(shell)[2] <= 1000)
        shell.width = 1280
    }

    // #1713: until MainActivity's first insets reach the root, its layout is not final, so the sibling stays hidden.
    function test_siblingStaysHiddenUntilTheInsetsAreKnown() {
        const shell = createShell({"insetsKnown": false})
        wait(200)
        verify(shell.pictureGeometry === "" || reported(shell)[4] === 0, "hidden before the insets")
        shell.insetTop = 24
        shell.insetsKnown = true
        tryVerify(function () { return shell.pictureGeometry !== "" && reported(shell)[4] === 1 },
                  5000, "visible once the insets are known")
        compare(reported(shell).slice(0, 4), expectedGeometry(shell))
        shell.insetTop = 0
    }

    // #1713: with zero insets (Chromebook, freeform, immersive) only the flag flips, and that alone shows the sibling.
    function test_siblingShowsWhenOnlyTheFlagFlips() {
        const shell = createShell({"insetsKnown": false})
        wait(200)
        verify(shell.pictureGeometry === "" || reported(shell)[4] === 0, "hidden before the insets")
        shell.insetsKnown = true
        tryVerify(function () { return shell.pictureGeometry !== "" && reported(shell)[4] === 1 },
                  5000, "visible with zero insets once the flag flips")
        compare(reported(shell).slice(0, 4), expectedGeometry(shell))
    }

    // Dragging the splitter on the picture's right edge resizes the picture area, and the report follows each move.
    function test_splitterDragMovesThePictureSurface() {
        const shell = createShell()
        tryVerify(function () { return shell.pictureGeometry !== "" && reported(shell)[4] === 1 },
                  5000, "the sibling is reported visible")
        const r = reported(shell)
        // The handle sits beyond the group's 1-unit border: DockWorkspace.handleSize wide (6 here, 12 on Android).
        const x = r[0] + r[2] + 1 + shell.shellItem.dockWorkspace.handleSize / 2
        const y = r[1] + r[3] / 2
        const spy = createTemporaryObject(signalSpyComponent, testCase, {"target": shell})
        mousePress(host.contentItem, x, y)
        for (let i = 1; i <= 12; ++i) {
            mouseMove(host.contentItem, x - 10 * i, y)
            wait(20)
        }
        mouseRelease(host.contentItem, x - 120, y)
        tryVerify(function () { return reported(shell)[2] < r[2] - 60 }, 5000,
                  "the picture area narrowed: " + shell.pictureGeometry + " from " + r)
        verify(spy.count >= 2, "one report per move, got " + spy.count)
        compare(reported(shell).slice(0, 4), expectedGeometry(shell))
    }

    function test_popupOverThePictureHidesTheSibling() {
        const shell = createShell()
        tryVerify(function () { return shell.pictureGeometry !== "" && reported(shell)[4] === 1 },
                  5000, "the sibling is reported visible")
        const r = reported(shell)
        const popup = createTemporaryObject(popupComponent, shell, {
            "x": r[0] + r[2] / 4, "y": r[1] + r[3] / 4, "width": r[2] / 2, "height": r[3] / 2
        })
        popup.open()
        tryVerify(function () { return reported(shell)[4] === 0 }, 5000, "hidden while the popup is open")
        compare(reported(shell).slice(0, 4), r.slice(0, 4))  // the rect is kept for when it shows again
        popup.close()
        tryVerify(function () { return reported(shell)[4] === 1 }, 5000, "shown again after the popup closed")
    }

    // WI-A.454 (§11.5.5 item 3): on Android any popup hides the sibling, also one away from the picture. This replaces
    // WI-A.400's desktop overlap rule, which kept the sibling for a popup that did not overlap it.
    function test_anyPopupHidesTheSibling() {
        const shell = createShell()
        tryVerify(function () { return shell.pictureGeometry !== "" && reported(shell)[4] === 1 },
                  5000, "the sibling is reported visible")
        const r = reported(shell)
        const popup = createTemporaryObject(popupComponent, shell, {"x": 0, "y": 0, "width": 8, "height": 8})
        popup.open()
        const corner = popup.contentItem.parent.mapToItem(null, 0, 0)
        verify(corner.x + 8 < r[0] || corner.y + 8 < r[1], "the popup is away from the picture")
        tryVerify(function () { return reported(shell)[4] === 0 }, 5000, "hidden while a popup elsewhere is open")
        popup.close()
        tryVerify(function () { return reported(shell)[4] === 1 }, 5000, "shown again after the popup closed")
    }

    // §11.5.5 item 3: a tooltip away from the picture keeps the sibling (no brightness flicker on hover); one
    // over the picture hides it like any popup.
    function test_toolTipHidesTheSiblingOnlyOverThePicture() {
        const shell = createShell()
        tryVerify(function () { return shell.pictureGeometry !== "" && reported(shell)[4] === 1 },
                  5000, "the sibling is reported visible")
        const r = reported(shell)
        const dpr = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
        const away = createTemporaryObject(toolTipComponent, shell, {"x": 0, "y": 0})
        away.open()
        tryVerify(function () { return away.opened }, 5000, "the tooltip is shown")
        const tip = away.contentItem.parent.mapToItem(null, 0, 0)
        verify(tip.y + away.height < r[1] / dpr, "the tooltip is above the picture")
        wait(100)  // a few frames: the report is checked on every frame
        compare(reported(shell)[4], 1, "a tooltip away from the picture keeps the sibling")
        away.close()

        const over = createTemporaryObject(toolTipComponent, shell, {
            "x": r[0] / dpr + r[2] / dpr / 2, "y": r[1] / dpr + r[3] / dpr / 2
        })
        over.open()
        tryVerify(function () { return reported(shell)[4] === 0 }, 5000, "hidden while a tooltip is over the picture")
        over.close()
        tryVerify(function () { return reported(shell)[4] === 1 }, 5000, "shown again after the tooltip closed")
    }

    Component {
        id: signalSpyComponent

        SignalSpy {
            signalName: "pictureSurfaceChanged"
        }
    }

    // WI-A.453d (§11.5.1 Back, #1252): backConsumable follows open popups and the drawer, and handleBack() closes the
    // topmost popup (a popover before the menu under it), else the drawer; MainActivity's callback follows the reports.
    SignalSpy {
        id: backSpy

        signalName: "backConsumableReported"
    }

    // WI-A.453d, from the Fold: the Back gesture's first touch reaches Qt and is then cancelled, so a popup must not
    // close on that press; a tap outside still closes it, on the release.
    function test_popupsCloseOnTheReleaseOutside() {
        const shell = createShell()
        const menu = findChild(shell, "toolOverflowMenu")
        verify(menu !== null)
        menu.open()
        tryVerify(() => menu.opened)
        tryVerify(() => (menu.closePolicy & Popup.CloseOnReleaseOutside) !== 0)
        verify((menu.closePolicy & Popup.CloseOnPressOutside) === 0)
        verify((menu.closePolicy & Popup.CloseOnEscape) !== 0)
        mousePress(host.contentItem, 5, host.height - 5)
        wait(50)
        verify(menu.opened, "a press outside alone leaves the menu open")
        mouseRelease(host.contentItem, 5, host.height - 5)
        tryVerify(() => !menu.opened)
    }

    // #1884 (Pixel Fold): the idle Jobs popup shows its "No jobs" line whole, and Escape and Back close it, as a second
    // tap on Jobs does; the shell's Back route then has nothing left to consume, so a further Back goes to the system.
    function test_jobsPopupShowsNoJobsAndClosesOnEscapeAndBack() {
        const touchWas = OvtStyle.touch
        OvtStyle.touch = true  // the device's chrome sizes
        try {
            const shell = createShell()
            const button = findChild(shell, "jobsButton")
            tryVerify(() => button.visible && button.width > 0)
            const jobs = shell.shellItem.jobsPopoverItem
            host.requestActivate()  // the key window, as the device's is after a tap
            tryVerify(() => host.active)
            JobsModel.cancelAll()  // earlier tests' jobs: the idle popup is the one that was cut
            tryVerify(() => JobsModel.activeCount === 0)
            JobsModel.clearFinished()
            // Escape (a hardware keyboard, adb's KEYCODE_ESCAPE), then the system Back that MainActivity's callback sends
            // while the popup is open. A Key_Back reaching Qt closes a focused popup only in Android builds of Qt.
            for (const how of ["Escape", "Back"]) {
                mouseClick(button)
                tryVerify(() => jobs.opened)
                const empty = findChild(jobs.contentItem, "jobsEmpty")
                compare(JobsModel.rowCount(), 0)
                tryVerify(() => empty.visible, 2000, "\"No jobs\" shows")
                verify(empty.height >= empty.implicitHeight - 0.5, "\"No jobs\" at its full height")
                // Whole inside the popup and inside every clipping item on the way (the list clips its rows).
                for (let item = empty.parent; item; item = item.parent) {
                    const r = empty.mapToItem(item, 0, 0)
                    if (item.clip || item === jobs.contentItem)
                        verify(r.y >= -0.5 && r.y + empty.height <= item.height + 0.5,
                               "\"No jobs\" whole in " + item + ": y " + r.y + ", height " + item.height)
                    if (item === jobs.contentItem)
                        break
                }
                tryVerify(() => shell.backConsumable)
                if (how === "Escape") {
                    tryVerify(() => jobs.activeFocus, 2000, "the Jobs popup has the key focus")
                    verify(testSetup.keyClickIn(host, Qt.Key_Escape))
                } else {
                    shell.backRequests += 1  // what MainActivity writes
                }
                tryVerify(() => !jobs.visible, 2000, how + " closes the Jobs popup")
                tryVerify(() => !shell.backConsumable)
            }
        } finally {
            OvtStyle.touch = touchWas
        }
    }

    function test_backClosesTheTopmostPopupThenTheDrawer() {
        const shell = createShell()
        backSpy.target = shell
        backSpy.clear()
        verify(!shell.backConsumable)
        verify(!shell.handleBack())
        // A popover (the shell's dialogs find no window in this test host, see tst_a11y).
        const jobs = shell.shellItem.jobsPopoverItem
        shell.shellItem.toggleJobs()
        tryVerify(() => jobs.opened)
        tryVerify(() => shell.backConsumable)
        compare(backSpy.signalArguments[backSpy.count - 1][0], true)
        shell.backRequests += 1  // what MainActivity writes
        tryVerify(() => !jobs.opened)
        tryVerify(() => !shell.backConsumable)
        compare(backSpy.signalArguments[backSpy.count - 1][0], false)
        // A popover over a menu: Back closes the popover first, then the menu.
        const menu = findChild(shell, "toolOverflowMenu")
        verify(menu !== null, "the toolbar's overflow menu")
        menu.open()
        tryVerify(() => menu.opened)
        tryVerify(() => shell.backConsumable)
        shell.shellItem.toggleJobs()
        tryVerify(() => jobs.opened)
        verify(shell.handleBack())
        tryVerify(() => !jobs.opened)
        verify(menu.opened, "the menu under the popover stays open")
        verify(shell.handleBack())
        tryVerify(() => !menu.opened)
        tryVerify(() => !shell.backConsumable)
        // The drawer of the two-pane layout.
        shell.shellItem.compactEnabled = true
        try {
            shell.configurationWidthDp = 900
            shell.shellItem.dockWorkspace.drawerOpen = true
            tryVerify(() => shell.backConsumable)
            verify(shell.handleBack())
            verify(!shell.shellItem.dockWorkspace.drawerOpen)
            tryVerify(() => !shell.backConsumable)
        } finally {
            Platform.widthDp = 1280
        }
    }

    // WI-A.452b: MainActivity hands every document it opened to the shell by URI, and the Storage Access Framework
    // recent list to the Welcome page; File ▸ Open…, a recent entry and the export action go back to it.
    SignalSpy {
        id: openSpy

        signalName: "openRequested"
    }
    SignalSpy {
        id: recentSpy

        signalName: "recentOpenRequested"
    }
    SignalSpy {
        id: exportSpy

        signalName: "exportRequested"
    }

    function test_documentsFromKotlinReachTheProject() {
        const shell = createShell()
        const uri = "content://com.android.providers.media.documents/document/video%3A1000"
        shell.openedDocument = JSON.stringify({"uri": uri, "name": "syn_h265_gop60_1080p.mp4", "seq": 1})
        compare(Project.fileCount, 1)
        compare(Project.files[0].path, uri)
        compare(Project.files[0].name, "syn_h265_gop60_1080p.mp4")
        tryCompare(findChild(shell, "statusFile"), "text", "syn_h265_gop60_1080p.mp4", 2000,
                   "status bar: " + findChild(shell, "statusFile").text)
        // WI-A.452c: this document cannot be read here, so it never gets a session, and Container as JSON… stays
        // disabled with its reason shown: no picker, so no empty document is created for an export that cannot run.
        exportSpy.target = shell
        exportSpy.clear()
        const actions = shell.shellItem.actions
        verify(!actions.isEnabled("file.export.containerJson"))
        compare(actions.disabledReason("file.export.containerJson"), "No indexed stream is open.")
        actions.trigger("file.export.containerJson")
        compare(exportSpy.count, 0)
        compare(actions.statusNote, "No indexed stream is open.")
    }

    // WI-A.452c: with a real file open, the suggested name comes from the file and the picked document gets the
    // container tree JSON. The shell must bind ExportActions itself (Main.qml does on the desktop): unbound, there
    // was no session, the name was "ovt_container.json" and the export left the document empty (Mini run, #1322).
    // Here the picked document is a local file; the content:// write descriptor is the Catch2 case in
    // test_export_actions.cpp and SafFlowsTest.
    function test_containerJsonExportOfAnOpenFile() {
        const shell = createShell()
        exportSpy.target = shell
        exportSpy.clear()
        const clip = Qt.resolvedUrl("../../../core/tests/data/container_stream/h264.mp4").toString().replace("file://", "")
        shell.openedDocument = JSON.stringify({"uri": clip, "name": "h264.mp4", "seq": 1})
        tryVerify(function () { return StreamSessions.activeIndex !== null }, 10000, StreamSessions.trackText)
        const actions = shell.shellItem.actions
        // Disabled while the file is being indexed (with its reason), enabled once its session is ready.
        tryVerify(function () { return actions.isEnabled("file.export.containerJson") }, 10000)
        compare(actions.disabledReason("file.export.containerJson"), "")
        actions.trigger("file.export.containerJson")
        compare(exportSpy.count, 1)
        compare(exportSpy.signalArguments[0][0], "h264_container.json")
        const out = testSetup.scratchPath("h264_container.json")
        shell.exportTarget = JSON.stringify({"uri": out, "name": "h264_container.json", "seq": 2})
        tryVerify(function () { return actions.statusNote.indexOf("Exported") >= 0 }, 10000, "note: " + actions.statusNote)
        // The status bar shows the note (the Mini saw none 1 s and 7 s after SAVE on the emulator: #1962).
        compare(findChild(shell, "statusNote").text, actions.statusNote)
        verify(findChild(shell, "statusNote").visible)
        const text = testSetup.readTextFile(out)
        verify(text.length > 100 && text.charAt(0) === "{", "container JSON: " + text.substring(0, 80))
        // A picked document the app cannot write to (on the desktop there is no ContentFds): the note says it failed.
        shell.exportTarget = JSON.stringify({"uri": "content://org.example.documents/document/1", "name": "c.json", "seq": 3})
        tryVerify(function () { return actions.statusNote.indexOf("ailed") >= 0 }, 3000, "note: " + actions.statusNote)
    }

    function test_recentListAndRequestsGoBackToKotlin() {
        const shell = createShell()
        openSpy.target = shell
        openSpy.clear()
        recentSpy.target = shell
        recentSpy.clear()
        const uri = "content://com.android.externalstorage.documents/document/primary%3AMovies%2Fa.mp4"
        shell.recentDocuments = JSON.stringify([{"uri": uri, "name": "a.mp4", "codec": "isobmff",
                                                 "lastOpened": 1700000000000}])
        const actions = shell.shellItem.actions
        // AT1: the Welcome page lists the Kotlin list (not the desktop singleton), without pin or remove.
        compare(actions.platformRecents.length, 1)
        const row = findShown(shell, "recentOpen_0")
        verify(row !== null)
        compare(row.Accessible.name, "a.mp4")
        let welcome = row
        while (welcome !== null && welcome.objectName !== "welcomePage")
            welcome = welcome.parent
        verify(welcome !== null)
        verify(welcome.platformRecent)
        verify(!findShown(shell, "recentPin_0"))
        verify(!findShown(shell, "welcomeDropZone"))
        // AT2: File ▸ Open… runs the Kotlin picker.
        verify(actions.isEnabled("file.open"))
        verify(!actions.isEnabled("file.export.containerJson"))  // nothing open yet
        actions.trigger("file.open")
        compare(openSpy.count, 1)
        // AT1: the Welcome page's recent row asks Kotlin to reopen the entry (persisted grant, list order).
        row.clicked()
        compare(recentSpy.count, 1)
        compare(recentSpy.signalArguments[0][0], uri)
        compare(Project.fileCount, 0)
    }

    // The Qt view covers the whole window (Qt 6.8 maps touches wrongly in a view off the window's origin, see
    // MainActivity.keepInsideSystemBars); MainActivity hands the system-bar insets to the root in dp, which keeps the
    // menu bar, toolbar, content and status bar out of them.
    function test_insetsKeepTheChromeOutOfTheSystemBars() {
        const shell = createShell()
        try {
            shell.insetTop = 42
            shell.insetBottom = 32
            shell.insetLeft = 10
            shell.insetRight = 6
            waitForRendering(shell)
            const menuBar = findChild(shell, "menuBar")
            const toolBar = findChild(shell, "toolBar")
            compare(menuBar.mapToItem(shell, 0, 0).y, 42)
            compare(menuBar.mapToItem(shell, 0, 0).x, 10)
            compare(menuBar.mapToItem(shell, menuBar.width, 0).x, shell.width - 6)
            verify(toolBar.mapToItem(shell, 0, 0).y >= 42 + menuBar.height)
            compare(toolBar.mapToItem(shell, 0, 0).x, 10)
            const footer = shell.footer
            compare(footer.y + footer.height, shell.height)
            verify(footer.bottomPadding >= 32)
            verify(footer.leftPadding >= 10)
            verify(footer.rightPadding >= 6)
            const content = shell.shellItem.mapToItem(shell, 0, 0)
            verify(content.x >= 10)
            verify(content.x + shell.shellItem.width <= shell.width - 6)
        } finally {
            shell.insetTop = 0
            shell.insetBottom = 0
            shell.insetLeft = 0
            shell.insetRight = 0
        }
    }

    // #1616: a phone in landscape (2400 x 1080 px at 420 dpi, 914 x 411 dp). The toolbar, both first-run banners, the
    // compact bar and the 120 dp timeline strip filled the height and the Picture came out at -131 px. The banners now
    // take at most a quarter of the shell and scroll, the privacy notice stays whole and dismissible, and the strip
    // gives way so the Picture keeps its minimum height.
    function createPhone(width, height) {
        const shell = createTemporaryObject(shellComponent, host.contentItem, {"width": width, "height": height})
        verify(shell !== null)
        // The 48 dp touch targets of the device (§11.5.4), so the chrome is as tall as on the phone.
        OvtStyle.touch = true
        shell.shellItem.compactEnabled = true
        shell.insetTop = 24
        shell.insetBottom = 16
        findChild(shell, "firstRunBanners").androidPlatform = true
        shell.configurationWidthDp = width
        return shell
    }

    function resetPhone(shell, privacyWas) {
        OvtStyle.touch = Qt.platform.os === "android"
        Platform.widthDp = 1280
        shell.insetTop = 0
        shell.insetBottom = 0
        Settings.setValue("privacy", "first_run_banner_dismissed", privacyWas)
        Settings.setValue("privacy", "android_banner_dismissed", false)
    }

    // The item lies whole inside the visible part of the banner column.
    function wholeInBanners(banners, item) {
        const top = item.mapToItem(banners, 0, 0).y
        return item.visible && top >= -0.5 && top + item.height <= banners.height + 0.5
    }

    // #1872: with the "System" theme the shell follows the night mode MainActivity reports (`systemNight`), not
    // Qt's palette, which stays light in an embedded QtQuickView. The Light and Dark settings win over it, and without
    // a report the palette decides, as on the desktop.
    function test_systemThemeFollowsTheReportedNightMode() {
        const themeWas = Settings.theme
        const shell = createShell()
        try {
            Settings.theme = "system"
            const paletteDark = OvtStyle.systemPalette.window.hslLightness < 0.5
            shell.systemNight = true
            compare(OvtStyle.dark, true)
            compare(shell.darkTheme, true)
            // The shared ToolTip of `ToolTip.text` follows too (a popup takes the window's palette otherwise).
            compare(shell.ToolTip.toolTip.palette.toolTipBase, OvtStyle.panel)
            compare(shell.ToolTip.toolTip.palette.toolTipText, OvtStyle.text)
            shell.systemNight = false
            compare(OvtStyle.dark, false)
            Settings.theme = "dark"
            compare(OvtStyle.dark, true)
            Settings.theme = "light"
            shell.systemNight = true
            compare(OvtStyle.dark, false)
            Settings.theme = "system"
            shell.systemNight = undefined
            compare(OvtStyle.dark, paletteDark)
        } finally {
            shell.systemNight = undefined
            Settings.theme = themeWas
        }
    }

    // #1567: the debug handle (DebugInfoOverlay, debuggable builds) sits `debugHandleLift` dp above the bottom inset:
    // clear of the status bar everywhere, and of the bottom navigation in the single-pane layout, where it covered the
    // More tab on the folded Fold. The bottom inset itself is not part of the lift (MainActivity adds it).
    function test_debugHandleLiftClearsTheBottomChrome() {
        const privacyWas = Settings.value("privacy", "first_run_banner_dismissed", false)
        const shell = createPhone(411, 900)
        try {
            Platform.widthDp = 411
            tryCompare(shell.shellItem, "layoutClass", "single")
            const nav = findChild(shell, "bottomNav")
            tryVerify(() => nav.visible && nav.height > 0)
            const footer = shell.footer
            tryCompare(shell, "debugHandleLift", footer.height - shell.insetBottom + nav.height)
            // The handle's bottom edge is at or above the navigation's top edge.
            tryVerify(() => Math.abs(shell.height - shell.insetBottom - shell.debugHandleLift
                                     - nav.mapToItem(shell, 0, 0).y) < 0.5, 2000,
                      "handle bottom " + (shell.height - shell.insetBottom - shell.debugHandleLift)
                      + " vs navigation top " + nav.mapToItem(shell, 0, 0).y)
            Platform.widthDp = 1280
            tryCompare(shell.shellItem, "layoutClass", "three")
            tryCompare(shell, "debugHandleLift", footer.height - shell.insetBottom)
        } finally {
            resetPhone(shell, privacyWas)
        }
    }

    function test_phoneLandscapeKeepsThePicture_data() {
        return [{"tag": "two-pane", "width": 914, "height": 411}, {"tag": "vertical", "width": 700, "height": 411}]
    }

    function test_phoneLandscapeKeepsThePicture(data) {
        const privacyWas = Settings.value("privacy", "first_run_banner_dismissed", false)
        Settings.setValue("privacy", "first_run_banner_dismissed", false)
        Settings.setValue("privacy", "android_banner_dismissed", false)
        const shell = createPhone(data.width, data.height)
        try {
            const banners = findChild(shell, "firstRunBanners")
            const ws = shell.shellItem.dockWorkspace
            const group = findChild(ws, "dockGroup_center")
            verify(findChild(shell, "androidBanner").visible)
            // Vertical also stacks the tabbed area (60 dp at least) below the strip, so in this short window the
            // Picture gets what the strip and the tabs leave.
            const pictureMin = () => data.tag === "vertical"
                ? Math.min(Math.max(ws.height * 0.5, ws.pictureMinHeight),
                           ws.height - 60 - 2 * ws.handleSize - ws.stripHeight)
                : ws.pictureMinHeight
            tryVerify(() => group.height >= pictureMin() - 0.5, 2000,
                      "Picture area " + group.height + " px in a " + ws.height + " px workspace")
            verify(visibleOnScreen(ws.panelItem("timeline")))
            verify(ws.panelItem("picture").height > 0)
            // A quarter of the shell at most, but the privacy notice fits whole, with its Dismiss button.
            // (+1: the layout rounds the height to whole pixels.)
            verify(banners.height <= Math.max(shell.shellItem.height * 0.25, banners.firstBannerHeight) + 1,
                   "banners " + banners.height + " of " + shell.shellItem.height)
            verify(banners.scrolls)
            verify(wholeInBanners(banners, findChild(shell, "privacyBanner")))
            verify(wholeInBanners(banners, findChild(shell, "privacyBannerDismiss")))
            // The Android banner scrolls into view, whole, with its own Dismiss button.
            const flick = banners.flickable
            flick.contentY = flick.contentHeight - flick.height
            verify(wholeInBanners(banners, findChild(shell, "androidBannerDismiss")))
            flick.contentY = 0
            mouseClick(findChild(shell, "privacyBannerDismiss"))
            verify(!findChild(shell, "privacyBanner").visible)
            // The Android banner moves up and now shows whole.
            tryVerify(() => wholeInBanners(banners, findChild(shell, "androidBanner")))
            verify(!banners.scrolls)
            tryVerify(() => group.height >= pictureMin() - 0.5)
        } finally {
            resetPhone(shell, privacyWas)
        }
    }

    // Shorter still (a phone in landscape with a large font, or split screen): the strip stops at one 48 dp touch row,
    // because the Timeline stays visible in every class (FR-AND-008), and the Picture keeps what is left.
    function test_shortWindowKeepsTheTimelineStripVisible() {
        const privacyWas = Settings.value("privacy", "first_run_banner_dismissed", false)
        Settings.setValue("privacy", "first_run_banner_dismissed", false)
        const shell = createPhone(914, 260)
        try {
            const ws = shell.shellItem.dockWorkspace
            const strip = findChild(ws, "dockArea_bottom")
            const group = findChild(ws, "dockGroup_center")
            tryVerify(() => ws.stripHeight === ws.stripMinHeight, 2000, "workspace " + ws.height + " px")
            tryVerify(() => visibleOnScreen(ws.panelItem("timeline")) && Math.abs(strip.height - ws.stripMinHeight) < 1)
            tryVerify(() => group.height >= ws.height - ws.handleSize - ws.stripMinHeight - 1)
            verify(group.height > 0)
            // Room again (taller window): the strip grows back to its 120 dp.
            shell.height = 600
            tryVerify(() => Math.abs(strip.height - ws.stripNominalHeight) < 1)
            tryVerify(() => group.height >= ws.pictureMinHeight)
        } finally {
            resetPhone(shell, privacyWas)
        }
    }

    // #1616, the emulator run of the first fix: with a file open the Picture panel's own tab header, its two header rows
    // and its status strip used the whole Picture area, and the frame's rect came out -73 px high. On a short window the
    // compact bar is now a rail beside the workspace, a Picture alone in its group has no tab header, its header keeps
    // one row, and the strip gives way until the frame itself has 96 dp. Nothing goes out of reach.
    // 411 dp is the phone: the frame gets its 96 dp and the strip what is left. At 330 dp there is less room than that:
    // the strip stops at its 48 dp floor and the frame still gets the rest. (The Picture's read-out strip left the panel
    // in WI-1.474, so its chrome is about 21 dp lower: 360 dp now gives the frame its 96 dp too, and the floor binds
    // from 330 dp.)
    function test_phoneLandscapeShowsTheFrame_data() {
        return [{"tag": "914x411", "height": 411, "full": true}, {"tag": "914x360", "height": 360, "full": true},
                {"tag": "914x330", "height": 330, "full": false}]
    }

    function test_phoneLandscapeShowsTheFrame(data) {
        const privacyWas = Settings.value("privacy", "first_run_banner_dismissed", false)
        Settings.setValue("privacy", "first_run_banner_dismissed", true)
        Settings.setValue("privacy", "android_banner_dismissed", true)
        const shell = createPhone(914, data.height)
        try {
            Project.openFile(Qt.resolvedUrl("tst_android_shell.qml"))
            const app = shell.shellItem
            const ws = app.dockWorkspace
            verify(app.shortWindow)
            const picture = ws.panelItem("picture")
            const frame = findChild(picture, "pictureInput")
            verify(frame !== null)
            const frameRect = () => frame.mapToItem(ws, 0, 0, frame.width, frame.height)
            const center = findChild(ws, "dockGroup_center")
            const expected = () => data.full ? ws.frameMinHeight
                                             : ws.height - ws.handleSize - ws.stripMinHeight - center.chromeHeight
            tryVerify(() => visibleOnScreen(frame) && frame.height >= expected() - 1, 2000)
            verify(frame.height > 48, "frame " + JSON.stringify(frameRect()) + " in a " + ws.height + " px workspace")
            if (!data.full)
                compare(ws.stripHeight, ws.stripMinHeight)
            // The whole frame lies inside the workspace, above the Timeline strip.
            const r = frameRect()
            const strip = findChild(ws, "dockArea_bottom")
            verify(r.y >= 0 && r.y + r.height <= strip.mapToItem(ws, 0, 0).y + 0.5, JSON.stringify(r))
            verify(visibleOnScreen(ws.panelItem("timeline")) && strip.height >= ws.stripMinHeight - 0.5)
            // The rail: the drawer and Menu buttons beside the workspace, both whole and inside the window.
            const bar = findChild(shell, "compactBar")
            compare(bar.width, 56)
            verify(bar.mapToItem(app, 0, 0).x + bar.width <= ws.mapToItem(app, 0, 0).x + 0.5)
            for (const name of ["drawerButton", "menuButton"]) {
                const button = findChild(bar, name)
                const at = button.mapToItem(bar, 0, 0)
                verify(visibleOnScreen(button) && at.y + button.height <= bar.height && at.x >= 0
                       && at.x + button.width <= bar.width, name)
            }
            // No tab header over the lone Picture; its header keeps one row with every control (the compare controls
            // scroll sideways).
            verify(!center.showTabBar)
            const header = findChild(picture, "pictureHeader")
            verify(!header.stacked)
            compare(header.height, header.rowHeight)
            verify(visibleOnScreen(findChild(picture, "planeSelector")))
            verify(findChild(picture, "compareCombo").visible)
            // The Menu button still opens the menus.
            mouseClick(findChild(bar, "menuButton"))
            tryVerify(() => bar.parent.mainMenu !== null && bar.parent.mainMenu.opened)
            bar.parent.mainMenu.close()
        } finally {
            resetPhone(shell, privacyWas)
        }
    }

    // CI #1728: the emulator, a 320 dp tall phone turned to landscape (640 x 320 dp, the vertical class), with both
    // banners and a file open. There is not room for the frame's 96 dp, the strip's row and the tabbed area's 60 dp:
    // the tabbed area gives way first, so the frame keeps what the strip leaves, and a late inset change (the status
    // bar) leaves it visible. Without the banners the tabbed area gets back what the frame does not need.
    function test_phoneLandscapeTabsGiveWayToTheFrame() {
        const privacyWas = Settings.value("privacy", "first_run_banner_dismissed", false)
        Settings.setValue("privacy", "first_run_banner_dismissed", false)
        Settings.setValue("privacy", "android_banner_dismissed", false)
        const shell = createPhone(640, 320)
        try {
            shell.insetTop = 0
            shell.insetBottom = 0
            Project.openFile(Qt.resolvedUrl("tst_android_shell.qml"))
            const app = shell.shellItem
            const ws = app.dockWorkspace
            compare(ws.layoutClass, "vertical")
            verify(app.shortWindow)
            const frame = findChild(ws.panelItem("picture"), "pictureInput")
            const center = findChild(ws, "dockGroup_center")
            const strip = findChild(ws, "dockArea_bottom")
            const tabs = findChild(ws, "dockArea_right")
            // What the frame gets: its 96 dp, or all that the handles, the strip's row and its own chrome leave.
            const expected = () => Math.min(ws.frameMinHeight,
                                            ws.height - 2 * ws.handleSize - ws.stripMinHeight - center.chromeHeight)
            for (const top of [0, 24, 0]) {
                shell.insetTop = top
                tryVerify(() => visibleOnScreen(frame) && frame.height >= expected() - 1, 2000,
                          "inset " + top + ": frame " + frame.height + " of " + expected() + " in a " + ws.height
                          + " px workspace, tabs " + tabs.height)
                verify(frame.height > 24, "frame " + frame.height)
                verify(visibleOnScreen(ws.panelItem("timeline")) && strip.height >= ws.stripMinHeight - 0.5)
                verify(tabs.height < 60)
            }
            // The banners dismissed: the frame gets the room first; the tabbed area what the frame and the strip leave.
            const before = frame.height
            Settings.setValue("privacy", "first_run_banner_dismissed", true)
            Settings.setValue("privacy", "android_banner_dismissed", true)
            tryVerify(() => frame.height > before && frame.height >= expected() - 1, 2000, "frame " + frame.height)
            tryVerify(() => Math.abs(tabs.height - ws.tabbedMinHeight) < 1, 2000,
                      "tabs " + tabs.height + " of " + ws.tabbedMinHeight + " in a " + ws.height + " px workspace")
            // A taller window (not short): the tabbed area keeps its 60 dp again.
            shell.height = 600
            tryVerify(() => !app.shortWindow && ws.tabbedMinHeight === 60 && tabs.height >= 60 - 0.5, 2000,
                      "tabs " + tabs.height)
        } finally {
            resetPhone(shell, privacyWas)
        }
    }
}
