// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The "analysis pending" band (chapter 11 §11.3.2 States, WI-2.480). The band alone against a fake store covers its
// states (hidden, ring, progress bar with ETA). The Picture panel part is acceptance test 2: with an analysis session
// attached (a fake analyzer behind a real FrameAnalysisStore and JobsModel), pressing `A` on an unanalysed frame shows
// the band, and it goes away when the FlatBuffer arrives. The fake analyzer cannot report progress through the public
// job API, so the running band shows the ring there; the progress bar is checked with the fake store.

import QtQuick
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "AnalysisBand"
    when: windowShown

    QtObject {
        id: fakeActions

        signal activated(string id)

        function isEnabled(id) { return id === "analysis.frame" && AnalysisHost.store !== null }
        function shortcutText(id) { return "" }
        function trigger(id) { if (isEnabled(id)) activated(id) }
    }

    QtObject {
        id: fakeStore

        property bool pending: false
        property real progress: -1
        property int etaSeconds: -1
        property string text: "Block data not analysed — press A"
        property string failedText: ""
    }

    Component {
        id: bandComponent

        AnalysisPendingBand {
            // Shown only when the whole parent chain is: give it a visible window.
            property Window stage: Window {
                width: 420
                height: 100
                visible: true
            }
            parent: stage.contentItem
            width: 400
            store: fakeStore
        }
    }

    Component {
        id: panelComponent

        PicturePanel {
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

    function findByName(item, objectName) {
        if (item.objectName === objectName)
            return item
        for (let i = 0; i < item.children.length; ++i) {
            const found = findByName(item.children[i], objectName)
            if (found)
                return found
        }
        return null
    }

    function init() {
        fakeStore.pending = false
        fakeStore.progress = -1
        fakeStore.etaSeconds = -1
        fakeStore.failedText = ""
        Project.closeAll()
        Selection.clearSelection("test")
    }
    function cleanup() {
        OverlayModes.mode = 1
        testSetup.detachAnalysis()
        Project.closeAll()
        Selection.clearSelection("test")
    }

    // Spec §11.3.2 / §11.7 (GUI-ANA-0001, rc139): a failed analysis replaces "press A" with the red badge, its code and a Details link.
    function test_failedFrameShowsTheErrorBadge() {
        const band = createTemporaryObject(bandComponent, testCase)
        verify(band !== null)
        fakeStore.pending = false  // the store reports no pending state for a failed frame
        fakeStore.failedText = "Analysis of frame 5 failed (ANA-0005)"
        verify(band.visible)
        compare(findByName(band, "analysisPendingText").text, "Analysis of frame 5 failed (ANA-0005)")
        verify(findByName(band, "analysisFailedDetails").visible)
        verify(!findByName(band, "analysisPendingRing").visible)
        compare(band.color, OvtStyle.error)
        // `A` retried it: the badge goes and the ordinary band is back while the job runs.
        fakeStore.failedText = ""
        fakeStore.pending = true
        compare(findByName(band, "analysisPendingText").text, "Block data not analysed — press A")
        verify(!findByName(band, "analysisFailedDetails").visible)
        verify(findByName(band, "analysisPendingRing").visible)
    }

    function test_bandStates() {
        const band = createTemporaryObject(bandComponent, testCase)
        verify(band !== null)
        verify(!band.visible)
        // Pending, no job yet or indeterminate: the ring and the sentence.
        fakeStore.pending = true
        verify(band.visible)
        verify(findByName(band, "analysisPendingRing").visible)
        verify(!findByName(band, "analysisPendingProgress").visible)
        verify(!findByName(band, "analysisPendingEta").visible)
        // A determinate job: the bar with its value, and the ETA.
        fakeStore.progress = 0.4
        fakeStore.etaSeconds = 7
        const bar = findByName(band, "analysisPendingProgress")
        verify(bar.visible)
        fuzzyCompare(bar.value, 0.4, 0.001)
        verify(!findByName(band, "analysisPendingRing").visible)
        compare(findByName(band, "analysisPendingEta").text, qsTr("%1 s left").arg(7))
        // The FlatBuffer arrived: the band goes.
        fakeStore.pending = false
        verify(!band.visible)
    }

    function test_noStoreNoBand() {
        const band = createTemporaryObject(bandComponent, testCase, {"store": null})
        verify(band !== null)
        verify(!band.visible)
    }

    // Acceptance test 2.
    function test_pressAShowsBandUntilArrival() {
        testSetup.attachSelection()
        Selection.selectFrame(5, 5, "test")
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel !== null)
        Project.openFile(Qt.resolvedUrl("tst_analysis_band.qml"))
        compare(Project.fileCount, 1)
        const band = findByName(panel, "analysisPendingBand")
        verify(band !== null)
        verify(!band.visible)  // no analysis session: no band, and A is disabled
        verify(!fakeActions.isEnabled("analysis.frame"))

        // The Picture panel asks for the frame by itself while an overlay mode needs block data (WI-2.481b); this test
        // is the `A` key flow, so it shows the plain picture (mode 11) first.
        OverlayModes.mode = 11
        testSetup.attachAnalysis(true)
        verify(fakeActions.isEnabled("analysis.frame"))
        compare(AnalysisHost.store.currentDecodeIndex, 5)
        verify(!band.visible)  // nothing requested yet

        fakeActions.trigger("analysis.frame")  // the A key
        tryVerify(function () { return band.visible })
        verify(AnalysisHost.store.pending)
        verify(findByName(band, "analysisPendingRing").visible)

        testSetup.releaseAnalysis()
        tryVerify(function () { return !band.visible }, 5000)
        verify(!AnalysisHost.store.pending)
        verify(AnalysisHost.store.hasAnalysis(5))
    }
}
