// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.450: the Android root item (AndroidShell.qml, which MainActivity's QtQuickView loads) hosts the desktop shell.
// Desktop half of acceptance test 1: on a fresh profile the Item root shows the Welcome page, the 8 menus, the toolbar
// and the status bar, as the desktop window does (tst_main.qml, tst_welcome.qml). The emulator half (the APK shows the
// Welcome page) is the manual record docs/acceptance/wi/WI-A.450.md.

import QtQuick
import QtQuick.Controls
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

    Component {
        id: shellComponent

        AndroidShell {
            width: 1280
            height: 800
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

    function createShell() {
        const shell = createTemporaryObject(shellComponent, host.contentItem)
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
