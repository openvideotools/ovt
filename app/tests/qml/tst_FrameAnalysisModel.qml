// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The models behind the overlay and Selection Info panels (chapter 14 §14.10.1, WI-2.584): SelectionInfoModel and the
// OverlayModes singleton (the spec's "OverlayToggleModel"; its change signal is `changed`; SPEC-ASSUMPTION(#2033)).
// `blockAt(x, y)` of the spec is SelectionInfoModel.selectBlockAt: it selects the leaf block under a sample, and the
// model lists that block's ext table as name/value rows. Overlay toggles emit `changed` once per effective change.
// Frames come from a fake analyzer (tst_main.cpp) that delivers a CTU with three CUs, the first with a HevcCu ext.

import QtQuick
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "FrameAnalysisModel"

    SignalSpy {
        id: changedSpy

        target: OverlayModes
        signalName: "changed"
    }

    SelectionInfoModel {
        id: info

        store: AnalysisHost.store
        selection: Selection
    }

    function init() {
        OverlayModes.hasAnalysis = true
        OverlayModes.mode = 1
        changedSpy.clear()
    }

    function cleanup() {
        OverlayModes.mode = 1
        testSetup.detachAnalysis()
    }

    function rowValue(rows, name) {
        for (let i = 0; i < rows.length; ++i) {
            if (rows[i].name === name)
                return rows[i].value
        }
        return undefined
    }

    function analyseFrameZero() {
        testSetup.attachBlockAnalysis()
        Selection.selectFrame(0, 0, "test")
        info.analyse()
        tryVerify(() => AnalysisHost.store.hasAnalysis(0))
    }

    function test_block_at_selects_the_leaf_block_and_lists_its_ext_fields() {
        analyseFrameZero()
        verify(info.selectBlockAt(10, 10))
        compare(Selection.blockId, 1)
        compare(info.state, "ready")
        compare(info.levelName, "CU")
        const rows = info.extRows
        verify(rows.length > 25)
        compare(rowValue(rows, "QpY"), "27")
        compare(rowValue(rows, "CtDepth"), "1")
        compare(rowValue(rows, "part_mode"), "0 (PART_2Nx2N)")
        // Every row is a name/value pair.
        for (let i = 0; i < rows.length; ++i) {
            verify(typeof rows[i].name === "string" && rows[i].name.length > 0)
            verify(typeof rows[i].value === "string")
        }
    }

    function test_block_at_picks_the_smallest_block_and_ignores_a_miss() {
        analyseFrameZero()
        verify(info.selectBlockAt(40, 10))
        compare(Selection.blockId, 2)
        verify(info.selectBlockAt(10, 50))
        compare(Selection.blockId, 3)
        // A point outside every block changes nothing.
        verify(!info.selectBlockAt(500, 500))
        compare(Selection.blockId, 3)
    }

    function test_block_at_without_analysis_selects_nothing() {
        Selection.selectFrame(0, 0, "test")
        verify(!info.selectBlockAt(10, 10))
    }

    function test_toggles_emit_one_change_each() {
        OverlayModes.mode = 3
        changedSpy.clear()
        OverlayModes.toggleMotionVectors()
        compare(changedSpy.count, 1)
        OverlayModes.toggleMotionVectors()
        compare(changedSpy.count, 2)
        OverlayModes.toggleGrid()
        compare(changedSpy.count, 3)
    }

    function test_setting_the_same_value_emits_nothing() {
        OverlayModes.mode = 2
        changedSpy.clear()
        OverlayModes.mode = 2
        compare(changedSpy.count, 0)
        OverlayModes.cvdPalette = true
        OverlayModes.cvdPalette = true
        compare(changedSpy.count, 1)
        OverlayModes.cvdPalette = false
        compare(changedSpy.count, 2)
    }

    function test_a_mode_switch_emits_one_change() {
        changedSpy.clear()
        OverlayModes.mode = 5
        compare(changedSpy.count, 1)
        compare(OverlayModes.mode, 5)
    }
}
