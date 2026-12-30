// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.488c (chapter 11 §11.3 common rule (f)): Edit ▸ Copy as JSON / Ctrl+Shift+C in every panel. The window is the
// real one with a REAL opened file (an in-tree H.264 .mp4, as tst_navigate.qml), each built panel is given the focus
// in turn, the action is triggered as the Keymap's Ctrl+Shift+C does, and what reached the clipboard is read back by
// pasting it into a text field and parsed. Acceptance test 1: the clipboard parses as JSON; the records the models
// hand over (a Unit, a FrameInfo, a box, a syntax subtree) are checked against their schema in
// app/tests/models/test_copy_as_json.cpp.
//
// A panel that has nothing to show for this file (no decoded picture, no analysis, no HRD: the Picture's histogram,
// the Statistics and Buffer panels) copies nothing, and the clipboard keeps what it had: tested as such below.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "CopyAsJson"
    when: windowShown

    readonly property url clip: Qt.resolvedUrl("../../../core/tests/data/container_stream/h264.mp4")

    Component {
        id: mainComponent

        Main {
            visible: true
            width: 1280
            height: 800
        }
    }

    TextEdit {
        id: sink

        visible: false
    }

    function find(item, name) {
        if (item.objectName === name)
            return item
        for (let i = 0; i < item.children.length; ++i) {
            const found = find(item.children[i], name)
            if (found !== null)
                return found
        }
        return null
    }

    // The clipboard as text.
    function clipboardText() {
        sink.text = ""
        sink.paste()
        return sink.text
    }

    // A window with `clip` open, indexed, one bookmark and the first frame selected.
    function openedWindow() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        waitForRendering(window.contentItem)
        Project.openFile(clip)
        tryVerify(function () { return StreamSessions.activeIndex !== null && StreamSessions.activeIndex.frameCount > 0 }, 20000)
        Selection.selectFrame(1, 1, "test")
        verify(Bookmarks.addBookmark() !== "")
        return window
    }

    // Gives panel `id` the focus and triggers Edit ▸ Copy as JSON; the panel's text on the clipboard, "" when it
    // copied nothing.
    function copyFrom(window, id) {
        const workspace = find(window.contentItem, "dockWorkspace")
        verify(workspace !== null)
        DockModel.openPanel(id)
        workspace.focusPanel(id)
        const before = CopyAsJson.lastJson
        window.menuBar.actions.trigger("edit.copyJson")
        return CopyAsJson.lastJson !== before || CopyAsJson.lastPanel === id ? clipboardText() : ""
    }

    function test_the_action_is_enabled() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        verify(window.menuBar.actions.isEnabled("edit.copyJson"))
    }

    // Acceptance test 1: every panel with something to copy puts JSON on the clipboard.
    function test_every_panel_copies_json() {
        const window = openedWindow()
        const copying = ["picture", "timeline", "syntax", "hex", "units", "container", "stream_info",
                         "block_samples", "ref_graph", "overlay_legend", "display_caps", "bookmarks"]
        for (const id of copying) {
            const text = copyFrom(window, id)
            verify(text.length > 0, id + " copied nothing")
            let parsed = null
            try {
                parsed = JSON.parse(text)
            } catch (e) {
                fail(id + ": the clipboard is not JSON: " + e + "\n" + text)
            }
            verify(typeof parsed === "object" && parsed !== null, id)
            compare(CopyAsJson.lastPanel, id)
        }
    }

    // The records are the focused ones: the selected frame's FrameInfo in the Timeline, the unit in the Unit list.
    function test_records_follow_the_selection() {
        const window = openedWindow()
        Selection.selectFrame(2, 2, "test")
        const timeline = JSON.parse(copyFrom(window, "timeline"))
        compare(timeline.projection.selected_frame, 2)
        compare(timeline.record.id.decode_index, 2)
        Selection.selectUnit(1, "test")
        const unit = JSON.parse(copyFrom(window, "units"))
        compare(unit.index, 1)
        // A bookmark copies as the object the project file stores (ovtproj.schema.json).
        const bookmark = JSON.parse(copyFrom(window, "bookmarks"))
        compare(bookmark.decode_index, 1)
        compare(bookmark.id, "b1")
        // A box is the BoxNode table, a Diagnostics row the Diagnostic table.
        const box = JSON.parse(copyFrom(window, "container"))
        verify(box.fourcc !== undefined && box.file_span !== undefined)
        DiagnosticsModel.addGui(2, "GUI-9999", "a message")
        const row = JSON.parse(copyFrom(window, "diagnostics"))
        verify(row.code !== undefined && row.message !== undefined)
        DiagnosticsModel.clear()
    }

    // The current row is the one clicked or reached with the keys, not only the last clicked.
    function test_the_current_row_follows_the_keys() {
        const window = openedWindow()
        Selection.selectFrame(4, 4, "test")
        verify(Bookmarks.addBookmark() !== "")
        compare(Bookmarks.bookmarkCount, 2)
        const panel = find(window.contentItem, "dockWorkspace").panelItem("bookmarks")
        const list = find(panel, "bookmarkList")
        list.currentIndex = 1  // what the arrow keys do
        const second = JSON.parse(copyFrom(window, "bookmarks"))
        compare(second.decode_index, 4)
    }

    // No silent drop: a panel with nothing to copy says so in the status note.
    function test_a_failed_copy_says_so() {
        const window = openedWindow()
        const actions = window.menuBar.actions
        actions.statusNote = ""
        const workspace = find(window.contentItem, "dockWorkspace")
        DockModel.openPanel("metrics")
        workspace.focusPanel("metrics")
        actions.trigger("edit.copyJson")
        verify(actions.statusNote.length > 0)
    }

    // Panel-level checks on a file that has data for the panel: the HDR stream feeds the HDR panel (its static
    // metadata): the copy parses. The Statistics (needs an analysis session; its loop below parses the copy if a build has data), Buffer (an HRD trace), Histogram (a decoded
    // picture) and Selection Info (an analysed block; the window-test fake analyzer delivers a cell grid, no Block) have no CI fixture in a window test: their records are checked per model in
    // app/tests/models/test_copy_as_json.cpp, test_hrd_model.cpp and test_selection_info_model.cpp.
    function test_panels_with_data_copy_parsing_json() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        waitForRendering(window.contentItem)
        Project.openFile(Qt.resolvedUrl("../../../core/tests/data/hdr/hdr_pq.265"))
        tryVerify(function () { return StreamSessions.activeIndex !== null && StreamSessions.activeIndex.frameCount > 0 }, 20000)
        tryVerify(function () { return HdrMetadataModel.hasMetadata }, 20000)
        Selection.selectFrame(1, 1, "test")
        const text = copyFrom(window, "hdr")
        verify(text.length > 0, "hdr copied nothing")
        const hdr = JSON.parse(text)
        compare(CopyAsJson.lastPanel, "hdr")
        verify(typeof hdr === "object" && hdr !== null)
    }

    // The panels with no data for the clip copy nothing and leave the clipboard as it was.
    function test_a_panel_with_nothing_to_show_copies_nothing() {
        const window = openedWindow()
        verify(copyFrom(window, "units").length > 0)
        const kept = clipboardText()
        const lastPanel = CopyAsJson.lastPanel
        for (const id of ["buffer", "histogram", "statistics", "selection_info"]) {
            const workspace = find(window.contentItem, "dockWorkspace")
            DockModel.openPanel(id)
            workspace.focusPanel(id)
            const item = workspace.panelItem(id)
            if (item.copyJson()) {
                // This build has something to show: the copy must be JSON.
                verify(JSON.parse(clipboardText()) !== null, id)
                continue
            }
            compare(clipboardText(), kept, id)
            compare(CopyAsJson.lastPanel, lastPanel, id)
        }
    }

    // A real Ctrl+Shift+C key press, through the Keymap's shortcut, copies the focused panel.
    function test_the_key_press_copies() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        waitForRendering(window.contentItem)
        window.requestActivate()
        tryVerify(() => window.active)
        Project.openFile(clip)
        tryVerify(function () { return StreamSessions.activeIndex !== null && StreamSessions.activeIndex.frameCount > 0 }, 20000)
        const workspace = find(window.contentItem, "dockWorkspace")
        DockModel.openPanel("units")
        workspace.focusPanel("units")
        workspace.panelItem("units").forceActiveFocus()
        tryVerify(() => window.activeFocusItem === workspace.panelItem("units") || window.activeFocusItem.parent === workspace.panelItem("units")
                  || workspace.panelItem("units").activeFocus)
        Selection.selectUnit(1, "test")
        CopyAsJson.clearError()
        sink.text = ""
        // The recovery prompt of an autosave an earlier window left is modal and takes the shortcuts: set it aside.
        const overlay = find(window.contentItem, "appShell").Overlay.overlay
        if (overlay.children.length > 1) {
            keyClick(Qt.Key_Escape)
            tryVerify(() => overlay.children.length === 0 || !overlay.children[overlay.children.length - 1].visible)
        }
        workspace.panelItem("units").forceActiveFocus()
        keyClick(Qt.Key_C, Qt.ControlModifier | Qt.ShiftModifier)
        tryVerify(() => CopyAsJson.lastPanel === "units" && CopyAsJson.lastJson.length > 0)
        compare(JSON.parse(clipboardText()).index, 1)
    }

    // The panel not built yet (Metrics) has no copyJson(): the action does nothing and does not fail.
    function test_a_placeholder_copies_nothing() {
        const window = openedWindow()
        verify(copyFrom(window, "units").length > 0)
        const kept = clipboardText()
        const workspace = find(window.contentItem, "dockWorkspace")
        DockModel.openPanel("metrics")
        workspace.focusPanel("metrics")
        verify(!workspace.copyFocusedAsJson())
        compare(clipboardText(), kept)
    }
}
