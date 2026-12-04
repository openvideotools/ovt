// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Statistics panel (chapter 11 §11.3.12, WI-2.485) without an analysis session: the controls drive the model and
// the table is empty. The numbers are tested in app/tests/models/test_stats_aggregator.cpp.

import QtQuick
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "Statistics"
    when: windowShown

    Component {
        id: panelComponent

        StatisticsPanel {
            property Window stage: Window {
                width: 700
                height: 480
                visible: true
            }
            parent: stage.contentItem
            width: 700
            height: 480
        }
    }

    function test_no_session() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel)
        compare(panel.model.framesInScope, 0)
        compare(findChild(panel, "statusLabel").text, "No analysis session: open a file to see statistics.")
        compare(findChild(panel, "statsTable").count, 0)
        compare(findChild(panel, "chartsLoader").active, false)
        compare(findChild(panel, "analyseButton").enabled, false)
        compare(findChild(panel, "exportCsvButton").enabled, false)
    }

    function test_controls_drive_the_model() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel)
        const model = panel.model
        compare(model.scope, StatisticsModel.Frame)
        compare(model.chart, StatisticsModel.PredKind)
        compare(model.normalisation, StatisticsModel.Area)

        const scopeBox = findChild(panel, "scopeBox")
        scopeBox.currentIndex = 2
        scopeBox.activated(2)
        compare(model.scope, StatisticsModel.Range)
        verify(findChild(panel, "rangeFirstBox").visible)

        const chartBox = findChild(panel, "chartBox")
        chartBox.currentIndex = StatisticsModel.QpHistogram
        chartBox.activated(StatisticsModel.QpHistogram)
        compare(model.chart, StatisticsModel.QpHistogram)
        // Histograms are bars only.
        compare(findChild(panel, "chartKindBox").enabled, false)

        const normBox = findChild(panel, "normBox")
        normBox.currentIndex = 2
        normBox.activated(2)
        compare(model.normalisation, StatisticsModel.Bits)
    }
}
