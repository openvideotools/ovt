// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Timeline panel (chapter 11 §11.3.1; WI-1.455b): series and order controls, the TimelineChart and the range status
// line. The chart reports clicks; this file turns them into Selection changes (origin "timeline") and shows the
// selected frame back on the chart. The filmstrip and thumbnails follow in WI-1.455d.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Item {
    id: panel

    // The StreamIndexModel of the open file; the panel is empty without one.
    property StreamIndexModel index: null
    property string panelId: "timeline"
    property alias chart: chart

    implicitWidth: 640
    implicitHeight: 220
    objectName: "timelinePanel"
    // Frames decoded but not shown (AV1 hidden frames); the test IPC reads it (§14.10.3 script 2).
    readonly property int hiddenFrameCount: panel.index ? panel.index.hiddenFrameCount : 0
    Accessible.role: Accessible.Pane
    Accessible.name: "Timeline"

    function rangeText() {
        const s = panel.index ? panel.index.rangeStats : ({})
        if (s.frames === undefined)
            return "No range selected: drag over the bars"
        const mb = (s.bytes / 1e6).toFixed(2)
        const mbit = (s.bitsPerSecond / 1e6).toFixed(1)
        const seconds = s.seconds.toFixed(2)
        return "range: " + panel.index.rangeFirst + "–" + panel.index.rangeLast + " · " + s.frames + " frames · "
                + seconds + " s · " + mb + " MB · " + mbit + " Mbit/s · avg QP " + s.meanQp.toFixed(1)
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: OvtStyle.spacing

        // The controls wrap onto more lines when the panel is narrow (a phone, WI-A.453b). As a RowLayout their
        // preferred widths set the column's minimum width, so on a 246 dp panel the chart was laid out 592 dp wide
        // and the panel clipped it: the bars on screen were the left part of a wider chart (#1568).
        Flow {
            objectName: "timelineToolRow"
            Layout.fillWidth: true
            spacing: OvtStyle.spacing

            Row {
                spacing: OvtStyle.spacing

                Label {
                    anchors.verticalCenter: parent.verticalCenter
                    text: "Series"
                    color: OvtStyle.text
                }
                ComboBox {
                    id: seriesBox

                    implicitHeight: OvtStyle.hitHeight(this)
                    objectName: "seriesBox"
                    model: ["Bits", "QP", "Temporal id"]
                    Accessible.name: "Series"
                    onActivated: chart.series = currentIndex
                }
            }
            CheckBox {
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                text: "Mean line"
                checked: chart.meanLine
                onToggled: chart.meanLine = checked
            }
            CheckBox {
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                text: "Reference arrows"
                checked: chart.refArrows
                onToggled: chart.refArrows = checked
            }
            Row {
                spacing: OvtStyle.spacing

                Label {
                    anchors.verticalCenter: parent.verticalCenter
                    text: "Order"
                    color: OvtStyle.text
                }
                ComboBox {
                    id: orderBox

                    implicitHeight: OvtStyle.hitHeight(this)
                    objectName: "orderBox"
                    model: ["Decode", "Display"]
                    currentIndex: panel.index && panel.index.displayOrder ? 1 : 0
                    Accessible.name: "Frame order"
                    onActivated: {
                        panel.index.displayOrder = currentIndex === 1
                        Selection.selectDisplayOrder(currentIndex === 1, panel.panelId)
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: OvtStyle.panel
            border.color: OvtStyle.border

            Label {
                anchors.centerIn: parent
                visible: !panel.index || panel.index.frameCount === 0
                text: "No file open"
                color: OvtStyle.textMuted
            }

            TimelineChart {
                id: chart

                objectName: "timelineChart"
                anchors.fill: parent
                anchors.margins: 1
                model: panel.index
                selectedFrame: Selection.frameDecodeIndex
                activeFocusOnTab: true
                Accessible.role: Accessible.Chart
                Accessible.name: "Frame timeline"

                // A second finger turns the first finger's press into part of a pinch or a two-finger drag: no range (#1523).
                multiTouch: touchGestures.multiTouch
                // The gesture log of the device runs (debug builds): every fit by double-click, and every double-click
                // that a two-finger gesture made and the chart ignored.
                onFitted: reason => {
                    if (Platform.isDebugBuild)
                        console.log("OVT: timeline fit (" + reason + ")")
                }
                onDoubleClickIgnored: {
                    if (Platform.isDebugBuild)
                        console.log("OVT: timeline double-click after a two-finger gesture ignored")
                }
                onFrameClicked: (decodeIndex, displayIndex) => Selection.selectFrame(decodeIndex, displayIndex,
                                                                                       panel.panelId)
                // ← / → while the chart has the focus (§11.3.1): the Navigate action, so display order skips hidden
                // frames as the menu and the window shortcut do. With the shortcut layer the window shortcut takes the key
                // first and this signal never fires for it, so a press steps once.
                onStepRequested: delta => {
                    const decode = FrameNavigator.targetFor(panel.index, Selection.frameDecodeIndex,
                                                            delta < 0 ? "navigate.previous" : "navigate.next")
                    if (decode >= 0)
                        Selection.selectFrame(decode, panel.index.displayIndexOf(decode), panel.panelId)
                }
                onHovered: (position, x) => {
                    hoverTip.text = position >= 0 ? chart.frameTooltip(position) : ""
                    hoverTip.x = Math.min(x + 12, chart.width - hoverTip.width)
                }
                HoverHandler {
                    id: hoverHandler
                }

                // Touch column of §11.4.4 (WI-A.453b): pinch = wheel zoom about the centroid, two-finger drag = Shift+wheel pan.
                // One-finger tap and drag arrive as the synthesized mouse events the chart already handles.
                TouchHandlers {
                    id: touchGestures

                    objectName: "timelineTouch"
                    anchors.fill: parent
                    gesturesEnabled: panel.index !== null && panel.index.frameCount > 0
                    // One wheel notch is a factor of kZoomPerNotch = 1.25 (TimelineViewport).
                    onPinchZoom: (factor, x, y) => chart.zoomAbout(Math.log(factor) / Math.log(1.25), x)
                    onPinchPan: (dx, dy) => chart.pan(-dx * chart.viewCount / Math.max(1, chart.width))
                    // Device runs (debug builds, logcat tag `qml`): the view before and after each two-finger gesture,
                    // to tell a zoom from a change of the chart's width.
                    onPinchingChanged: if (Platform.isDebugBuild)
                                           console.log("OVT: timeline gesture " + (pinching ? "start" : "end") + " first="
                                                       + chart.viewFirst.toFixed(3) + " count=" + chart.viewCount.toFixed(3)
                                                       + " width=" + chart.width.toFixed(1) + " panel=" + panel.width.toFixed(1))
                }
            }

            // "I" / "K" labels at the random access points (the ticks are drawn by the chart).
            Repeater {
                model: chart.gopMarkers

                Label {
                    required property var modelData

                    objectName: "gopLabel"
                    x: chart.x + modelData.x - width / 2
                    y: chart.y + chart.height - 6 - height
                    text: modelData.label
                    color: OvtStyle.text
                    font.pixelSize: OvtStyle.fontSize - 3
                    visible: x >= 0 && x + width <= chart.x + chart.width
                }
            }

            // Bookmark markers (§11.3.17): a coloured notch at the top edge of the chart.
            Repeater {
                model: Bookmarks.markers

                Rectangle {
                    required property var modelData
                    // Re-evaluated when the view scrolls or zooms (xOfFrame itself has no change signal).
                    readonly property double markerX: {
                        chart.viewFirst
                        chart.viewCount
                        chart.width
                        return chart.xOfFrame(modelData.decodeIndex)
                    }

                    objectName: "bookmarkMarker"
                    visible: markerX >= 0
                    x: chart.x + markerX - width / 2
                    y: chart.y
                    width: 6
                    height: 8
                    color: modelData.color
                    Accessible.name: "Bookmark " + modelData.name
                }
            }

            ToolTip {
                id: hoverTip

                parent: chart
                y: 8
                visible: hoverHandler.hovered && text !== ""
                delay: 300
            }

            Label {
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.margins: 4
                text: chart.maxValue > 0 ? Math.round(chart.maxValue).toString() : ""
                color: OvtStyle.textMuted
                font.pixelSize: OvtStyle.fontSize - 2
            }
        }

        Label {
            objectName: "rangeLabel"
            Layout.fillWidth: true
            text: panel.rangeText()
            color: OvtStyle.text
            elide: Text.ElideRight
        }
    }
}
