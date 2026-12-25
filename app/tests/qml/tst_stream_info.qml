// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Stream Info panel (chapter 11 §11.3.8, WI-1.461) without a file: the empty state. The rows and the copy texts
// are tested in app/tests/models/test_stream_summary.cpp.

import QtQuick
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "StreamInfo"
    when: windowShown

    Component {
        id: panelComponent

        StreamInfoPanel {
            property Window stage: Window {
                width: 400
                height: 480
                visible: true
            }
            parent: stage.contentItem
            width: 400
            height: 480
        }
    }

    function test_empty_state() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel)
        compare(panel.model.state, "empty")
        compare(panel.model.groups.length, 0)
        compare(panel.model.emptyText, "No stream (open a file).")
    }
}
