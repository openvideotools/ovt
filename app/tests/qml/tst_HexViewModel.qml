// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.576, chapter 14 §14.10.1 row `tst_HexViewModel.qml`: the Hex panel's TableView over a 2 GiB mock file. The
// model arithmetic (paging, the RBSP→raw highlight with an EPB, search, Go to) is asserted in
// app/tests/models/test_hex_model.cpp; this file checks what only shows through QML: the view stays windowed over
// 134 M rows, a selection near the end of the file scrolls the table to it, the selected and highlighted bytes reach
// the delegates, an EPB is drawn as an inserted byte (struck through), and switching files while scrolled deep does
// not hang the table (Qt 6.8 TableView, see HexPanel.qml).
// SPEC-ASSUMPTION(#1535): §14.10.1's `HexViewModel` is HexModel and `highlight(ByteSpan, BitSpan)` is the Selection.

import QtQuick
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "HexViewModel"
    when: windowShown

    // 2 GiB plus one 64 KiB page, so the last page is a short one and the file is larger than an int32 offset.
    readonly property real fileSize: 2147483648 + 65536 + 37

    Window {
        id: stage

        width: 900
        height: 500
        visible: true

        HexPanel {
            id: panel

            anchors.fill: parent
        }
    }

    function init() {
        Selection.clearSelection("test")
        testSetup.openGeneratedHex(panel.hex, fileSize)
        // The table rebuilds after the source changes; a reveal before the new rows are laid out is lost.
        tryVerify(function () { return panel.table.visible && panel.table.rows === Math.ceil(fileSize / 16) })
        loadedCell(0)
    }

    function cleanup() {
        panel.streamIndex = null
        panel.hex.closeFile()
        Selection.clearSelection("test")
        tryVerify(function () { return panel.table.rows === 0 })
    }

    // The bytes of the generated source (Setup::openGeneratedHex): (offset × 7 + 3) mod 256.
    function byteAt(offset) {
        return (offset * 7 + 3) % 256
    }

    function hex2(value) {
        return (value < 16 ? "0" : "") + value.toString(16).toUpperCase()
    }

    function cellOf(offset) {
        return panel.table.itemAtCell(1 + offset % 16, panel.hex.rowOfOffset(offset))
    }

    // Waits until the byte's delegate exists and its page is in memory.
    function loadedCell(offset) {
        tryVerify(function () {
            const cell = cellOf(offset)
            return cell !== null && cell.loaded
        }, 5000, "byte " + offset + " never loaded")
        return cellOf(offset)
    }

    function textOf(cell) {
        for (let i = 0; i < cell.children.length; ++i) {
            if (cell.children[i].text !== undefined)
                return cell.children[i]
        }
        return null
    }

    function test_rowsCoverTheFileAndTheViewStaysWindowed() {
        compare(panel.hex.fileSize, fileSize)
        compare(panel.hex.rowCount(), Math.ceil(fileSize / 16))
        compare(panel.hex.offsetOfRow(panel.hex.rowCount() - 1), Math.floor((fileSize - 1) / 16) * 16)
        const first = loadedCell(0)
        compare(first.display, hex2(byteAt(0)))
        // Only the rows on screen have delegates: a few hundred items for 134 M rows.
        verify(panel.table.contentItem.children.length < 18 * 60, "delegates: " + panel.table.contentItem.children.length)
    }

    // A selection far into the file (1.5 GiB: row 100 M, y = 1.8e9 px) scrolls the table there. Past about 1.9 GiB
    // (y > 2^31 px at 18 px a row) Qt 6.8's TableView cannot position or scroll without walking every row: #1547.
    function test_aSelectionFarIntoTheFileScrollsTheTableToIt() {
        const offset = 1610612736 + 21
        Selection.selectBytes(offset, 4, "test")
        const cell = loadedCell(offset)
        const row = panel.hex.rowOfOffset(offset)
        verify(panel.table.topRow <= row && row <= panel.table.bottomRow, "row " + row + " not in view")
        compare(cell.display, hex2(byteAt(offset)))
        verify(cell.selected)
        verify(loadedCell(offset + 3).selected)
        verify(!loadedCell(offset + 4).selected)
        verify(panel.table.contentItem.children.length < 18 * 60)
    }

    function test_aFieldThatStartsInsideAByteHighlightsPartialCells() {
        // Bits 3..12 of the byte 1 GiB + 5: five bits of the first byte, five of the next.
        const offset = 1073741824 + 5
        Selection.selectContainerField("test.field", offset * 8 + 3, 10, "test")
        const a = loadedCell(offset)
        const b = loadedCell(offset + 1)
        verify(a.highlight > 0 && a.highlight < 255, "first byte mask " + a.highlight)
        verify(b.highlight > 0 && b.highlight < 255, "second byte mask " + b.highlight)
        compare(a.partial, true)
        compare(loadedCell(offset - 1).highlight, 0)
        compare(loadedCell(offset + 2).highlight, 0)
    }

    function test_switchingFilesWhileScrolledDeepStartsTheNewFileAtTheTop() {
        // Deep in the 2 GiB file, then another file without a frame in between (the app switching the active file).
        Selection.selectBytes(1503238553, 2, "test")
        loadedCell(1503238553)
        Selection.clearSelection("test")
        testSetup.openGeneratedHex(panel.hex, 100000000)
        compare(loadedCell(0).display, hex2(byteAt(0)))
        compare(panel.table.topRow, 0)
    }

    function test_anEpbIsDrawnAsAnInsertedByte() {
        // testIndex (Setup): unit 1, the slice of frame 0, has its payload at 110 and EPBs at payload offsets 3 and 9.
        panel.streamIndex = testIndex
        const epb = loadedCell(113)
        tryVerify(function () { return cellOf(113).epb })
        verify(textOf(epb).font.strikeout)
        verify(!loadedCell(112).epb)
        verify(!textOf(loadedCell(112)).font.strikeout)
        verify(loadedCell(119).epb)
    }
}
