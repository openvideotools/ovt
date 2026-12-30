// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.451 acceptance test 1, desktop half: the layouts by width of §11.5.2 switch live as `Platform.widthDp`
// changes, without losing state. `Platform.widthDp` is writable, so the test stands in for the Android Configuration
// (platform_android.cpp) by setting it; the shell is created with `compactEnabled` as the Android build has it. The
// emulator half is test_android_breakpoints.py and docs/acceptance/wi/WI-A.451.md.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "Breakpoints"
    when: windowShown

    Window {
        id: host

        width: 1300
        height: 800
        visible: true
    }

    Component {
        id: shellComponent

        AppShell {
            width: 1300
            height: 800
            compactEnabled: true
        }
    }

    // The Android root with its header and footer, for the window-fit case (WI-A.451b): the panel layout is chosen
    // by the setting, the player layout being the default below 1200 dp (WI-A.460).
    Component {
        id: androidShellComponent

        AndroidShell {
            width: 701
            height: 841
            insetsKnown: true
        }
    }

    function initTestCase() {
        testSetup.attachSelection()
    }

    function init() {
        Project.closeAll()
        Platform.widthDp = 1300
        Settings.setValue("android", "layout", "panels")
    }

    function cleanup() {
        Platform.widthDp = 1280
        Settings.setValue("android", "layout", "player")
    }

    function createShell() {
        const shell = createTemporaryObject(shellComponent, host.contentItem)
        verify(shell !== null)
        return shell
    }

    function shown(item) {
        return item !== null && item.visible && item.width > 0 && item.height > 0
    }

    function test_layoutClassTable() {
        compare(Platform.layoutClassForWidth(1920), "three")
        compare(Platform.layoutClassForWidth(1200), "three")
        compare(Platform.layoutClassForWidth(1199), "two")
        compare(Platform.layoutClassForWidth(840), "two")
        compare(Platform.layoutClassForWidth(839), "vertical")
        compare(Platform.layoutClassForWidth(600), "vertical")
        compare(Platform.layoutClassForWidth(599), "single")
        compare(Platform.layoutClassForWidth(320), "single")
    }

    // Where there is no Configuration (desktop), the window width given is the width.
    function test_refreshTakesTheWindowWidth() {
        Platform.refresh(700)
        compare(Platform.widthDp, 700)
        Platform.refresh(0)
        compare(Platform.widthDp, 700)
    }

    // The desktop never compacts: the same width on a desktop shell stays three-pane.
    function test_desktopStaysThreePane() {
        const shell = createTemporaryObject(shellComponent, host.contentItem, {"compactEnabled": false})
        Platform.widthDp = 700
        compare(shell.layoutClass, "three")
        verify(!shown(findChild(shell, "compactBar")))
    }

    // Acceptance test 1: 1300 -> 900 -> 700 dp.
    function test_resizeSwitchesLayoutsKeepingSelection() {
        const shell = createShell()
        const ws = shell.dockWorkspace
        const picture = ws.panelItem("picture")
        Selection.selectFrame(42, -1, "test")
        compare(Selection.frameDecodeIndex, 42)

        compare(shell.layoutClass, "three")
        verify(!ws.compact)
        verify(ws.dragEnabled)
        verify(!shown(findChild(shell, "compactBar")))
        compare(ws.splitRoot.orientation, Qt.Horizontal)

        Platform.widthDp = 900
        compare(shell.layoutClass, "two")
        verify(ws.compact)
        verify(!ws.dragEnabled)
        tryVerify(function () { return shown(findChild(shell, "compactBar")) })
        // A tablet-sized window is not short (#1616): the compact bar stays a bar above the workspace, and the
        // Picture keeps its tab header and its stacked header rule.
        verify(!shell.shortWindow)
        tryCompare(findChild(shell, "compactBar"), "width", shell.width)
        verify(findChild(shell, "dockGroup_center").showTabBar)
        verify(shown(findChild(shell, "drawerButton")))
        verify(!shown(findChild(shell, "bottomNav")))
        compare(Selection.frameDecodeIndex, 42)

        Platform.widthDp = 700
        compare(shell.layoutClass, "vertical")
        verify(ws.stacked)
        compare(ws.splitRoot.orientation, Qt.Vertical)
        compare(Selection.frameDecodeIndex, 42)
        // The picture panel and its state survive the switches: the same item, not a rebuilt one.
        verify(ws.panelItem("picture") === picture)

        // Back up: three-pane again, drag-and-drop on, the drawer closed.
        ws.drawerOpen = true
        Platform.widthDp = 1300
        compare(shell.layoutClass, "three")
        verify(!ws.drawerOpen)
        verify(ws.dragEnabled)
        compare(Selection.frameDecodeIndex, 42)
    }

    function test_twoPanePicture60PercentAndCompactTimeline() {
        const shell = createShell()
        Platform.widthDp = 900
        const ws = shell.dockWorkspace
        const right = findChild(shell, "dockArea_right")
        const bottom = findChild(shell, "dockArea_bottom")
        // Picture 60 %, tabbed area 40 % of the workspace; the timeline is the 120 dp strip.
        tryVerify(function () { return right.visible && Math.abs(right.width / ws.width - 0.4) < 0.02 },
                  5000, "right " + right.width + " of " + ws.width)
        if (bottom.visible)
            tryCompare(bottom, "height", 120)
    }

    function test_verticalStacksPictureTimelineAndTabs() {
        const shell = createShell()
        Platform.widthDp = 700
        const center = findChild(shell, "dockGroup_center")
        const right = findChild(shell, "dockArea_right")
        const bottom = findChild(shell, "dockArea_bottom")
        tryVerify(function () { return right.visible && right.height > 0 && right.width === shell.dockWorkspace.width })
        const top = center.mapToItem(null, 0, 0).y
        const mid = bottom.visible ? bottom.mapToItem(null, 0, 0).y : top + center.height
        const low = right.mapToItem(null, 0, 0).y
        verify(top < mid && mid <= low, "picture " + top + " / timeline " + mid + " / tabs " + low)
        if (bottom.visible)
            compare(bottom.height, 96)
        // A tall window: the Picture gets exactly half the height (the column counts its handle, #1616), and the
        // tabbed area the rest after the strip and both handles.
        const ws = shell.dockWorkspace
        tryVerify(function () { return Math.abs(center.height - ws.height / 2) <= 1 },
                  1000, "picture " + center.height + " of " + ws.height)
        verify(Math.abs(right.height - (ws.height / 2 - 96 - 2 * ws.handleSize)) <= 1, "tabs " + right.height)
        // Full width: the areas are stacked, not side by side.
        compare(right.width, shell.dockWorkspace.width)
    }

    // WI-A.451b (#1251): a Pixel Fold in portrait is about 701 x 841 dp. With a file open, the toolbar, the status bar
    // and every pane of the vertical layout lie inside the window and the Picture is the topmost pane.
    function inWindow(item, window) {
        const p = item.mapToItem(window, 0, 0)
        return item.width > 0 && item.height > 0 && p.x >= -1 && p.y >= -1
               && p.x + item.width <= window.width + 1 && p.y + item.height <= window.height + 1
    }

    function test_verticalFitsTheWindow() {
        Platform.widthDp = 701
        host.width = 701
        host.height = 841
        try {
            const shell = createTemporaryObject(androidShellComponent, host.contentItem)
            verify(shell !== null)
            shell.shellItem.compactEnabled = true
            Project.openFile(Qt.resolvedUrl("../../../core/tests/data/container_stream/h264.mp4"))
            tryVerify(function () { return StreamSessions.activeIndex !== null }, 20000, "h264.mp4 indexed")
            const center = findChild(shell, "dockGroup_center")
            const bottom = findChild(shell, "dockArea_bottom")
            const right = findChild(shell, "dockArea_right")
            tryCompare(shell.shellItem, "layoutClass", "vertical")
            tryVerify(function () { return shown(right) && shown(center) })
            const content = host.contentItem
            for (const [name, item] of [["picture", center], ["timeline", bottom], ["tabs", right],
                                        ["toolbar", shell.header], ["status bar", shell.footer]])
                tryVerify(function () { return inWindow(item, content) }, 2000,
                          name + " at " + JSON.stringify(item.mapToItem(content, 0, 0)) + " size " + item.width
                          + " x " + item.height + " in " + content.width + " x " + content.height)
            const top = center.mapToItem(content, 0, 0).y
            verify(top <= bottom.mapToItem(content, 0, 0).y && top <= right.mapToItem(content, 0, 0).y,
                   "the Picture is the topmost pane")
        } finally {
            host.width = 1300
            host.height = 800
        }
    }

    // Pixel Fold, 2026-12-23: portrait (vertical) and back to landscape (two) left the right area at the full width and
    // no Picture, while the model still had every area. Folding (two, single, two) brought it back.
    function test_verticalBackToTwoKeepsThePicture() {
        const shell = createShell()
        const ws = shell.dockWorkspace
        const center = findChild(shell, "dockGroup_center")
        const right = findChild(shell, "dockArea_right")
        Platform.widthDp = 841
        tryVerify(function () { return shown(center) && Math.abs(right.width / ws.width - 0.4) < 0.02 },
                  5000, "two: right " + right.width + " of " + ws.width)
        Platform.widthDp = 701
        tryVerify(function () { return right.visible && right.width === ws.width }, 5000, "vertical")
        Platform.widthDp = 841
        tryVerify(function () { return shown(center) && Math.abs(right.width / ws.width - 0.4) < 0.02 },
                  5000, "two again: picture " + center.width + ", right " + right.width + " of " + ws.width)
        verify(center.width > ws.width * 0.5, "picture " + center.width + " of " + ws.width)
    }

    // < 600 dp: a single pane with bottom navigation; it must not crash and every entry shows one area.
    function test_singlePaneBottomNavigation() {
        const shell = createShell()
        Platform.widthDp = 500
        compare(shell.layoutClass, "single")
        const nav = findChild(shell, "bottomNav")
        tryVerify(function () { return shown(nav) })
        compare(nav.count, 4)
        const center = findChild(shell, "dockGroup_center")
        const right = findChild(shell, "dockArea_right")
        tryVerify(function () { return shown(center) })
        verify(!right.visible)
        nav.currentIndex = 2
        tryVerify(function () { return right.visible && right.width > 0 })
        verify(!center.visible)
        nav.currentIndex = 0
        tryVerify(function () { return shown(center) })
        verify(!right.visible)
        Platform.widthDp = 1300
        tryVerify(function () { return shown(center) && right.visible })
    }

    function test_drawerButtonTogglesLeftArea() {
        const shell = createShell()
        Platform.widthDp = 900
        const ws = shell.dockWorkspace
        verify(!ws.drawerOpen)
        findChild(shell, "drawerButton").clicked()
        verify(ws.drawerOpen)
        findChild(shell, "drawerButton").clicked()
        verify(!ws.drawerOpen)
    }

    // §11.5.2 two-pane: one Right tabbed area holding every Right and Bottom panel but the Timeline, and the Timeline
    // alone in the Bottom strip (no tab bar). The model's groups come back unchanged at 1200 dp and wider.
    function test_twoPaneHasOneTabbedAreaAndTheTimelineStrip() {
        DockModel.resetLayout()
        const rightIds = shellPanels("right")
        const bottomIds = shellPanels("bottom")
        verify(bottomIds.indexOf("timeline") >= 0, "Analyze has the Timeline at the bottom: " + bottomIds)
        verify(bottomIds.length > 1, "Analyze has another bottom panel: " + bottomIds)

        const shell = createShell()
        const ws = shell.dockWorkspace
        Platform.widthDp = 900
        const right = findChild(shell, "dockArea_right")
        const bottom = findChild(shell, "dockArea_bottom")
        tryVerify(function () { return right.merged && bottom.merged })
        const tabs = findChild(right, "dockGroup_right_merged")
        const strip = findChild(bottom, "dockGroup_bottom_merged")
        const expected = rightIds.concat(bottomIds.filter(id => id !== "timeline"))
        compare(JSON.stringify(tabs.panelIds), JSON.stringify(expected))
        compare(JSON.stringify(strip.panelIds), JSON.stringify(["timeline"]))
        tryVerify(function () { return shown(tabs) && shown(strip) })
        // No model group is shown while merged (each panel item has one parent).
        verify(findChild(right, "dockGroup_right_0") === null)
        verify(findChild(bottom, "dockGroup_bottom_0") === null)
        // The strip is the Timeline itself, without tab headers.
        const timeline = ws.panelItem("timeline")
        tryVerify(function () { return timeline.visible && timeline.height > 0 })
        tryCompare(findChild(strip, "dockTab_timeline"), "visible", false)

        // A bottom panel of the desktop layout is a tab here; tapping it shows it.
        const other = bottomIds.filter(id => id !== "timeline")[0]
        const tab = findChild(tabs, "dockTab_" + other)
        verify(tab !== null)
        mouseClick(tab)
        compare(ws.tabbedPanel, other)
        tryVerify(function () { return ws.panelItem(other).visible })
        verify(!ws.panelItem(rightIds[0]).visible)

        // Wide again: the model's groups, as they were.
        Platform.widthDp = 1300
        tryVerify(function () { return !right.merged && findChild(right, "dockGroup_right_0") !== null })
        verify(findChild(bottom, "dockGroup_bottom_0") !== null)
        compare(JSON.stringify(shellPanels("right")), JSON.stringify(rightIds))
        compare(JSON.stringify(shellPanels("bottom")), JSON.stringify(bottomIds))
        tryVerify(function () { return timeline.visible && timeline.height > 0 })
    }

    function shellPanels(area) {
        const ids = []
        for (const g of DockModel.areas[area])
            for (const id of g.panelIds)
                ids.push(id)
        return ids
    }

    // #1694: a layout saved after the side areas were dragged wide on a small window (here 45 % + 53 % of the width,
    // and the timeline at 90 % of the height) restored on a tablet-sized window. Each fraction was clamped to 90 % on
    // its own, so together they left the Picture column no width at all, and no splitter to drag it back. The model now
    // keeps the Picture at least 30 % of the width and of the height, and the splitters stop there too.
    function test_restoredSmallScreenSizesKeepThePicture() {
        const saved = JSON.parse(DockModel.toJson())
        try {
            const layout = JSON.parse(DockModel.toJson())
            layout.leftSize = 0.45
            layout.rightSize = 0.53
            layout.bottomSize = 0.9
            verify(DockModel.restoreJson(JSON.stringify(layout)))
            verify(DockModel.leftSize + DockModel.rightSize <= 0.7 + 1e-6,
                   "left " + DockModel.leftSize + " + right " + DockModel.rightSize)
            verify(DockModel.bottomSize <= 0.7 + 1e-6, "bottom " + DockModel.bottomSize)
            const shell = createShell()
            const ws = shell.dockWorkspace
            compare(shell.layoutClass, "three")
            const center = findChild(shell, "dockGroup_center")
            tryVerify(function () { return center.width >= ws.width * 0.3 - 1 && center.height >= ws.height * 0.3 - 1 },
                      2000, "picture " + center.width + " x " + center.height + " of " + ws.width + " x " + ws.height)
            verify(shown(ws.panelItem("picture")))
            verify(shown(findChild(shell, "dockArea_left")) && shown(findChild(shell, "dockArea_right")))
        } finally {
            verify(DockModel.restoreJson(JSON.stringify(saved)))
        }
    }
}
