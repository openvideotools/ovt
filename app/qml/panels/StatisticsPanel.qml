// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Statistics panel (chapter 11 §11.3.12, WI-2.485): distributions of block sizes, prediction kinds, modes, QP, transform
// sizes and types, reference usage, partitions and motion vectors over a frame, the Selection rectangle or a range of
// frames, as a chart (Qt Graphs 2D, StatisticsCharts.qml, where the module exists) and the table beside it. All numbers
// come from StatisticsModel (C++ StatsAggregator over the FrameAnalysis grids); the CSV is the `ovt stats` CSV of the
// core writer (WI-2.524a).
// Frames without an analysis are analysed first, one job at a time, and the table follows each arrival.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtCore
import OvtStudio

Item {
    id: panel

    // Set by the dock workspace when it creates the panel item (it passes {"panelId": id}).
    property string panelId: "statistics"
    property alias model: stats
    readonly property bool histogram: stats.chart === StatisticsModel.QpHistogram
                                      || stats.chart === StatisticsModel.MvMagnitude

    objectName: "statisticsPanel"
    implicitWidth: 520
    implicitHeight: 420
    Accessible.role: Accessible.Pane
    Accessible.name: "Statistics"

    StatisticsModel {
        id: stats

        objectName: "statisticsModel"
        store: AnalysisHost.store
        frame: Selection.frameDecodeIndex
        selectionRect: Selection.selectionRect
        Component.onCompleted: {
            bindSessions(StreamSessions)
            ExportActions.statistics = stats  // File ▸ Export ▸ Statistics CSV writes this scope (WI-2.488)
        }
        Component.onDestruction: {
            if (ExportActions.statistics === stats)
                ExportActions.statistics = null
        }
    }

    function statusText() {
        if (!AnalysisHost.store)
            return qsTr("No analysis session: open a file to see statistics.")
        if (stats.framesInScope === 0)
            return qsTr("No frame selected.")
        if (stats.analysing)
            return qsTr("Analysing: %1 of %2 frames done").arg(stats.framesAnalysed).arg(stats.framesInScope)
        if (stats.framesAnalysed < stats.framesInScope)
            return qsTr("%1 of %2 frames analysed").arg(stats.framesAnalysed).arg(stats.framesInScope)
        return qsTr("%1 frame(s)").arg(stats.framesAnalysed)
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: OvtStyle.spacing

        Flow {
            Layout.fillWidth: true
            spacing: OvtStyle.spacing

            Label {
                text: qsTr("Scope")
                color: OvtStyle.text
                height: scopeBox.height
                verticalAlignment: Text.AlignVCenter
            }
            ComboBox {
                id: scopeBox

                popup.palette: OvtStyle.popupPalette

                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "scopeBox"
                model: [qsTr("Frame"), qsTr("Selection"), qsTr("Range")]
                currentIndex: stats.scope
                Accessible.name: "Scope"
                onActivated: stats.scope = currentIndex
            }
            OvtSpinBox {
                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "rangeFirstBox"
                visible: stats.scope === StatisticsModel.Range
                from: 0
                to: 1000000
                editable: true
                value: stats.rangeFirst
                Accessible.name: "First frame of the range"
                onValueModified: stats.rangeFirst = value
            }
            OvtSpinBox {
                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "rangeLastBox"
                visible: stats.scope === StatisticsModel.Range
                from: 0
                to: 1000000
                editable: true
                value: stats.rangeLast
                Accessible.name: "Last frame of the range"
                onValueModified: stats.rangeLast = value
            }
            ComboBox {
                id: chartBox

                popup.palette: OvtStyle.popupPalette

                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "chartBox"
                model: [qsTr("Block size"), qsTr("Pred kind"), qsTr("Intra mode Y"), qsTr("Intra mode C"),
                        qsTr("QP histogram"), qsTr("TX size"), qsTr("TX type"), qsTr("Ref index usage"),
                        qsTr("Partition type"), qsTr("MV magnitude"), qsTr("MV scatter")]
                currentIndex: stats.chart
                Accessible.name: "Chart"
                onActivated: stats.chart = currentIndex
            }
            ComboBox {
                id: normBox

                popup.palette: OvtStyle.popupPalette

                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "normBox"
                model: [qsTr("Count"), qsTr("Area (cells)"), qsTr("Bits")]
                currentIndex: stats.normalisation
                Accessible.name: "Normalisation"
                onActivated: stats.normalisation = currentIndex
            }
            ComboBox {
                id: kindBox

                popup.palette: OvtStyle.popupPalette

                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "chartKindBox"
                model: [qsTr("Bar"), qsTr("Pie")]
                enabled: !panel.histogram && stats.chart !== StatisticsModel.MvScatter
                Accessible.name: "Chart type"
            }
            Button {
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                objectName: "analyseButton"
                text: qsTr("Analyse")
                enabled: AnalysisHost.store !== null && !stats.analysing
                         && stats.framesAnalysed < stats.framesInScope
                onClicked: stats.analyseScope()
            }
            Button {
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                objectName: "exportCsvButton"
                text: qsTr("Export CSV")
                enabled: stats.framesAnalysed > 0
                onClicked: exportRow.visible = !exportRow.visible
            }
        }

        // Export asks for a path in a field, as the Bookmarks panel does.
        RowLayout {
            id: exportRow

            objectName: "exportRow"
            Layout.fillWidth: true
            visible: false

            TextField {
                id: path

                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "exportPathField"
                Layout.fillWidth: true
                placeholderText: qsTr("Statistics CSV file")
                text: decodeURIComponent(StandardPaths.writableLocation(StandardPaths.DocumentsLocation).toString()
                                         .replace(/^file:\/\//, "")) + "/ovt-statistics.csv"
                Accessible.name: "File path"
                onAccepted: go.clicked()
            }
            Button {
                id: go

                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                objectName: "exportGo"
                text: qsTr("Save")
                onClicked: result.text = stats.exportCsv(path.text) ? qsTr("Saved.") : qsTr("Nothing to export.")
            }
            Label {
                id: result

                objectName: "exportResult"
                color: OvtStyle.textMuted
            }
        }

        Label {
            objectName: "statusLabel"
            Layout.fillWidth: true
            text: panel.statusText()
            color: OvtStyle.textMuted
            elide: Text.ElideRight
        }

        Loader {
            id: charts

            objectName: "chartsLoader"
            Layout.fillWidth: true
            Layout.preferredHeight: 200
            active: stats.graphsAvailable && stats.available
            visible: active
            source: "StatisticsCharts.qml"
            onLoaded: {
                item.model = stats
                item.pie = Qt.binding(() => kindBox.currentIndex === 1)
            }
        }

        Label {
            objectName: "naLabel"
            Layout.fillWidth: true
            visible: !stats.available && stats.framesAnalysed > 0
            text: qsTr("n/a: this plugin did not report the fields of this chart.")
            color: OvtStyle.textMuted
            wrapMode: Text.Wrap
        }

        // The table beside the chart: class, count, %, area %, bits %.
        RowLayout {
            Layout.fillWidth: true
            visible: stats.chart !== StatisticsModel.MvScatter
            spacing: OvtStyle.spacing

            Repeater {
                model: [qsTr("Class"), qsTr("Count"), qsTr("Count %"), qsTr("Area %"), qsTr("Bits %")]

                Label {
                    required property string modelData
                    required property int index

                    Layout.fillWidth: index === 0
                    Layout.preferredWidth: index === 0 ? -1 : 72
                    horizontalAlignment: index === 0 ? Text.AlignLeft : Text.AlignRight
                    text: modelData
                    font.bold: true
                    color: OvtStyle.text
                }
            }
        }
        ListView {
            id: table

            objectName: "statsTable"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: stats.chart !== StatisticsModel.MvScatter
            clip: true
            model: stats.rows
            boundsBehavior: Flickable.StopAtBounds
            Accessible.role: Accessible.Table
            Accessible.name: "Statistics table"

            delegate: RowLayout {
                id: tableRow

                required property var modelData

                width: table.width
                spacing: OvtStyle.spacing

                Repeater {
                    model: [tableRow.modelData.label, tableRow.modelData.count,
                            tableRow.modelData.countPercent.toFixed(2), tableRow.modelData.areaPercent.toFixed(2),
                            tableRow.modelData.bitsPercent.toFixed(2)]

                    Label {
                        required property var modelData
                        required property int index

                        Layout.fillWidth: index === 0
                        Layout.preferredWidth: index === 0 ? -1 : 72
                        horizontalAlignment: index === 0 ? Text.AlignLeft : Text.AlignRight
                        text: modelData
                        color: OvtStyle.text
                        elide: Text.ElideRight
                    }
                }
            }
        }
    }

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the `FrameInfo` of the frame in scope plus the table the chart is drawn
    // from (the bins are projections, §11.3.12).
    function copyJson() {
        if (!stats.available)
            return false
        const index = StreamSessions.activeIndex
        return CopyAsJson.copyRecord(panelId, index ? index.frameJson(stats.frame) : "",
                                     {"scope": stats.scope, "frame": stats.frame, "range_first": stats.rangeFirst,
                                      "range_last": stats.rangeLast, "chart": stats.chart,
                                      "normalisation": stats.normalisation, "frames_in_scope": stats.framesInScope,
                                      "frames_analysed": stats.framesAnalysed, "rows": stats.rows})
    }
}
