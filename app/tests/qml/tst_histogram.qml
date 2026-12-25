// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Histogram panel (WI-1.471; FR-GUI-001, FR-PLN-006): it registers as a dock panel that View ▸ Panels opens, its
// plane combo pins the model's plane, and without a picture it says so instead of drawing bins. The counts themselves
// are tested on a real file in ovt_tests_app_models and on a real PictureHost in ovt_tests_app_picture.

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "HistogramPanel"
    when: windowShown

    Component {
        id: panelComponent

        HistogramPanel {
            property Window stage: Window {
                width: 420
                height: 300
                visible: true
            }
            parent: stage.contentItem
            width: 400
            height: 280
        }
    }

    function test_is_a_dock_panel_in_the_view_menu() {
        verify(DockModel.allPanels().indexOf("histogram") >= 0)
        compare(DockModel.panelTitle("histogram"), "Histogram")
    }

    function test_empty_state_and_plane_combo() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel !== null)
        const model = findChild(panel, "histogramModel")
        verify(model !== null)
        verify(model.active)
        verify(!model.valid)
        if (model.status.indexOf("libovt-render") >= 0)
            skip("this build has no libovt-render")
        tryCompare(model, "status", "No picture")
        compare(findChild(panel, "histogramReadout").text, "No picture")
        compare(panel.hoverText, "")

        const plane = findChild(panel, "histogramPlane")
        compare(plane.currentIndex, 0)  // Follow picture
        compare(model.planeChoice, -1)
        plane.currentIndex = 3
        plane.activated(3)
        compare(model.planeChoice, 2)  // V (Cr)
        plane.activated(0)
        compare(model.planeChoice, -1)

        verify(findChild(panel, "histogramScale") !== null)
        verify(findChild(panel, "histogramChart") !== null)
    }
}
