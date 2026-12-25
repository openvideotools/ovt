// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.455b: the Timeline panel and chart over a synthetic 300-frame index (context property `testIndex`, built in
// tst_main.cpp): click selects a frame, drag selects a range with its status line, wheel zooms, double-click fits,
// the order toggle keeps the selection on the same frame.

import QtQuick
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "Timeline"
    width: 800
    height: 300
    visible: true
    when: windowShown

    Component {
        id: panelComponent

        TimelinePanel {
            width: 800
            height: 300
            index: testIndex
        }
    }

    function initTestCase() {
        testSetup.attachSelection()
    }

    function createPanel() {
        testIndex.clearRange()
        testIndex.displayOrder = false
        Selection.clearSelection("test")
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel !== null)
        waitForRendering(panel.chart)
        return panel
    }

    function test_clickSelectsFrame() {
        const panel = createPanel()
        const chart = panel.chart
        // Zoomed to fit, 300 frames across the chart: the frame at a given x.
        const x = chart.width * (120.5 / 300)
        mouseClick(chart, x, chart.height / 2)
        compare(Selection.frameDecodeIndex, 120)
        compare(Selection.origin, "timeline")
        compare(chart.selectedFrame, 120)
    }

    function test_dragSelectsRangeAndShowsStatus() {
        const panel = createPanel()
        const chart = panel.chart
        mouseDrag(chart, chart.width * (120.5 / 300), chart.height / 2, chart.width * (120 / 300), 0)
        verify(testIndex.hasRange)
        compare(testIndex.rangeFirst, 120)
        compare(testIndex.rangeLast, 240)
        compare(testIndex.rangeStats.frames, 121)
        verify(panel.rangeText().indexOf("121 frames") >= 0)
    }

    function test_wheelZoomsAndDoubleClickFits() {
        const panel = createPanel()
        const chart = panel.chart
        compare(chart.viewCount, 300)
        mouseWheel(chart, chart.width / 2, chart.height / 2, 0, 120)
        fuzzyCompare(chart.viewCount, 300 / 1.25, 0.001)
        mouseDoubleClickSequence(chart, chart.width / 2, chart.height / 2)
        compare(chart.viewCount, 300)
    }

    function test_orderToggleKeepsSelectedFrame() {
        const panel = createPanel()
        Selection.selectFrame(7, -1, "test")
        testIndex.displayOrder = true
        compare(testIndex.positionOf(7), testIndex.displayIndexOf(7))
        compare(panel.chart.selectedFrame, 7)
    }

    function test_arrowKeysStepFrames() {
        const panel = createPanel()
        Selection.selectFrame(10, -1, "test")
        panel.chart.forceActiveFocus()
        keyClick(Qt.Key_Right)
        compare(Selection.frameDecodeIndex, 11)
        keyClick(Qt.Key_Left)
        keyClick(Qt.Key_Left)
        compare(Selection.frameDecodeIndex, 9)
    }

    function test_tooltipText() {
        const panel = createPanel()
        const tip = panel.chart.frameTooltip(5)
        verify(tip.indexOf("#") === 0)
        verify(tip.indexOf("QP") > 0)
        compare(panel.chart.frameTooltip(-1), "")
    }

    function test_gopMarkersAndRefArrows() {
        const panel = createPanel()
        const chart = panel.chart
        // 300 frames with an I frame every 60: five markers, all labelled "I".
        compare(chart.gopMarkers.length, 5)
        compare(chart.gopMarkers[0].label, "I")
        verify(chart.gopMarkers[1].x > chart.gopMarkers[0].x)
        // Zoomed in on the first 20 frames only the first marker remains.
        mouseWheel(chart, 1, chart.height / 2, 0, 120 * 12)
        verify(chart.viewCount < 60)
        compare(chart.gopMarkers.length, 1)
        compare(chart.refArrows, false)
        chart.refArrows = true
        compare(chart.refArrows, true)
        waitForRendering(chart)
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

    // WI-A.453b AT2: Given a Timeline with wheel zoom, When a pinch is performed on a touch device, Then zoom changes
    // about the centroid: the frame under the centroid stays where it is.
    function test_at2_pinchZoomsAboutCentroid() {
        const panel = createPanel()
        const chart = panel.chart
        const cx = chart.width * (120.5 / 300)
        const cy = chart.height / 2
        const before = chart.viewCount
        const frame = chart.positionAt(cx)
        twoFingers(chart, cx, cy, 30, 120, 0)
        verify(chart.viewCount < before / 1.5, "view " + chart.viewCount + " of " + before)
        verify(Math.abs(chart.positionAt(cx) - frame) <= 2)
    }

    // WI-A.453b: the two-finger drag pans like Shift+wheel.
    function test_twoFingerDragPans() {
        const panel = createPanel()
        const chart = panel.chart
        mouseWheel(chart, 1, chart.height / 2, 0, 120 * 8)
        const first = chart.viewFirst
        twoFingers(chart, chart.width / 2, chart.height / 2, 40, 40, 100)  // fingers move right: earlier frames
        verify(chart.viewFirst < first, "viewFirst " + chart.viewFirst + " from " + first)
    }

    // #1523: neither a pinch nor a two-finger drag selects frames. The first finger's synthesized mouse drag used to set
    // a range before the pinch took over; the chart now keeps the range it had (here 10-20, then none).
    function test_twoFingerGesturesLeaveTheRangeAlone() {
        const panel = createPanel()
        const chart = panel.chart
        const cy = chart.height / 2
        testIndex.setRange(10, 20)
        twoFingers(chart, 400, cy, 60, 180, 0)  // pinch
        compare(testIndex.rangeFirst, 10)
        compare(testIndex.rangeLast, 20)
        twoFingers(chart, 400, cy, 75, 75, -200)  // two-finger drag
        compare(testIndex.rangeFirst, 10)
        compare(testIndex.rangeLast, 20)
        testIndex.clearRange()
        twoFingers(chart, 400, cy, 75, 75, -200)
        verify(!testIndex.hasRange, "range " + testIndex.rangeFirst + "-" + testIndex.rangeLast)
    }

    // #1523: the first finger drags (and starts a range) before the second lands. The second finger takes the range
    // back, and the drag then pans.
    function test_lateSecondFingerTakesTheRangeBack() {
        const panel = createPanel()
        const chart = panel.chart
        const cy = chart.height / 2
        // The first finger's press must not pair with the previous test's last press into a double-click (which fits).
        wait(Qt.styleHints.mouseDoubleClickInterval + 50)
        mouseWheel(chart, 1, cy, 0, 120 * 8)
        const first = chart.viewFirst
        const t = touchEvent(chart)
        t.press(0, chart, 300, cy).commit()
        for (let i = 1; i <= 3; ++i) {
            wait(20)
            t.move(0, chart, 300 - 10 * i, cy).commit()
        }
        t.stationary(0).press(1, chart, 420, cy).commit()
        verify(!testIndex.hasRange, "range " + testIndex.rangeFirst + "-" + testIndex.rangeLast)
        for (let i = 1; i <= 10; ++i) {
            wait(20)
            t.move(0, chart, 270 - 20 * i, cy).move(1, chart, 420 - 20 * i, cy).commit()
        }
        t.release(0, chart, 70, cy).release(1, chart, 220, cy).commit()
        verify(!testIndex.hasRange, "range " + testIndex.rangeFirst + "-" + testIndex.rangeLast)
        verify(chart.viewFirst > first, "viewFirst " + chart.viewFirst + " from " + first)
    }

    // The emulator run's two-finger drag (fingers 150 px apart, 200 px to the left, view at the start of the stream)
    // zoomed out and didn't pan; that came from the injection. Here the same drag pans to later frames and keeps the
    // zoom.
    function test_twoFingerDragFromTheStartPansWithoutZooming() {
        const panel = createPanel()
        const chart = panel.chart
        const cy = chart.height / 2
        mouseWheel(chart, 1, cy, 0, 120 * 8)
        const first = chart.viewFirst
        const count = chart.viewCount
        twoFingers(chart, 400, cy, 75, 75, -200)
        verify(chart.viewFirst > first, "viewFirst " + chart.viewFirst + " from " + first)
        fuzzyCompare(chart.viewCount, count, 1e-6)
    }

    // #1523, reviewer T1: a second finger that lands and lifts again at once. The range the first finger started goes
    // back, the first finger then selects nothing (no range, no click) until it is lifted, and the next one-finger
    // drag selects a range as usual.
    function test_briefSecondFingerTakesBackTheRangeUntilTheFirstLifts() {
        const panel = createPanel()
        const chart = panel.chart
        const cy = chart.height / 2
        wait(Qt.styleHints.mouseDoubleClickInterval + 50)
        Selection.selectFrame(7, -1, "test")
        const t = touchEvent(chart)
        t.press(0, chart, 300, cy).commit()
        for (let i = 1; i <= 3; ++i) {
            wait(20)
            t.move(0, chart, 300 + 20 * i, cy).commit()
        }
        verify(testIndex.hasRange)
        t.stationary(0).press(1, chart, 500, cy).commit()
        verify(!testIndex.hasRange, "range " + testIndex.rangeFirst + "-" + testIndex.rangeLast)
        wait(20)
        t.stationary(0).release(1, chart, 500, cy).commit()
        for (let i = 1; i <= 4; ++i) {
            wait(20)
            t.move(0, chart, 360 + 20 * i, cy).commit()
        }
        verify(!testIndex.hasRange, "range " + testIndex.rangeFirst + "-" + testIndex.rangeLast)
        t.release(0, chart, 440, cy).commit()
        verify(!testIndex.hasRange)
        compare(Selection.frameDecodeIndex, 7)  // the lift was no click
        wait(Qt.styleHints.mouseDoubleClickInterval + 50)
        t.press(0, chart, 300, cy).commit()
        for (let i = 1; i <= 4; ++i) {
            wait(20)
            t.move(0, chart, 300 + 20 * i, cy).commit()
        }
        t.release(0, chart, 380, cy).commit()
        verify(testIndex.hasRange)
        compare(testIndex.rangeFirst, chart.positionAt(300))
        compare(testIndex.rangeLast, chart.positionAt(380))
    }

    Component {
        id: narrowComponent

        TimelinePanel {
            width: 246
            height: 300
            index: testIndex
        }
    }

    // Device run of #1527 (3.3): on a phone the Timeline panel is about 246 dp wide, and its one-line controls made
    // the chart 592 dp wide, clipped by the panel. The controls now wrap and the chart fits the panel; at the desktop
    // width they stay on one line.
    function test_chartFitsANarrowPanel() {
        const narrow = createTemporaryObject(narrowComponent, testCase)
        verify(narrow !== null)
        waitForRendering(narrow.chart)
        const row = findChild(narrow, "timelineToolRow")
        verify(narrow.chart.width <= narrow.width, "chart " + narrow.chart.width + " in a panel " + narrow.width)
        verify(row.width <= narrow.width, "controls " + row.width)
        verify(row.height > findChild(narrow, "seriesBox").height * 1.5, "controls wrap: height " + row.height)
        const wide = createPanel()
        const wideRow = findChild(wide, "timelineToolRow")
        verify(wide.chart.width <= wide.width)
        verify(wideRow.height < findChild(wide, "seriesBox").height * 1.5, "one line: height " + wideRow.height)
    }

    // Device run of #1527 (3.3): the first two-finger drag right after a pinch zoomed out on the emulator. Here the
    // drag right after a pinch pans and keeps the zoom, in the narrow panel too.
    function test_twoFingerDragRightAfterAPinchPans() {
        for (const component of [panelComponent, narrowComponent]) {
            testIndex.clearRange()
            const panel = createTemporaryObject(component, testCase)
            waitForRendering(panel.chart)
            const chart = panel.chart
            const cy = chart.height / 2
            const cx = chart.width / 2
            mouseWheel(chart, 1, cy, 0, 120 * 8)
            twoFingers(chart, cx, cy, 20, 60, 0)  // pinch out
            const first = chart.viewFirst
            const count = chart.viewCount
            // Straight after the pinch, with the first finger where the pinch's first finger went down: the two presses
            // make a synthesized double-click, which used to fit the chart (reviewer R1).
            twoFingers(chart, cx, cy, 20, 20, -40)
            verify(chart.viewFirst > first, "viewFirst " + chart.viewFirst + " from " + first)
            fuzzyCompare(chart.viewCount, count, 1e-6)
            verify(!testIndex.hasRange)
        }
    }

    // Reviewer R1: a deliberate one-finger double-tap, away from any two-finger gesture, still fits the chart
    // (§11.3.1 "double-click → fit"; SPEC-ASSUMPTION(#1572): §11.4.4's table says "Navigate" for the Timeline).
    function test_doubleTapStillFits() {
        const panel = createPanel()
        const chart = panel.chart
        const cy = chart.height / 2
        wait(Qt.styleHints.mouseDoubleClickInterval + 50)
        mouseWheel(chart, chart.width / 2, cy, 0, 120 * 4)
        verify(chart.viewCount < 300)
        const t = touchEvent(chart)
        t.press(0, chart, 200, cy).commit()
        t.release(0, chart, 200, cy).commit()
        wait(50)
        t.press(0, chart, 200, cy).commit()
        t.release(0, chart, 200, cy).commit()
        tryCompare(chart, "viewCount", 300)
    }

    // Reviewer R1, the rule itself (Qt 6.8.3 offscreen synthesizes no double-click in the flow above; Qt 6.4 does): a
    // double-click during a two-finger gesture or within a double-click interval after it doesn't fit; later it does.
    function test_doubleClickRightAfterATwoFingerGestureDoesNotFit() {
        const panel = createPanel()
        const chart = panel.chart
        const cy = chart.height / 2
        let fits = 0
        let ignored = 0
        const onFitted = function () { fits += 1 }
        const onIgnored = function () { ignored += 1 }
        chart.fitted.connect(onFitted)
        chart.doubleClickIgnored.connect(onIgnored)
        try {
            mouseWheel(chart, chart.width / 2, cy, 0, 120 * 4)
            const count = chart.viewCount
            chart.multiTouch = true
            mouseDoubleClickSequence(chart, 200, cy)
            chart.multiTouch = false
            mouseDoubleClickSequence(chart, 200, cy)
            fuzzyCompare(chart.viewCount, count, 1e-9)
            compare(ignored, 2)
            compare(fits, 0)
            wait(Qt.styleHints.mouseDoubleClickInterval + 50)
            mouseDoubleClickSequence(chart, 200, cy)
            compare(chart.viewCount, 300)
            compare(fits, 1)
        } finally {
            chart.fitted.disconnect(onFitted)
            chart.doubleClickIgnored.disconnect(onIgnored)
        }
    }
}
