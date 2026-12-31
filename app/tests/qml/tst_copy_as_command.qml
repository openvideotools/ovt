// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.522 ("Copy as command", chapter 12 §12.5 item 1): the context-menu items of the Container, Syntax, Unit list,
// Timeline and Picture panels put the `ovt` command line of the panel's state on the clipboard. The window is the real
// one with a real opened file (as tst_copy_as_json.qml); an item is triggered as a click on it does, and the clipboard
// is read back by pasting it into a text field. The line itself, its quoting and its parsing by the CLI11 tree are
// checked in app/tests/models/test_command_builder.cpp.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "CopyAsCommand"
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

    // An object by name below `item`, through the children and the data (a Menu is a popup, not a child item) and the
    // content of a menu.
    function find(item, name) {
        if (item === null || item === undefined)
            return null
        if (item.objectName === name)
            return item
        const lists = [item.children, item.data, item.contentData]
        for (const list of lists) {
            if (list === undefined || list === null)
                continue
            for (let i = 0; i < list.length; ++i) {
                const found = find(list[i], name)
                if (found !== null)
                    return found
            }
        }
        return null
    }

    function clipboardText() {
        sink.text = ""
        sink.paste()
        return sink.text
    }

    function openedWindow() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        waitForRendering(window.contentItem)
        Project.openFile(clip)
        tryVerify(function () { return StreamSessions.activeIndex !== null && StreamSessions.activeIndex.frameCount > 0 }, 20000)
        Selection.clearSelection("test")  // the Selection singleton keeps the last test's frame: report a change
        Selection.selectDisplayOrder(true, "test")  // the order is set here, not left to the default
        Selection.selectFrame(1, 1, "test")
        return window
    }

    // Triggers the menu item `itemName` of panel `panelId` and returns the clipboard.
    function trigger(window, panelId, itemName) {
        const workspace = find(window.contentItem, "dockWorkspace")
        verify(workspace !== null)
        DockModel.openPanel(panelId)
        workspace.focusPanel(panelId)
        const item = find(workspace.panelItem(panelId), itemName)
        verify(item !== null, itemName + " is not in the " + panelId + " panel")
        item.triggered()
        return clipboardText()
    }

    function test_timeline_copies_the_frames_command() {
        const window = openedWindow()
        const text = trigger(window, "timeline", "timelineMoreCopyCommand")
        // The selection maps decode to display index through the stream: the expected number is read back from it.
        verify(new RegExp("^ovt frames '.*h264\\.mp4' -t 0 --frames " + Selection.frameDisplayIndex + " --format json$").test(text),
               text + " | " + CommandBuilder.lastError)
        compare(CommandBuilder.lastPanel, "timeline")
    }

    // The command follows the order of the selection: a decode index with --order decode.
    function test_decode_order_is_written() {
        const window = openedWindow()
        Selection.selectDisplayOrder(false, "test")
        Selection.selectFrame(2, 3, "test")
        const frames = trigger(window, "timeline", "timelineMoreCopyCommand")
        compare(Selection.frameDecodeIndex, 2)
        verify(/^ovt frames '.*h264\.mp4' -t 0 --frames 2 --order decode --format json$/.test(frames), frames)
        Selection.selectDisplayOrder(true, "test")
        Selection.selectFrame(2, 3, "test")
        const shown = Selection.frameDisplayIndex
        const display = trigger(window, "timeline", "timelineMoreCopyCommand")
        verify(new RegExp("^ovt frames '.*h264\\.mp4' -t 0 --frames " + shown + " --format json$").test(display), display)
    }

    function test_picture_copies_the_analyze_command_of_the_overlay_mode() {
        const window = openedWindow()
        OverlayModes.mode = 5  // QP map
        const text = trigger(window, "picture", "pictureMenuCopyCommand")
        verify(new RegExp("^ovt analyze '.*h264\\.mp4' -t 0 --frame " + Selection.frameDisplayIndex + " --fields qp --format json$").test(text),
               text + " | " + CommandBuilder.lastError)
    }

    function test_syntax_and_units_copy_the_unit() {
        const window = openedWindow()
        Selection.selectUnit(1, "test")
        const syntax = trigger(window, "syntax", "syntaxCopyCommandItem")
        verify(/^ovt syntax '.*h264\.mp4' -t 0 --unit 1 --format json$/.test(syntax), syntax)
        const units = trigger(window, "units", "unitsCopyCommandItem")
        verify(/^ovt syntax '.*h264\.mp4' -t 0 --unit \d+ --format json$/.test(units), units)
    }

    function test_container_copies_the_probe_command() {
        const window = openedWindow()
        const text = trigger(window, "container", "containerCopyCommandItem")
        verify(/^ovt probe '.*h264\.mp4' -t 0( --offset \d+)? --format json$/.test(text), text + " | " + CommandBuilder.lastError)
    }

    // The items follow CommandBuilder.available: hidden and disabled without a file that has a command (no file open;
    // on Android every file is a content:// document, which the model tests cover).
    function test_items_follow_availability() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        waitForRendering(window.contentItem)
        Project.closeAll()  // the singletons outlive a test: earlier cases opened a file
        tryVerify(function () { return !CommandBuilder.available })
        const workspace = find(window.contentItem, "dockWorkspace")
        DockModel.openPanel("timeline")
        const item = find(workspace.panelItem("timeline"), "timelineMoreCopyCommand")
        verify(item !== null)
        verify(!item.visible)
        verify(!item.enabled)
        Project.openFile(clip)
        tryVerify(function () { return StreamSessions.activeIndex !== null && StreamSessions.activeIndex.frameCount > 0 }, 20000)
        Selection.selectFrame(1, 1, "test")
        tryVerify(function () { return CommandBuilder.available })
        verify(item.enabled)
    }

    // No silent drop: with no file selected the status note says why and the clipboard keeps what it had.
    function test_nothing_to_copy_says_so() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        waitForRendering(window.contentItem)
        Project.closeAll()
        const kept = clipboardText()
        tryVerify(function () { return !CommandBuilder.available })
        verify(!CommandBuilder.copyCommand("timeline", "frames"))
        verify(CommandBuilder.lastError.length > 0)
        compare(clipboardText(), kept)
    }
}
