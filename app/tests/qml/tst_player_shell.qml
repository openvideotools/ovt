// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.460: the Android player layout (chapter 11 §11.5.8). Below 1200 dp AndroidShell shows the Picture panel alone,
// full window, with the controls over it or in its letterbox; `android.layout = "panels"` gives the panel layout back
// with the same panel item. The compact layouts are turned on as tst_breakpoints.qml does (AppShell.compactEnabled,
// Platform.widthDp), since this desktop test is not Android.

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "PlayerShell"
    when: windowShown

    Window {
        id: host

        width: 841
        height: 701
        visible: true
    }

    Component {
        id: shellComponent

        AndroidShell {
            width: 841
            height: 701
            insetsKnown: true
        }
    }

    // A sheet as WI-A.461 to WI-A.463 add them: a plain Item.
    Component {
        id: testSheet

        Rectangle {
            objectName: "testSheet"
            property Item player: null
            color: "#e6181d24"
        }
    }

    function initTestCase() {
        testSetup.attachSelection()
    }

    function init() {
        Project.closeAll()
        Settings.setValue("android", "layout", "player")
        Platform.widthDp = 841
    }

    function cleanup() {
        Settings.setValue("android", "layout", "player")
        Platform.widthDp = 1280
    }

    function shown(item) {
        return item !== null && item.visible && item.opacity > 0 && item.width > 0 && item.height > 0
    }

    function createShell(size) {
        const shell = createTemporaryObject(shellComponent, host.contentItem, size || {})
        verify(shell !== null)
        shell.shellItem.compactEnabled = true
        tryVerify(function () { return shell.playerActive })
        return shell
    }

    function overlayChildrenShown(shell) {
        return Array.from(shell.Overlay.overlay.children).filter(c => c.visible).length
    }

    // AT1: the Picture panel fills the window; no menu bar, toolbar, status bar or tab bar shows.
    function test_pictureFillsTheWindow() {
        const shell = createShell()
        const player = shell.playerItem
        const picture = shell.shellItem.dockWorkspace.panelItem("picture")
        tryCompare(picture, "parent", findChild(player, "playerStage"))
        compare(picture.width, shell.width)
        compare(picture.height, shell.height)
        verify(picture.bare)
        verify(!shown(findChild(shell, "menuBar")))
        verify(!shown(findChild(shell, "toolBar")))
        verify(!shell.footer.visible)
        compare(shell.shellItem.dockWorkspace.reservedPanel, "picture")
        // The HDR sibling follows the panel into the player (§11.5.5 item 1).
        tryVerify(function () { return shell.pictureGeometry.startsWith("0,0,") })
    }

    // With no file the top bar stays, and the Welcome page sits below it.
    function test_noFileKeepsTheTopBar() {
        const shell = createShell()
        const player = shell.playerItem
        verify(player.controlsVisible)
        const bar = findChild(player, "playerTopBar")
        tryVerify(function () { return shown(bar) })
        const picture = shell.shellItem.dockWorkspace.panelItem("picture")
        compare(picture.welcomeTopMargin, bar.height)
        verify(!shown(findChild(player, "playerBottomBar")))
    }

    // AT2: a tap shows the controls; in the letterbox on an 841 × 701 dp window with a 16:9 picture, over the picture
    // on a scrim at 797 × 411 dp.
    function test_controlsPlacement() {
        Project.openFile(Qt.resolvedUrl("tst_player_shell.qml"))
        const shell = createShell()
        const player = shell.playerItem
        player.pictureAspect = 16 / 9
        player.showControls()
        verify(player.letterbox)  // (701 - 841 / (16 / 9)) / 2 = 114 dp bands
        verify(!findChild(player, "playerTopScrim").visible)
        verify(!findChild(player, "playerBottomScrim").visible)

        const wide = createShell({"width": 797, "height": 411})
        wide.playerItem.pictureAspect = 16 / 9
        wide.playerItem.showControls()
        verify(!wide.playerItem.letterbox)
        tryVerify(function () { return findChild(wide.playerItem, "playerTopScrim").visible })
        tryVerify(function () { return findChild(wide.playerItem, "playerBottomScrim").visible })
    }

    // A file is open (any file: the Project lists it whatever its contents), so the controls start hidden and a tap
    // toggles them.
    function test_tapTogglesControls() {
        const shell = createShell()
        const player = shell.playerItem
        Project.openFile(Qt.resolvedUrl("tst_player_shell.qml"))
        tryVerify(function () { return player.hasFile })
        verify(!player.controlsVisible)
        tapAt(player, player.width / 2, player.height / 2)
        tryVerify(function () { return player.controlsShown })
        tryVerify(function () { return shown(findChild(player, "playerTopBar")) })
        verify(shown(findChild(player, "playerBottomBar")))
        compare(findChild(player, "playerFileName").text, "tst_player_shell.qml")
        // A tap on the bar is the bar's: the controls stay.
        tapAt(findChild(player, "playerTopBar"), 4, 4)
        verify(player.controlsShown)
        tapAt(player, player.width / 2, player.height / 2)
        tryVerify(function () { return !player.controlsShown })
        // A mouse click shows them and leaves them shown.
        wait(player.touchEcho)
        mouseClick(player, player.width / 2, player.height / 2)
        tryVerify(function () { return player.controlsShown })
        mouseClick(player, player.width / 2 + 10, player.height / 2)
        wait(300)
        verify(player.controlsShown)
        // A touch right after a mouse move still toggles: the mouse side gives way.
        tapAt(player, player.width / 2, player.height / 2)
        wait(300)
        verify(!player.controlsShown)
    }

    function tapAt(item, x, y) {
        const touch = touchEvent(item)
        touch.press(0, item, x, y).commit()
        wait(20)
        touch.release(0, item, x, y).commit()
    }

    // AT3: playing, the controls hide 3 s after the last touch; paused, they stay; a sheet keeps them.
    function test_autoHide() {
        const shell = createShell()
        const player = shell.playerItem
        Project.openFile(Qt.resolvedUrl("tst_player_shell.qml"))
        tryVerify(function () { return player.hasFile })
        player.hideDelay = 300
        // Paused: the controls stay.
        player.playing = false
        player.showControls()
        wait(600)
        verify(player.controlsShown)
        // Playing: they hide once the delay has passed without a touch; a touch starts the delay again.
        player.playing = true
        wait(200)
        player.poke()
        wait(200)
        verify(player.controlsShown)
        tryVerify(function () { return !player.controlsShown }, 1000)
        // A sheet keeps them.
        player.sheetComponents = {"info": testSheet}
        player.showControls()
        player.openSheetNamed("info")
        wait(600)
        verify(player.controlsShown)
        player.closeSheet()
        tryVerify(function () { return !player.controlsShown }, 1000)
    }

    // AT4: the switch to the panel layout and back keeps the panel item, the frame and the zoom.
    function test_layoutSwitchKeepsState() {
        const shell = createShell()
        const ws = shell.shellItem.dockWorkspace
        const picture = ws.panelItem("picture")
        Selection.selectFrame(17, -1, "test")
        Settings.setValue("android", "layout", "panels")
        tryVerify(function () { return !shell.playerActive })
        compare(ws.reservedPanel, "")
        verify(!picture.bare)
        verify(picture.parent !== findChild(shell.playerItem, "playerStage"))
        tryVerify(function () { return shown(picture) }, 2000, "picture " + picture.visible + " " + picture.width + "x" + picture.height + " parent " + picture.parent)
        verify(shown(shell.footer))
        compare(Selection.frameDecodeIndex, 17)
        // View ▸ Player layout brings the player back.
        verify(shell.shellItem.actions.isEnabled("view.playerLayout"))
        verify(!shell.shellItem.actions.isChecked("view.playerLayout"))
        shell.shellItem.actions.trigger("view.playerLayout")
        tryVerify(function () { return shell.playerActive })
        compare(ws.panelItem("picture"), picture)
        compare(picture.parent, findChild(shell.playerItem, "playerStage"))
        compare(Selection.frameDecodeIndex, 17)
    }

    // The Panels button of the top bar (until the More sheet) switches too.
    function test_panelsButton() {
        const shell = createShell()
        const button = findChild(shell.playerItem, "playerPanelLayout")
        // The shell registers the More sheet (WI-A.463), which carries Panel layout, so the button gives way to More.
        tryVerify(function () { return shown(findChild(shell.playerItem, "playerMore")) })
        verify(!shown(button))
        // The button is for a player without that sheet.
        shell.playerItem.sheetComponents = {}
        tryVerify(function () { return shown(button) })
        mouseClick(button)
        tryVerify(function () { return !shell.playerActive })
    }

    // #1567 in the player: the debug handle sits above the bottom bar with a gap, not on the timeline strip's end
    // (Fold round 3 of WI-A.460).
    function test_debugHandleClearsTheBottomBar() {
        const shell = createShell()
        verify(shell.debugHandleLift >= shell.playerItem.bottomBarHeight + 8,
               "lift " + shell.debugHandleLift + " dp, bottom bar " + shell.playerItem.bottomBarHeight + " dp")
    }

    // At 1200 dp and wider the three-pane layout applies whatever the setting; the desktop never sees the entry.
    function test_widePanelsAndDesktop() {
        const shell = createShell()
        Platform.widthDp = 1300
        tryVerify(function () { return !shell.playerActive })
        verify(!shell.shellItem.actions.isEnabled("view.playerLayout"))
        const view = shell.shellItem.actions.menus.find(m => m.text === "View")
        verify(view.items.every(i => i.id !== "view.playerLayout"))
    }

    // AT5: Back closes a sheet first; nothing goes into Overlay.overlay.
    function test_backClosesTheSheet() {
        const shell = createShell()
        const player = shell.playerItem
        player.sheetComponents = {"info": testSheet}
        const info = findChild(player, "playerInfo")
        tryVerify(function () { return shown(info) })
        waitForRendering(player)  // the bar lays out again now that the More sheet is gone from it
        mouseClick(info)
        compare(player.openSheet, "info")
        verify(player.sheetItem !== null)
        verify(shell.backConsumable)
        compare(overlayChildrenShown(shell), 0)
        // Side sheet at this width, between the bars.
        compare(player.sheetItem.width, 312)
        verify(shell.handleBack())
        compare(player.openSheet, "")
        verify(!shell.backConsumable)
        compare(overlayChildrenShown(shell), 0)
        verify(!shell.handleBack())
    }

    // A narrow window opens sheets from the bottom.
    function test_bottomSheetWhenNarrow() {
        const shell = createShell({"width": 411, "height": 800})
        Platform.widthDp = 411
        const player = shell.playerItem
        player.sheetComponents = {"info": testSheet}
        player.openSheetNamed("info")
        const sheet = findChild(player, "playerSheet")
        compare(sheet.width, 411)
        compare(sheet.y + sheet.height, player.height)
    }

    // WI-A.460b, §11.5.8 item 1: the system bars hide while the player's controls do.
    function test_systemBarsMode() {
        const shell = createShell()
        const player = shell.playerItem
        compare(shell.systemBarsMode, "player")  // no file: the top bar stays
        Project.openFile(Qt.resolvedUrl("tst_player_shell.qml"))
        tryCompare(shell, "systemBarsMode", "immersive")
        tapAt(player, player.width / 2, player.height / 2)
        tryCompare(shell, "systemBarsMode", "player")
        Settings.setValue("android", "layout", "panels")
        tryCompare(shell, "systemBarsMode", "panels")
    }

    // WI-A.460b: the transport runs the Navigate actions; every control keeps a 48 dp target (§11.5.4).
    function test_transport() {
        const shell = createShell()
        const player = shell.playerItem
        Project.openFile(Qt.resolvedUrl("tst_player_shell.qml"))
        player.showControls()
        const actions = shell.shellItem.actions
        for (const id of ["navigate.previousKey", "navigate.previous", "navigate.playPause", "navigate.next",
                          "navigate.nextKey"]) {
            const button = findChild(player, "playerTransport." + id)
            verify(button !== null, id)
            verify(button.width >= 48 && button.height >= 48, id)
            compare(button.enabled, actions.isEnabled(id), id)
        }
        const chart = findChild(player, "playerTimeline")
        verify(chart !== null)
        verify(chart.height >= 36)
        compare(chart.selectedFrame, Selection.frameDecodeIndex)
        // The overlay chip opens the Layers sheet once there is one.
        const chip = findChild(player, "playerOverlayChip")
        player.sheetComponents = {}  // the shell registers the real Layers sheet (WI-A.462); this tests the plumbing
        verify(!chip.enabled)
        player.sheetComponents = {"layers": testSheet}
        verify(chip.enabled)
        tryVerify(function () { return shown(findChild(player, "playerBottomBar")) })
        tryCompare(findChild(player, "playerBottomBar"), "opacity", 1)
        mouseClick(chip)
        compare(player.openSheet, "layers")
        compare(overlayChildrenShown(shell), 0)
        for (const name of ["playerOpen", "playerLayers", "playerPanelLayout", "playerOverlayChip"]) {
            const item = findChild(player, name)
            verify(item.width >= 48 && item.height >= 48, name)
        }
    }

    // WI-A.460b AT1: a frame chosen on the strip (the Timeline chart's own tap and drag, §11.3.1) becomes the
    // selected frame. AT2: each transport button runs its Navigate action, so it steps exactly as the menu and the
    // keys do (the action's stepping is the Navigate tests'; this file has no stream index to step through).
    // AT1: a tap on the strip at frame 30 selects frame 30. The strip is the §11.3.1 chart over the 300-frame
    // `testIndex` (tst_main.cpp, a GOP of 60), so the tap goes through the chart's own position-to-frame mapping.
    function test_stripTapSelectsTheFrame() {
        testSetup.attachSelection()
        Selection.clearSelection("test")
        Project.openFile(Qt.resolvedUrl("tst_player_shell.qml"))
        const shell = createShell()
        const player = shell.playerItem
        player.showControls()
        tryCompare(findChild(player, "playerBottomBar"), "opacity", 1)
        const transport = findChild(player, "playerTransport")
        transport.index = testIndex
        const chart = findChild(player, "playerTimeline")
        compare(chart.model, testIndex)
        waitForRendering(chart)
        tryVerify(function () { return chart.xOfFrame(30) >= 0 }, 1000, "frame 30 is on the strip")
        const x = chart.xOfFrame(30)  // the middle of frame 30's bar
        compare(chart.positionAt(x), 30)
        mouseClick(chart, x, chart.height / 2)
        compare(Selection.frameDecodeIndex, 30)
        compare(Selection.origin, "timeline")
        compare(chart.selectedFrame, 30)
        // A second tap further on moves the selection again.
        mouseClick(chart, chart.xOfFrame(200), chart.height / 2)
        compare(Selection.frameDecodeIndex, 200)
    }

    // AT2: with the real actions over a real opened file (the WI-1.576 screenshot fixture: 1000 frames, a GOP of
    // 50), the transport's next and previous key frame buttons land where navigate.nextKey and navigate.previousKey
    // do. FrameNavigator reads StreamSessions' active index, so this case opens a file rather than using testIndex.
    function test_transportKeyButtonsMoveAsNavigate() {
        Project.openFile(Qt.resolvedUrl("../data/screenshots/timeline_1000_64x48.264"))
        const shell = createShell()
        const player = shell.playerItem
        tryVerify(function () { return FrameNavigator.available }, 20000, "the file is indexed")
        StreamSessions.activeIndex.displayOrder = false
        player.showControls()
        tryCompare(findChild(player, "playerBottomBar"), "opacity", 1)
        waitForRendering(player)
        const actions = shell.shellItem.actions
        const transport = findChild(player, "playerTransport")
        compare(transport.actions, actions)
        const index = StreamSessions.activeIndex
        const select = function (decode) {
            Selection.selectFrame(decode, index.displayIndexOf(decode), "test")
            compare(Selection.frameDecodeIndex, decode)
        }
        for (const step of [{ id: "navigate.nextKey", from: 5 }, { id: "navigate.previousKey", from: 75 }]) {
            select(step.from)
            actions.trigger(step.id)
            const expected = Selection.frameDecodeIndex
            verify(expected !== step.from, step.id + " moves from " + step.from)
            select(step.from)
            const button = findChild(player, "playerTransport." + step.id)
            tryVerify(function () { return button.enabled }, 1000, step.id)
            mouseClick(button)
            compare(Selection.frameDecodeIndex, expected, step.id)
        }
    }

    // Every other transport button runs its own Navigate action (a stub records the trigger).
    function test_transportButtonsTriggerTheirActions() {
        Project.openFile(Qt.resolvedUrl("tst_player_shell.qml"))
        const shell = createShell()
        const player = shell.playerItem
        player.showControls()
        tryCompare(findChild(player, "playerBottomBar"), "opacity", 1)
        waitForRendering(player)
        const transport = findChild(player, "playerTransport")
        const triggered = []
        transport.actions = {
            "isEnabled": function (id) { return true },
            "trigger": function (id) { triggered.push(id) }
        }
        for (const id of ["navigate.nextKey", "navigate.previousKey", "navigate.next", "navigate.previous",
                          "navigate.playPause"]) {
            const button = findChild(player, "playerTransport." + id)
            tryVerify(function () { return button.enabled }, 1000, id)
            mouseClick(button)
            compare(triggered[triggered.length - 1], id)
        }
        compare(triggered.length, 5)
    }

    // #2005: the tone-map badge (FR-HDR-007, top right of the picture) keeps clear of the top bar while it shows,
    // and of the status bar or cutout when it hides; the panel layout gives the badge its usual place back.
    function test_toneMapBadgeClearsTheBars() {
        Project.openFile(Qt.resolvedUrl("tst_player_shell.qml"))
        const shell = createShell({ insetTop: 24, insetRight: 16 })
        const player = shell.playerItem
        const picture = shell.shellItem.dockWorkspace.panelItem("picture")
        const bar = findChild(player, "playerTopBar")
        player.showControls()
        tryCompare(picture, "badgeTopMargin", bar.height)
        compare(bar.height, player.topBarHeight + 24)
        compare(picture.badgeRightMargin, 16)
        player.hideControls()
        tryCompare(picture, "badgeTopMargin", 24)
        Settings.setValue("android", "layout", "panels")
        tryVerify(function () { return !shell.playerActive })
        compare(picture.badgeTopMargin, 0)
        compare(picture.badgeRightMargin, 0)
    }
}
