// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Buffer (HRD) panel (chapter 11 §11.3.20, WI-4.470, FR-GUI-032): the CPB fullness curve of the active stream with a
// dashed line at CpbSize, a cursor at the selected frame's access unit and red markers at underflow / overflow. All
// numbers come from HrdModel (the trace of ovt_index_hrd_trace); the panel only draws them (FR-GUI-101).
//
// SPEC-ASSUMPTION(#1137): the chart is drawn with QtQuick.Shapes, not Qt Graphs, so that it exists on every Qt the
// application builds with (Qt Graphs 2D needs Qt >= 6.8 and is optional, OVT_STUDIO_GRAPHS) and so that the markers and
// the cursor share one coordinate system with the curve.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes
import OvtStudio

Item {
    id: panel

    // Set by the dock workspace when it creates the panel item (it passes {"panelId": id}).
    property string panelId: "buffer"
    property alias model: hrd

    // The §11.3.20 marker colour.
    readonly property color eventColor: "#E53935"

    objectName: "bufferPanel"
    implicitWidth: 560
    implicitHeight: 360
    Accessible.role: Accessible.Pane
    Accessible.name: "Buffer"

    HrdModel {
        id: hrd

        objectName: "hrdModel"
        sessions: StreamSessions
        selection: Selection
        diagnostics: DiagnosticsModel
    }

    EmptyState {
        id: emptyState

        anchors.fill: parent
        visible: hrd.state === "idle" || hrd.state === "empty"
        text: hrd.state === "empty" ? hrd.message : emptyState.textFor("buffer")
    }

    // The progress band while the trace job runs, and the error row when it failed.
    ProgressBar {
        objectName: "bufferProgress"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        indeterminate: true
        visible: hrd.state === "computing"
        Accessible.name: qsTr("Computing the HRD buffer trace")
    }
    Label {
        objectName: "bufferError"
        anchors.centerIn: parent
        width: Math.min(parent.width - 2 * OvtStyle.spacing, 480)
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        color: OvtStyle.error
        visible: hrd.state === "error"
        text: hrd.message
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: OvtStyle.spacing
        visible: hrd.state === "ready" || hrd.state === "computing"

        RowLayout {
            Layout.fillWidth: true
            spacing: OvtStyle.spacing

            Label {
                text: qsTr("Schedule")
                color: OvtStyle.text
            }
            SpinBox {
                id: schedule

                objectName: "scheduleSpin"
                from: 0
                to: 31
                value: hrd.schedSelIdx
                onValueModified: hrd.schedSelIdx = value
                Accessible.name: qsTr("Schedule index (SchedSelIdx)")
            }
            ComboBox {
                id: type

                objectName: "hrdTypeCombo"
                model: [qsTr("NAL HRD"), qsTr("VCL HRD")]
                currentIndex: hrd.nalHrd ? 0 : 1
                onActivated: index => hrd.nalHrd = index === 0
                Accessible.name: qsTr("HRD type")
            }
            Label {
                objectName: "modeBadge"
                text: (hrd.cbr ? qsTr("CBR") : qsTr("VBR")) + (hrd.lowDelay ? qsTr(" · low-delay") : "")
                color: OvtStyle.textMuted
                visible: hrd.state === "ready"
            }
            Item {
                Layout.fillWidth: true
            }
            Label {
                objectName: "eventCounts"
                text: qsTr("%1 underflow · %2 overflow").arg(hrd.underflowCount).arg(hrd.overflowCount)
                color: hrd.underflowCount + hrd.overflowCount > 0 ? OvtStyle.error : OvtStyle.textMuted
                visible: hrd.state === "ready"
            }
        }

        Item {
            id: chart

            objectName: "bufferChart"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: hrd.state === "ready"
            clip: true
            Accessible.role: Accessible.Graphic
            Accessible.name: qsTr("CPB fullness curve")

            // The curve is recomputed when the trace or the size changes (hrd.pointCount, state and the axis cover it).
            readonly property var polyline: {
                hrd.state
                hrd.pointCount
                hrd.axisMaxBits
                return hrd.curve(width, height)
            }
            readonly property real sizeY: {
                hrd.axisMaxBits
                return hrd.yOfBits(hrd.cpbSizeBits, height)
            }
            readonly property point cursorPosition: {
                hrd.state
                hrd.axisMaxBits
                return hrd.position(hrd.cursorPoint, width, height)
            }

            Rectangle {
                anchors.fill: parent
                color: OvtStyle.panel
                border.color: OvtStyle.border
            }

            Shape {
                anchors.fill: parent

                // CpbSize, dashed.
                ShapePath {
                    objectName: "cpbSizeLine"
                    strokeColor: OvtStyle.textMuted
                    strokeWidth: 1
                    strokeStyle: ShapePath.DashLine
                    fillColor: "transparent"
                    startX: 0
                    startY: chart.sizeY

                    PathLine {
                        x: chart.width
                        y: chart.sizeY
                    }
                }
                // The fullness curve.
                ShapePath {
                    objectName: "fullnessCurve"
                    strokeColor: OvtStyle.accent
                    strokeWidth: 1.5
                    fillColor: "transparent"

                    PathPolyline {
                        path: chart.polyline
                    }
                }
            }

            // The cursor at the selected frame's access unit.
            Rectangle {
                objectName: "bufferCursor"
                visible: hrd.cursorPoint >= 0
                x: chart.cursorPosition.x - width / 2
                width: 1
                height: chart.height
                color: OvtStyle.text
            }

            // Underflow / overflow markers.
            Repeater {
                model: hrd.events

                Rectangle {
                    id: marker

                    required property var modelData
                    required property int index
                    readonly property point at: {
                        hrd.axisMaxBits
                        return hrd.position(modelData.point, chart.width, chart.height)
                    }

                    objectName: "eventMarker"
                    x: at.x - width / 2
                    y: at.y - height / 2
                    width: 9
                    height: 9
                    radius: 5
                    color: panel.eventColor
                    Accessible.role: Accessible.Button
                    Accessible.name: modelData.text

                    ToolTip.text: modelData.text
                    ToolTip.visible: markerHover.hovered
                    HoverHandler {
                        id: markerHover
                    }
                    TapHandler {
                        gesturePolicy: TapHandler.ReleaseWithinBounds
                        onDoubleTapped: hrd.activateEvent(marker.index)
                    }
                }
            }

            // Click on the curve selects the nearest access unit's frame.
            TapHandler {
                objectName: "bufferTap"
                gesturePolicy: TapHandler.WithinBounds
                onTapped: point => hrd.selectPoint(hrd.nearestPoint(point.position.x, chart.width))
            }
        }

        Label {
            objectName: "cursorReadout"
            Layout.fillWidth: true
            text: hrd.cursorPoint >= 0 ? hrd.cursorText : qsTr("CpbSize %1 bits").arg(hrd.cpbSizeBits)
            color: OvtStyle.text
            elide: Text.ElideRight
            visible: hrd.state === "ready"
            Accessible.name: qsTr("Fullness at the cursor")
        }
    }
}
