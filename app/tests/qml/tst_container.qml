// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.460a/b (chapter 11 §11.3.7, FR-GUI-015): the Container panel's Boxes view over the core's tree of a small MP4
// (tst_main.cpp, openContainer). Without a file the panel shows its empty state; with one, the box tree; clicking
// tkhd shows its fields and clicking `duration` selects the field's bits as a container field, which Hex highlights
// (acceptance test 2; the byte-exact Hex check is in app/tests/models/test_container_tree_model.cpp).

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtTest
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
}
