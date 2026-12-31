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
        compare(panel.model.extRows.length, 0)
    }

    function test_sample_text_reaches_the_model() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel)
        panel.sampleText = "Y 723 U 512 V 512"
        compare(panel.model.sampleText, "Y 723 U 512 V 512")
    }

    // WI-1.475b (#1956): the pinned probe's block shows without analysis data and without a selected block.
    function test_probe_block_without_analysis() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel)
        compare(panel.model.state, "none")
        compare(panel.model.probePinned, false)
        const block = findChild(panel, "probeBlock")
        verify(block)
        compare(block.visible, false)
        panel.previousText = "Y 44 U 128 V 200"
        panel.deltaText = "Y +3 U 0 V -1"
        Selection.selectProbe(10, 12, "test")
        compare(panel.model.probePinned, true)
        compare(panel.model.state, "none")
        compare(block.visible, true)
        compare(findChild(panel, "probeLabel").visible, true)
        compare(findChild(panel, "probePreviousLabel").visible, true)
        compare(findChild(panel, "probeDeltaLabel").visible, true)
        compare(findChild(panel, "probeHintLabel").visible, false)
        panel.previousText = ""
        panel.deltaText = ""
        panel.previousPending = true
        compare(findChild(panel, "probeHintLabel").text, "Previous frame: decoding…")
        Selection.selectProbe(-1, -1, "test")
        compare(block.visible, false)
    }
}
