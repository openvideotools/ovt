// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Block Samples panel (chapter 11 §11.3.10, WI-2.483): the numeric sample grid of the selected block per pipeline
// stage and plane, from BlockGridModel; the panel formats and computes nothing (FR-GUI-101). "Compare with B" adds
// the B grid and the A - B grid.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio
import QtCore

Item {
    id: panel

    // Set by the dock workspace when it creates the panel item (it passes {"panelId": id}).
    property string panelId: "block_samples"
    // The decode index of the compared frame, when a B side exists (bound by the shell; -1 = none).
    property int bDecodeIndex: -1
    property var bStore: null
    property int stage: 0
    property int plane: 0
    property bool hex: false
    property bool compare: false
    property int fontPx: OvtStyle.fontSize
    property alias model: gridA.gridModel

    objectName: "blockSamplesPanel"
    implicitWidth: 520
    implicitHeight: 460
    Accessible.role: Accessible.Pane
    Accessible.name: "Block Samples"

    // One grid (A, B or A - B) over the shared selection.
    component SampleGrid: ColumnLayout {
        id: sg

        property alias gridModel: m
        property string title: ""

        spacing: 2
        Layout.fillWidth: true
        Layout.fillHeight: true

        BlockGridModel {
            id: m

            objectName: sg.objectName + "Model"
            store: AnalysisHost.store
            selection: Selection
            bStore: panel.bStore
            bDecodeIndex: panel.bDecodeIndex
            stage: panel.stage
            plane: panel.plane
            hex: panel.hex
        }

        Label {
            text: sg.title + (m.state === "ready" ? "   " + m.statsText : "")
            color: OvtStyle.text
            font.bold: true
            elide: Text.ElideRight
            Layout.fillWidth: true
            visible: sg.title.length > 0 || m.state === "ready"
            Accessible.name: qsTr("Statistics")
        }
        Label {
            visible: m.state !== "ready"
            color: OvtStyle.textMuted
            text: m.state === "pending" ? qsTr("Analysis pending — press A.")
                  : m.state === "loading" ? qsTr("Loading plane…")
                  : m.state === "noB" ? qsTr("No B frame with planes.")
                  : m.state === "unavailable" ? qsTr("Stage not exported by plugin.") : ""
            Layout.fillWidth: true
        }

        HorizontalHeaderView {
            id: colHeader

            syncView: table
            visible: m.state === "ready"
            clip: true
            Layout.fillWidth: true
            Layout.leftMargin: rowHeader.width
            delegate: Label {
                required property var model
                text: model.display
                font.family: "monospace"
                font.pixelSize: panel.fontPx - 2
                color: OvtStyle.textMuted
                horizontalAlignment: Text.AlignHCenter
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0
            visible: m.state === "ready"

            VerticalHeaderView {
                id: rowHeader

                syncView: table
                clip: true
                Layout.fillHeight: true
                delegate: Label {
                    required property var model
                    text: model.display
                    font.family: "monospace"
                    font.pixelSize: panel.fontPx - 2
                    color: OvtStyle.textMuted
                    rightPadding: 4
                    horizontalAlignment: Text.AlignRight
                }
            }
            TableView {
                id: table

                objectName: sg.objectName + "Table"
                model: m
                clip: true
                Layout.fillWidth: true
                Layout.fillHeight: true
                columnSpacing: 1
                rowSpacing: 1
                interactive: true
                columnWidthProvider: function (column) {
                    return panel.fontPx * (panel.hex ? 6 : 4.2) + 8
                }
                rowHeightProvider: function (row) {
                    return panel.fontPx + 8
                }

                WheelHandler {
                    acceptedModifiers: Qt.ControlModifier
                    onWheel: event => {
                        panel.fontPx = Math.max(8, Math.min(32, panel.fontPx + (event.angleDelta.y > 0 ? 1 : -1)))
                        table.forceLayout()
                    }
                }

                delegate: Rectangle {
                    id: cell

                    required property var model
                    required property int row
                    required property int column

                    // Grey ramp for samples, diverging blue-white-red centred at 0 for signed stages.
                    color: {
                        const r = Math.max(-1, Math.min(1, model.ramp))
                        if (m.isSigned) {
                            const k = Math.round(255 * (1 - Math.abs(r)))
                            return r >= 0 ? Qt.rgba(1, k / 255, k / 255, 1) : Qt.rgba(k / 255, k / 255, 1, 1)
                        }
                        const g = Math.round(255 * Math.max(0, r))
                        return Qt.rgba(g / 255, g / 255, g / 255, 1)
                    }
                    implicitWidth: 40
                    implicitHeight: 20

                    Label {
                        anchors.centerIn: parent
                        text: cell.model.display
                        font.family: "monospace"
                        font.pixelSize: panel.fontPx
                        // Black on light cells, white on dark ones.
                        color: (0.3 * cell.color.r + 0.59 * cell.color.g + 0.11 * cell.color.b) > 0.5 ? "#000000" : "#ffffff"
                    }
                    HoverHandler {
                        onHoveredChanged: if (hovered) m.probeCell(cell.row, cell.column)
                    }
                    TapHandler {
                        onTapped: m.probeCell(cell.row, cell.column)
                    }
                }
            }
        }
    }

    // §11.3.10 "Plane requests": while the panel is shown (visible in a dock group or the compact view) the analysis
    // requests carry all seven PlaneStage bits, otherwise 0. A frame analysed before needs the Analyse action.
    Binding {
        target: AnalysisHost.store
        property: "planeStageMask"
        value: panel.visible ? 0x7F : 0
        when: AnalysisHost.store !== null
        restoreMode: Binding.RestoreNone
    }
    // The B side (Dual view, WI-2.489) has its own store: the same mask.
    Binding {
        target: panel.bStore
        property: "planeStageMask"
        value: panel.visible ? 0x7F : 0
        when: panel.bStore !== null
        restoreMode: Binding.RestoreNone
    }

    // A closed panel is destroyed by the dock (DockWorkspace.prune()): the mask goes back to 0 with it, §11.3.10.
    Component.onDestruction: {
        if (AnalysisHost.store !== null)
            AnalysisHost.store.planeStageMask = 0
        if (panel.bStore !== null)
            panel.bStore.planeStageMask = 0
    }

    function copy(text) {
        copyBuffer.text = text
        copyBuffer.selectAll()
        copyBuffer.copy()
    }

    TextEdit {
        id: copyBuffer

        visible: false
    }

    // The Analyse action sits above both states: a frame analysed before the panel opened has no planes, and a plane the
    // core evicted needs a new analysis (§11.3.10 "Plane requests").
    RowLayout {
        id: header

        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: OvtStyle.spacing

        Item {
            Layout.fillWidth: true
        }
        Button {
            objectName: "analyseButton"
            text: qsTr("Analyse")
            implicitHeight: OvtStyle.hitHeight(this)
            implicitWidth: OvtStyle.hitWidth(this)
            enabled: AnalysisHost.store !== null && Selection.frameDecodeIndex >= 0
            Accessible.name: qsTr("Analyse the selected frame with planes")
            onClicked: AnalysisHost.reanalyseFrame(Selection.frameDecodeIndex)
        }
    }

    EmptyState {
        id: emptyState

        anchors.top: header.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        visible: gridA.gridModel.state === "none"
        text: emptyState.textFor("block_samples")
    }

    ColumnLayout {
        anchors.top: header.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        spacing: OvtStyle.spacing
        visible: gridA.gridModel.state !== "none"

        RowLayout {
            Layout.fillWidth: true
            spacing: OvtStyle.spacing

            Repeater {
                model: gridA.gridModel.stages

                delegate: Button {
                    required property var modelData

                    objectName: "stageTab" + modelData.stage
                    text: modelData.name
                    checkable: true
                    checked: panel.stage === modelData.stage
                    enabled: modelData.available
                    implicitHeight: OvtStyle.hitHeight(this)
                    implicitWidth: OvtStyle.hitWidth(this)
                    ToolTip.visible: hovered && modelData.tooltip.length > 0
                    ToolTip.text: modelData.tooltip
                    Accessible.name: qsTr("Stage %1").arg(modelData.name)
                    onClicked: panel.stage = modelData.stage
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: OvtStyle.spacing

            Repeater {
                model: ["Y", "U", "V"]

                delegate: Button {
                    required property string modelData
                    required property int index

                    objectName: "planeTab" + modelData
                    text: modelData
                    checkable: true
                    checked: panel.plane === index
                    implicitHeight: OvtStyle.hitHeight(this)
                    implicitWidth: OvtStyle.hitWidth(this)
                    Accessible.name: qsTr("Plane %1").arg(modelData)
                    onClicked: panel.plane = index
                }
            }
            Item {
                Layout.fillWidth: true
            }
            Button {
                objectName: "hexToggle"
                text: panel.hex ? qsTr("Hex") : qsTr("Dec")
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                Accessible.name: qsTr("Decimal or hexadecimal")
                onClicked: panel.hex = !panel.hex
            }
            Button {
                objectName: "compareToggle"
                text: qsTr("Compare with B")
                checkable: true
                checked: panel.compare
                enabled: gridA.gridModel.hasB
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                onClicked: panel.compare = !panel.compare
            }
            Button {
                objectName: "exportCsvButton"
                text: qsTr("Export CSV")
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                enabled: gridA.gridModel.state === "ready"
                onClicked: exportRow.visible = !exportRow.visible
            }
            Button {
                objectName: "copyTsvButton"
                text: qsTr("Copy TSV")
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                enabled: gridA.gridModel.state === "ready"
                onClicked: panel.copy(gridA.gridModel.tsv())
            }
        }

        // Export asks for a path in a field, as the Statistics and Bookmarks panels do.
        RowLayout {
            id: exportRow

            objectName: "exportRow"
            Layout.fillWidth: true
            visible: false

            TextField {
                id: path

                objectName: "exportPathField"
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                Layout.fillWidth: true
                placeholderText: qsTr("CSV file")
                text: decodeURIComponent(StandardPaths.writableLocation(StandardPaths.DocumentsLocation).toString()
                                         .replace(/^file:\/\//, "")) + "/ovt-block-samples.csv"
                Accessible.name: "File path"
                onAccepted: go.clicked()
            }
            Button {
                id: go

                objectName: "exportGo"
                text: qsTr("Save")
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                onClicked: result.text = gridA.gridModel.exportCsv(path.text) ? qsTr("Saved.") : qsTr("Nothing to export.")
            }
            Label {
                id: result

                objectName: "exportResult"
                color: OvtStyle.textMuted
            }
        }

        SampleGrid {
            id: gridA

            objectName: "gridA"
            title: panel.compare ? qsTr("A") : ""
        }
        SampleGrid {
            objectName: "gridB"
            visible: panel.compare
            Layout.fillHeight: panel.compare
            title: qsTr("B")
            Component.onCompleted: gridModel.source = BlockGridModel.SourceB
        }
        SampleGrid {
            objectName: "gridDiff"
            visible: panel.compare
            Layout.fillHeight: panel.compare
            title: qsTr("A − B")
            Component.onCompleted: gridModel.source = BlockGridModel.SourceDiff
        }
    }

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the frame's `FrameInfo` plus the grid on show (stage, plane, size, the
    // statistics line and the cells).
    function copyJson() {
        const grid = gridA.gridModel
        const index = StreamSessions.activeIndex
        const cells = grid.tsv().split("\n").filter(r => r.length > 0).map(r => r.split("\t"))
        return CopyAsJson.copyRecord(panelId, index ? index.frameJson(Selection.frameDecodeIndex) : "",
                                     {"state": grid.state, "stage": grid.stage, "plane": grid.plane, "hex": grid.hex,
                                      "width": grid.gridWidth, "height": grid.gridHeight, "statistics": grid.statsText,
                                      "cells": cells})
    }
}
