// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.460a (chapter 11 §11.3.7, FR-GUI-015): the Container panel's Boxes view over the core's tree of a small MP4
// (tst_main.cpp, openContainer). Without a file the panel shows its empty state; with one, the box tree, whose
// boxes open on click and select their bytes.

import QtQuick
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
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

    function test_1_empty_without_a_file() {
        compare(panel.boxes.state, "none")
        verify(!panel.boxTree.visible)
    }

    function test_2_box_tree_open_and_select() {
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
        compare(Selection.byteOffset, panel.boxes.currentOffset)
        compare(Selection.byteLength, panel.boxes.currentSize)
    }
}
