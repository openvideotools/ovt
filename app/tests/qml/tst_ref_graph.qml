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

    // #1617: a phone-sized panel over an index whose frames carry a full 16-frame DPB.
    Component {
        id: dpbComponent

        RefGraphPanel {
            width: 400
            height: 240
            index: testDpbIndex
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
    function twoFingers(item, cx, cy, from, to, shift, steps) {
        const n = steps || 10
        const t = touchEvent(item)
        t.press(0, item, cx - from, cy).press(1, item, cx + from, cy).commit()
        for (let i = 1; i <= n; ++i) {
            wait(20)
            const d = from + (to - from) * i / n
            const s = shift * i / n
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
        const pos = graph.nodePosition(40)
        const first = graph.windowFirst
        twoFingers(graph, pos.x + 40, pos.y, 40, 40, -200)
        verify(graph.windowFirst > first, "the drag didn't scroll")
        compare(Selection.frameDecodeIndex, 3)
    }

    // #1595, #1688: a two-finger drag moves the graph by the whole travel of the fingers, however coarse the move
    // events are. A slow device can deliver the drag as one or two large events; the handler activates on the first
    // one, and that movement used to be dropped (one 200 px event scrolled nothing, ten scrolled 176 px).
    function test_twoFingerDragFollowsTheFingers_data() {
        return [{ tag: "1 event", steps: 1 }, { tag: "2 events", steps: 2 }, { tag: "10 events", steps: 10 }]
    }
    function test_twoFingerDragFollowsTheFingers(row) {
        const panel = createPanel()
        const graph = panel.graph
        const x0 = graph.nodePosition(60).x
        twoFingers(graph, 500, graph.height / 2, 40, 40, -200, row.steps)
        const moved = x0 - graph.nodePosition(60).x
        // The scroll is in whole columns, so it may stop up to one column short of the fingers.
        verify(Math.abs(moved - 200) < graph.columnWidth() + 0.5,
               "moved " + moved + " px for a 200 px drag in " + row.steps + " move events")
    }

    // #1688 (reviewer D): finger 0 moves 60 px alone, then the second finger lands and both move 200 px. The graph
    // follows the two-finger travel only: 200 px, not 230 (half of the lone finger's 60 px).
    function test_twoFingerDragAfterALoneFingerMoves() {
        const panel = createPanel()
        const graph = panel.graph
        const x0 = graph.nodePosition(60).x
        const cy = graph.height / 2
        const t = touchEvent(graph)
        t.press(0, graph, 400, cy).commit()
        for (let i = 1; i <= 3; ++i) {
            wait(20)
            t.move(0, graph, 400 + 20 * i, cy).commit()
        }
        const afterLone = graph.nodePosition(60).x
        t.stationary(0).press(1, graph, 560, cy).commit()
        for (let i = 1; i <= 10; ++i) {
            wait(20)
            t.move(0, graph, 460 - 20 * i, cy).move(1, graph, 560 - 20 * i, cy).commit()
        }
        t.release(0, graph, 260, cy).release(1, graph, 360, cy).commit()
        const moved = afterLone - graph.nodePosition(60).x
        verify(Math.abs(moved - 200) < graph.columnWidth() + 0.5, "moved " + moved + " px for a 200 px two-finger drag")
        compare(afterLone, x0)  // one finger alone doesn't scroll the graph
    }

    // #1595 bug 3: a one-finger tap on a node selects it and opens no menu; a right-click still opens the menu.
    function test_tapSelectsAndOpensNoMenu() {
        const panel = createPanel()
        const graph = panel.graph
        const menu = findChild(panel, "refGraphMenu")
        verify(menu !== null)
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

    // #1617: a 16-frame DPB stays on one line that scrolls sideways, and leaves the graph its height.
    function test_fullDpbKeepsTheGraphHeight() {
        Selection.clearSelection("test")
        const panel = createTemporaryObject(dpbComponent, testCase)
        verify(panel !== null)
        const graph = panel.graph
        waitForRendering(graph)
        verify(graph.dpbKnown)
        Selection.selectFrame(30, -1, "test")
        waitForRendering(graph)
        verify(graph.height >= 80, "the graph is only " + graph.height + " px high")
        const chips = findChild(panel, "dpbChips")
        compare(chips.count, 16)
        const strip = findChild(panel, "dpbStrip")
        verify(strip.height < 1.5 * OvtStyle.minHitTarget, "the DPB strip is " + strip.height + " px high")
        verify(strip.width <= panel.width, "the DPB strip is " + strip.width + " px wide")
        verify(chips.contentWidth > chips.width, "16 chips should not fit in 400 px")
        // The far end can be scrolled to, and a chip still selects its frame.
        chips.positionViewAtEnd()
        const last = chips.itemAtIndex(15)
        verify(last !== null)
        tryVerify(function () { return last.x + last.width <= chips.contentX + chips.width + 1 })
        chips.positionViewAtBeginning()
        const first = chips.itemAtIndex(0)
        tryVerify(function () { return first.x >= chips.contentX - 1 })
        mouseClick(first)
        compare(Selection.frameDecodeIndex, 15)
    }
}
