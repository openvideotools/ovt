// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Overlay Legend panel (WI-2.481d; chapter 11 §11.3.3): it lists every row of the Legend data model of
// WI-2.481 in order with its swatch and label, shows the heatmap controls only in a heatmap mode, says "Analysis
// pending" while the mode lacks its FrameAnalysis, and a click on an entry toggles that layer.

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "LegendPanel"
    when: windowShown

    Component {
        id: panelComponent

        LegendPanel {
            // Shown only when the whole parent chain is: give it a visible window.
            property Window stage: Window {
                width: 340
                height: 500
                visible: true
            }
            parent: stage.contentItem
            width: 320
            height: 480
        }
    }

    function init() {
        OverlayModes.hasAnalysis = true
        OverlayModes.mode = 1
    }

    function cleanup() {
        OverlayModes.mode = 1
        OverlayModes.setUnavailableModes(0)
    }

    function test_rows_follow_the_model_in_order() {
        OverlayModes.mode = 3
        const rows = OverlayModes.legend()
        if (!OverlayModes.hasRenderLegend)
            skip("this build has no libovt-render legend")
        verify(rows.length > 0)
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel !== null)
        const list = findChild(panel, "legendList")
        verify(list !== null)
        compare(list.count, rows.length)
        for (let i = 0; i < rows.length; ++i) {
            list.positionViewAtIndex(i, ListView.Beginning)
            // Delegates are created lazily as the view scrolls to them.
            tryVerify(() => findChild(list, "legendEntry" + i) !== null)
            const entry = findChild(list, "legendEntry" + i)
            compare(findChild(entry, "legendLabel").text, rows[i].name)
            verify(findChild(entry, "legendSwatch") !== null)
        }
    }

    function test_pending_and_hidden_states() {
        OverlayModes.mode = 2
        OverlayModes.hasAnalysis = false
        const panel = createTemporaryObject(panelComponent, testCase)
        const state = findChild(panel, "legendState")
        verify(state.visible)
        compare(state.text, "Analysis pending")
        OverlayModes.hasAnalysis = true
        verify(!state.visible)
        OverlayModes.mode = 11
        verify(state.visible)
        verify(!findChild(panel, "legendList").visible)
    }

    function test_heatmap_controls_only_in_a_heatmap_mode() {
        const panel = createTemporaryObject(panelComponent, testCase)
        const controls = findChild(panel, "heatmapControls")
        OverlayModes.mode = 3
        verify(!controls.visible)
        OverlayModes.mode = 5
        verify(controls.visible)
        verify(findChild(panel, "gradientLabel").text.indexOf("QP") === 0)
    }

    // WI-2.431b AT3: hovering an entry writes its §10.5.2 row to OverlayConfig::highlight_class, leaving writes 0xFF.
    function test_hover_sets_and_clears_the_highlight_class() {
        OverlayModes.mode = 3
        const rows = OverlayModes.legend()
        if (!OverlayModes.hasRenderLegend)
            skip("this build has no libovt-render legend")
        verify(rows.length > 0)
        const panel = createTemporaryObject(panelComponent, testCase)
        const list = findChild(panel, "legendList")
        const entry = findChild(list, "legendEntry0")
        compare(OverlayModes.highlightClass, 255)
        mouseMove(entry, entry.width / 2, entry.height / 2)
        tryCompare(OverlayModes, "highlightClass", rows[0].colorIndex)
        mouseMove(testCase, 1, 1)
        tryCompare(OverlayModes, "highlightClass", 255)
    }

    function test_click_toggles_the_layer() {
        OverlayModes.mode = 3
        const rows = OverlayModes.legend()
        if (!OverlayModes.hasRenderLegend)
            skip("this build has no libovt-render legend")
        verify(rows.length > 0)
        const panel = createTemporaryObject(panelComponent, testCase)
        const list = findChild(panel, "legendList")
        const layer = rows[0].layer
        verify(rows[0].enabled)
        mouseClick(findChild(list, "legendEntry0"))
        compare(OverlayModes.legend()[0].enabled, false)
        mouseClick(findChild(list, "legendEntry0"))
        compare(OverlayModes.legend()[0].enabled, true)
        verify(layer !== 0)
    }
}
