// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Block Samples panel (chapter 11 §11.3.10, WI-2.483) without an analysis session: the empty state. The grid, the
// hex rendering and the B / A - B grids are tested in app/tests/models/test_block_grid_model.cpp.

import QtQuick
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "BlockSamples"
    when: windowShown

    Component {
        id: panelComponent

        BlockSamplesPanel {
            property Window host: Window {
                width: 560
                height: 480
                visible: true
            }
            parent: host.contentItem
            width: 560
            height: 480
        }
    }

    function test_empty_state() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel)
        compare(panel.model.state, "none")
        compare(panel.model.gridHeight, 0)
        compare(panel.hex, false)
    }
}
