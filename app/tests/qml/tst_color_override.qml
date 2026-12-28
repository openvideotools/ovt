// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The colour override in the HDR panel and on the picture (FR-HDR-005, WI-1.472a acceptance test 4, badge half; the
// pixel half, the HDR monitor window included, is ovt_tests_app_picture's "WI-1.472a AT4"):
//  - the Display tab's override combos start on "From file (<the picture's own value>)" and write HdrView;
//  - while an override is set, the Metadata tab says so above a table that keeps the file's own rows;
//  - the badge over the picture names the overridden fields and "Dolby Vision off" for a Dolby Vision file;
//  - "Use the file's colours", Reset, a change of the active file clears the
//    override (the A/B swap is the C++ AT4).

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "ColorOverride"
    when: windowShown

    // The main window's PictureHost as the HDR panel reads it (ExportActions.pictureHost.fileColor).
    QtObject {
        id: fakeHost

        property var fileColor: ({"primaries": 9, "transfer": 16, "matrix": 9, "fullRange": 0,
                                  "hasDolbyVision": false})
    }

    Component {
        id: hdrComponent

        HdrPanel {
            width: 640
            height: 480
        }
    }

    // The banner's visibility is checked, so this panel sits in a shown window (an item outside one is never visible).
    Component {
        id: shownHdrComponent

        HdrPanel {
            property Window stage: Window {
                width: 640
                height: 480
                visible: true
            }
            parent: stage.contentItem
            anchors.fill: parent
        }
    }

    Component {
        id: badgeComponent

        ColorOverrideBadge {
            property Window stage: Window {
                width: 480
                height: 80
                visible: true
            }
            parent: stage.contentItem
            fields: HdrView.colorOverrideText
        }
    }

    Component {
        id: viewComponent

        Item {
            property Window stage: Window {
                width: 320
                height: 240
                visible: true
            }
            parent: stage.contentItem
            width: 320
            height: 240
            property alias loader: loader
            Loader {
                id: loader

                anchors.fill: parent
                source: Qt.resolvedUrl("../../qml/panels/PictureView.qml")
            }
        }
    }

    readonly property var pqTable: ({
        "track_id": 1,
        "kind": "HDR10",
        "color": {"primaries": 9, "transfer": 16, "matrix": 9, "full_range": 0},
        "signals": [{"source": "sps_vui", "unit_index": 1, "present": true, "summary": "BT.2020 / PQ / BT.2020-NCL"}],
        "box_vs_bitstream_mismatch": false,
        "diagnostics": []
    })

    property var savedHost: null

    function initTestCase() {
        savedHost = ExportActions.pictureHost
    }

    function cleanup() {
        HdrMetadataModel.clear()
        HdrView.reset()
        ExportActions.pictureHost = savedHost
    }

    function test_displayTabWritesOverrideFromFileFirst() {
        ExportActions.pictureHost = fakeHost
        const panel = createTemporaryObject(hdrComponent, testCase)
        verify(panel)
        findChild(panel, "hdrTabs").currentIndex = 2
        const matrix = findChild(panel, "matrixOverrideCombo")
        const range = findChild(panel, "rangeOverrideCombo")
        const transfer = findChild(panel, "transferOverrideCombo")
        compare(matrix.currentIndex, 0)
        compare(matrix.model[0], "From file (BT.2020-NCL)")
        compare(range.model[0], "From file (limited)")
        compare(transfer.model[0], "From file (PQ)")
        compare(matrix.model.length, 4)
        verify(!findChild(panel, "clearColorOverride").enabled)

        matrix.activated(1)  // BT.601
        compare(HdrView.matrixOverride, 6)
        compare(matrix.currentIndex, 1)
        range.activated(2)  // full
        compare(HdrView.rangeOverride, 1)
        compare(HdrView.colorOverrideText, "matrix BT.601, range full")
        verify(findChild(panel, "clearColorOverride").enabled)

        matrix.activated(0)  // back to the file's value
        compare(HdrView.matrixOverride, -1)
        findChild(panel, "clearColorOverride").clicked()
        verify(!HdrView.colorOverrideActive)
        compare(range.currentIndex, 0)
    }

    function test_withoutPictureTheEntryIsFromFile() {
        ExportActions.pictureHost = null
        const panel = createTemporaryObject(hdrComponent, testCase)
        findChild(panel, "hdrTabs").currentIndex = 2
        compare(findChild(panel, "primariesOverrideCombo").model[0], "From file")
    }

    function test_metadataBannerKeepsTheFilesRows() {
        verify(HdrMetadataModel.setFromJson(pqTable))
        const panel = createTemporaryObject(shownHdrComponent, testCase)
        tryVerify(() => panel.stage.visible)
        const banner = findChild(panel, "colorOverrideBanner")
        verify(!banner.visible)
        const rows = findChild(panel, "metadataList").count
        verify(rows > 0)
        HdrView.transferOverride = 1
        verify(HdrView.colorOverrideActive)
        verify(banner.visible)
        verify(banner.text.indexOf("transfer BT.709") >= 0)
        verify(banner.text.indexOf("file's own values") >= 0)
        compare(findChild(panel, "metadataList").count, rows)  // the table is the file's, unchanged
        compare(HdrMetadataModel.kindText, "HDR10")
        HdrView.reset()
        verify(!banner.visible)
    }

    function test_badgeNamesFieldsAndDolbyVision() {
        const badge = createTemporaryObject(badgeComponent, testCase)
        verify(!badge.visible)
        HdrView.rangeOverride = 1
        badge.overridden = true
        verify(badge.visible)
        compare(badge.text, "Colour override: range full")
        badge.dolbyVision = true
        compare(badge.text, "Colour override: range full · Dolby Vision off")
        compare(badge.Accessible.name, badge.text)
    }

    function test_fileChangeAndSwapClearTheOverride() {
        if (!Platform.pictureHostAvailable)
            skip("PictureHost needs Qt 6.7 and libovt-render")
        const holder = createTemporaryObject(viewComponent, testCase)
        tryVerify(() => holder.loader.status === Loader.Ready)
        const view = holder.loader.item
        HdrView.rangeOverride = 1
        compare(view.host.rangeOverride, 1)
        view.activeFile = "another file"  // what Project.activeFile does when the user switches or opens a file
        compare(HdrView.rangeOverride, -1)
        compare(view.host.rangeOverride, -1)

        HdrView.matrixOverride = 6
        view.monitor = true  // the HDR monitor window's view follows the main host instead
        compare(view.host.matrixOverride, -1)
        view.activeFile = "a third file"
        compare(HdrView.matrixOverride, 6)  // only the main window's view clears it
    }

    // WI-1.472b (FR-GUI-025): Preferences > Picture > Picture background drives the host's background.
    // #1784: an opaque backing in the background colour lies under the host, and the NATIVE hole (Android) above it.
    function test_opaqueBackingUnderTheHost() {
        if (!Platform.pictureHostAvailable)
            skip("PictureHost needs Qt 6.7 and libovt-render")
        const saved = Settings.value("picture", "background", "black")
        const holder = createTemporaryObject(viewComponent, testCase)
        tryVerify(() => holder.loader.status === Loader.Ready)
        const view = holder.loader.item
        const host = view.host
        const backing = findChild(view, "pictureBacking")
        verify(backing !== null)
        verify(backing.visible)
        compare(backing.width, host.width)
        compare(backing.height, host.height)
        const order = view.children
        const hole = findChild(view, "nativeHole")
        verify(order.indexOf(backing) >= 0 && order.indexOf(backing) < order.indexOf(host))
        verify(hole !== null && order.indexOf(hole) > order.indexOf(host))
        verify(Settings.setValue("picture", "background", "grey18"))
        verify(Qt.colorEqual(backing.color, "#767676"))
        compare(backing.color.a, 1)
        verify(Settings.setValue("picture", "background", "black"))
        verify(Qt.colorEqual(backing.color, "#000000"))
        compare(backing.color.a, 1)
        verify(Settings.setValue("picture", "background", "checkerboard"))
        verify(Qt.colorEqual(backing.color, "#000000"))  // the renderer draws the checkerboard; the backing stays black
        compare(backing.color.a, 1)
        Settings.setValue("picture", "background", saved)
    }

    // #1771 (D, S1): the empty Picture panel's message order is host error > decode error > unavailable > loading.
    function test_pictureMessageOrder() {
        if (!Platform.pictureHostAvailable)
            skip("PictureHost needs Qt 6.7 and libovt-render")
        const holder = createTemporaryObject(viewComponent, testCase)
        tryVerify(() => holder.loader.status === Loader.Ready)
        const view = holder.loader.item
        const loading = qsTr("Decoding first frame…")
        compare(view.pictureMessage("host", "decode", "unavailable"), "host")
        compare(view.pictureMessage("host", "", "unavailable"), "host")
        compare(view.pictureMessage("", "decode", "unavailable"), "decode")
        compare(view.pictureMessage("", "", "unavailable"), "unavailable")
        compare(view.pictureMessage("", "", ""), loading)
        // The panel's label uses it: with no file the loading text, and the host's error state replaces it. The host's
        // errorState and the label's binding update on queued notifications, so the label is awaited too.
        const empty = findChild(view, "pictureEmptyState")
        verify(empty !== null)
        compare(empty.text, loading)
        const message = "RND-0002 renderer init failed: no surface"
        view.host.setRendererStateForTest(message, true)
        tryCompare(view.host, "errorState", message)  // statsChanged is queued
        tryCompare(empty, "text", message)
        verify(empty.visible)
        view.host.setRendererStateForTest("", false)
        tryCompare(empty, "text", loading)
        DiagnosticsModel.clear()  // the error state's Diagnostics row
    }

    function test_backgroundSettingDrivesTheHost() {
        if (!Platform.pictureHostAvailable)
            skip("PictureHost needs Qt 6.7 and libovt-render")
        const saved = Settings.value("picture", "background", "black")
        const holder = createTemporaryObject(viewComponent, testCase)
        tryVerify(() => holder.loader.status === Loader.Ready)
        const host = holder.loader.item.host
        verify(Settings.setValue("picture", "background", "black"))
        verify(Qt.colorEqual(host.backgroundColor, "#000000"))
        verify(!host.backgroundCheckerboard)
        verify(Settings.setValue("picture", "background", "grey18"))
        verify(Qt.colorEqual(host.backgroundColor, "#767676"))
        verify(Settings.setValue("picture", "background", "checkerboard"))
        verify(host.backgroundCheckerboard)
        Settings.setValue("picture", "background", saved)
    }
}
