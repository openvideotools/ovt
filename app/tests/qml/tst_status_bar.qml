// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.474 (chapter 11 §11.2.4 status bar; FR-PLN-002, FR-HDR-004; `ui-test:StatusBar`): the bar shows the frame
// summary of the selected frame, the cursor read-out the Picture panel hands over (with WI-1.474b's nit value), the
// HDR/DV label with the tone map and display peak, the live zoom and the process's RSS. The Picture panel no longer
// carries a read-out strip.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "StatusBar"
    width: 1600
    height: 400
    visible: true
    when: windowShown

    readonly property url clip: Qt.resolvedUrl("../../../core/tests/data/container_stream/h264.mp4")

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
        HdrMetadataModel.clear()
        HdrView.reset()
        OverlayModes.hex = false
    }

    function cleanup() {
        Project.closeAll()
        Selection.clearSelection("test")
        HdrMetadataModel.clear()
        HdrView.reset()
        OverlayModes.hex = false
        bar.cursorText = ""
        bar.zoomText = ""
    }

    function label(name) {
        const item = findChild(bar, name)
        verify(item !== null, name)
        return item
    }

    function test_emptyBarShowsNoPictureFields() {
        for (const name of ["statusFrame", "statusCursor", "statusSelection", "statusHdr", "statusToneMap", "statusZoom"])
            verify(!label(name).visible, name)
        verify(label("statusRss").visible)
    }

    function test_frameSummaryOfTheSelectedFrame() {
        Project.openFile(clip)
        tryVerify(function () { return FrameNavigator.available }, 20000)
        StreamSessions.activeIndex.displayOrder = false
        verify(FrameNavigator.goToPosition(1))
        const frame = label("statusFrame")
        tryVerify(function () { return frame.visible })
        const match = /^#(\d+) disp \/ #(\d+) dec · (I|P|B|Key|Inter|IntraOnly|Switch|\?) · [\d,]+ B · QP -?\d+ · T\d+ · POC -?\d+$/
                .exec(frame.text)
        verify(match !== null, frame.text)
        compare(Number(match[2]), Selection.frameDecodeIndex)
        compare(Number(match[2]), 1)
        verify(bar.frameSummary === frame.text)
    }

    // FR-PLN-002: the Picture panel hands over `x … y … · Y … U … V …`, hex while H is on.
    function test_cursorReadoutFollowsThePicturePanelAndTheHexToggle() {
        const panel = createTemporaryObject(pictureComponent, testCase)
        verify(panel !== null)
        panel.cursorTextChanged.connect(function () { bar.cursorText = panel.cursorText })
        Project.openFile(clip)
        compare(Project.fileCount, 1)
        panel.controller.setPicture(1920, 1080, Qt.rect(0, 0, 0, 0))
        panel.controller.zoomTo(1)
        panel.controller.sampleReader = function (x, y) { return [723, 512, 512] }
        panel.controller.hoverAt(panel.controller.viewportWidth / 2, panel.controller.viewportHeight / 2)
        const at = panel.controller.hover
        verify(at.x >= 0)
        const cursor = label("statusCursor")
        tryVerify(function () { return cursor.visible })
        compare(cursor.text, "x " + at.x + " y " + at.y + " · Y 723 U 512 V 512")
        OverlayModes.hex = true
        compare(cursor.text, "x " + at.x + " y " + at.y + " · Y 0x2D3 U 0x200 V 0x200")
        OverlayModes.hex = false
        compare(cursor.text, "x " + at.x + " y " + at.y + " · Y 723 U 512 V 512")
        panel.controller.leave()
        tryVerify(function () { return !cursor.visible })
    }

    // WI-1.474b: the read-out ends with `· <n> nit`, the luminance reader's value rounded; no tail while it is < 0.
    function test_cursorReadoutEndsWithTheNitValue() {
        const panel = createTemporaryObject(pictureComponent, testCase)
        verify(panel !== null)
        panel.cursorTextChanged.connect(function () { bar.cursorText = panel.cursorText })
        Project.openFile(clip)
        panel.controller.setPicture(1920, 1080, Qt.rect(0, 0, 0, 0))
        panel.controller.zoomTo(1)
        panel.controller.sampleReader = function (x, y) { return [723, 512, 512] }
        let nits = 1000.4
        panel.controller.luminanceReader = function (x, y) { return nits }
        panel.controller.hoverAt(panel.controller.viewportWidth / 2, panel.controller.viewportHeight / 2)
        const at = panel.controller.hover
        verify(at.x >= 0)
        const cursor = label("statusCursor")
        tryVerify(function () { return cursor.visible })
        compare(cursor.text, "x " + at.x + " y " + at.y + " · Y 723 U 512 V 512 · 1000 nit")
        OverlayModes.hex = true
        compare(cursor.text, "x " + at.x + " y " + at.y + " · Y 0x2D3 U 0x200 V 0x200 · 1000 nit")
        OverlayModes.hex = false
        nits = -1
        panel.controller.refreshReadout()
        compare(cursor.text, "x " + at.x + " y " + at.y + " · Y 723 U 512 V 512")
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
        if (panel.host.interop === "")
            skip("the renderer draws nothing here (OVT_RENDER_STUB or no GPU): VideoSurface::pick() has no picture")
        const c = panel.controller
        const cursor = label("statusCursor")
        // Another sample first: its luminance is not picked yet, so the read-out has no tail.
        let p = c.devicePoint(33.5, 24.5)
        c.hoverAt(p.x, p.y)
        compare(c.hover, Qt.point(33, 24))
        compare(panel.host.luminanceAt(33, 24), -1)
        verify(cursor.text.indexOf(" nit") < 0, cursor.text)
        verify(/^x 33 y 24 · Y \d+ U \d+ V \d+$/.test(cursor.text), cursor.text)
        p = c.devicePoint(32.5, 24.5)
        c.hoverAt(p.x, p.y)
        compare(c.hover, Qt.point(32, 24))
        tryVerify(function () { return panel.host.luminanceAt(32, 24) >= 0 }, 10000)
        const nits = Math.round(panel.host.luminanceAt(32, 24))
        tryVerify(function () { return cursor.text.endsWith(" · " + nits + " nit") }, 5000, cursor.text)
        verify(/^x 32 y 24 · Y \d+ U \d+ V \d+ · \d+ nit$/.test(cursor.text), cursor.text)
        verify(nits > 0)  // a PQ picture of testsrc colours: some light
    }

    function test_zoomIsTheHandedOverText() {
        bar.zoomText = "400 %"
        compare(label("statusZoom").text, "400 %")
        verify(label("statusZoom").visible)
    }

    // The HDR label and the tone map of an HDR10 stream (FR-HDR-004).
    function test_hdrLabelToneMapAndPeak() {
        HdrMetadataModel.setFromJson({"kind": "HDR10", "color": {"primaries": 9, "transfer": 16, "matrix": 9,
                                                                 "max_cll": 1000}})
        compare(label("statusHdr").text, "PQ BT.2020 · MaxCLL 1000")
        verify(label("statusToneMap").visible)
        HdrView.toneMap = 1
        HdrView.targetPeakOverride = 0
        DisplayCaps.outputEncoding = "Srgb8"
        compare(label("statusToneMap").text, "Tone map BT.2390 · peak 100 nit")
        HdrView.targetPeakOverride = 600
        compare(label("statusToneMap").text, "Tone map BT.2390 · peak 600 nit")
        HdrView.toneMap = 4
        HdrView.clipNits = 1000
        HdrView.targetPeakOverride = 0
        compare(label("statusToneMap").text, "Tone map Clip · peak 1000 nit")
    }

    function test_dolbyLabelAndNothingForSdr() {
        HdrMetadataModel.setFromJson({"kind": "DolbyVision", "dv_profile": 8, "dv_bl_compat_id": 1, "dv_level": 6})
        compare(label("statusHdr").text, "Dolby Vision profile 8.1, level 6")
        HdrMetadataModel.setFromJson({"kind": "SDR", "color": {"primaries": 1, "transfer": 1, "matrix": 1}})
        verify(!label("statusHdr").visible)
        verify(!label("statusToneMap").visible)
    }

    // AT1 on the real file: core/tests/data/hdr/hdr_pq.265 (HDR10 PQ BT.2020) opened through the file-open chain. The
    // file has three frames (decode 0 to 2, 949 bytes), so the AT's "frame 3" is its last frame, #2. The label comes from the stream's own colour description, the summary from its StreamIndex.
    function test_hdrPqFileLabelAndFrameSummary() {
        HdrMetadataModel.bind(StreamSessions)
        Project.openFile(Qt.resolvedUrl("../../../core/tests/data/hdr/hdr_pq.265"))
        tryVerify(function () { return FrameNavigator.available }, 20000)
        StreamSessions.activeIndex.displayOrder = false
        tryVerify(function () { return HdrMetadataModel.statusLabel.indexOf("PQ BT.2020") === 0 }, 20000)
        verify(label("statusHdr").visible)
        verify(label("statusHdr").text.indexOf("PQ BT.2020") === 0, label("statusHdr").text)
        verify(label("statusToneMap").visible)
        verify(FrameNavigator.goToPosition(2))
        compare(Selection.frameDecodeIndex, 2)
        const summary = StreamSessions.activeIndex.frameSummary(2)
        verify(/^#\d+ disp \/ #2 dec · \S+ · [\d,]+ B · QP -?\d+ · T\d+ · POC -?\d+$/.test(summary), summary)
        tryVerify(function () { return label("statusFrame").text === summary })
        HdrMetadataModel.bind(null)
    }

    function test_rssIsPolled() {
        verify(/^RSS \d+(\.\d)? (MB|GB)$/.test(label("statusRss").text), label("statusRss").text)
    }

    // §11.2.4: the Picture panel's strip no longer shows the read-out or the zoom.
    function test_picturePanelHasNoReadoutStrip() {
        const panel = createTemporaryObject(pictureComponent, testCase)
        Project.openFile(clip)
        compare(findChild(panel, "pictureReadout"), null)
        verify(!findChild(panel, "pictureStatusStrip").visible)
        compare(findChild(panel, "pictureStatusStrip").height, 0)
    }
}
