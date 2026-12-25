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

    // WI-A.453b (Pixel Fold): on touch the unit box stays put whatever the unit's name, the name is elided instead of
    // pushing the box and the buttons after it off the panel, and the box's field has room for four digits.
    Component {
        id: touchStage

        Window {
            property alias panel: touchPanel

            width: 760
            height: 400
            visible: true

            SyntaxPanel {
                id: touchPanel

                anchors.fill: parent
                streamIndex: testSyntaxIndex
            }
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

    // Every visible control of the tool rows lies inside the panel.
    function checkRowsInside(p, spin) {
        const rows = spin.parent.parent
        for (let j = 0; j < rows.children.length; ++j) {
            const row = rows.children[j]
            for (let i = 0; i < row.children.length; ++i) {
                const c = row.children[i]
                if (!c.visible)
                    continue
                const r = c.mapToItem(p, 0, 0, c.width, c.height)
                verify(r.x >= -0.5 && r.x + r.width <= p.width + 0.5, p.width + ": " + (c.objectName || c.text)
                       + " spans " + r.x + " to " + (r.x + r.width))
            }
        }
    }

    function test_touch_unit_box_stays_put_with_a_long_unit_name() {
        OvtStyle.touch = true
        try {
            const w = createTemporaryObject(touchStage, null)
            verify(w !== null)
            const p = w.panel
            tryCompare(p.syntaxTree, "unitIndex", 1)
            const spin = findByName(p, "syntaxUnitSpin")
            const label = findByName(p, "syntaxUnit")
            verify(spin && label)
            waitForRendering(p)
            const x0 = spin.mapToItem(p, 0, 0).x
            verify(spin.up.indicator.width >= 48 && spin.down.indicator.width >= 48)
            const digits = Qt.createQmlObject('import QtQuick; TextMetrics { text: "0000" }', testCase)
            digits.font = spin.font
            verify(spin.contentItem.width >= digits.advanceWidth, "field " + spin.contentItem.width + " for "
                   + digits.advanceWidth)
            label.text = "Unit: #3 slice_layer_without_partitioning_rbsp (IDR) with a name long enough to overflow"
            waitForRendering(p)
            compare(spin.mapToItem(p, 0, 0).x, x0)
            verify(label.truncated, "the long name is elided")
            checkRowsInside(p, spin)
            // The Fold's width (841 dp) and wider: the filter stays whole and usable next to a long name, and a short
            // name is not elided while there is room.
            const filterField = findByName(p, "syntaxFilter")
            for (const width of [841, 1100, 1400]) {
                w.width = width
                waitForRendering(p)
                compare(spin.mapToItem(p, 0, 0).x, x0)
                verify(label.truncated, width + ": the long name is elided")
                verify(filterField.width >= 120, width + ": filter " + filterField.width)
                checkRowsInside(p, spin)
            }
            label.text = "Unit: #2 SEI"
            waitForRendering(p)
            verify(!label.truncated, "a short name is elided at 1400 px")
        } finally {
            OvtStyle.touch = Qt.platform.os === "android"
        }
    }

    // The desktop layout at the dock's default widths: the right area is 24 % of the 1280 px default window (307 px)
    // and 36 % in the Syntax preset (461 px; DockModel). Nothing runs off the panel, and the buttons wrap below the
    // unit box and the filter; at 1280 px everything is one row.
    function test_desktop_tool_rows_fit_the_default_dock_widths() {
        verify(!OvtStyle.touch)
        const w = createTemporaryObject(touchStage, null)
        verify(w !== null)
        const p = w.panel
        tryCompare(p.syntaxTree, "unitIndex", 1)
        const spin = findByName(p, "syntaxUnitSpin")
        const filterField = findByName(p, "syntaxFilter")
        const copy = findByName(p, "syntaxHex")
        for (const width of [307, 461]) {
            w.width = width
            waitForRendering(p)
            verify(spin.parent.parent.stacked, width + ": one row")
            checkRowsInside(p, spin)
            verify(filterField.width >= 120, width + ": filter " + filterField.width)
            verify(copy.mapToItem(p, 0, 0).y > filterField.mapToItem(p, 0, 0).y, width + ": the buttons are below")
        }
        w.width = 1280
        waitForRendering(p)
        verify(!spin.parent.parent.stacked)
        checkRowsInside(p, spin)
        compare(copy.mapToItem(p, 0, 0).y, filterField.mapToItem(p, 0, 0).y)
    }
}
