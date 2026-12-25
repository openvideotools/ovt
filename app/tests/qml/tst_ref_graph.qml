// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.484: the Reference Graph panel over the synthetic 300-frame index (context property `testIndex`, built in
// tst_main.cpp). A click on a node changes Selection.frame to that node's frame, and the panel outlines the selected
// frame back. The layout itself is covered by test_ref_graph_layout.cpp.

import QtQuick
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "RefGraph"
    width: 800
    height: 300
    visible: true
    when: windowShown

    Component {
        id: panelComponent

        RefGraphPanel {
            width: 800
            height: 300
            index: testIndex
        }
    }

    // A phone-width panel (#1595): the toolbar must not make the graph wider than the panel.
    Component {
        id: narrowComponent

        RefGraphPanel {
            width: 400
            height: 300
            index: testIndex
        }
    }

    function initTestCase() {
        testSetup.attachSelection()
    }

    function createPanel(component) {
        testIndex.displayOrder = false
        Selection.clearSelection("test")
        const panel = createTemporaryObject(component || panelComponent, testCase)
        verify(panel !== null)
        waitForRendering(panel.graph)
        return panel
    }

    function test_windowHoldsFramesAndDeclaredRefs() {
        const panel = createPanel()
        const graph = panel.graph
        compare(graph.nodeCount, 129)  // ±64 around the first frame, clamped to the stream
        // The synthetic stream: every inter frame refers to the previous frame, the I frames to nothing.
        let refs = 0
        for (const a of graph.arrows()) {
            compare(a.from - a.to, 1)
            ++refs
        }
        compare(refs, graph.nodeCount - 3)  // frames 0, 60 and 120 are intra
    }

    function test_clickSelectsFrame() {
        const panel = createPanel()
        const graph = panel.graph
        const pos = graph.nodePosition(5)
        verify(pos.x !== undefined)
        mouseClick(graph, pos.x, pos.y)
        compare(Selection.frameDecodeIndex, 5)
        compare(Selection.origin, "ref_graph")
        compare(graph.selectedFrame, 5)
    }

    function test_selectionOutsideWindowRecentres() {
        const panel = createPanel()
        const graph = panel.graph
        Selection.selectFrame(250, -1, "test")
        verify(graph.windowFirst > 100)
        verify(graph.nodePosition(250).x !== undefined)
    }

    function test_noDpbForThisIndex() {
        const panel = createPanel()
        verify(!panel.graph.dpbKnown)
        Selection.selectFrame(3, -1, "test")
        verify(panel.dpbText().indexOf("not derivable") >= 0)
    }

    // Two fingers moving from +-`from` to +-`to` about (cx, cy) while the pair drifts by `shift` pixels, in 10 timed steps.
    function twoFingers(item, cx, cy, from, to, shift) {
        const t = touchEvent(item)
        t.press(0, item, cx - from, cy).press(1, item, cx + from, cy).commit()
        for (let i = 1; i <= 10; ++i) {
            wait(20)
            const d = from + (to - from) * i / 10
            const s = shift * i / 10
            t.move(0, item, cx - d + s, cy).move(1, item, cx + d + s, cy).commit()
        }
        t.release(0, item, cx - to + shift, cy).release(1, item, cx + to + shift, cy).commit()
    }

    // WI-A.453b: the two-finger drag scrolls the window like the wheel (fingers moving left show later frames).
    function test_twoFingerDragScrolls() {
        const panel = createPanel()
        const graph = panel.graph
        const before = JSON.stringify(graph.nodes()[0])
        twoFingers(graph, graph.width / 2, graph.height / 2, 40, 40, -200)
        verify(JSON.stringify(graph.nodes()[0]) !== before)
    }

    // #1595 bug 1: in a phone-width panel the graph fits the panel, and scrolling to the end shows the last frame.
    function test_lastFrameReachableInANarrowPanel() {
        const panel = createPanel(narrowComponent)
        const graph = panel.graph
        verify(graph.width <= panel.width, "graph " + graph.width + " in a panel " + panel.width)
        graph.scrollWindow(1000)
        const last = graph.nodePosition(299)
        verify(last.x !== undefined, "frame 299 is not in the window")
        verify(last.x < graph.width, "frame 299 at x " + last.x + " in a graph " + graph.width)
    }

    // #1595 bug 2: a two-finger drag whose first finger lands on a node scrolls, and keeps the selection.
    function test_twoFingerDragKeepsTheSelection() {
        const panel = createPanel()
        const graph = panel.graph
        Selection.selectFrame(3, -1, "test")
        wait(Qt.styleHints.mouseDoubleClickInterval + 50)
        const pos = graph.nodePosition(40)
        const first = graph.windowFirst
        twoFingers(graph, pos.x + 40, pos.y, 40, 40, -200)
        verify(graph.windowFirst > first, "the drag didn't scroll")
        compare(Selection.frameDecodeIndex, 3)
    }

    // #1595: a two-finger drag moves the graph by the fingers' travel, less the drag threshold (one frame per column
    // width; it was width / 128, which was only close while the graph fitted its panel).
    function test_twoFingerDragFollowsTheFingers() {
        const panel = createPanel()
        const graph = panel.graph
        wait(Qt.styleHints.mouseDoubleClickInterval + 50)
        const x0 = graph.nodePosition(60).x
        twoFingers(graph, 500, graph.height / 2, 40, 40, -200)
        const x1 = graph.nodePosition(60).x
        const moved = x0 - x1
        // The pinch handler's drag threshold eats the start of the travel, and a scroll is in whole columns.
        const slack = 2 * Qt.styleHints.startDragDistance + 2 * graph.columnWidth()
        verify(moved > 200 - slack && moved < 200 + graph.columnWidth(),
               "moved " + moved + " px for a 200 px drag")
    }

    // #1595 bug 3: a one-finger tap on a node selects it and opens no menu; a right-click still opens the menu.
    function test_tapSelectsAndOpensNoMenu() {
        const panel = createPanel()
        const graph = panel.graph
        const menu = findChild(panel, "refGraphMenu")
        verify(menu !== null)
        wait(Qt.styleHints.mouseDoubleClickInterval + 50)
        const pos = graph.nodePosition(7)
        const t = touchEvent(graph)
        t.press(0, graph, pos.x, pos.y).commit()
        t.release(0, graph, pos.x, pos.y).commit()
        compare(Selection.frameDecodeIndex, 7)
        wait(50)
        verify(!menu.opened, "a tap opened the context menu")
        mouseClick(graph, pos.x, pos.y, Qt.RightButton)
        tryVerify(function () { return menu.opened })
        menu.close()
        tryVerify(function () { return !menu.visible })
        // The touch way to the menu (§11.4.4): a two-finger tap.
        findChild(panel, "refGraphTouch").twoFingerTapped(pos.x, pos.y)
        tryVerify(function () { return menu.opened })
        menu.close()
    }
}
