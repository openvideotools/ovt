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
        // Light above PQ black: a 10-bit limited-range luma code above 64 gives a luminance above 0.
        const raw = panel.host.luminanceAt(32, 24)
        const y = panel.host.codeValues(32, 24)[0]
        verify(y <= 64 || raw > 0, "Y " + y + " but " + raw + " nit")
    }
}
