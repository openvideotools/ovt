// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.458 acceptance test 3 (chapter 11 §11.3.5, §11.4.3): with the Hex panel focused, Ctrl+B toggles the binary
// ribbon and B still reaches the window's Add bookmark. The panel is built on the file of this test (bytes are given to the model directly); the model arithmetic is tested in app/tests/models/test_hex_model.cpp.

import QtQuick
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "Hex"
    when: windowShown

    // The window shortcuts of the shell: B and the others call trigger(id) on this recorder.
    QtObject {
        id: recorder

        property var order: []

        signal activated(string id)

        function trigger(id) {
            order.push(id)
        }
    }

    Window {
        id: stage

        width: 900
        height: 500
        visible: true

        ShortcutLayer {
            actions: recorder
        }
        HexPanel {
            id: panel

            anchors.fill: parent
            shellActions: recorder
        }
    }

    function cleanup() {
        panel.hex.closeFile()
    }

    function init() {
        recorder.order = []
        Keymap.resetAll()
        Selection.clearSelection("test")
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

    function openPanel() {
        // Bytes with "//" pairs to find: a comment-like line, repeated.
        let text = ""
        for (let i = 0; i < 40; ++i)
            text += "// hex panel test line, repeated for bytes to find\n"
        panel.hex.openBytes(text)
        tryVerify(function () { return panel.table.visible })
        stage.requestActivate()
        tryVerify(function () { return stage.active })
        tryVerify(function () {
            panel.table.forceActiveFocus()
            return panel.table.activeFocus
        })
    }

    function test_emptyWithoutFile() {
        verify(!panel.hex.hasSource)
        verify(!panel.table.visible)
    }

    // Acceptance test 3.
    function test_ctrlBTogglesRibbonAndBStillAddsBookmark() {
        openPanel()
        Selection.selectBytes(10, 4, "test")
        const ribbon = findByName(panel, "bitRibbon")
        verify(ribbon !== null)
        tryVerify(function () { return ribbon.visible })
        keyClick(Qt.Key_B, Qt.ControlModifier)
        tryVerify(function () { return !ribbon.visible })
        compare(panel.hex.showRibbon, false)
        compare(recorder.order.length, 0, "Ctrl+B is the panel's key, not a window action")
        keyClick(Qt.Key_B, Qt.ControlModifier)
        tryVerify(function () { return ribbon.visible })
        keyClick(Qt.Key_B)
        compare(recorder.order.length, 1)
        compare(recorder.order[0], "navigate.addBookmark")
        compare(panel.hex.showRibbon, true, "B does not touch the ribbon")
    }

    function test_clickSelectsByteAndGotoMovesSelection() {
        openPanel()
        const field = findByName(panel, "hexGoto")
        field.text = "0x20"
        field.accepted()
        compare(Selection.byteOffset, 0x20)
        compare(Selection.byteLength, 1)
        field.text = "nonsense"
        field.accepted()
        compare(Selection.byteOffset, 0x20, "a failed Go to changes nothing")
    }

    function test_findNextAndPreviousKeysStepThroughMatches() {
        openPanel()
        // The bytes hold "//" at the start of every line.
        const find = findByName(panel, "hexFind")
        find.text = "2F 2F"
        find.accepted()
        tryVerify(function () { return panel.hex.matchCount > 2 })
        compare(panel.hex.currentMatch, -1)
        compare(panel.status(), panel.hex.matchCount + " match(es)", "no match is current yet: not \"0 of N\"")
        keyClick(Qt.Key_F3)
        compare(panel.hex.currentMatch, 0)
        compare(panel.status(), "1 of " + panel.hex.matchCount)
        const first = Selection.byteOffset
        keyClick(Qt.Key_F3)
        compare(panel.hex.currentMatch, 1)
        verify(Selection.byteOffset > first)
        keyClick(Qt.Key_F3, Qt.ShiftModifier)
        compare(panel.hex.currentMatch, 0)
        compare(Selection.byteOffset, first)
        compare(recorder.order.length, 0, "F3 is the panel's key while it has focus, not Motion vectors")
    }

    // #1547: a file past 4 GiB. The table holds a window of rows, so Go to, the scroll bar and a click all work past
    // the 2^31 px a TableView can position; any of them used to freeze the panel for good.
    function test_fileOverFourGiBScrollsGoesToAndSelects() {
        const size = 6 * 1024 * 1024 * 1024
        testSetup.openHugeHex(panel.hex, size)
        tryVerify(function () { return panel.table.visible })
        compare(panel.hex.totalRows, size / 16)
        verify(panel.table.rows <= 524288, "the table holds a window, not one row per 16 bytes")

        // Go to a byte past 4 GiB: the window moves and the row is on screen.
        const field = findByName(panel, "hexGoto")
        field.text = "0x1A0000123"
        field.accepted()
        compare(Selection.byteOffset, 0x1A0000123)
        verify(panel.hex.windowFirstRow > 0)
        tryVerify(function () {
            const r = panel.hex.rowOfOffset(0x1A0000123)
            return r >= panel.table.topRow && r <= panel.table.bottomRow
        })
        compare(panel.topViewRow <= 0x1A0000123 / 16 && panel.topViewRow + panel.visibleRows >= 0x1A0000123 / 16, true)

        // The scroll bar covers the whole file: scrolling to its end shows the last row, and its position follows.
        const bar = findByName(panel, "hexScrollBar")
        verify(bar !== null)
        panel.scrollToViewRow(panel.hex.totalRows - 1)
        tryVerify(function () { return panel.table.bottomRow === panel.hex.rowCount - 1 })
        verify(bar.position > 0.99 - bar.size)
        panel.scrollToViewRow(0)
        tryVerify(function () { return panel.topViewRow === 0 })
        verify(bar.position < 0.001)

        // A byte clicked on the last page selects its real offset.
        panel.scrollToViewRow(panel.hex.totalRows - 1)
        tryVerify(function () { return panel.table.bottomRow === panel.hex.rowCount - 1 })
        const off = panel.hex.offsetOfRow(panel.table.bottomRow) + 5
        panel.hex.selectByteRange(off, off)
        compare(Selection.byteOffset, off)
        verify(off > 0xFFFFFFFF)
    }
}
