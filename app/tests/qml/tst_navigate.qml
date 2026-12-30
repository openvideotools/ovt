// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.469 (chapter 11 §11.2.3 Navigate, §11.2.4 toolbar, §11.4.3 keys; FR-DEC-009): the Navigate keys, the Navigate
// menu entries and the toolbar's Step buttons and frame box move the Selection through a REAL opened file (an in-tree
// H.264 .mp4, opened by Project and indexed by StreamSessions as in the application), in decode and in display order.
// The shell pieces are the real ones: Actions, ShortcutLayer, MainToolBar, the Timeline panel over the file's index.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "Navigate"
    width: 1200
    height: 400
    visible: true
    when: windowShown

    readonly property url clip: Qt.resolvedUrl("../../../core/tests/data/container_stream/h264.mp4")

    Actions {
        id: actions
    }

    ShortcutLayer {
        id: layer

        actions: actions
    }

    MainToolBar {
        id: toolBar

        actions: actions
        width: 1200
    }

    Component {
        id: hexComponent

        HexPanel {
            width: 800
            height: 300
            streamIndex: StreamSessions.activeIndex
            shellActions: actions
        }
    }

    Component {
        id: textFieldComponent

        TextField {
            width: 200
            text: "frame"
        }
    }

    Component {
        id: containerComponent

        ContainerPanel {
            width: 900
            height: 300
        }
    }

    Component {
        id: syntaxComponent

        SyntaxPanel {
            width: 900
            height: 300
            streamIndex: StreamSessions.activeIndex
        }
    }

    Component {
        id: pictureComponent

        PicturePanel {
            width: 600
            height: 400
            panelId: "picture"
            shellActions: actions
        }
    }

    Component {
        id: timelineComponent

        TimelinePanel {
            width: 800
            height: 200
            index: StreamSessions.activeIndex
        }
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

    // The shown arrows of rows with children (TreeArrow with objectName `name`) under `item`.
    function shownArrows(item, name, out) {
        if (item.objectName === name && item.visible && item.opacity === 1)
            out.push(item)
        const kids = item.children
        for (let i = 0; i < kids.length; ++i)
            shownArrows(kids[i], name, out)
        return out
    }

    // The pixels of `item`'s grab that differ from its top-left corner, which a TreeArrow never covers.
    function drawnPixelCount(item) {
        // grabImage(item) crops the window at the item's position in its PARENT (seen with Qt 6.8.3), so crop the whole window here.
        const image = grabImage(testCase)
        const origin = item.mapToItem(testCase, 0, 0)
        const x0 = Math.round(origin.x)
        const y0 = Math.round(origin.y)
        const w = Math.round(item.width)
        const h = Math.round(item.height)
        const bg = image.pixel(x0, y0)
        const drawn = function (c) { return Math.abs(c.r - bg.r) + Math.abs(c.g - bg.g) + Math.abs(c.b - bg.b) > 0.3 }
        let n = 0
        for (let y = 0; y < h; ++y) {
            for (let x = 0; x < w; ++x) {
                if (drawn(image.pixel(x0 + x, y0 + y)))
                    ++n
            }
        }
        return n
    }

    function initTestCase() {
        StreamSessions.bind(Project, JobsModel, AnalysisHost, Selection)
        FrameNavigator.bind(StreamSessions, Selection)
    }

    function init() {
        // Shortcuts need an active window. Offscreen it is active at once; under xcb (the OpenGL lane, #1875) only
        // once asked. Here, so that no shortcut test depends on another having run first.
        testCase.Window.window.requestActivate()
        tryVerify(function () { return testCase.Window.window.active }, 5000, "the test window becomes active")
        Project.closeAll()
        Selection.clearSelection("test")
        Keymap.resetAll()
        layer.blocked = false
        OverlayModes.setUnavailableModes(0)
        Project.openFile(clip)
        tryVerify(function () { return FrameNavigator.available }, 20000)
        StreamSessions.activeIndex.displayOrder = false
    }

    function cleanup() {
        Project.closeAll()
    }

    // Selects position 0 of the current order the way the frame box does.
    function toFirst() {
        if (FrameNavigator.position !== 0)  // a file opens on its first frame (WI-2.486c)
            verify(FrameNavigator.goToPosition(0))
        compare(FrameNavigator.position, 0)
    }

    function test_menuItemsAreEnabledWithAFile() {
        const ids = ["navigate.next", "navigate.previous", "navigate.next10", "navigate.previous10", "navigate.first",
                     "navigate.last", "navigate.nextKey", "navigate.previousKey", "navigate.nextType.i",
                     "navigate.nextType.p", "navigate.nextType.b", "navigate.nextType.temporalId",
                     "navigate.previousType.b", "navigate.nextSameType", "navigate.nextDecode",
                     "navigate.previousDecode", "navigate.nextGop", "navigate.previousGop", "navigate.forwardSecond",
                     "navigate.backSecond"]
        for (let i = 0; i < ids.length; ++i)
            verify(actions.isEnabled(ids[i]), ids[i])
        // Play/pause (WI-1.470, tst_playback.qml binds Playback; this file does not) and the error moves (WI-1.462).
        verify(!actions.isEnabled("navigate.playPause"))
        Project.closeAll()
        tryVerify(function () { return !FrameNavigator.available })
        for (let i = 0; i < ids.length; ++i)
            verify(!actions.isEnabled(ids[i]), ids[i] + " without a file")
    }

    function test_arrowKeysInBothOrders() {
        const index = StreamSessions.activeIndex
        const orders = [false, true]
        for (let o = 0; o < orders.length; ++o) {
            index.displayOrder = orders[o]
            toFirst()
            keyClick(Qt.Key_Right)
            compare(FrameNavigator.position, 1)
            compare(Selection.frameDecodeIndex, index.decodeIndexAt(1))
            compare(Selection.frameDisplayIndex, index.displayIndexOf(Selection.frameDecodeIndex))
            keyClick(Qt.Key_Right)
            keyClick(Qt.Key_Right)
            compare(FrameNavigator.position, 3)
            keyClick(Qt.Key_Left)
            compare(FrameNavigator.position, 2)
            keyClick(Qt.Key_Right, Qt.ShiftModifier)
            compare(FrameNavigator.position, 12 < index.frameCount ? 12 : index.frameCount - 1)
            keyClick(Qt.Key_Home)
            compare(FrameNavigator.position, 0)
            keyClick(Qt.Key_End)
            compare(FrameNavigator.position, index.frameCount - 1)
            keyClick(Qt.Key_Right)  // the end: nothing happens
            compare(FrameNavigator.position, index.frameCount - 1)
        }
        // The decode-order keys move by decode index whatever the order is.
        index.displayOrder = true
        toFirst()
        const d = Selection.frameDecodeIndex
        keyClick(Qt.Key_Period)
        compare(Selection.frameDecodeIndex, d + 1)
        keyClick(Qt.Key_Comma)
        compare(Selection.frameDecodeIndex, d)
    }

    function test_rebindingTheStepKey() {
        compare(Keymap.setKeys("action.navigate.next", ["J"]), "")
        toFirst()
        keyClick(Qt.Key_J)
        compare(FrameNavigator.position, 1)
    }

    function test_stepButtonsAndFrameBox() {
        const back = findByName(toolBar, "stepBackButton")
        const forward = findByName(toolBar, "stepForwardButton")
        const box = findByName(toolBar, "frameSpinBox")
        verify(back && forward && box)
        verify(box.enabled)
        compare(box.to, StreamSessions.activeIndex.frameCount - 1)
        toFirst()
        verify(!back.enabled)
        verify(forward.enabled)
        forward.clicked()
        compare(FrameNavigator.position, 1)
        compare(box.value, 1)
        verify(back.enabled)
        forward.clicked()
        back.clicked()
        compare(FrameNavigator.position, 1)
        // The box's own Up key, as a user presses it (a QML assignment would break the value binding, which the real
        // control never does; increase() does not emit valueModified).
        box.contentItem.forceActiveFocus()
        tryVerify(function () { return box.contentItem.activeFocus })
        for (let i = 0; i < 4; ++i)
            keyClick(Qt.Key_Up)
        compare(box.value, 5)
        compare(FrameNavigator.position, 5)
        compare(Selection.frameDecodeIndex, StreamSessions.activeIndex.decodeIndexAt(5))
        verify(FrameNavigator.navigate("navigate.last"))
        verify(!forward.enabled)
        // Without a file the controls are disabled.
        Project.closeAll()
        tryVerify(function () { return !FrameNavigator.available })
        verify(!back.enabled && !forward.enabled && !box.enabled)
    }

    function test_menuTriggerMovesTheSelection() {
        toFirst()
        actions.trigger("navigate.next")
        compare(FrameNavigator.position, 1)
        actions.trigger("navigate.next10")
        compare(FrameNavigator.position, Math.min(11, StreamSessions.activeIndex.frameCount - 1))
        actions.trigger("navigate.first")
        compare(FrameNavigator.position, 0)
    }

    // The Timeline's own ← / → (§11.3.1) and the window shortcut must not both step: one press, one frame, in either
    // order, whichever of them handles the key.
    function test_arrowWithTheTimelineFocusedStepsOnce() {
        const panel = createTemporaryObject(timelineComponent, testCase)
        verify(panel !== null)
        const chart = panel.chart
        for (let o = 0; o < 2; ++o) {
            StreamSessions.activeIndex.displayOrder = o === 1
            toFirst()
            chart.forceActiveFocus()
            keyClick(Qt.Key_Right)
            compare(FrameNavigator.position, 1)
            keyClick(Qt.Key_Right)
            compare(FrameNavigator.position, 2)
            keyClick(Qt.Key_Left)
            compare(FrameNavigator.position, 1)
            compare(chart.selectedFrame, Selection.frameDecodeIndex)
        }
    }

    // Typing in a text control must not step frames: the TextInput claims these keys in ShortcutOverride, which this
    // Qt version has to be shown to do (the toolbar's frame box and a plain TextField, as the Syntax search field is).
    function test_typingInTextFieldsDoesNotStep() {
        const box = findByName(toolBar, "frameSpinBox")
        const field = createTemporaryObject(textFieldComponent, testCase)
        verify(box && field)
        verify(FrameNavigator.goToPosition(5))
        const keys = [[Qt.Key_Left, 0], [Qt.Key_Right, 0], [Qt.Key_Home, 0], [Qt.Key_End, 0],
                      [Qt.Key_Right, Qt.ControlModifier], [Qt.Key_Left, Qt.ControlModifier], [Qt.Key_Space, 0],
                      [Qt.Key_Right, Qt.ShiftModifier], [Qt.Key_Period, 0]]
        const targets = [box.contentItem, field]
        for (let t = 0; t < targets.length; ++t) {
            targets[t].forceActiveFocus()
            tryVerify(function () { return targets[t].activeFocus })
            for (let i = 0; i < keys.length; ++i) {
                keyClick(keys[i][0], keys[i][1])
                compare(FrameNavigator.position, 5, "target " + t + " key " + i)
            }
        }
        // The box's own Up / Down still change its value (and so the frame, through onValueModified).
        box.contentItem.forceActiveFocus()
        keyClick(Qt.Key_Up)
        compare(box.value, 6)
    }

    // The Picture panel focused: one → is one frame, and Space still reaches its pan mode (Playback is not bound here, so play/pause is disabled).
    function test_picturePanelKeys() {
        const panel = createTemporaryObject(pictureComponent, testCase)
        verify(panel !== null)
        const input = findByName(panel, "pictureInput")
        verify(input !== null)
        verify(FrameNavigator.goToPosition(2))
        input.forceActiveFocus()
        tryVerify(function () { return input.activeFocus })
        keyClick(Qt.Key_Right)
        compare(FrameNavigator.position, 3)
        keyClick(Qt.Key_Left)
        compare(FrameNavigator.position, 2)
        verify(!actions.isEnabled("navigate.playPause"))
        keyPress(Qt.Key_Space)
        verify(input.spaceHeld)
        keyRelease(Qt.Key_Space)
        verify(!input.spaceHeld)
        compare(FrameNavigator.position, 2)
    }

    // ← / → in the Container and Syntax trees collapse and expand the active row instead of stepping (§11.4.3).
    function test_containerTreeArrowsExpandAndCollapse() {
        const panel = createTemporaryObject(containerComponent, testCase)
        verify(panel !== null)
        tryCompare(panel.boxes, "state", "ready")
        let row = -1
        for (let r = 0; r < panel.boxTree.rows; ++r) {
            if (panel.boxes.data(panel.boxTree.modelIndex(Qt.point(0, r)), ContainerTreeModel.PathRole) === "moov")
                row = r
        }
        verify(row >= 0)
        verify(FrameNavigator.goToPosition(4))
        panel.boxTree.activeRow = row
        panel.boxTree.forceActiveFocus()
        tryVerify(function () { return panel.boxTree.activeFocus })
        verify(!panel.boxTree.isExpanded(row))
        keyClick(Qt.Key_Right)
        tryVerify(function () { return panel.boxTree.isExpanded(row) })
        keyClick(Qt.Key_Left)
        tryVerify(function () { return !panel.boxTree.isExpanded(row) })
        compare(FrameNavigator.position, 4)
        // With no active row the key is the window's again.
        panel.boxTree.activeRow = -1
        keyClick(Qt.Key_Right)
        compare(FrameNavigator.position, 5)
    }

    // The Container panel's field table claims ← / → the same way: they open and close the active field (WI-1.460).
    function test_containerFieldTableArrowsDoNotStep() {
        const panel = createTemporaryObject(containerComponent, testCase, { height: 700 })
        verify(panel !== null)
        tryCompare(panel.boxes, "state", "ready")
        // Step first: a frame selection makes the box holding its bytes current, which would replace tkhd's fields.
        verify(FrameNavigator.goToPosition(4))
        verify(panel.boxes.selectByPath("moov/trak/tkhd", "test"))
        verify(panel.boxes.fields.fieldCount > 0)
        const fields = panel.boxes.fields
        let field = null
        for (let r = 0; r < fields.rowCount() && field === null; ++r) {
            if (fields.hasChildren(fields.index(r, 0)))
                field = fields.index(r, 0)
        }
        verify(field !== null, "tkhd has a field with children")
        tryVerify(function () { return panel.fieldTree.rowAtIndex(field) >= 0 })
        const row = panel.fieldTree.rowAtIndex(field)
        panel.fieldTree.activeRow = row
        panel.fieldTree.forceActiveFocus()
        tryVerify(function () { return panel.fieldTree.activeFocus })
        verify(!panel.fieldTree.isExpanded(row))
        keyClick(Qt.Key_Right)
        tryVerify(function () { return panel.fieldTree.isExpanded(row) })
        keyClick(Qt.Key_Left)
        tryVerify(function () { return !panel.fieldTree.isExpanded(row) })
        compare(FrameNavigator.position, 4)
        // With no active field the key is the window's again.
        panel.fieldTree.activeRow = -1
        keyClick(Qt.Key_Right)
        compare(FrameNavigator.position, 5)
    }

    function test_syntaxTreeArrowsExpandAndCollapse() {
        const panel = createTemporaryObject(syntaxComponent, testCase)
        verify(panel !== null)
        // The first unit of the file whose headers have a tree.
        let found = false
        for (let u = 0; u < 40 && !found; ++u) {
            Selection.selectUnit(u, "test")
            tryCompare(panel.syntaxTree, "unitIndex", u)
            found = panel.syntaxTree.nodeCount > 0
        }
        verify(found)
        tryVerify(function () { return panel.tree.rows > 0 })
        // #1863: a row with children shows an arrow that really draws (pixels, not only properties).
        waitForRendering(panel)
        const arrows = shownArrows(panel, "syntaxTreeArrow", [])
        verify(arrows.length > 0, "a Syntax row with children shows its arrow")
        verify(drawnPixelCount(arrows[0]) >= 10, "the Syntax row's arrow draws")
        verify(FrameNavigator.goToPosition(4))
        const unit = Selection.unitIndex
        panel.tree.activeRow = 0
        panel.tree.forceActiveFocus()
        tryVerify(function () { return panel.tree.activeFocus })
        const collapsed = panel.tree.rows
        keyClick(Qt.Key_Right)
        compare(FrameNavigator.position, 4)
        tryVerify(function () { return panel.tree.rows > collapsed })  // the row really expanded
        keyClick(Qt.Key_Left)
        compare(FrameNavigator.position, 4)
        tryCompare(panel.tree, "rows", collapsed)
        compare(Selection.unitIndex, unit)
    }

    // The shortcut layer's `enabled` binding calls Actions.isEnabled(), whose overlay-mode branch goes through an
    // invokable that notifies nothing: the binding has to be re-evaluated when the plugin's mode set changes, which the
    // property read of OverlayModes.mode in that branch arranges (the same shape as the layer's binding).
    property bool f2Enabled: actions.isEnabled("overlays.mode.f2")

    function test_overlayModeEnabledBindingFollowsAvailability() {
        verify(f2Enabled)
        OverlayModes.setUnavailableModes(1 << 1)
        verify(!f2Enabled)
        OverlayModes.setUnavailableModes(0)
        verify(f2Enabled)
        keyClick(Qt.Key_F2)
        compare(OverlayModes.mode, 2)
        keyClick(Qt.Key_F1)
        compare(OverlayModes.mode, 1)
    }

    // WI-1.469b: the decode / display order is one setting: the O key, the toolbar's Dec/Disp button, View ▸ Order and the
    // Timeline's combo all drive and show the same StreamIndexModel.displayOrder, and Selection follows it.
    function test_orderIsOneSetting() {
        const index = StreamSessions.activeIndex
        const button = findByName(toolBar, "orderButton")
        const timeline = createTemporaryObject(timelineComponent, testCase)
        const combo = findByName(timeline, "orderBox")
        verify(button && timeline)
        verify(button.enabled)
        verify(actions.isEnabled("view.order"))
        verify(!index.displayOrder)
        verify(!button.checked)
        verify(FrameNavigator.goToPosition(3))
        const frame = Selection.frameDecodeIndex
        keyClick(Qt.Key_O)
        verify(index.displayOrder)
        verify(FrameNavigator.displayOrder)
        verify(Selection.displayOrder)
        verify(button.checked)
        compare(Selection.frameDecodeIndex, frame)  // the selected frame stays selected
        compare(FrameNavigator.position, index.positionOf(frame))
        if (combo)
            compare(combo.currentIndex, 1)
        button.clicked()
        verify(!index.displayOrder)
        verify(!Selection.displayOrder)
        verify(!button.checked)
        actions.trigger("view.order")
        verify(index.displayOrder)
        verify(actions.isChecked("view.order"))
        // The Timeline's own combo sets the same thing.
        index.displayOrder = false
        verify(!FrameNavigator.displayOrder)
        verify(!Selection.displayOrder)
        verify(!button.checked)
        Project.closeAll()
        tryVerify(function () { return !FrameNavigator.available })
        verify(!button.enabled)
        verify(!actions.isEnabled("view.order"))
    }

    // The toolbar's zoom, plane, overlay and compare controls trigger the actions the menus and keys do and show the
    // state of the main Picture panel.
    function test_toolbarFitsTheDefaultWindow() {
        // The Jobs button sits at the right end; Main.qml's default window is 1280 px wide and must still hold the
        // whole bar (the Play/Pause button of WI-1.470 comes next, so keep it well below that).
        verify(toolBar.implicitWidth > 0, "toolbar has no width")
        verify(toolBar.implicitWidth <= 1280, "toolbar implicitWidth " + toolBar.implicitWidth)
    }

    function test_toolbarPictureControls() {
        const panel = createTemporaryObject(pictureComponent, testCase)
        verify(panel !== null)
        const plane = findByName(toolBar, "planeCombo")
        const overlay = findByName(toolBar, "overlayModeCombo")
        const compareBox = findByName(toolBar, "toolbarCompareCombo")
        const zoomIn = findByName(toolBar, "zoomInButton")
        verify(plane && overlay && compareBox && zoomIn)
        verify(plane.enabled && overlay.enabled && zoomIn.enabled)
        // A compare mode needs a reference (#1468): with one file the combo is off and says why, as are the menu
        // items and keys; Single stays.
        verify(!compareBox.enabled)
        verify(!actions.isEnabled("compare.sideBySide") && !actions.isEnabled("compare.nextMode"))
        verify(actions.isEnabled("compare.single"))
        compare(compareBox.Accessible.description, "open a reference first")
        compare(plane.currentIndex, 0)
        // The combos are the actions: the plane keys and the combo agree.
        keyClick(Qt.Key_3)
        compare(panel.controller.planeMode, 2)
        compare(plane.currentIndex, 2)
        plane.activated(4)
        compare(panel.controller.planeMode, 4)
        compare(plane.currentIndex, 4)
        plane.activated(0)
        // Overlay mode F1–F12.
        overlay.activated(4)
        compare(OverlayModes.mode, 5)
        compare(overlay.currentIndex, 4)
        overlay.activated(0)
        compare(OverlayModes.mode, 1)
        // Zoom buttons.
        const before = panel.controller.zoom
        zoomIn.clicked()
        verify(panel.controller.zoom !== before || panel.controller.hasPicture === false)
        // Compare: with a reference the combo is on, and the state is the panel's.
        Project.openReference(clip)
        tryVerify(function () { return compareBox.enabled }, 20000)
        verify(actions.isEnabled("compare.sideBySide"))
        compare(compareBox.currentIndex, panel.compare.mode)
        compareBox.activated(1)
        compare(panel.compare.mode, 1)
        compare(compareBox.currentIndex, 1)
        compareBox.activated(0)
        compare(panel.compare.mode, 0)
        Project.closeAll()
        tryVerify(function () { return !plane.enabled })
        verify(!overlay.enabled && !compareBox.enabled && !zoomIn.enabled)
    }

    // The compact row's "⋯" menu (WI-A.453c) runs the same actions as the row: Zoom + changes the main Picture
    // panel's zoom, and a compare mode from its Compare mode submenu becomes the panel's mode (Pixel Fold, 2026-12-24).
    SignalSpy {
        id: activatedSpy

        target: actions
        signalName: "activated"
    }

    function test_overflowMenuRunsZoomAndCompare() {
        const panel = createTemporaryObject(pictureComponent, testCase)
        verify(panel !== null)
        toolBar.layoutClass = "two"
        try {
            const overflow = findChild(toolBar, "toolOverflow")
            verify(overflow && overflow.visible)
            verify(!findChild(toolBar, "zoomInButton").visible)
            overflow.clicked()
            const menu = findChild(toolBar, "toolOverflowMenu")
            tryVerify(function () { return menu.opened })
            const zoomIn = findChild(toolBar, "toolOverflowZoomIn")
            verify(zoomIn && zoomIn.enabled)
            const before = panel.controller.zoom
            activatedSpy.clear()
            zoomIn.triggered()
            compare(activatedSpy.count, 1)
            compare(activatedSpy.signalArguments[0][0], "view.zoom.in")
            // Without a decoded picture (no decoder in some test builds) the zoom has nothing to scale, as in
            // test_toolbarPictureControls.
            if (panel.controller.hasPicture)
                tryVerify(function () { return panel.controller.zoom > before }, 2000,
                          "zoom " + panel.controller.zoom + " after " + before)
            // A compare mode needs a reference (#1468: with one file the mode stays Single).
            const compareMenu = findChild(toolBar, "toolOverflowCompare")
            verify(compareMenu && !compareMenu.enabled)
            compare(compareMenu.title, "Compare mode (open a reference first)")
            Project.openReference(clip)
            tryVerify(function () { return Project.fileCount === 2 }, 20000)
            tryVerify(function () { return compareMenu.enabled })
            compare(compareMenu.title, "Compare mode")
            compare(compareMenu.count, 7)
            const sideBySide = compareMenu.itemAt(1)
            compare(sideBySide.text, "Side by side")
            sideBySide.triggered()
            tryCompare(panel.compare, "mode", 1)
            compare(actions.compareMode, 1)
            verify(sideBySide.checked)
            verify(!compareMenu.itemAt(0).checked)
            compareMenu.itemAt(0).triggered()
            tryCompare(panel.compare, "mode", 0)
            menu.close()
        } finally {
            toolBar.layoutClass = "three"
        }
    }

    // Ctrl+F in the Hex panel focuses its search field when the panel has the focus (FR-GUI-014), also while the table
    // inside holds it.
    function test_ctrlFFocusesTheHexSearch() {
        const panel = createTemporaryObject(hexComponent, testCase)
        verify(panel !== null)
        const table = findByName(panel, "hexTable")
        const field = findByName(panel, "hexFind")
        verify(table && field)
        verify(actions.isEnabled("edit.find"))
        table.forceActiveFocus()
        tryVerify(function () { return table.activeFocus })
        verify(!field.activeFocus)
        keyClick(Qt.Key_F, Qt.ControlModifier)
        tryVerify(function () { return field.activeFocus })
        compare(FrameNavigator.position, 0)  // nothing else happened: still the first frame the file opened on
    }
}
