// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.576, chapter 14 §14.10.1 row `tst_TimelineModel.qml`: the Timeline panel over a 100 000-frame index with
// reordered frames (`testSetup.largeIndex()`, built in tst_main.cpp). The frame table, the order mapping and the
// viewport arithmetic are asserted in app/tests/models/test_stream_index_model.cpp and test_timeline_viewport.cpp;
// this file checks what only shows through QML: zoomed in at the end of a long stream, the panel creates items for
// the visible frames only (GOP labels), and a click there reports the frame under the cursor in both orders.
// SPEC-ASSUMPTION(#1535): §14.10.1's `TimelineModel` is StreamIndexModel + TimelineChart, and `visibleRange` is the
// chart's viewFirst / viewCount.

import QtQuick
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "TimelineModel"
    width: 1000
    height: 300
    visible: true
    when: windowShown

    property var index: null

    Component {
        id: panelComponent

        TimelinePanel {
            width: 1000
            height: 300
            index: testCase.index
        }
    }

    SignalSpy {
        id: clicks

        signalName: "frameClicked"
    }

    function initTestCase() {
        index = testSetup.largeIndex()
        verify(index !== null)
    }

    function cleanup() {
        index.displayOrder = false
        clicks.clear()
    }

    function createPanel() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel !== null)
        waitForRendering(panel.chart)
        clicks.target = panel.chart
        return panel
    }

    function gopLabels(panel) {
        let n = 0
        for (let i = 0; i < panel.children.length; ++i)
            n += countByName(panel.children[i], "gopLabel")
        return n
    }

    function countByName(item, name) {
        let n = item.objectName === name ? 1 : 0
        for (let i = 0; i < item.children.length; ++i)
            n += countByName(item.children[i], name)
        return n
    }

    // Zooms about the right edge until at most `frames` frames are in view.
    function zoomToTail(chart, frames) {
        for (let i = 0; i < 80 && chart.viewCount > frames; ++i)
            chart.zoomAbout(1, chart.width - 1)
        verify(chart.viewCount <= frames, "viewCount " + chart.viewCount)
        chart.pan(100000)  // clamped to the end of the series
    }

    function test_aFittedViewShowsEveryFrame() {
        compare(index.frameCount, 100000)
        const panel = createPanel()
        compare(panel.chart.viewFirst, 0)
        compare(panel.chart.viewCount, 100000)
    }

    function test_zoomedAtTheEndOnlyVisibleFramesGetItems() {
        const panel = createPanel()
        const chart = panel.chart
        zoomToTail(chart, 600)
        verify(chart.viewFirst + chart.viewCount >= 100000 - 0.5, "view ends at " + (chart.viewFirst + chart.viewCount))
        // A RAP every 60 frames: about viewCount / 60 markers, not the 1667 of the whole stream.
        const expected = Math.ceil(chart.viewCount / 60) + 1
        verify(chart.gopMarkers.length <= expected, chart.gopMarkers.length + " markers")
        verify(chart.gopMarkers.length >= 1)
        tryVerify(function () { return gopLabels(panel) === chart.gopMarkers.length })
        // Frames before the view have no x.
        compare(chart.xOfFrame(10), -1)
    }

    function test_aClickAtTheTailReportsTheFrameInBothOrders() {
        const panel = createPanel()
        const chart = panel.chart
        zoomToTail(chart, 200)
        const x = chart.width * 0.5
        const position = chart.positionAt(x)
        verify(position >= 99800, "position " + position)

        // Decode order: the bar at a position is that decode index.
        mouseClick(chart, x, chart.height / 2)
        compare(clicks.count, 1)
        compare(clicks.signalArguments[0][0], position)
        compare(clicks.signalArguments[0][1], index.displayIndexOf(position))

        // Display order: the same position is the frame displayed there, which is not the one decoded there.
        index.displayOrder = true
        waitForRendering(chart)
        const decode = index.decodeIndexAt(chart.positionAt(x))
        mouseClick(chart, x, chart.height / 2)
        compare(clicks.count, 2)
        compare(clicks.signalArguments[1][0], decode)
        compare(clicks.signalArguments[1][1], chart.positionAt(x))
        compare(index.displayIndexOf(decode), chart.positionAt(x))
        // The index reorders pairs of inter frames, so a position in a reordered pair maps to the other frame.
        let reordered = 0
        for (let p = 99800; p < 99900; ++p)
            reordered += index.decodeIndexAt(p) !== p ? 1 : 0
        verify(reordered > 0)
    }

    // #1548 review G3: per-frame values at the tail. gop60 (synthetic_index.h): a RAP (I, 60000 + i bytes) every 60
    // frames, P frames of 900 + (i × 37) mod 400 bytes between. Each RAP in view has exactly one GOP marker over it,
    // and the hover text gives each frame's own type and size.
    function test_atTheTailEachFrameShowsItsOwnSizeTypeAndRap() {
        const panel = createPanel()
        const chart = panel.chart
        zoomToTail(chart, 300)
        const first = Math.ceil(chart.viewFirst)
        const end = Math.min(100000, Math.floor(chart.viewFirst + chart.viewCount))
        let raps = []
        for (let p = first; p < end; ++p) {
            if (p % 60 === 0)
                raps.push(p)
        }
        verify(raps.length >= 4, "RAPs in view: " + raps.length)
        compare(chart.gopMarkers.length, raps.length)
        for (let m = 0; m < chart.gopMarkers.length; ++m) {
            compare(chart.positionAt(chart.gopMarkers[m].x), raps[m], "marker " + m)
            compare(chart.gopMarkers[m].label, "I")
        }
        for (let p = end - 130; p < end; ++p) {
            const tip = chart.frameTooltip(p)
            const rap = p % 60 === 0
            const size = rap ? 60000 + p : 900 + (p * 37) % 400
            verify(tip.indexOf("#" + index.displayIndexOf(p) + "/#" + p + " · ") === 0, tip)
            verify(tip.indexOf(" · " + (rap ? "I" : "P") + " · " + size + " B · ") > 0, "frame " + p + ": " + tip)
        }
    }
}
