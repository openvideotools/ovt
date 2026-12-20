// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Buffer (HRD) panel (chapter 11 §11.3.20, WI-4.470) without an open file: the empty state and the structure the
// panel exposes. The trace, the cursor numbers, the markers and the navigation are tested in
// app/tests/models/test_hrd_model.cpp over HrdTrace FlatBuffers.

import QtQuick
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "BufferPanel"
    when: windowShown

    Component {
        id: panelComponent

        BufferPanel {
            property Window host: Window {
                width: 600
                height: 380
                visible: true
            }
            parent: host.contentItem
            width: 600
            height: 380
        }
    }

    function test_empty_state_without_a_file() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel)
        compare(panel.model.state, "idle")
        compare(panel.model.pointCount, 0)
        compare(panel.model.cursorPoint, -1)
        compare(panel.model.events.length, 0)
        const chart = findChild(panel, "bufferChart")
        verify(chart)
        verify(!chart.visible)
        verify(!findChild(panel, "bufferProgress").visible)
    }

    function test_the_panel_is_registered_in_the_dock() {
        verify(DockModel.panelTitle("buffer").length > 0)
    }
}
