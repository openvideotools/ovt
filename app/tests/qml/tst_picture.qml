// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Picture panel (chapter 11 §11.3.2): the WI-1.405 wiring (Welcome page without a file; with a file, the
// PictureHost view where the build has it and the "cannot show pictures" sentence where it does not) and the
// WI-1.456 input: wheel zoom about the cursor (AT1), Ctrl+click probe with its crosshair (AT2), keys 1–5 for the plane
// mode (AT3), pan, the selection rectangle, Esc and the shell's actions. The crosshair and the rectangle are drawn by
// the renderer (WI-2.436). Runs on the offscreen platform; the picture geometry is given to the controller directly
// (no decoder before WI-2.171). The rendering itself is tested in C++ (app/tests/picture, a real RHI), the
// controller's arithmetic in app/tests/models/test_picture_controller.cpp.

import QtQuick
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "Picture"
    when: windowShown

    // A stand-in for the shell's Actions: the signal the panel listens to and what the Welcome page reads.
    QtObject {
        id: fakeActions

        signal activated(string id)

        function isEnabled(id) { return false }
        function shortcutText(id) { return "" }
        function trigger(id) {}
    }

    Component {
        id: panelComponent

        PicturePanel {
            // A top-level item has no window of its own, so it is hidden; the tests need it shown. keyClick() goes
            // to the active window, so the tests that type activate it.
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

    // The same panel in a 1920 px wide window (a 1080p desktop), where the Dual view header is at its most crowded.
    Component {
        id: widePanelComponent

        PicturePanel {
            property Window stage: Window {
                width: 1920
                height: 1080
                visible: true
            }
            parent: stage.contentItem
            panelId: "picture"
            shellActions: fakeActions
            width: 1920
            height: 1080
        }
    }

    // The HDR monitor window's panel (WI-1.463b): it shows the main window's picture and reports nothing itself.
    Component {
        id: monitorPanelComponent

        PicturePanel {
            property Window stage: Window {
                width: 900
                height: 760
                visible: true
            }
            parent: stage.contentItem
            panelId: "picture"
            monitor: true
            width: 900
            height: 760
        }
    }

    function init() {
        Project.closeAll()
        Selection.clearSelection("test")
    }
    function cleanup() {
        Project.closeAll()
        Selection.clearSelection("test")
    }

    function findByName(item, objectName) {
        if (item.objectName === objectName)
            return item
        // An index loop: a QQmlListProperty is not for-of iterable on Qt 6.4.
        for (let i = 0; i < item.children.length; ++i) {
            const found = findByName(item.children[i], objectName)
            if (found)
                return found
        }
        return null
    }

    // A panel with a file open and a 1920 x 1080 picture in its controller.
    function openPanel() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel !== null)
        Project.openFile(Qt.resolvedUrl("tst_picture.qml"))
        compare(Project.fileCount, 1)
        tryVerify(function () { return findByName(panel, "pictureInput").visible })
        if (Platform.pictureHostAvailable)
            tryVerify(function () { return panel.host !== null })
        waitForRendering(panel)
        panel.controller.setPicture(1920, 1080, Qt.rect(0, 0, 0, 0))
        verify(panel.controller.hasPicture)
        return panel
    }

    // ---- WI-1.405 wiring ---------------------------------------------------------------------------------------

    function test_welcomeWithoutFile() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel !== null)
        verify(findByName(panel, "welcomePage").visible)
        verify(!findByName(panel, "pictureViewLoader").active)
        verify(!findByName(panel, "pictureHeader").visible)
        compare(panel.host, null)
    }

    function test_pictureViewWithFile() {
        const panel = createTemporaryObject(panelComponent, testCase)
        Project.openFile(Qt.resolvedUrl("tst_picture.qml"))
        compare(Project.fileCount, 1)
        tryVerify(function () { return !findByName(panel, "welcomePage").visible })
        verify(findByName(panel, "pictureHeader").visible)
        const loader = findByName(panel, "pictureViewLoader")
        compare(loader.active, Platform.pictureHostAvailable)
        if (Platform.pictureHostAvailable) {
            tryVerify(function () { return panel.host !== null })
            compare(panel.host.objectName, "pictureHost")
            verify(!panel.host.hasPicture)  // nothing decoded yet: the §11.8 sentence shows
            compare(panel.host.zoom, 0)     // fit
        }
    }

    // ---- WI-1.456 ----------------------------------------------------------------------------------------------

    // AT1: Given a frame at zoom 1, When the wheel turns at device (400,300) so zoom becomes 2, Then the image point
    // under the cursor is unchanged (pick() before/after equal).
    function test_at1_wheelZoomKeepsPointUnderCursor() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const c = panel.controller
        c.zoomTo(1)
        compare(c.zoom, 1)
        const dpr = c.viewportWidth / input.width
        const x = 400 / dpr
        const y = 300 / dpr
        const before = c.pick(400, 300)
        verify(before.x >= 0)
        mouseWheel(input, x, y, 0, 120)
        compare(c.zoom, 2)
        compare(c.pick(400, 300), before)
        if (Platform.pictureHostAvailable) {
            compare(panel.host.zoom, 2)  // the host draws with the controller's ViewState
            compare(panel.host.panX, c.panX)
            compare(panel.host.panY, c.panY)
        }
    }

    // AT2: Given a frame shown, When the picture is Ctrl+clicked, Then Selection.probe is set and the crosshair drawn.
    // The crosshair is the renderer's overlay pass 12 (WI-2.436, issue #650): the panel hands the probe to the host,
    // and app/tests/picture/test_picture_host.cpp checks the drawn pixels.
    function test_at2_ctrlClickPinsProbeAndDrawsCrosshair() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const c = panel.controller
        c.zoomTo(1)
        const dpr = c.viewportWidth / input.width
        const expected = c.pick(250 * dpr, 180 * dpr)
        mouseClick(input, 250, 180, Qt.LeftButton, Qt.ControlModifier)
        compare(Selection.probe, expected)
        compare(Selection.origin, "picture")
        compare(c.probe, expected)
        verify(findByName(panel, "probeCrosshairH") === null)  // no scene-graph marker any more (FR-GUI-030)
        if (Platform.pictureHostAvailable)
            compare(panel.host.probe, expected)
        // Panning keeps the probe on its sample.
        c.panBy(-30 * dpr, 0)
        compare(Selection.probe, expected)
        // Ctrl+click on the pinned sample (now 30 px further left) unpins.
        mouseClick(input, 220, 180, Qt.LeftButton, Qt.ControlModifier)
        compare(Selection.probe, Qt.point(-1, -1))
        if (Platform.pictureHostAvailable)
            compare(panel.host.probe, Qt.point(-1, -1))
    }

    // FR-GUI-009 (#2043): a left click selects the block under it; the panel asks blockClicker(x, y, repeat) with the
    // luma sample and whether it is a repeat (± 2 device px of the last click). The model's cycling is tested in C++
    // (test_selection_info_model.cpp), so the stand-in here records the calls.
    function recordClicks(panel) {
        const calls = []
        panel.blockClicker = function (x, y, repeat) { calls.push({x: x, y: y, repeat: repeat}); return true }
        return calls
    }

    function test_2043_leftClickSelectsAndRepeatsAtTheSameSpot() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const c = panel.controller
        c.zoomTo(1)
        const calls = recordClicks(panel)
        const dpr = c.viewportWidth / input.width
        mouseClick(input, 250, 180)
        compare(calls.length, 1)
        compare(Qt.point(calls[0].x, calls[0].y), c.pick(250 * dpr, 180 * dpr))
        compare(calls[0].repeat, false)  // the first click at a position
        mouseClick(input, 250, 180)
        compare(calls.length, 2)
        compare(calls[1].repeat, true)
    }

    function test_2043_repeatNeedsWithinTwoDevicePixels() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const c = panel.controller
        c.zoomTo(1)
        const calls = recordClicks(panel)
        const dpr = c.viewportWidth / input.width
        mouseClick(input, 250, 180)
        mouseClick(input, 251, 180)  // 1 logical px = dpr device px, at most 2 for dpr <= 2
        compare(calls[1].repeat, dpr <= 2)
        mouseClick(input, 254, 180)  // at least 3 device px from the last click
        compare(calls[2].repeat, false)
        mouseClick(input, 254, 180)
        compare(calls[3].repeat, true)
    }

    function test_2043_dragPansAndDoesNotSelect() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const c = panel.controller
        c.zoomTo(2)
        const calls = recordClicks(panel)
        const panBefore = c.panX
        mousePress(input, 300, 200)
        mouseMove(input, 340, 200)
        mouseRelease(input, 340, 200)
        verify(c.panX !== panBefore)
        compare(calls.length, 0)
    }

    function test_2043_ctrlClickPinsTheProbeAndDoesNotSelect() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const c = panel.controller
        c.zoomTo(1)
        const calls = recordClicks(panel)
        mouseClick(input, 250, 180, Qt.LeftButton, Qt.ControlModifier)
        compare(calls.length, 0)
        verify(Selection.probe.x >= 0)
    }

    function test_2043_playerLayoutClickDoesNotSelect() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const c = panel.controller
        c.zoomTo(1)
        const calls = recordClicks(panel)
        panel.bare = true  // the player layout: its taps are for the player, its long-press selects
        mouseClick(input, 250, 180)
        compare(calls.length, 0)
    }

    function test_2043_clickOutsideThePictureSelectsNothing() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const c = panel.controller
        c.zoomTo(0.25)  // the 1920 x 1080 picture is smaller than the view: its edge is inside the panel
        const calls = recordClicks(panel)
        mouseClick(input, 2, 2)
        compare(calls.length, 0)
    }

    // AT3: Given the Picture focused, When keys 1–5 are pressed, Then ViewState.plane_mode reads 0–4.
    function test_at3_keysSelectPlanes() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        panel.stage.requestActivate()
        tryVerify(function () { return panel.stage.active })
        input.forceActiveFocus()
        tryVerify(function () { return input.activeFocus })
        const keys = [Qt.Key_5, Qt.Key_4, Qt.Key_3, Qt.Key_2, Qt.Key_1]
        for (let i = 0; i < keys.length; ++i) {
            keyClick(keys[i])
            compare(panel.controller.planeMode, 4 - i)
            if (Platform.pictureHostAvailable)
                compare(panel.host.planeMode, 4 - i)
        }
        // The header's segmented control follows and sets the same state.
        mouseClick(findByName(panel, "plane_V"))
        compare(panel.controller.planeMode, 3)
        verify(findByName(panel, "plane_V").checked)
    }

    function test_shellActionsDriveZoomAndPlanes() {
        const panel = openPanel()
        const c = panel.controller
        verify(c.fit)
        fakeActions.activated("view.zoom.100")
        compare(c.zoom, 1)
        fakeActions.activated("view.zoom.in")
        compare(c.zoom, 2)
        fakeActions.activated("view.plane.gray")
        compare(c.planeMode, 4)
        fakeActions.activated("view.zoom.fit")
        verify(c.fit)
    }

    function test_dragPansAndDoubleClickFits() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const c = panel.controller
        c.zoomTo(1)
        const dpr = c.viewportWidth / input.width
        const panX = c.panX
        const panY = c.panY
        mouseDrag(input, 300, 300, 60, 40, Qt.LeftButton)
        verify(Math.abs(c.panX - (panX - 60 * dpr)) <= 1, "panX " + c.panX)
        verify(Math.abs(c.panY - (panY - 40 * dpr)) <= 1, "panY " + c.panY)
        verify(!c.panning)
        mouseDoubleClickSequence(input, 300, 300)
        verify(c.fit)
    }

    function test_shiftDragDrawsSelectionRectAndEscClears() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const c = panel.controller
        c.zoomTo(1)
        mouseDrag(input, 200, 200, 50, 30, Qt.LeftButton, Qt.ShiftModifier)
        const r = Selection.selectionRect
        verify(r.width > 0 && r.height > 0, "rect " + r)
        compare(r.x % 4, 0)
        compare(r.y % 4, 0)
        compare(r.width % 4, 0)
        if (Platform.pictureHostAvailable)
            compare(panel.host.selectionRect, r)  // drawn by the renderer (WI-2.436)
        panel.stage.requestActivate()
        tryVerify(function () { return panel.stage.active })
        input.forceActiveFocus()
        tryVerify(function () { return input.activeFocus })
        keyClick(Qt.Key_Escape)
        compare(Selection.selectionRect.width, 0)
        if (Platform.pictureHostAvailable)
            compare(panel.host.selectionRect.width, 0)
    }

    function test_hoverShowsReadout() {
        const panel = openPanel()
        const input = findByName(panel, "pictureInput")
        const c = panel.controller
        c.zoomTo(1)
        c.sampleReader = function (x, y) { return [x % 256, 128, 64] }
        panel.stage.requestActivate()
        tryVerify(function () { return panel.stage.active })
        mouseMove(input, 90, 90)
        mouseMove(input, 100, 100)
        const p = c.hover
        verify(p.x >= 0)
        // The read-out is in the status bar now (WI-1.474, tst_status_bar.qml); the panel hands it over.
        compare(findByName(panel, "pictureReadout"), null)
        const text = panel.cursorText
        compare(text.indexOf("x " + p.x + " y " + p.y), 0)
        verify(text.indexOf("Y " + (p.x % 256) + " U 128 V 64") > 0, text)
        compare(panel.zoomText, "100 %")
        OverlayModes.hex = true  // the H / D toggle (FR-PLN-002)
        verify(panel.cursorText.indexOf("Y 0x" + (p.x % 256).toString(16).toUpperCase() + " U 0x80 V 0x40") > 0, panel.cursorText)
        OverlayModes.hex = false
        verify(panel.cursorText.indexOf("Y " + (p.x % 256) + " U 128 V 64") > 0, panel.cursorText)
    }
    // ---- Compare controls (WI-2.486) ------------------------------------------------------------------------------

    function test_compareComboNeedsB() {
        const panel = openPanel()
        const combo = findByName(panel, "compareCombo")
        verify(combo !== null)
        verify(!combo.enabled)
        panel.compare.setFileB(10)
        verify(combo.enabled)
        compare(combo.count, 7)
        panel.compare.nextMode()
        compare(combo.currentIndex, 1)
        verify(!findByName(panel, "compareDivider").visible)
    }

    // #1468: in Side by side on a narrow panel (the Pixel Fold) Swap A/B and Find first mismatch ran under the plane
    // buttons. Now the compare controls take a second header row when the two do not fit, and never overlap them.
    function test_compareControlsNeverOverlapThePlanes() {
        const panel = openPanel()
        panel.compare.setFileB(10)
        panel.compare.mode = CompareController.SideBySide
        const header = findByName(panel, "pictureHeader")
        const strip = findByName(panel, "compareStrip")
        const planes = findByName(panel, "planeSelector")
        const find = findByName(panel, "compareFindMismatch")
        verify(header && strip && planes && find && find.visible)
        const widths = [900, 520, 300]
        for (let i = 0; i < widths.length; ++i) {
            panel.width = widths[i]
            waitForRendering(panel)
            const s = strip.mapToItem(header, 0, 0, strip.width, strip.height)
            const p = planes.mapToItem(header, 0, 0, planes.width, planes.height)
            const apart = s.x + s.width <= p.x || s.y >= p.y + p.height || s.y + s.height <= p.y
            verify(apart, "width " + widths[i] + ": compare " + JSON.stringify(s) + " planes " + JSON.stringify(p))
            verify(s.x >= 0 && s.x + s.width <= header.width, "width " + widths[i] + ": strip " + JSON.stringify(s))
            verify(s.y + s.height <= header.height && p.y + p.height <= header.height)
        }
        verify(header.stacked)
        // At 300 px the row is wider than the panel: it scrolls sideways to Find first mismatch.
        verify(strip.interactive)
        strip.contentX = strip.contentWidth - strip.width
        const f = find.mapToItem(strip, 0, 0, find.width, find.height)
        verify(f.x >= 0 && f.x + f.width <= strip.width + 0.5, JSON.stringify(f))
        // Wide again: one row.
        panel.width = 900
        tryVerify(function () { return !header.stacked })
        verify(!strip.interactive)
    }

    function test_splitDividerTrackMovesTheDivider() {
        const panel = openPanel()
        panel.compare.setFileB(10)
        panel.compare.mode = CompareController.SplitVertical
        const divider = findByName(panel, "compareDivider")
        verify(divider.visible)
        const track = findByName(panel, "compareDividerTrack")
        mouseClick(track, divider.width * 0.25, 5)
        verify(Math.abs(panel.compare.splitPosition - 0.25) <= 0.01, "split " + panel.compare.splitPosition)
    }

    function test_cKeyCyclesWithPanelFocus() {
        const panel = openPanel()
        panel.compare.setFileB(10)
        panel.stage.requestActivate()
        tryVerify(function () { return panel.stage.active })
        const input = findByName(panel, "pictureInput")
        input.forceActiveFocus()
        tryVerify(function () { return input.activeFocus })
        const order = [1, 2, 3, 4, 5, 6]
        for (let i = 0; i < order.length; ++i) {
            keyClick(Qt.Key_C)
            compare(panel.compare.mode, order[i])
        }
        keyClick(Qt.Key_X)
        verify(panel.compare.swapped)
    }

    // ---- WI-2.491: panel_state wiring (the QML calls of PicturePanel.qml and Main.qml) --------------------------

    // #1179: the status text of Dual view sat in the header between the lock row and the overlay combos and had no
    // width left at 1080p, so `dualStatus.text` was right while nothing showed. Check what is on screen: the label is
    // visible, has width, is not elided, and sits in the status strip.
    function test_dualStatusShowsInTheStatusStripAt1920() {
        const panel = createTemporaryObject(widePanelComponent, testCase)
        verify(panel !== null)
        Project.openFile(Qt.resolvedUrl("tst_picture.qml"))
        compare(Project.fileCount, 1)
        const strip = findByName(panel, "pictureStatusStrip")
        const status = findByName(panel, "dualStatus")
        verify(strip !== null && status !== null)
        verify(!strip.visible)  // Dual view is off: no strip
        verify(!status.visible)  // Dual view is off
        panel.dual.active = true
        tryVerify(function () { return status.visible })
        compare(status.text, "")  // every lock on: nothing differs between A and B
        panel.dual.lockOverlay = false
        compare(status.text.indexOf("overlay A F"), 0)
        verify(status.width > 0)
        verify(status.paintedWidth > 0)
        verify(!status.truncated)
        const statusX = status.mapToItem(strip, 0, 0).x
        verify(statusX >= 0)
        verify(statusX + status.width <= strip.width)
    }

    function test_panelStateDual() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel !== null)
        Project.closeAll()
        verify(!Project.dirty)
        panel.dual.arrangement = 1  // DualViewController.Vertical
        verify(Project.dirty)
        compare(Project.panelState().dual.arrangement, "vertical")
    }

    function test_panelStateOverlayModes() {
        Project.attachOverlayModes(OverlayModes)  // what Main.qml does once at start-up
        Project.closeAll()
        verify(!Project.dirty)
        OverlayModes.hasAnalysis = true
        OverlayModes.mode = 3
        verify(Project.dirty)
        compare(Project.panelState().overlay_modes.mode, 3)
        OverlayModes.mode = 1
    }

    // ---- #1501: renderer errors beside the picture, the §10.2.7 error state, Diagnostics --------------------------

    function errorPanel() {
        if (!Platform.pictureHostAvailable)
            skip("this build has no PictureHost")
        const panel = openPanel()
        DiagnosticsModel.clear()
        return panel
    }

    // (a) An overlay-style error with a picture: the badge, no error state, one Diagnostics row however many reports.
    function test_1501_overlayErrorIsABadge() {
        const panel = errorPanel()
        const message = "RND-0002 renderer init failed: overlays: overlay passes need libplacebo's Vulkan backend"
        panel.host.setRendererStateForTest(message, false)
        const badge = findByName(panel, "pictureRenderError")
        tryVerify(function () { return badge.visible })  // statsChanged is queued
        compare(findByName(panel, "pictureRenderErrorText").text, message)
        verify(!findByName(panel, "pictureEmptyState").visible)
        tryCompare(DiagnosticsModel, "errorCount", 1)
        for (let i = 0; i < 3; ++i) {
            panel.host.update()  // more frames, more statsChanged
            waitForRendering(panel)
        }
        compare(DiagnosticsModel.errorCount, 1)
        // The badge sits at the bottom left while no decode error is shown.
        verify(!findByName(panel, "pictureDecodeError").visible)
        compare(badge.y + badge.height, badge.parent.height - OvtStyle.spacing)

        // (b) the same message again adds no row; (c) a new one adds one.
        panel.host.setRendererStateForTest("", false)
        tryVerify(function () { return !badge.visible })
        panel.host.setRendererStateForTest(message, false)
        tryVerify(function () { return badge.visible })
        waitForRendering(panel)
        compare(DiagnosticsModel.errorCount, 1)
        panel.host.setRendererStateForTest("RND-0040 no HDR surface format; falling back to Srgb8", false)
        tryVerify(function () { return DiagnosticsModel.warningCount === 1 })
        compare(DiagnosticsModel.errorCount, 1)
        panel.host.setRendererStateForTest("", false)
    }

    // The badge sits above the compare mode's centred "B: decoding…" line (#1494), never over it.
    function test_1501_badgeClearsTheCompareLine() {
        const panel = errorPanel()
        panel.host.setRendererStateForTest("RND-0040 no HDR surface format; falling back to Srgb8", false)
        const badge = findByName(panel, "pictureRenderError")
        tryVerify(function () { return badge.visible })
        const line = findByName(panel, "compareDecodingB")
        verify(line !== null)
        line.text = "B: decoding frame 12…"
        line.visible = true  // a temporary panel: the binding of a pair being decoded is not needed here
        waitForRendering(panel)
        const b = badge.mapToItem(panel, 0, 0, badge.width, badge.height)
        const l = line.mapToItem(panel, 0, 0, line.width, line.height)
        verify(b.y + b.height <= l.y, "badge bottom " + (b.y + b.height) + " is below the line's top " + l.y)
        panel.host.setRendererStateForTest("", false)
    }

    // The badge also clears the "B not in step" line of compare playback (#1531), alone or above the decoding line.
    function test_1501_badgeClearsTheNotInStepLine() {
        const panel = errorPanel()
        panel.host.setRendererStateForTest("RND-0040 no HDR surface format; falling back to Srgb8", false)
        const badge = findByName(panel, "pictureRenderError")
        tryVerify(function () { return badge.visible })
        const notInStep = findByName(panel, "compareNotInStepB")
        const decoding = findByName(panel, "compareDecodingB")
        verify(notInStep !== null && decoding !== null)
        notInStep.text = "B not in step (frame 12)"
        notInStep.visible = true  // a temporary panel: the binding of a lagging B is not needed here
        waitForRendering(panel)
        let b = badge.mapToItem(panel, 0, 0, badge.width, badge.height)
        let n = notInStep.mapToItem(panel, 0, 0, notInStep.width, notInStep.height)
        verify(b.y + b.height <= n.y, "badge bottom " + (b.y + b.height) + " is below the line's top " + n.y)
        decoding.text = "B: decoding frame 13…"
        decoding.visible = true
        waitForRendering(panel)
        b = badge.mapToItem(panel, 0, 0, badge.width, badge.height)
        n = notInStep.mapToItem(panel, 0, 0, notInStep.width, notInStep.height)
        const d = decoding.mapToItem(panel, 0, 0, decoding.width, decoding.height)
        verify(n.y + n.height <= d.y, "the not-in-step line overlaps the decoding line")
        verify(b.y + b.height <= n.y, "badge bottom " + (b.y + b.height) + " is below the line's top " + n.y)
        notInStep.visible = false
        decoding.visible = false
        panel.host.setRendererStateForTest("", false)
    }

    // (d) Nothing drawn: the error state with the message, no badge, and its Diagnostics row.
    function test_1501_noPictureShowsTheErrorState() {
        const panel = errorPanel()
        const message = "could not create the picture pipeline"
        panel.host.setRendererStateForTest(message, true)
        const empty = findByName(panel, "pictureEmptyState")
        tryVerify(function () { return empty.visible && empty.text === message })
        verify(!findByName(panel, "pictureRenderError").visible)
        tryCompare(DiagnosticsModel, "errorCount", 1)
        panel.host.setRendererStateForTest("", false)
    }

    // The Details link opens the Diagnostics panel.
    function test_1501_detailsOpensDiagnostics() {
        const panel = errorPanel()
        panel.host.setRendererStateForTest("RND-0002 renderer init failed: overlays: x", false)
        tryVerify(function () { return findByName(panel, "pictureRenderError").visible })
        DockModel.closePanel("diagnostics")
        verify(DockModel.openPanels.indexOf("diagnostics") < 0)
        findByName(panel, "pictureRenderErrorDetails").linkActivated("diagnostics")
        verify(DockModel.openPanels.indexOf("diagnostics") >= 0)
        panel.host.setRendererStateForTest("", false)
    }

    // (e) The monitor window's view shows the badge but adds no row: the main window's view reports it.
    function test_1501_monitorAddsNoDiagnostics() {
        if (!Platform.pictureHostAvailable)
            skip("this build has no PictureHost")
        Project.openFile(Qt.resolvedUrl("tst_picture.qml"))
        const panel = createTemporaryObject(monitorPanelComponent, testCase)
        verify(panel !== null)
        tryVerify(function () { return panel.host !== null })
        DiagnosticsModel.clear()
        panel.host.setRendererStateForTest("RND-0002 renderer init failed: overlays: x", false)
        tryVerify(function () { return findByName(panel, "pictureRenderError").visible })
        waitForRendering(panel)
        compare(DiagnosticsModel.errorCount, 0)
        panel.host.setRendererStateForTest("", false)
    }

    // ---- WI-A.408a AT3 (Spec rc126 (#1530)): a pass the renderer cannot run is a Warning, not an error ----------

    function test_1530_unavailablePassIsOneWarningRow() {
        const panel = errorPanel()
        OverlayModes.setUnavailableModes(0)
        panel.host.setRendererStateForTest("", false)  // no error, and a picture when the host has none
        panel.host.setRendererCapsForTest(1, true)     // OverlayPass::Fill
        tryCompare(DiagnosticsModel, "warningCount", 1)
        for (let i = 0; i < 3; ++i) {
            panel.host.update()  // more frames, more stats syncs
            waitForRendering(panel)
        }
        compare(DiagnosticsModel.warningCount, 1)
        compare(DiagnosticsModel.errorCount, 0)
        compare(panel.host.lastError, "")
        verify(!findByName(panel, "pictureRenderError").visible)  // no badge
        verify(!findByName(panel, "pictureEmptyState").visible)   // the picture still renders
        compare(panel.host.overlayPassMessage(1), "RND-0080 overlay pass fill unavailable: forced by the test")
        verify(!OverlayModes.modeAvailable(5))
        verify(OverlayModes.modeText(5).endsWith("n/a (renderer)"))
        verify(OverlayModes.modeAvailable(1))

        // The measurements too: one more Warning row, and the false colour view is n/a.
        panel.host.setRendererCapsForTest(1, false)
        tryCompare(DiagnosticsModel, "warningCount", 2)
        verify(!panel.host.measurementsAvailable)
        verify(!OverlayModes.modeAvailable(12))
        OverlayModes.setRendererCaps(0, true)
    }
}
