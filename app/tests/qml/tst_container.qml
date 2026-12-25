// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.460a–f (chapter 11 §11.3.7, FR-GUI-015): the Container panel's Boxes view over the core's tree of a small MP4
// (tst_main.cpp, openContainer). Without a file the panel shows its empty state; with one, the box tree; clicking
// tkhd shows its fields and clicking `duration` selects the field's bits as a container field, which Hex highlights
// (acceptance test 2; the byte-exact Hex check is in app/tests/models/test_container_tree_model.cpp); the Tracks and
// Fragments tabs (WI-1.460c).

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtTest
import QtCore
import OvtStudio

TestCase {
    id: testCase

    name: "Container"
    when: windowShown

    Window {
        id: stage

        width: 1100
        height: 600
        visible: true

        ContainerPanel {
            id: panel

            anchors.fill: parent
        }
    }

    function findByObjectName(item, name) {
        if (item.objectName === name)
            return item
        for (let i = 0; i < item.children.length; ++i) {
            const found = findByObjectName(item.children[i], name)
            if (found)
                return found
        }
        return null
    }

    function test_1_empty_without_a_file() {
        compare(panel.boxes.state, "none")
        verify(!panel.boxTree.visible)
    }

    function test_2_box_tree_and_field_click() {
        verify(testSetup.openContainer(panel.boxes))
        tryCompare(panel.boxes, "state", "ready")
        verify(panel.boxTree.visible)
        compare(panel.boxes.rowCount(), 3)

        // Open moov, trak, then click tkhd (row order: ftyp, mdat, moov, mvhd, trak, tkhd).
        panel.openBox(2)
        tryVerify(() => panel.boxTree.isExpanded(2))
        panel.openBox(4)
        tryVerify(() => panel.boxTree.isExpanded(4))
        const tkhd = panel.boxTree.modelIndex(Qt.point(0, 5))
        compare(panel.boxes.data(tkhd, ContainerTreeModel.PathRole), "moov/trak/tkhd")
        panel.boxes.select(tkhd, panel.panelId)
        compare(panel.boxes.currentPath, "moov/trak/tkhd")
        compare(Selection.byteLength, panel.boxes.currentSize)
        verify(panel.boxes.fields.fieldCount > 0)

        const duration = panel.boxes.fields.indexOfPath("duration")
        verify(duration.valid)
        waitForRendering(panel.fieldTree)
        const row = panel.fieldTree.rowAtIndex(duration)
        verify(row >= 0)
        const cell = panel.fieldTree.itemAtCell(Qt.point(0, row))
        verify(cell !== null)
        mouseClick(cell)
        tryVerify(() => Selection.containerField)
        compare(Selection.fieldPath, "moov/trak/tkhd/duration")
        compare(Selection.unitIndex, -1)
        compare(Selection.bitLength, 32)
        compare(Selection.byteLength, 4)

        // The hex button selects the whole box again.
        const hexButton = findByObjectName(panel, "containerHexButton")
        verify(hexButton !== null)
        mouseClick(hexButton)
        verify(!Selection.containerField)
        compare(Selection.byteOffset, panel.boxes.currentOffset)
    }

    // The Boxes column headers are wider than their side of a narrow panel: they are clipped at the field pane, so
    // they never run under its box path or empty-state text (Mini run of 2026-12-24).
    function test_2b_box_headers_stop_at_the_field_pane() {
        tryCompare(panel.boxes, "state", "ready")
        panel.tabs.currentIndex = 0
        verify(panel.boxPane.clip)
        compare(panel.boxPane.x + panel.boxPane.width, panel.fieldPane.x)
    }

    function test_3_tracks_and_fragments_tabs() {
        tryCompare(panel.boxes, "state", "ready")
        panel.tabs.currentIndex = 1
        verify(panel.tracksTab.visible)
        verify(!panel.boxTree.visible)
        waitForRendering(panel.tracksTab.table)
        compare(panel.tracksTab.table.rows, 1)
        mouseClick(panel.tracksTab.table.itemAtCell(Qt.point(0, 0)))
        compare(panel.boxes.currentPath, "moov/trak")
        // This file is not fragmented: the Fragments tab says so.
        panel.tabs.currentIndex = 4
        verify(panel.fragmentsTab.visible)
        tryVerify(() => !panel.boxes.fragments.loading)
        compare(panel.fragmentsTab.table.rows, 0)
        panel.tabs.currentIndex = 0
        verify(panel.boxTree.visible)
    }

    // WI-1.460e: the Samples tab lists the chosen track's samples; a row click selects the sample's bytes.
    function test_3b_samples_tab() {
        tryCompare(panel.boxes, "state", "ready")
        panel.tabs.currentIndex = 2
        verify(panel.samplesTab.visible)
        tryVerify(() => panel.boxes.samples.track === 0 && !panel.boxes.samples.loading)
        waitForRendering(panel.samplesTab.table)
        verify(panel.samplesTab.table.rows > 1)
        const cell = panel.samplesTab.table.itemAtCell(Qt.point(0, 1))
        verify(cell !== null)
        mouseClick(cell)
        compare(Selection.byteOffset, cell.sampleOffset)
        compare(Selection.byteLength, cell.sampleSize)
        panel.tabs.currentIndex = 0
    }

    // WI-1.460g: the Edit list tab. The test file has no elst, so the one row is the implicit edit over all 10 samples
    // and the summary says so; a row click selects the segment's first sample.
    function test_3c_edit_list_tab() {
        tryCompare(panel.boxes, "state", "ready")
        panel.tabs.currentIndex = 2  // the Samples tab loads track 0, so the row click below selects bytes
        tryVerify(() => panel.boxes.samples.track === 0 && !panel.boxes.samples.loading)
        panel.tabs.currentIndex = 3
        verify(panel.editListTab.visible)
        tryVerify(() => panel.boxes.editList.track === 0 && !panel.boxes.editList.loading)
        verify(!panel.boxes.editList.present)
        waitForRendering(panel.editListTab.table)
        compare(panel.editListTab.table.rows, 1)
        compare(panel.editListTab.table.itemAtCell(Qt.point(1, 0)).display, "normal (implicit)")
        compare(panel.editListTab.table.itemAtCell(Qt.point(6, 0)).display.replace(/\u2009/g, ""), "0 – 9")
        const summary = findByObjectName(panel, "containerEditListSummary")
        verify(summary.visible)
        verify(summary.text.startsWith("No elst"))
        verify(!findByObjectName(panel, "containerEditListEmpty").visible)
        const cell = panel.editListTab.table.itemAtCell(Qt.point(0, 0))
        compare(cell.firstSample, 0)
        mouseClick(cell)
        compare(Selection.byteOffset, panel.boxes.samples.data(panel.boxes.samples.index(0, 0), SampleTableModel.OffsetRole))
        verify(Selection.byteLength > 0)
        panel.tabs.currentIndex = 0
    }

    // WI-1.460d: the Encryption and HDR tabs load for the chosen track, and the search field finds a box.
    function test_4_encryption_hdr_tabs_and_search() {
        tryCompare(panel.boxes, "state", "ready")
        panel.tabs.currentIndex = 5
        verify(panel.encryptionTab.visible)
        tryVerify(() => panel.boxes.encryption.track === 0 && !panel.boxes.encryption.loading)
        verify(!panel.boxes.encryption.encrypted)  // h264.mp4 is clear
        compare(panel.encryptionTab.list.count, 0)
        panel.tabs.currentIndex = 6
        verify(panel.hdrTab.visible)
        tryVerify(() => panel.boxes.hdrTrack === 0 && !panel.boxes.hdrLoading)
        panel.tabs.currentIndex = 0
        // Enter in the field (the key events of this TestCase go to its own window, not the stage).
        panel.searchField.text = "tkhd"
        panel.searchField.accepted()
        compare(panel.boxes.currentPath, "moov/trak/tkhd")
        verify(!findByObjectName(panel, "containerSearchNoMatch").visible)
        panel.searchField.text = "zzzz"
        panel.searchField.accepted()
        compare(panel.boxes.currentPath, "moov/trak/tkhd")
        verify(findByObjectName(panel, "containerSearchNoMatch").visible)
        panel.searchField.text = ""
    }

    // WI-1.460f: the box context menu; Export box bytes asks before it replaces a file; Validate fills Diagnostics.
    function test_5_box_menu_export_and_validate() {
        tryCompare(panel.boxes, "state", "ready")
        panel.tabs.currentIndex = 0
        waitForRendering(panel.boxTree)
        panel.openBoxMenu(0)
        tryVerify(() => panel.boxMenu.opened)
        compare(panel.boxes.currentPath, panel.boxes.data(panel.boxTree.modelIndex(Qt.point(0, 0)),
                                                          ContainerTreeModel.PathRole))
        panel.boxMenu.close()
        panel.exportPopup.openFor(panel.boxMenu.index)
        tryVerify(() => panel.exportPopup.opened)
        const dir = decodeURIComponent(StandardPaths.writableLocation(StandardPaths.TempLocation).toString()
                                       .replace(/^file:\/\//, ""))
        panel.exportPopup.path.text = dir + "/ovt-tst-container-" + Date.now() + ".bin"
        panel.exportPopup.submit(false)
        tryVerify(() => panel.exportPopup.result.text.indexOf("Saved") === 0)
        verify(panel.boxes.fileExists(panel.exportPopup.path.text))
        // The same path again: the question comes first, nothing is written until it is answered.
        panel.exportPopup.submit(false)
        const replace = panel.exportPopup.replaceDialog
        tryVerify(() => replace.opened)
        replace.reject()
        compare(panel.exportPopup.result.text, "")
        panel.exportPopup.close()

        const spy = createTemporaryQmlObject("import QtTest; SignalSpy { signalName: \"validated\" }", testCase)
        spy.target = panel.boxes
        verify(panel.boxes.validate())
        tryCompare(spy, "count", 1)
        verify(!panel.boxes.busy)
        verify(spy.signalArguments[0][0] > 0)  // h264.mp4 has Info notes (moov after mdat, a reserved hdlr field)
    }
}
