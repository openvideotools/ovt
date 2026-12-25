// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Statistics charts (chapter 11 §11.3.12, WI-2.485b) over a fake analyzer whose frames differ: frame n has n % 16 + 1
// Intra cells of 16. AT1: the bar values equal the aggregator's percentages. AT2: with 4 unanalysed frames in a Range,
// the chart updates after each arrival. Qt Graphs is a Qt 6.8 module: the cases skip where it is absent.

import QtQuick
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "StatisticsCharts"
    when: windowShown

    Component {
        id: modelComponent

        StatisticsModel {
            chart: StatisticsModel.PredKind
            normalisation: StatisticsModel.Area
        }
    }

    Window {
        id: stage

        width: 400
        height: 300
        visible: true
    }

    function chartFor(model) {
        const component = Qt.createComponent("qrc:/qt/qml/OvtStudio/StatisticsCharts.qml")
        compare(component.status, Component.Ready, component.errorString())
        const chart = component.createObject(stage.contentItem, {"width": 400, "height": 300, "model": model})
        verify(chart)
        return chart
    }

    function cleanup() {
        testSetup.detachAnalysis()
    }

    function test_at1_bar_values_equal_the_aggregator_percentages() {
        testSetup.attachAnalysis(false)
        const model = createTemporaryObject(modelComponent, testCase, {"store": AnalysisHost.store})
        if (!model.graphsAvailable)
            skip("Qt Graphs is not part of this Qt")
        const chart = chartFor(model)
        model.frame = 2  // Auto-analyse is on: three Intra cells of 16
        tryCompare(model, "framesAnalysed", 1, 5000)
        compare(model.rows.length, 2)
        tryCompare(chart.barValues, "length", 2)
        for (let i = 0; i < model.rows.length; ++i)
            fuzzyCompare(chart.barValues[i], model.rows[i].percent, 1e-9)
        fuzzyCompare(chart.barValues[0], 100 * 3 / 16, 1e-9)
        chart.destroy()
    }

    function test_at2_the_chart_updates_after_each_arrival() {
        testSetup.attachAnalysis(false)
        const model = createTemporaryObject(modelComponent, testCase, {"store": AnalysisHost.store})
        if (!model.graphsAvailable)
            skip("Qt Graphs is not part of this Qt")
        const chart = chartFor(model)
        const seen = []
        model.resultChanged.connect(function() {
            // The chart connected first, so it has rebuilt on this signal already: read its bars here, not later (a later
            // read sees the last of several arrivals when jobs end at once).
            if (chart.barValues.length > 0) seen.push(chart.barValues[0])
        })
        const before = chart.rebuilds
        model.rangeFirst = 10
        model.rangeLast = 13  // 4 frames, none analysed: Intra cells 11, 12, 13, 14 of 16 each
        model.scope = StatisticsModel.Range
        tryCompare(model, "framesAnalysed", 4, 10000)
        verify(chart.rebuilds - before >= 4, "rebuilt after every arrival")
        // The Intra share of the scope after 1, 2, 3 and 4 frames: 11/16, 23/32, 36/48, 50/64 (all different).
        const distinct = seen.filter((v, i) => seen.indexOf(v) === i)
        verify(distinct.length >= 3, "the chart showed " + distinct.length + " different states")
        tryVerify(function() { return Math.abs(chart.barValues[0] - 100 * 50 / 64) < 1e-9 }, 2000)
        chart.destroy()
    }
}
