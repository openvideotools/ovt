// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
// Loaded by tools/mac/check_bundle_qml.sh against the finished bundle: it imports QtGraphs and creates the chart
// types of app/qml/panels/StatisticsCharts.qml (GraphsView with a bar, a pie and a scatter series), so every QML
// plugin and framework the Statistics panel needs is resolved from the bundle's own folders. No Studio code runs.
import QtQuick
import QtGraphs

// A QtObject root: qml then creates no window, and the three charts are created as plain objects without one.
QtObject {
    property var barChart: GraphsView {
        axisX: BarCategoryAxis { categories: ["a", "b"] }
        axisY: ValueAxis { min: 0; max: 100; titleText: "%" }

        BarSeries {
            BarSet { values: [10, 20] }
        }
    }
    property var pieChart: GraphsView {
        PieSeries { PieSlice { label: "x"; value: 1 } }
    }
    property var scatterChart: GraphsView {
        axisX: ValueAxis { min: -64; max: 64 }
        axisY: ValueAxis { min: -64; max: 64 }

        ScatterSeries { color: "red" }
    }

    // The script samples the live process after the pass line and then stops it by its pid; this is only the last stop.
    property Timer quitter: Timer {
        interval: 90000
        running: true
        onTriggered: Qt.quit()
    }

    Component.onCompleted: console.log("bundle_qml_check: ok")
}
