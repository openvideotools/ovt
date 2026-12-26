// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.576, chapter 14 §14.10.1 row `tst_HexViewModel.qml`: the Hex panel's TableView over a 2 GiB mock file (and, for
// #1547, over a 6 GiB one: the table holds a window of rows, Go to, the scroll bar and a click work past 2^31 px). The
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

    // Counts the window moves and the model resets: a move is one windowChanged and no reset (a reset makes the
    // TableView walk every row from its old top row, and a nested move would be a re-entry, #1649 R1).
    property int resets: 0
    property int moves: 0

    Connections {
        target: panel.hex

        function onModelReset() {
            ++testCase.resets
        }

        function onWindowChanged() {
            ++testCase.moves
        }
    }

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
        tryVerify(function () { return panel.table.visible && panel.table.rows === windowRows(fileSize) })
        loadedCell(0)
    }

    // The rows the table holds for a file: all of them, up to HexModel::kWindowRows (#1547).
    function windowRows(size) {
        return Math.min(524288, Math.ceil(size / 16))
    }

    function cleanup() {
        panel.streamIndex = null
        panel.hex.closeFile()
        Selection.clearSelection("test")
        tryVerify(function () { return panel.table.rows === 0 })
    }

    // The bytes of the generated source (Setup::openGeneratedHex): the low byte of splitmix64(offset), which does not
    // repeat with any period an offset cut to 32 bits could alias.
    function byteAt(offset) {
        return testSetup.generatedByte(offset)
    }

    // The model's byte at `offset` (ByteRole), read without the view: the page is loaded on demand.
    function modelByte(offset) {
        panel.hex.showViewRow(Math.floor(offset / 16))
        const idx = panel.hex.index(panel.hex.rowOfOffset(offset), 1 + offset % 16)
        let value = -1
        tryVerify(function () {
            panel.hex.loadPendingPages()
            value = panel.hex.data(idx, 257)
            return value >= 0
        }, 5000, "byte " + offset + " never paged in")
        return value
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
        compare(panel.hex.totalRows, Math.ceil(fileSize / 16))
        compare(panel.hex.rowCount(), windowRows(fileSize))
        panel.hex.showViewRow(panel.hex.totalRows - 1)
        compare(panel.hex.offsetOfRow(panel.hex.rowCount() - 1), Math.floor((fileSize - 1) / 16) * 16)
        panel.hex.showViewRow(0)
        const first = loadedCell(0)
        compare(first.display, hex2(byteAt(0)))
        // Only the rows on screen have delegates: a few hundred items for 134 M rows.
        verify(panel.table.contentItem.children.length < 18 * 60, "delegates: " + panel.table.contentItem.children.length)
    }

    // A selection far into the file (1.5 GiB) scrolls the table there; past it works too, see the 6 GiB tests below.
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

    // R1 of the #1548 review: bytes past 2^31 and in the last, short page come from their own offsets, not from an
    // offset cut to 32 bits (the pattern differs there).
    function test_theModelReadsPastTwoGiBAndTheLastShortPage() {
        const offsets = [2147483648, 2147483648 + 4097, 2147483648 + 65536, 2147483648 + 65536 + 20, fileSize - 1]
        let differs = 0
        for (const offset of offsets) {
            compare(modelByte(offset), byteAt(offset), "byte at " + offset)
            if (byteAt(offset) !== byteAt(offset % 4294967296 % 2147483648))
                ++differs
        }
        verify(differs >= 3, "the pattern must tell these offsets from their low 31 bits")
        compare(panel.hex.rowOfOffset(fileSize - 1), panel.hex.rowCount() - 1)
        compare(panel.hex.data(panel.hex.index(panel.hex.rowCount() - 1, 1 + 5), 257), -1, "past the end of the file")
    }

    // #1547: a selection past 2^31 px (2 GiB and more) moves the table's window there and scrolls to it.
    function test_aSelectionPastTwoGiBScrollsTheTableToIt() {
        const far = fileSize - 37
        Selection.selectBytes(far, 2, "test")
        const cell = loadedCell(far)
        const row = panel.hex.rowOfOffset(far)
        verify(row >= 0 && panel.table.topRow <= row && row <= panel.table.bottomRow, "row " + row + " not in view")
        verify(panel.hex.windowFirstRow > 0)
        compare(cell.display, hex2(byteAt(far)))
        verify(cell.selected)
        verify(panel.table.contentItem.children.length < 18 * 60)

        const near = 1610612736 + 3
        Selection.selectBytes(near, 1, "test")
        verify(loadedCell(near).selected)
    }

    // The same on a 6 GiB file (offsets past 2^32, 16-digit offset column): Go to, the scroll bar, a click.
    function test_aFileOverFourGiBScrollsGoesToAndSelects() {
        const size = 6 * 1024 * 1024 * 1024
        testSetup.openGeneratedHex(panel.hex, size)
        tryVerify(function () { return panel.table.rows === windowRows(size) })
        compare(panel.hex.totalRows, size / 16)

        const field = findChild(panel, "hexGoto")
        field.text = "0x170000123"
        field.accepted()
        compare(Selection.byteOffset, 0x170000123)
        const cell = loadedCell(0x170000123)
        compare(cell.display, hex2(byteAt(0x170000123)))
        verify(cell.selected)
        verify(panel.topViewRow <= 0x170000123 / 16 && panel.topViewRow + panel.visibleRows >= 0x170000123 / 16)

        // The scroll bar covers the whole file: its end is the last row, its start the first, and it follows.
        const bar = findChild(panel, "hexScrollBar")
        verify(bar !== null)
        panel.scrollToViewRow(panel.hex.totalRows - 1)
        tryVerify(function () { return panel.table.bottomRow === panel.hex.rowCount() - 1 })
        verify(bar.position > 0.99 - bar.size)
        panel.scrollToViewRow(0)
        tryVerify(function () { return panel.topViewRow === 0 })
        verify(bar.position < 0.001)

        // A byte on the last page selects its real offset, past 2^32.
        panel.scrollToViewRow(panel.hex.totalRows - 1)
        tryVerify(function () { return panel.table.bottomRow === panel.hex.rowCount() - 1 })
        const off = panel.hex.offsetOfRow(panel.table.bottomRow) + 5
        verify(off > 0xFFFFFFFF)
        panel.hex.selectByteRange(off, off)
        compare(Selection.byteOffset, off)
    }

    // Wheel and keys scroll inside the window; near its edge the window follows and the same row stays on top.
    function test_scrollingNearTheWindowEdgeMovesTheWindow() {
        const before = panel.hex.windowFirstRow
        panel.table.contentY = (panel.hex.rowCount() - 20) * panel.rowHeight
        tryVerify(function () { return panel.hex.windowFirstRow > before }, 5000, "the window never followed")
        tryVerify(function () { return panel.pendingRow === -1 && panel.topViewRow > 400000 }, 15000,
                  "top view row " + panel.topViewRow)
        verify(!panel.hex.nearWindowEdge(panel.table.topRow, panel.table.bottomRow))
    }

    // #1649 R1: two window moves down and one up. Each is one windowChanged and no model reset, ends at the wanted row
    // with nothing pending, and none of them walks the table's rows (a few hundred ms each, not tens of seconds; the limits leave room for a loaded runner).
    function test_eachWindowMoveIsOneMoveWithoutAResetAndLandsOnItsRow() {
        const size = 6 * 1024 * 1024 * 1024
        testSetup.openGeneratedHex(panel.hex, size)
        tryVerify(function () { return panel.table.rows === windowRows(size) })
        const resetsBefore = testCase.resets
        const targets = [60000000, 100000000, 5000000, 133000000, 0]
        for (const target of targets) {
            const moves = testCase.moves
            const t0 = Date.now()
            panel.scrollToViewRow(target)
            tryVerify(function () { return panel.pendingRow === -1 && panel.topViewRow === target }, 15000,
                      "top row " + panel.topViewRow + " for " + target)
            compare(testCase.moves - moves, 1, "one window move to " + target)
            verify(Date.now() - t0 < 10000, "the move to " + target + " took " + (Date.now() - t0) + " ms")
            verify(!panel.resetting)
            compare(panel.scrollError, "")
        }
        // A move back inside the window is no move at all.
        const moves = testCase.moves
        panel.scrollToViewRow(5000)
        tryVerify(function () { return panel.topViewRow === 5000 })
        compare(testCase.moves, moves)
        compare(testCase.resets, resetsBefore, "a window move never resets the model")
    }
}
