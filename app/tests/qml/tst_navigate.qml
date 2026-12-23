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

        width: 1200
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

    function initTestCase() {
        StreamSessions.bind(Project, JobsModel, AnalysisHost, Selection)
        FrameNavigator.bind(StreamSessions, Selection)
    }

    function init() {
        Project.closeAll()
        Selection.clearSelection("test")
        Keymap.resetAll()
        Project.openFile(clip)
        tryVerify(function () { return FrameNavigator.available }, 20000)
        StreamSessions.activeIndex.displayOrder = false
    }

    function cleanup() {
        Project.closeAll()
    }

    // Selects position 0 of the current order the way the frame box does.
    function toFirst() {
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
        // Play/pause and the error moves are other work items' (WI-1.470, WI-1.462).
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
        box.value = 5
        box.valueModified()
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
}
