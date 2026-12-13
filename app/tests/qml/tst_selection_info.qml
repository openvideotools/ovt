// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Selection Info panel (chapter 11 §11.3.9, WI-2.482) without an analysis session: the empty state and the
// controls. The sections and the cycle are tested in app/tests/models/test_selection_info_model.cpp.

import QtQuick
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "SelectionInfo"
    when: windowShown

    Component {
        id: panelComponent

        SelectionInfoPanel {
            property Window stage: Window {
                width: 560
                height: 480
                visible: true
            }
            parent: stage.contentItem
            width: 560
            height: 480
        }
    }

    function test_empty_state() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel)
        compare(panel.model.state, "none")
        compare(panel.panelId, "selection_info")
        compare(panel.model.levels.length, 0)
        compare(panel.model.extRows.length, 0)
        compare(findChild(panel, "analyseButton").visible, false)
    }

    function test_tab_without_block_is_harmless() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel)
        panel.forceActiveFocus()
        keyClick(Qt.Key_Tab)
        keyClick(Qt.Key_Backtab)
        compare(panel.model.state, "none")
    }

    function test_sample_text_reaches_the_model() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel)
        panel.sampleText = "Y 723 U 512 V 512"
        compare(panel.model.sampleText, "Y 723 U 512 V 512")
    }
}
