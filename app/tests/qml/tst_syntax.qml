// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.457 (chapter 11 §11.3.4): the Syntax panel over an index whose unit 1 carries an SPS-like tree (tst_main.cpp,
// testSyntaxIndex). Hovering a ue(v) node shows the FR-SYN-017 tooltip (acceptance test 3), a click selects the field,
// and the filter keeps the matching rows and their ancestors (acceptance test 2's behaviour; the 50 k-node timing is
// in app/tests/models/test_syntax_tree_model.cpp).

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "Syntax"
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

    function rowOf(name) {
        for (let r = 0; r < panel.tree.rows; ++r) {
            const item = panel.tree.itemAtCell(Qt.point(0, r))
            if (item && item.display === name)
                return r
        }
        return -1
    }

    // WI-1.457b: the panel's model follows the StreamSessions singleton, which is how a lazily indexed unit gets its tree.
    function test_syntax_model_is_bound_to_the_stream_sessions() {
        compare(panel.syntaxTree.sessions, StreamSessions)
    }

    function test_rows_follow_selected_unit() {
        compare(panel.syntaxTree.nodeCount, 5)
        verify(rowOf("chroma_format_idc") > 0)
        Selection.selectUnit(0, "test")
        tryCompare(panel.syntaxTree, "nodeCount", 0)
    }

    function test_hover_tooltip_shows_spec_ref_descriptor_and_glossary() {
        const item = panel.tree.itemAtCell(Qt.point(0, rowOf("chroma_format_idc")))
        verify(item)
        mouseMove(item, item.width / 2, item.height / 2)
        tryVerify(() => item.tipVisible, 3000)
        const lines = item.toolTip.split("\n")
        compare(lines[0], "H.264 7.3.2.1.1 · ue(v)")
        verify(lines[1].startsWith("the subsampling of Cb/Cr"))
        compare(lines.length, 2)
    }

    function test_click_selects_field() {
        const item = panel.tree.itemAtCell(Qt.point(0, rowOf("log2_max_frame_num_minus4")))
        mouseClick(item, item.width / 2, item.height / 2)
        compare(Selection.fieldPath, "seq_parameter_set_data/log2_max_frame_num_minus4")
        compare(Selection.bitOffset, 36)
        compare(Selection.bitLength, 1)
    }

    function test_filter_keeps_matches_and_ancestors() {
        panel.filter.filterText = "log2"
        tryVerify(() => !panel.filter.busy && panel.filter.matchCount === 2)
        tryCompare(panel.tree, "rows", 3)
        compare(panel.tree.itemAtCell(Qt.point(0, 0)).display, "seq_parameter_set_data")
        verify(rowOf("chroma_format_idc") < 0)
    }

    function test_hex_toggle() {
        panel.syntaxTree.hexValues = true
        const r = rowOf("log2_max_pic_order_cnt_lsb_minus4")
        tryCompare(panel.tree.itemAtCell(Qt.point(1, r)), "display", "0x2")
        panel.syntaxTree.hexValues = false
    }
}
