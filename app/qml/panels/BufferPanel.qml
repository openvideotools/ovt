// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Buffer (HRD) panel (chapter 11 §11.3.20, WI-4.470, FR-GUI-032): the CPB fullness curve, a dashed CpbSize line, the
// cursor and red event markers, all numbers from HrdModel. QtQuick.Shapes, not Qt Graphs (spec rc98, #1137).

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes
import OvtStudio

Item {
    id: panel

    property string panelId: "buffer"
    property alias model: hrd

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
            OvtSpinBox {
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

                popup.palette: OvtStyle.popupPalette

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

            Rectangle {
                objectName: "bufferCursor"
                visible: hrd.cursorPoint >= 0
                x: chart.cursorPosition.x - width / 2
                width: 1
                height: chart.height
                color: OvtStyle.text
            }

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

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the HRD trace's parameters and verdict, with the point under the cursor.
    function copyJson() {
        if (hrd.state !== "ready")
            return false
        return CopyAsJson.copyProjection(panelId, {
            "sched_sel_idx": hrd.schedSelIdx, "nal_hrd": hrd.nalHrd, "point_count": hrd.pointCount,
            "cpb_size_bits": hrd.cpbSizeBits, "bit_rate_bps": hrd.bitRateBps, "cbr": hrd.cbr,
            "low_delay": hrd.lowDelay, "underflow_count": hrd.underflowCount, "overflow_count": hrd.overflowCount,
            "duration_seconds": hrd.durationSeconds, "events": hrd.events,
            "cursor": {"point": hrd.cursorPoint, "fullness_bits": hrd.cursorFullnessBits,
                       "percent": hrd.cursorPercent}})
    }
}
