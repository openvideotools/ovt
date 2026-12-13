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

    // WI-A.400 (chapter 11 §11.5.5 items 1 and 3), desktop half of acceptance test 1: the root reports the Picture
    // panel's picture area in window pixels, follows a resize, and hides the sibling while a popup overlaps it. The
    // emulator half (the SurfaceView follows within 1 px on every frame) is HdrSurfaceGeometryTest.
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
}
