// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The FR-HDR-007 `Tone-mapped` badge (WI-1.468 acceptance test 3, `ui-test:ToneMapBadge`). The badge is bound here as
// PictureView.qml binds it: to the picture's transfer and the surface's active encoding (PictureHost.pictureTransfer
// and .outputEncoding, stand-ins below because the host needs a GPU) and to the HDR panel's tone-map settings (the
// HdrView singleton). HDR input on an SDR surface with BT.2390 selected shows `Tone-mapped (BT.2390, 203 → 100 nit)`;
// with Auto it names the spline the renderer applies (#1096). HDR output
// (ScRgbLinear16F, Pq10, Hlg10) and SDR input hide it.

import QtQuick
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "ToneMapBadge"
    when: windowShown

    QtObject {
        id: fakeHost

        property int pictureTransfer: 0
        property string outputEncoding: ""
    }

    Component {
        id: badgeComponent

        ToneMapBadge {
            // Shown only when the whole parent chain is: give it a visible window.
            property Window stage: Window {
                width: 480
                height: 80
                visible: true
            }
            parent: stage.contentItem
            transfer: fakeHost.pictureTransfer
            encoding: fakeHost.outputEncoding
            toneMap: HdrView.toneMap
            targetPeakOverride: HdrView.targetPeakOverride
            clipNits: HdrView.clipNits
        }
    }

    property int savedToneMap: 0
    property real savedOverride: 0
    property real savedClip: 1000

    function initTestCase() {
        savedToneMap = HdrView.toneMap
        savedOverride = HdrView.targetPeakOverride
        savedClip = HdrView.clipNits
    }

    function init() {
        HdrView.toneMap = 0
        HdrView.targetPeakOverride = 0
        HdrView.clipNits = 1000
        fakeHost.pictureTransfer = 0
        fakeHost.outputEncoding = ""
    }

    function cleanupTestCase() {
        HdrView.toneMap = savedToneMap
        HdrView.targetPeakOverride = savedOverride
        HdrView.clipNits = savedClip
    }

    // AT3: HDR input on an SDR surface shows the badge; ScRgbLinear16F output hides it.
    function test_hdrInputOnSdrSurface() {
        const badge = createTemporaryObject(badgeComponent, testCase)
        verify(badge !== null)
        compare(badge.objectName, "toneMapBadge")
        verify(!badge.visible)                    // no picture yet

        HdrView.toneMap = 1                       // BT.2390, the function of the FR-HDR-007 text
        fakeHost.pictureTransfer = 16             // PQ
        fakeHost.outputEncoding = "Srgb8"         // EMBEDDED SDR swapchain
        tryVerify(function () { return badge.visible })
        compare(badge.text, "Tone-mapped (BT.2390, 203 → 100 nit)")
        compare(badge.children[0].text, badge.text)
        compare(badge.Accessible.name, badge.text)
        verify(badge.width > 0 && badge.height > 0)

        fakeHost.outputEncoding = "ScRgbLinear16F"  // NATIVE on an EDR display
        tryVerify(function () { return !badge.visible })
    }

    function test_hiddenOnHdrOutputAndSdrInput_data() {
        return [
            {tag: "PQ on Pq10", transfer: 16, encoding: "Pq10", visible: false},
            {tag: "HLG on Hlg10", transfer: 18, encoding: "Hlg10", visible: false},
            {tag: "HLG on Srgb8", transfer: 18, encoding: "Srgb8", visible: true},
            {tag: "BT.709 on Srgb8", transfer: 1, encoding: "Srgb8", visible: false},
            {tag: "PQ before the first frame", transfer: 16, encoding: "", visible: false},
        ]
    }

    function test_hiddenOnHdrOutputAndSdrInput(data) {
        const badge = createTemporaryObject(badgeComponent, testCase)
        fakeHost.pictureTransfer = data.transfer
        fakeHost.outputEncoding = data.encoding
        tryCompare(badge, "visible", data.visible)
    }

    // The badge names the function the HDR panel selected and the target peak the renderer maps to.
    function test_namesFunctionAndTargetPeak() {
        const badge = createTemporaryObject(badgeComponent, testCase)
        fakeHost.pictureTransfer = 16
        fakeHost.outputEncoding = "Srgb8"
        tryVerify(function () { return badge.visible })

        compare(badge.text, "Tone-mapped (Spline, 203 → 100 nit)")  // Auto: the renderer's spline (#1096)
        HdrView.toneMap = 2
        compare(badge.text, "Tone-mapped (BT.2446a, 203 → 100 nit)")
        HdrView.toneMap = 3
        compare(badge.text, "Tone-mapped (Spline, 203 → 100 nit)")
        HdrView.toneMap = 1
        HdrView.targetPeakOverride = 250
        compare(badge.text, "Tone-mapped (BT.2390, 203 → 250 nit)")
        HdrView.toneMap = 4
        HdrView.clipNits = 500
        compare(badge.text, "Tone-mapped (Clip, 203 → 500 nit)")
        verify(badge.visible)                    // persistent: it stays whatever the function
    }
}
