// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Block Samples panel (chapter 11 §11.3.10, WI-2.483, WI-2.483b): the empty state, and the panel half of the plane
// requests ("Plane requests"): the mask binding follows the panel's visibility, the Analyse button analyses again, and a
// destroyed panel resets the mask to 0. The grid, the hex rendering, the B / A - B grids
// and the store half are tested in app/tests/models/test_block_grid_model.cpp and test_frame_analysis_store.cpp.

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

    function findByName(item, objectName) {
        if (item.objectName === objectName)
            return item
        for (let i = 0; i < item.children.length; ++i) {
            const found = findByName(item.children[i], objectName)
            if (found)
                return found
        }
        return null
    }

    function cleanup() {
        testSetup.detachAnalysis()
        Selection.clearSelection("test")
    }

    // AT1-AT3, panel half: shown → all seven PlaneStage bits, hidden → 0, shown again → all seven.
    function test_mask_follows_visibility() {
        testSetup.attachAnalysis(false)
        verify(AnalysisHost.store !== null)
        compare(AnalysisHost.store.planeStageMask, 0)
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel)
        compare(AnalysisHost.store.planeStageMask, 0x7F)
        panel.visible = false
        compare(AnalysisHost.store.planeStageMask, 0)
        panel.visible = true
        compare(AnalysisHost.store.planeStageMask, 0x7F)
    }

    // The B side's store gets the same mask.
    function test_mask_reaches_the_b_store() {
        testSetup.attachAnalysis(false)
        const b = testSetup.attachBStore()
        verify(b)
        const panel = createTemporaryObject(panelComponent, testCase, {"bStore": b})
        verify(panel)
        compare(b.planeStageMask, 0x7F)
        panel.visible = false
        compare(b.planeStageMask, 0)
    }

    // Analyse analyses again even when the record already carries every requested bit.
    function test_analyse_button_analyses_again() {
        testSetup.attachAnalysis(false)
        Selection.selectFrame(5, 5, "test")
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel)
        AnalysisHost.analyseFrame(5)
        tryVerify(function () { return AnalysisHost.store.hasAnalysis(5) }, 5000)
        compare(testSetup.analysisCalls(), 1)
        compare(testSetup.lastPlaneMask(), 0x7F)
        AnalysisHost.analyseFrame(5)  // nothing is missing: no second analysis
        wait(100)
        compare(testSetup.analysisCalls(), 1)
        const button = findByName(panel, "analyseButton")
        verify(button)
        verify(button.enabled)
        button.clicked()
        tryVerify(function () { return testSetup.analysisCalls() === 2 }, 5000)
        tryVerify(function () { return AnalysisHost.store.hasAnalysis(5) }, 5000)
        compare(testSetup.lastPlaneMask(), 0x7F)
    }

    // The dock destroys a closed panel (DockWorkspace.prune()): the mask goes back to 0 on both stores, so a later request
    // does not carry the planes (§11.3.10, AT3).
    function test_destroyed_panel_resets_the_mask() {
        testSetup.attachAnalysis(false)
        const b = testSetup.attachBStore()
        const panel = createTemporaryObject(panelComponent, testCase, {"bStore": b})
        verify(panel)
        compare(AnalysisHost.store.planeStageMask, 0x7F)
        compare(b.planeStageMask, 0x7F)
        panel.destroy()
        tryCompare(AnalysisHost.store, "planeStageMask", 0)
        compare(b.planeStageMask, 0)
    }
}
