// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The charts of the Statistics panel (§11.3.12) on Qt Graphs 2D (GPL module, Qt >= 6.8): bars, pie (not for
// histograms) and the MV scatter, coloured by density (viridis, four steps). Loaded only where the module exists.

import QtQuick
import QtGraphs
import OvtStudio

Item {
    id: root

    property StatisticsModel model: null
    property bool pie: false
    readonly property bool scatter: model !== null && model.chart === StatisticsModel.MvScatter
    readonly property bool showPie: pie && !scatter && model !== null
                                    && model.chart !== StatisticsModel.QpHistogram
                                    && model.chart !== StatisticsModel.MvMagnitude
    readonly property var viridis: ["#440154", "#31688e", "#35b779", "#fde725"]

    objectName: "statisticsCharts"

    // The bar values and the number of rebuilds (one per result change), read by tst_statistics_charts.qml.
    readonly property var barValues: barSet.values
    property int rebuilds: 0

    function rebuild() {
        ++rebuilds
        // The BarSet is declared below and only its values change: BarSeries.clear() would delete it.
        pieSeries.clear()
        for (let i = 0; i < density.length; ++i)
            density[i].clear()
        if (!model)
            return
        if (scatter) {
            const bins = model.scatterBins
            let peak = 1
            for (const b of bins)
                peak = Math.max(peak, b.count)
            for (const b of bins) {
                const level = Math.min(3, Math.floor(4 * Math.log(1 + b.count) / Math.log(1 + peak)))
                density[level].append(b.x, b.y)
            }
            return
        }
        const rows = model.rows
        const names = []
        const values = []
        for (const r of rows) {
            names.push(r.label)
            values.push(r.percent)
            pieSeries.append(r.label, r.percent)
        }
        categories.categories = names
        barSet.values = values
    }

    property var density: [d0, d1, d2, d3]

    Connections {
        target: root.model
        function onResultChanged() { root.rebuild() }
    }
    Component.onCompleted: rebuild()

    GraphsView {
        anchors.fill: parent
        visible: !root.showPie && !root.scatter
        axisX: BarCategoryAxis { id: categories }
        axisY: ValueAxis { min: 0; max: 100; titleText: "%" }

        BarSeries {
            id: bars

            BarSet { id: barSet }
        }
    }
    GraphsView {
        anchors.fill: parent
        visible: root.showPie

        PieSeries { id: pieSeries }
    }
    GraphsView {
        anchors.fill: parent
        visible: root.scatter
        axisX: ValueAxis { min: -64; max: 64; titleText: "mv x (px)" }
        axisY: ValueAxis { min: -64; max: 64; titleText: "mv y (px)" }

        ScatterSeries { id: d0; color: root.viridis[0] }
        ScatterSeries { id: d1; color: root.viridis[1] }
        ScatterSeries { id: d2; color: root.viridis[2] }
        ScatterSeries { id: d3; color: root.viridis[3] }
    }
}
