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

    Component {
        id: shellComponent

        AndroidShell {
            width: 1280
            height: 800
            insetsKnown: true // MainActivity's first insets
        }
    }

    function init() {
        Project.closeAll()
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
        // AT3: with a document open, File ▸ Export ▸ Container as JSON… asks Kotlin for ACTION_CREATE_DOCUMENT.
        exportSpy.target = shell
        exportSpy.clear()
        const actions = shell.shellItem.actions
        verify(actions.isEnabled("file.export.containerJson"))
        actions.trigger("file.export.containerJson")
        compare(exportSpy.count, 1)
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
}
