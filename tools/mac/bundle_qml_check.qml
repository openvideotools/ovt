// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// Loaded by tools/mac/check_bundle_qml.sh against the finished bundle: it imports QtGraphs and creates the chart
// types of app/qml/panels/StatisticsCharts.qml (GraphsView with a bar, a pie and a scatter series), so every QML
// plugin and framework the Statistics panel needs is resolved from the bundle's own folders. No Studio code runs.
import QtQuick
import QtGraphs

Item {
    GraphsView {
        axisX: BarCategoryAxis { categories: ["a", "b"] }
        axisY: ValueAxis { min: 0; max: 100; titleText: "%" }

        BarSeries {
            BarSet { values: [10, 20] }
        }
    }
    GraphsView {
        PieSeries { PieSlice { label: "x"; value: 1 } }
    }
    GraphsView {
        axisX: ValueAxis { min: -64; max: 64 }
        axisY: ValueAxis { min: -64; max: 64 }

        ScatterSeries { color: "red" }
    }

    Component.onCompleted: {
        console.log("bundle_qml_check: ok")
        Qt.quit()
    }
}
