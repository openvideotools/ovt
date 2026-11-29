// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.467 (chapter 11 §11.3.4, §11.3.16) acceptance tests 2 and 3: the Spec cell of the Syntax panel and the spec
// reference of a Diagnostics row open the popup with Copy and Open; Copy puts exactly the reference on the
// clipboard; a row without a spec_ref opens nothing.

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "SpecRefPopup"
    when: windowShown

    Window {
        id: stage

        width: 1000
        height: 500
        visible: true

        SyntaxPanel {
            id: panel

            anchors.fill: parent
            streamIndex: testSyntaxIndex
        }
    }

    Component {
        id: diagnosticsComponent

        DiagnosticsPanel {
            width: 700
            height: 240
        }
    }

    Component {
        id: popupComponent

        SpecRefPopup {}
    }

    TextEdit {
        id: pasteTarget

        visible: false
    }

    function init() {
        panel.filter.debounceMs = 0
        panel.filter.filterText = ""
        tryVerify(() => !panel.filter.busy)
        Selection.clearSelection("test")
        Selection.selectUnit(1, "test")
        tryCompare(panel.syntaxTree, "unitIndex", 1)
        panel.tree.expandRecursively()
        tryCompare(panel.tree, "rows", 5)
    }

    function cleanup() {
        DiagnosticsModel.clear()
    }

    function rowOf(name) {
        for (let r = 0; r < panel.tree.rows; ++r) {
            const item = panel.tree.itemAtCell(Qt.point(0, r))
            if (item && item.display === name)
                return r
        }
        return -1
    }

    function clipboardText() {
        pasteTarget.text = ""
        pasteTarget.paste()
        return pasteTarget.text
    }

    function test_spec_cell_click_opens_popup_with_copy_and_open() {
        const row = rowOf("log2_max_frame_num_minus4")
        verify(row >= 0)
        const cell = panel.tree.itemAtCell(Qt.point(panel.specColumn, row))
        verify(cell)
        mouseClick(cell, cell.width / 2, cell.height / 2)
        const popup = findChild(panel, "specRefPopup")
        verify(popup)
        tryVerify(() => popup.opened)
        compare(findChild(popup, "specRefText").text, "H.264 7.4.2.1.1")
        verify(findChild(popup, "specRefCopy").visible)
        verify(findChild(popup, "specRefOpen").visible)
        findChild(popup, "specRefCopy").clicked()
        compare(clipboardText(), "H.264 7.4.2.1.1")
        popup.close()
    }

    function test_other_columns_do_not_open_the_popup() {
        const cell = panel.tree.itemAtCell(Qt.point(1, rowOf("log2_max_frame_num_minus4")))
        verify(cell)
        mouseClick(cell, cell.width / 2, cell.height / 2)
        verify(!findChild(panel, "specRefPopup").opened)
    }

    function test_go_to_spec_ref_menu_item() {
        const row = rowOf("chroma_format_idc")
        const cell = panel.tree.itemAtCell(Qt.point(0, row))
        verify(cell)
        panel.openRowMenu(row, cell)
        const item = findChild(panel, "goToSpecRef")
        verify(item.enabled)
        item.triggered()
        const popup = findChild(panel, "specRefPopup")
        tryVerify(() => popup.opened)
        compare(findChild(popup, "specRefText").text, "H.264 7.4.2.1.1")
        popup.close()
        panel.rowMenu.close()
    }

    function test_diagnostics_spec_ref_click() {
        const diagnostics = createTemporaryObject(diagnosticsComponent, stage.contentItem)
        testSetup.setDiagnostics(["AV1 5.9.2", ""])
        const list = findChild(diagnostics, "errorsList")
        tryCompare(list, "count", 2)
        const popup = findChild(diagnostics, "specRefPopup")
        verify(!popup.opened)
        let withRef = null
        let withoutRef = null
        for (let i = 0; i < list.count; ++i) {
            const row = list.itemAtIndex(i)
            const label = findChild(row, "diagnosticSpecRef")
            if (label.visible)
                withRef = label
            else
                withoutRef = label
        }
        verify(withRef)
        verify(withoutRef)
        // A row without a spec_ref has nothing to click, and the popup does not open for an empty reference.
        verify(!popup.open("", null))
        verify(!popup.opened)
        mouseClick(withRef, withRef.width / 2, withRef.height / 2)
        tryVerify(() => popup.opened)
        compare(findChild(popup, "specRefText").text, "AV1 5.9.2")
        popup.close()
    }

    function test_unknown_standard_has_no_open_link() {
        const popup = createTemporaryObject(popupComponent, stage.contentItem)
        verify(popup.open("Foo 1.2", stage.contentItem))
        tryVerify(() => popup.opened)
        verify(findChild(popup, "specRefCopy").visible)
        verify(!findChild(popup, "specRefOpen").visible)
        popup.close()
    }
}
