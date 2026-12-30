// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.474b acceptance test 1 (chapter 11 §11.2.4 cursor read-out, `ui-test:StatusBar`): the nit value at the end of
// the read-out comes from VideoSurface::pick(), so it needs a renderer that draws. The offscreen suite has none (the
// software scene graph: PictureHost draws nothing and the test would skip), so this file is not named tst_* and runs
// only on the OpenGL lane (xvfb + llvmpipe, app/tests/CMakeLists.txt), where a SKIP fails the entry.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "StatusBarNits"
    width: 1600
    height: 400
    visible: true
    when: windowShown

    Actions {
        id: actions
    }

    StatusBar {
        id: bar

        y: 300
        width: 1600
        actions: actions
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

    function initTestCase() {
        StreamSessions.bind(Project, JobsModel, AnalysisHost, Selection)
        FrameNavigator.bind(StreamSessions, Selection)
    }

    function cleanupTestCase() {
        Project.closeAll()
        Selection.clearSelection("test")
        HdrMetadataModel.clear()
        HdrView.reset()
        OverlayModes.hex = false
    }

    function cleanup() {
        Project.closeAll()
        Selection.lockPixelSelection = false
        Selection.clearSelection("test")
        bar.cursorText = ""
    }

    function label(name) {
        const item = findChild(bar, name)
        verify(item !== null, name)
        return item
    }

    // WI-1.474b AT1: core/tests/data/hdr/hdr_pq.265 with frame 2 selected and the cursor over (32, 24): the read-out
    // ends with the nit value VideoSurface::pick() returns for that sample (PictureHost.luminanceAt), and has no tail
    // while that value is not known (< 0).
    function test_at1_hdrPqReadoutEndsWithThePickedNits() {
        if (!Platform.pictureHostAvailable)
            skip("this build has no PictureHost")
        const panel = createTemporaryObject(pictureComponent, testCase)
        verify(panel !== null)
        panel.cursorTextChanged.connect(function () { bar.cursorText = panel.cursorText })
        Project.openFile(Qt.resolvedUrl("../../../core/tests/data/hdr/hdr_pq.265"))
        tryVerify(function () { return FrameNavigator.available }, 20000)
        StreamSessions.activeIndex.displayOrder = false
        tryVerify(function () { return panel.host !== null })
        verify(FrameNavigator.goToPosition(2))
        compare(Selection.frameDecodeIndex, 2)
        tryVerify(function () { return panel.host.hasPicture && panel.controller.hasPicture }, 20000)
        compare(panel.host.pictureWidth, 64)
        waitForRendering(panel)
        tryVerify(function () { return panel.host.interop !== "" }, 10000,
                  "the renderer draws nothing (OVT_RENDER_STUB, or no RHI interop): VideoSurface::pick() has no picture")
        const c = panel.controller
        const cursor = label("statusCursor")
        // Another sample first: its luminance is not picked yet, so the read-out has no tail.
        let p = c.devicePoint(33.5, 24.5)
        c.hoverAt(p.x, p.y)
        compare(c.hover, Qt.point(33, 24))
        compare(panel.host.luminanceAt(33, 24), -1)
        verify(cursor.text.indexOf(" nit") < 0, cursor.text)
        const codes = panel.host.codeValues(33, 24)
        verify(/^x 33 y 24 · Y \d+ U \d+ V \d+$/.test(cursor.text),
               cursor.text + " (codeValues " + JSON.stringify(codes) + ", Array.isArray " + Array.isArray(codes)
               + ", length " + codes.length + ")")
        p = c.devicePoint(32.5, 24.5)
        c.hoverAt(p.x, p.y)
        compare(c.hover, Qt.point(32, 24))
        tryVerify(function () { return panel.host.luminanceAt(32, 24) >= 0 }, 10000)
        const nits = Math.round(panel.host.luminanceAt(32, 24))
        tryVerify(function () { return cursor.text.endsWith(" · " + nits + " nit") }, 5000, cursor.text)
        verify(/^x 32 y 24 · Y \d+ U \d+ V \d+ · \d+ nit$/.test(cursor.text), cursor.text)
        // (32, 24) of frame 2 is Y 104 (the Mini's reference read-out): just above 10-bit PQ black (64), about 0.05 nit,
        // so the tail reads "· 0 nit" and the unrounded value lies between 0 and 1.
        const raw = panel.host.luminanceAt(32, 24)
        compare(panel.host.codeValues(32, 24)[0], 104)
        verify(raw > 0 && raw < 1, raw + " nit at Y 104")
        // The lit end: the sample of the highest luma code reads at least 1 nit in the tail.
        let lit = Qt.point(-1, -1)
        let litY = -1
        for (let yy = 0; yy < panel.host.pictureHeight; ++yy) {
            for (let xx = 0; xx < panel.host.pictureWidth; ++xx) {
                const code = panel.host.codeValues(xx, yy)[0]
                if (code > litY) {
                    litY = code
                    lit = Qt.point(xx, yy)
                }
            }
        }
        verify(litY > 400, "brightest luma code " + litY)  // well above PQ black: some tens of nits or more
        p = c.devicePoint(lit.x + 0.5, lit.y + 0.5)
        c.hoverAt(p.x, p.y)
        compare(c.hover, lit)
        tryVerify(function () { return panel.host.luminanceAt(lit.x, lit.y) >= 1 }, 10000,
                  "Y " + litY + " at " + lit.x + "," + lit.y + ": " + panel.host.luminanceAt(lit.x, lit.y) + " nit")
        const litNits = Math.round(panel.host.luminanceAt(lit.x, lit.y))
        tryVerify(function () { return cursor.text.endsWith(" · " + litNits + " nit") }, 5000, cursor.text)
        verify(litNits >= 1, cursor.text)
    }

    // #1969 for WI-1.475: the pinned probe's previous-frame row reads PictureHost.previousCodeValues(), a QVariantList
    // through a Q_INVOKABLE like codeValues(), on a real decoded picture: frame 1 to frame 2 of hdr_pq.265 with the
    // probe pinned at (32, 24).
    function test_pinnedProbePreviousFrameValuesOnARealPicture() {
        if (!Platform.pictureHostAvailable)
            skip("this build has no PictureHost")
        const panel = createTemporaryObject(pictureComponent, testCase)
        verify(panel !== null)
        Project.openFile(Qt.resolvedUrl("../../../core/tests/data/hdr/hdr_pq.265"))
        tryVerify(function () { return FrameNavigator.available }, 20000)
        StreamSessions.activeIndex.displayOrder = false
        tryVerify(function () { return panel.host !== null })
        verify(FrameNavigator.goToPosition(1))
        tryVerify(function () { return panel.host.hasPicture && panel.controller.hasPicture }, 20000)
        const c = panel.controller
        Selection.lockPixelSelection = true  // §11.4.1: otherwise the frame change drops the probe
        const p = c.devicePoint(32.5, 24.5)
        c.toggleProbe(p.x, p.y)
        compare(c.probe, Qt.point(32, 24))
        const before = panel.host.codeValues(32, 24)
        compare(before.length, 3)
        verify(FrameNavigator.goToPosition(2))
        compare(Selection.frameDecodeIndex, 2)
        compare(c.probe, Qt.point(32, 24))
        tryVerify(function () { return panel.host.previousCodeValues(32, 24, Selection.displayOrder).length === 3 }, 20000)
        const prev = panel.host.previousCodeValues(32, 24, Selection.displayOrder)
        const cur = panel.host.codeValues(32, 24)
        for (let i = 0; i < 3; ++i)
            compare(prev[i], before[i])
        tryCompare(c, "probePrevious", "Y " + prev[0] + " U " + prev[1] + " V " + prev[2], 5000)
        const sign = function (d) { return (d > 0 ? "+" : "") + d }
        compare(c.probeDelta, "Y " + sign(cur[0] - prev[0]) + " U " + sign(cur[1] - prev[1]) + " V "
                + sign(cur[2] - prev[2]))
    }
}
