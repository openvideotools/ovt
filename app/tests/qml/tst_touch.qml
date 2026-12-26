// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.453: the touch column of the gesture table (chapter 11 §11.4.4), right-click and the keyboard route to the
// context menu (§11.5.3), and the hit areas of §11.5.4. TouchHandlers is tested on its own with synthetic touch
// events (pinch, long-press, two-finger tap); the Picture panel is tested with the same events and with a mouse.
// Acceptance test 1 here uses a synthetic pinch on the panel (the emulator half is test_desktop_idioms.py on a
// device), test 2 a right-click on the picture (the ChromeOS half is the same script), test 3 the touch-target
// scan with OvtStyle.touch on at 900 dp.

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "Touch"
    when: windowShown

    property var zooms: []
    property var presses: []
    property var taps: []

    QtObject {
        id: fakeActions

        signal activated(string id)

        function isEnabled(id) { return false }
        function shortcutText(id) { return "" }
        function trigger(id) {}
    }

    Window {
        id: handlerWindow

        width: 600
        height: 400
        visible: true

        TouchHandlers {
            id: handlers

            objectName: "handlers"
            anchors.fill: parent
            onPinchZoom: function (factor, x, y) { testCase.zooms.push([factor, x, y]) }
            onLongPressed: function (x, y) { testCase.presses.push([x, y]) }
            onTwoFingerTapped: function (x, y) { testCase.taps.push([x, y]) }
        }
    }

    // #1602: ContextMenuArea on its own, over a plain item, in a window of its own (as `handlers` above).
    Window {
        width: 200
        height: 100
        visible: true

        Rectangle {
            id: menuBox

            property int requests: 0
            property point last

            anchors.fill: parent
            ContextMenuArea {
                longPressMs: 200  // short, to keep the suite fast; the 600 ms default is checked in tst_dock
                onRequested: (x, y) => {
                    menuBox.requests += 1
                    menuBox.last = Qt.point(x, y)
                }
            }
        }
    }

    Component {
        id: panelComponent

        PicturePanel {
            property Window stage: Window {
                width: 900
                height: 760
                visible: true
            }
            parent: stage.contentItem
            panelId: "picture"
            shellActions: fakeActions
            width: 900
            height: 760
        }
    }

    function init() {
        zooms = []
        presses = []
        taps = []
        Project.closeAll()
        Selection.clearSelection("test")
    }
    function cleanup() {
        Project.closeAll()
        Selection.clearSelection("test")
        OvtStyle.touch = Qt.platform.os === "android"
    }

    function findByName(item, objectName) {
        if (item.objectName === objectName)
            return item
        for (let i = 0; i < item.children.length; ++i) {
            const found = findByName(item.children[i], objectName)
            if (found)
                return found
        }
        return null
    }

    function openPanel() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel !== null)
        Project.openFile(Qt.resolvedUrl("tst_touch.qml"))
        compare(Project.fileCount, 1)
        tryVerify(function () { return findByName(panel, "pictureInput").visible })
        if (Platform.pictureHostAvailable)
            tryVerify(function () { return panel.host !== null })
        waitForRendering(panel)
        panel.controller.setPicture(1920, 1080, Qt.rect(0, 0, 0, 0))
        verify(panel.controller.hasPicture)
        return panel
    }

    // Two fingers moving apart in steps; the handler needs distinct timestamps to see each step.
    function pinchOut(item, cx, cy, from, to) {
        const t = touchEvent(item)
        t.press(0, item, cx - from, cy).press(1, item, cx + from, cy).commit()
        for (let i = 1; i <= 10; ++i) {
            wait(20)
            const d = from + (to - from) * i / 10
            t.move(0, item, cx - d, cy).move(1, item, cx + d, cy).commit()
        }
        t.release(0, item, cx - to, cy).release(1, item, cx + to, cy).commit()
    }

    // ---- TouchHandlers on its own ------------------------------------------------------------------------------

    function test_handlers_pinchReportsZoomAboutCentroid() {
        pinchOut(handlers, 300, 200, 50, 150)
        verify(zooms.length > 0)
        let total = 1
        for (const z of zooms)
            total *= z[0]
        verify(total > 1.8)
        fuzzyCompare(zooms[zooms.length - 1][1], 300, 5)
        fuzzyCompare(zooms[zooms.length - 1][2], 200, 5)
    }

    function test_handlers_longPress600ms() {
        const t = touchEvent(handlers)
        t.press(0, handlers, 100, 120).commit()
        wait(750)
        t.release(0, handlers, 100, 120).commit()
        compare(presses.length, 1)
        fuzzyCompare(presses[0][0], 100, 2)
        fuzzyCompare(presses[0][1], 120, 2)
    }

    function test_handlers_shortTapIsNoLongPress() {
        const t = touchEvent(handlers)
        t.press(0, handlers, 100, 120).commit()
        wait(100)
        t.release(0, handlers, 100, 120).commit()
        compare(presses.length, 0)
    }

    function test_handlers_twoFingerTap() {
        const t = touchEvent(handlers)
        t.press(0, handlers, 250, 200).press(1, handlers, 350, 200).commit()
        wait(60)
        t.release(0, handlers, 250, 200).release(1, handlers, 350, 200).commit()
        compare(taps.length, 1)
        fuzzyCompare(taps[0][0], 300, 5)
        compare(zooms.length, 0)  // a tap is not a pinch
    }

    // ---- The Picture panel ---------------------------------------------------------------------------------------

    // AT1 (panel half): Given a frame, When a pinch is performed, Then zoom changes about the centroid: the image
    // point under the centroid stays within one image pixel.
    function test_at1_pinchZoomsAboutCentroid() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const c = panel.controller
        c.zoomTo(1)
        const dpr = c.viewportWidth / input.width
        const cx = 400 / dpr
        const cy = 300 / dpr
        const before = c.pick(400, 300)
        verify(before.x >= 0)
        const touch = findByName(panel, "pictureTouch")
        pinchOut(input, cx, cy, 40, 120)
        verify(c.zoom > 1.8, "zoom " + c.zoom + " pinching " + touch.pinching + " enabled " + touch.gesturesEnabled
               + " dpr " + dpr + " size " + input.width + "x" + input.height)
        const after = c.pick(400, 300)
        verify(Math.abs(after.x - before.x) <= 1)
        verify(Math.abs(after.y - before.y) <= 1)
    }

    // AT1 with the fingers landing apart (#1522), as real fingers and the emulator's injected pinch do: the first finger
    // drags 30 px before the second lands, which starts the one-finger pan. The second finger takes that pan back, so
    // the image point under the centroid still stays within one image pixel.
    function test_at1_pinchWithALateSecondFingerZoomsAboutCentroid() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const touch = findByName(panel, "pictureTouch")
        const c = panel.controller
        c.zoomTo(1)
        const dpr = c.viewportWidth / input.width
        const cx = 400 / dpr
        const cy = 300 / dpr
        const before = c.imagePoint(400, 300)
        const t = touchEvent(input)
        t.press(0, input, cx - 40, cy).commit()
        for (let i = 1; i <= 3; ++i) {
            wait(20)
            t.move(0, input, cx - 40 - 10 * i, cy).commit()
        }
        compare(touch.touchPoints, 1)
        t.stationary(0).press(1, input, cx + 70, cy).commit()
        compare(touch.touchPoints, 2)
        verify(touch.multiTouch)
        for (let i = 1; i <= 10; ++i) {
            wait(20)
            const d = 70 + 10 * i
            t.move(0, input, cx - d, cy).move(1, input, cx + d, cy).commit()
        }
        t.release(0, input, cx - 170, cy).release(1, input, cx + 170, cy).commit()
        compare(touch.touchPoints, 0)
        verify(c.zoom > 1.5, "zoom " + c.zoom)
        const after = c.imagePoint(400, 300)
        verify(Math.abs(after.x - before.x) <= 1, "x " + before.x + " -> " + after.x)
        verify(Math.abs(after.y - before.y) <= 1, "y " + before.y + " -> " + after.y)
    }

    // #1522, reviewer T1: a second finger that lands and lifts again at once. The first finger's pan is taken back, the
    // first finger then moves the picture no more until it is lifted, and the next one-finger drag pans as usual.
    function test_briefSecondFingerTakesBackThePanUntilTheFirstLifts() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const touch = findByName(panel, "pictureTouch")
        const c = panel.controller
        c.zoomTo(4)
        const dpr = c.viewportWidth / input.width
        const cx = 400 / dpr
        const cy = 300 / dpr
        const start = Qt.point(c.panX, c.panY)
        const t = touchEvent(input)
        t.press(0, input, cx, cy).commit()
        for (let i = 1; i <= 3; ++i) {
            wait(20)
            t.move(0, input, cx - 10 * i, cy).commit()
        }
        t.stationary(0).press(1, input, cx + 100, cy).commit()
        verify(touch.multiTouch)
        fuzzyCompare(c.panX, start.x, 1e-6)
        fuzzyCompare(c.panY, start.y, 1e-6)
        wait(20)
        t.stationary(0).release(1, input, cx + 100, cy).commit()
        compare(touch.touchPoints, 1)
        for (let i = 1; i <= 4; ++i) {
            wait(20)
            t.move(0, input, cx - 30 - 10 * i, cy).commit()
        }
        fuzzyCompare(c.panX, start.x, 1e-6)
        fuzzyCompare(c.panY, start.y, 1e-6)
        t.release(0, input, cx - 70, cy).commit()
        compare(touch.touchPoints, 0)
        // A new one-finger drag, after the double-click interval so that it is not read as a second click.
        wait(Qt.styleHints.mouseDoubleClickInterval + 50)
        t.press(0, input, cx, cy).commit()
        for (let i = 1; i <= 4; ++i) {
            wait(20)
            t.move(0, input, cx - 10 * i, cy).commit()
        }
        t.release(0, input, cx - 40, cy).commit()
        verify(c.panX > start.x + 1, "panX " + c.panX + " from " + start.x)
    }

    // Reviewer R1: a tap straight after a pinch, where the pinch's first finger went down, pairs with that finger's
    // press into a synthesized double-click. It must not fit the picture; a deliberate double-tap still does
    // (§11.4.4).
    function test_tapStraightAfterAPinchKeepsTheZoom() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const c = panel.controller
        c.zoomTo(1)
        const dpr = c.viewportWidth / input.width
        const cx = 400 / dpr
        const cy = 300 / dpr
        wait(Qt.styleHints.mouseDoubleClickInterval + 50)
        pinchOut(input, cx, cy, 40, 120)
        const zoom = c.zoom
        verify(zoom > 1.5, "zoom " + zoom)
        const t = touchEvent(input)
        t.press(0, input, cx - 40, cy).commit()
        t.release(0, input, cx - 40, cy).commit()
        wait(50)
        verify(!c.fit, "the tap fitted the picture")
        fuzzyCompare(c.zoom, zoom, 1e-9)
        wait(Qt.styleHints.mouseDoubleClickInterval + 50)
        t.press(0, input, cx, cy).commit()
        t.release(0, input, cx, cy).commit()
        wait(50)
        t.press(0, input, cx, cy).commit()
        t.release(0, input, cx, cy).commit()
        tryVerify(function () { return c.fit }, 1000, "a deliberate double-tap fits")
    }

    // Reviewer R1, the rule itself: a double-click within a double-click interval after a two-finger gesture doesn't
    // fit the picture; a later one does.
    function test_doubleClickRightAfterATwoFingerGestureDoesNotFit() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const touch = findByName(panel, "pictureTouch")
        const c = panel.controller
        c.zoomTo(2)
        touch.multiTouchEndedAt = Date.now()
        mouseDoubleClickSequence(input, input.width / 2, input.height / 2)
        verify(!c.fit)
        compare(c.zoom, 2)
        wait(Qt.styleHints.mouseDoubleClickInterval + 50)
        mouseDoubleClickSequence(input, input.width / 2, input.height / 2)
        verify(c.fit)
    }

    // #1602 (§11.4.4): a touch tap or a touch drag never asks for the context menu; a long-press and a right-click do.
    function test_contextMenuAreaGestures() {
        const box = menuBox
        box.requests = 0
        const t = touchEvent(box)
        t.press(0, box, 50, 50).commit()
        t.release(0, box, 50, 50).commit()
        wait(50)
        compare(box.requests, 0, "a tap asked for the menu")
        t.press(0, box, 50, 50).commit()
        for (let i = 1; i <= 5; ++i) {
            wait(60)
            t.move(0, box, 50 + 20 * i, 50).commit()
        }
        t.release(0, box, 150, 50).commit()
        compare(box.requests, 0, "a drag asked for the menu")
        t.press(0, box, 60, 40).commit()
        tryCompare(box, "requests", 1, 2000, "a long-press didn't ask for the menu")  // fires while the finger is down
        t.release(0, box, 60, 40).commit()
        compare(box.requests, 1)
        fuzzyCompare(box.last.x, 60, 1)
        fuzzyCompare(box.last.y, 40, 1)
        mouseClick(box, 120, 30, Qt.RightButton)
        compare(box.requests, 2, "a right-click didn't ask for the menu")
        fuzzyCompare(box.last.x, 120, 1)
        mouseClick(box, 120, 30, Qt.LeftButton)
        compare(box.requests, 2)
    }

    // AT2: Given a mouse, When the picture is right-clicked, Then the context menu opens (ChromeOS delivers the
    // right button as a mouse event). Its "Details" entry waits for block hit-testing (§11.4.4 / §11.5.3, rc63).
    function test_at2_rightClickOpensContextMenu() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        verify(!panel.contextMenu.visible)
        mouseClick(input, 200, 150, Qt.RightButton)
        tryVerify(function () { return panel.contextMenu.visible })
        verify(!findMenuItem(panel.contextMenu, "pictureMenuDetails").enabled)
        panel.contextMenu.close()
    }

    function findMenuItem(menu, objectName) {
        for (let i = 0; i < menu.count; ++i) {
            if (menu.itemAt(i).objectName === objectName)
                return menu.itemAt(i)
        }
        return null
    }

    function test_twoFingerTapOpensContextMenu() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const t = touchEvent(input)
        t.press(0, input, 300, 300).press(1, input, 380, 300).commit()
        wait(60)
        t.release(0, input, 300, 300).release(1, input, 380, 300).commit()
        tryVerify(function () { return panel.contextMenu.visible })
        panel.contextMenu.close()
    }

    function test_longPressPinsProbe() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const c = panel.controller
        c.zoomTo(1)
        compare(c.probe.x, -1)
        const t = touchEvent(input)
        t.press(0, input, 300, 300).commit()
        wait(750)
        t.release(0, input, 300, 300).commit()
        tryVerify(function () { return c.probe.x >= 0 })
    }

    // Keyboard parity: Shift+F10 opens the same menu (the Menu key does too, it cannot be sent to every platform).
    function test_shiftF10OpensContextMenu() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        input.forceActiveFocus()
        keyClick(Qt.Key_F10, Qt.ShiftModifier)
        tryVerify(function () { return panel.contextMenu.visible })
        panel.contextMenu.close()
    }

    function test_menuProbeEntryPinsProbe() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        mouseClick(input, 300, 300, Qt.RightButton)
        tryVerify(function () { return panel.contextMenu.visible })
        const entry = findMenuItem(panel.contextMenu, "pictureMenuProbe")
        verify(entry.enabled)
        entry.triggered()
        verify(panel.controller.probe.x >= 0)
        panel.contextMenu.close()
    }

    // ---- Hit areas (§11.5.4) -------------------------------------------------------------------------------------

    // Controls whose hit area is the item itself: every visible one must be at least 48 dip on both axes.
    function collectControls(item, found) {
        if (!item.visible)
            return
        if (item instanceof AbstractButton || item instanceof ComboBox) {
            found.push(item)
        }
        for (let i = 0; i < item.children.length; ++i)
            collectControls(item.children[i], found)
    }

    // AT3 (panel half): Given the Picture panel at 900 dp width with the touch layout, Then all its controls are
    // at least 48 x 48 dip. (The shell-wide scan runs on a device in test_desktop_idioms.py.)
    function test_at3_touchTargets48dip() {
        Platform.widthDp = 900
        OvtStyle.touch = true
        compare(OvtStyle.minHitTarget, 48)
        const panel = openPanel()
        const found = []
        collectControls(panel, found)
        verify(found.length > 0)
        for (const control of found) {
            verify(control.height >= 48, control.objectName + " height " + control.height)
            verify(control.width >= 48, control.objectName + " width " + control.width)
        }
        Platform.widthDp = 1280
    }

    // The context menu's entries are touch targets too: 28 dp on the Pixel Fold before (WI-A.453b), and the scan above
    // never opened the menu.
    function test_at3_contextMenuEntries48dip() {
        OvtStyle.touch = true
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const t = touchEvent(input)
        t.press(0, input, 300, 300).press(1, input, 380, 300).commit()
        wait(60)
        t.release(0, input, 300, 300).release(1, input, 380, 300).commit()
        tryVerify(function () { return panel.contextMenu.opened })
        let entries = 0
        for (let i = 0; i < panel.contextMenu.count; ++i) {
            const item = panel.contextMenu.itemAt(i)
            if (!item.visible || item.text === undefined || item.text === "")
                continue
            ++entries
            verify(item.height >= 48, item.text + " height " + item.height)
        }
        compare(entries, 4)
        panel.contextMenu.close()
    }
}
