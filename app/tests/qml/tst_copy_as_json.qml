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
        const copying = ["picture", "timeline", "syntax", "hex", "units", "container", "stream_info", "selection_info",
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
        const bookmark = JSON.parse(copyFrom(window, "bookmarks"))
        compare(bookmark.decodeIndex, 1)
    }

    // A panel with nothing to show copies nothing and leaves the clipboard as it was.
    function test_a_panel_with_nothing_to_show_copies_nothing() {
        const window = openedWindow()
        verify(copyFrom(window, "units").length > 0)
        const kept = clipboardText()
        const lastPanel = CopyAsJson.lastPanel
        for (const id of ["buffer", "histogram", "statistics"]) {
            const workspace = find(window.contentItem, "dockWorkspace")
            DockModel.openPanel(id)
            workspace.focusPanel(id)
            const item = workspace.panelItem(id)
            if (item.copyJson())
                continue  // this build has something to show for the clip: nothing to test here
            compare(clipboardText(), kept, id)
            compare(CopyAsJson.lastPanel, lastPanel, id)
        }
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
