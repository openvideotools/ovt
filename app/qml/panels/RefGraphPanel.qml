// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Reference / GOP graph panel (chapter 11 §11.3.11; WI-2.484): the RefGraph item, its row and order controls and the
// DPB strip. The item reports clicks; this file turns them into Selection changes (origin "ref_graph") and shows the
// selected frame back on the graph. References come from the index headers (`declared_refs`); the "used" arrow mode
// needs FrameAnalysis.refs and stays disabled until the analysis path is wired.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Item {
    id: panel

    // The StreamIndexModel of the open file; the panel is empty without one.
    property StreamIndexModel index: null
    readonly property string panelId: "ref_graph"
    property alias graph: graph

    implicitWidth: 640
    implicitHeight: 240
    objectName: "refGraphPanel"
    Accessible.role: Accessible.Pane
    Accessible.name: "Reference graph"

    function dpbText() {
        if (!panel.index || Selection.frameDecodeIndex < 0)
            return "DPB: select a frame"
        if (!graph.dpbKnown)
            return "DPB: not derivable for this codec/plugin"
        const chips = graph.dpbChips(Selection.frameDecodeIndex)
        return "DPB after #" + Selection.frameDecodeIndex + ": " + chips.length + " frame" + (chips.length === 1 ? "" : "s")
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: OvtStyle.spacing

        // A Flow, not a RowLayout: a row of fixed-width controls set the column's minimum width, so on a phone the
        // graph was laid out wider than the panel and its last frames could never be seen (#1595, as #1568).
        Flow {
            objectName: "refGraphToolRow"
            Layout.fillWidth: true
            spacing: OvtStyle.spacing

            Label {
                height: rowBox.height
                verticalAlignment: Text.AlignVCenter
                text: "Rows"
                color: OvtStyle.text
            }
            ComboBox {
                id: rowBox

                popup.palette: OvtStyle.popupPalette

                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "rowModeBox"
                model: ["Temporal layers", "Decode vs display", "Flat"]
                Accessible.name: "Row mode"
                onActivated: graph.rowMode = currentIndex
            }
            Label {
                height: rowBox.height
                verticalAlignment: Text.AlignVCenter
                text: "Order"
                color: OvtStyle.text
            }
            ComboBox {
                id: axisBox

                popup.palette: OvtStyle.popupPalette

                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "axisBox"
                model: ["Decode", "Display"]
                currentIndex: 1
                enabled: graph.rowMode !== 1
                Accessible.name: "Frame order"
                onActivated: graph.displayAxis = currentIndex === 1
            }
            Label {
                height: rowBox.height
                verticalAlignment: Text.AlignVCenter
                text: "Arrows"
                color: OvtStyle.text
            }
            Label {
                objectName: "arrowSource"
                height: rowBox.height
                verticalAlignment: Text.AlignVCenter
                // "Used" arrows need FrameAnalysis.refs, which the panel does not receive yet.
                text: "declared"
                color: OvtStyle.textMuted
            }
            Label {
                height: rowBox.height
                verticalAlignment: Text.AlignVCenter
                text: "window ±64 frames · wheel scrolls"
                color: OvtStyle.textMuted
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

            RefGraph {
                id: graph

                objectName: "refGraph"
                anchors.fill: parent
                anchors.margins: 1
                model: panel.index
                selectedFrame: Selection.frameDecodeIndex
                multiTouch: touchGestures.multiTouch
                textColor: OvtStyle.text
                outlineColor: OvtStyle.text
                Accessible.role: Accessible.Chart
                Accessible.name: "Reference graph"

                onFrameClicked: (decodeIndex, displayIndex) => Selection.selectFrame(decodeIndex, displayIndex,
                                                                                       panel.panelId)

                ToolTip {
                    id: tip

                    palette: OvtStyle.popupPalette

                    visible: false
                }
                onFrameHovered: decodeIndex => {
                    // Touch has no hover (§11.4.4): a finger's synthesized hover left the tooltip up after a drag.
                    if (decodeIndex < 0 || touchGestures.touchPoints > 0) {
                        tip.visible = false
                        return
                    }
                    tip.text = graph.frameTooltip(decodeIndex)
                    tip.visible = true
                }

                TapHandler {
                    acceptedButtons: Qt.RightButton
                    // A touch tap reports no button, so a right-button TapHandler fires on every tap; touch opens the
                    // menu by two-finger tap or long-press instead (§11.4.4, #1595).
                    acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
                    onTapped: contextMenu.popup()
                }

                // Touch column of §11.4.4 (WI-A.453b): the two-finger drag scrolls the ±64 frame window like the wheel,
                // one frame per column width of finger travel.
                TouchHandlers {
                    id: touchGestures

                    property real carry: 0

                    objectName: "refGraphTouch"
                    anchors.fill: parent
                    gesturesEnabled: panel.index !== null && panel.index.frameCount > 0
                    onTouchPointsChanged: if (touchPoints > 0) tip.visible = false
                    // The touch way to the context menu (§11.4.4).
                    onTwoFingerTapped: (x, y) => contextMenu.popup()
                    onLongPressed: (x, y) => contextMenu.popup()
                    onPinchPan: (dx, dy) => {
                        carry += -dx / Math.max(1, graph.columnWidth())
                        const frames = Math.trunc(carry)
                        if (frames !== 0) {
                            carry -= frames
                            graph.scrollWindow(frames)
                        }
                    }
                }
                Menu {
                    id: contextMenu

                    palette: OvtStyle.popupPalette

                    objectName: "refGraphMenu"
                    MenuItem {
                        text: "Copy graph as SVG"
                        onTriggered: graph.copySvg()
                    }
                    MenuItem {
                        text: "Copy frame list"
                        onTriggered: graph.copyFrameList()
                    }
                }
            }
        }

        // The DPB strip: the frames in the decoded picture buffer after the selected frame; a chip selects its frame.
        // The DPB strip: the label, then the chips on one line that scrolls sideways. A DPB holds up to 16 frames of
        // 48 dp chips; a wrapping strip took the graph's height on a narrow panel (#1617), and a row of them set the
        // panel's minimum width (#1595).
        RowLayout {
            objectName: "dpbStrip"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            spacing: OvtStyle.spacing

            Label {
                objectName: "dpbLabel"
                text: panel.dpbText()
                color: OvtStyle.text
                elide: Text.ElideRight
                Layout.maximumWidth: Math.max(80, panel.width / 2)
            }
            ListView {
                objectName: "dpbChips"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                // One chip high, also while empty, so the graph doesn't jump when the selection changes.
                Layout.preferredHeight: Math.max(OvtStyle.minHitTarget, contentItem.childrenRect.height)
                orientation: ListView.Horizontal
                spacing: OvtStyle.spacing
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: graph.dpbKnown && panel.index ? graph.dpbChips(Selection.frameDecodeIndex) : []

                delegate: Button {
                    implicitHeight: OvtStyle.hitHeight(this)
                    implicitWidth: OvtStyle.hitWidth(this)
                    required property var modelData

                    objectName: "dpbChip"
                    text: modelData.label
                    onClicked: Selection.selectFrame(modelData.decodeIndex, panel.index.displayIndexOf(modelData.decodeIndex),
                                                     panel.panelId)
                }
            }
        }
    }

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the selected frame's `FrameInfo` plus the graph's view of it: its
    // references (arrows leaving it) and the frames the window shows.
    function copyJson() {
        if (!index || index.frameCount <= 0)
            return false
        const frame = graph.selectedFrame
        const refs = graph.arrows().filter(a => a.from === frame).map(a => a.to)
        return CopyAsJson.copyRecord(panelId, index.frameJson(frame),
                                     {"selected_frame": frame, "references": refs, "window_first": graph.windowFirst,
                                      "node_count": graph.nodeCount, "arrow_count": graph.arrowCount})
    }
}
