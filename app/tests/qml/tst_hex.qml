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
        stage.height = 500  // a test that fitted the table height must not leave its size to the next one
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

    // #2070: a revealed byte whose row is cut by the bottom edge is scrolled fully into view (TableView's bottomRow
    // counts a partly visible row, so the old check left it half hidden).
    function test_revealedRowCutByTheBottomEdgeEndsFullyVisible() {
        openPanel()
        const rowHeight = panel.rowHeight
        tryVerify(function () { return panel.table.height > 3 * rowHeight })
        if (panel.table.height % rowHeight === 0)
            stage.height += 5  // a table height that is a whole number of rows has no partly visible row
        tryVerify(function () { return panel.table.height % rowHeight !== 0 })
        const cutRow = Math.floor(panel.table.height / rowHeight)  // its top is on screen, its bottom is not
        verify(cutRow * rowHeight < panel.table.height && (cutRow + 1) * rowHeight > panel.table.height)
        const bytesPerRow = 16  // HexModel::kBytesPerRow
        Selection.selectBytes(cutRow * bytesPerRow + 3, 1, "test")
        tryVerify(function () {
            const top = panel.table.contentY
            return cutRow * rowHeight >= top && (cutRow + 1) * rowHeight <= top + panel.table.height
        }, 5000, "the revealed row ends fully inside the view")
    }

    // Sets the stage height so that the table is `rows` rows high (a fraction is a partly visible row).
    function fitTableHeight(rows) {
        const target = rows * panel.rowHeight
        for (let i = 0; i < 6 && Math.abs(panel.table.height - target) > 1; ++i) {
            stage.height = Math.max(1, stage.height + (target - panel.table.height))
            wait(50)
        }
    }

    // #2070, a short panel: the lead of two rows above the revealed row does not fit, so it is cut down and the
    // reveal ends with the row on screen and no "Could not scroll" error (it used to reapply for 5 s and then fail).
    function test_revealInAPanelOfAboutTwoAndAHalfRowsEndsVisibleWithoutError() {
        openPanel()
        fitTableHeight(2.5)
        verify(Math.abs(panel.table.height - 2.5 * panel.rowHeight) <= 3, "table height " + panel.table.height)
        Selection.selectBytes(9 * 16 + 3, 1, "test")
        tryVerify(function () { return panel.pendingRow < 0 }, 3000, "the reveal finished")
        compare(panel.scrollError, "")
        const top = panel.table.contentY
        verify(9 * panel.rowHeight >= top && 10 * panel.rowHeight <= top + panel.table.height,
               "the revealed row is fully inside the view")
    }

    function test_revealInAPanelUnderOneRowPutsTheRowAtTheTopWithoutError() {
        openPanel()
        fitTableHeight(0.6)
        verify(panel.table.height < panel.rowHeight, "table height " + panel.table.height)
        Selection.selectBytes(9 * 16 + 3, 1, "test")
        tryVerify(function () { return panel.pendingRow < 0 }, 3000, "the reveal finished")
        compare(panel.scrollError, "")
        compare(Math.floor(panel.table.contentY / panel.rowHeight), 9)
    }
}
