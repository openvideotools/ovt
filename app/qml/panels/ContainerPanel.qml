// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Container panel (chapter 11 §11.3.7, FR-GUI-015; WI-1.460a): the Boxes view. Left, the box tree (fourcc, offset,
// size, version/flags, description, ⚠ count), expanded lazily: opening a box that is not decoded yet runs
// ovt_container_expand for that box (a spinner shows meanwhile) and then opens it; `mdat` is never opened. A box
// click selects its bytes (Hex highlights them). The Field table arrives with WI-1.460b and the derived tabs
// (Tracks, Samples, Edit list, Fragments, Encryption, HDR) with WI-1.460c/d; until then the panel has no tab bar.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Item {
    id: panel

    // Set by the dock workspace when it creates the panel item (it passes {"panelId": id}).
    property string panelId: "container"
    readonly property alias boxes: boxes
    readonly property alias boxTree: boxTree

    objectName: "containerPanel"
    implicitHeight: 300
    Accessible.name: "Container"

    readonly property var boxColumnWidths: [150, 96, 96, 92, 260, 44]
    readonly property var severityColor: ["", "#c58a00", OvtStyle.error, OvtStyle.error]

    ContainerTreeModel {
        id: boxes

        objectName: "containerTree"
        sessions: StreamSessions
        selection: Selection
        jobs: JobsModel
        // The children of a box that was not decoded have arrived: open it.
        onExpanded: function (index) {
            const row = boxTree.rowAtIndex(index)
            if (row >= 0)
                boxTree.expand(row)
        }
    }

    function openBox(row) {
        if (boxTree.isExpanded(row)) {
            boxTree.collapse(row)
            return
        }
        // An undecoded box expands in a job first; expanded(index) then opens it.
        if (!boxes.requestExpand(boxTree.modelIndex(Qt.point(0, row))))
            boxTree.expand(row)
    }

    // The §11.8 Container empty states: no file, loading, the load error, or the elementary-stream sentence.
    EmptyState {
        anchors.fill: parent
        visible: boxes.state !== "ready"
        text: boxes.state === "elementary" ? textFor("container")
              : boxes.state === "loading" ? qsTr("Reading the box tree…")
              : boxes.state === "error" ? boxes.errorText
              : qsTr("Open a file to see its boxes.")
    }

    ColumnLayout {
        anchors.fill: parent
        visible: boxes.state === "ready"
        spacing: 0

        Row {
            Layout.fillWidth: true
            Repeater {
                model: [qsTr("Box"), qsTr("Offset"), qsTr("Size"), qsTr("Version / flags"), qsTr("Description"),
                        "⚠"]
                Label {
                    required property string modelData
                    required property int index
                    width: panel.boxColumnWidths[index]
                    leftPadding: 4
                    text: modelData
                    color: OvtStyle.textMuted
                    elide: Text.ElideRight
                }
            }
        }

        TreeView {
            id: boxTree

            objectName: "containerBoxTree"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            reuseItems: true
            boundsBehavior: Flickable.StopAtBounds
            model: boxes
            focus: true
            columnWidthProvider: column => panel.boxColumnWidths[column]
            rowHeightProvider: () => OvtStyle.minHitTarget
            ScrollBar.vertical: ScrollBar {}
            ScrollBar.horizontal: ScrollBar {}

            property int activeRow: -1

            delegate: Rectangle {
                id: cell

                required property TreeView treeView
                required property bool expanded
                required property bool hasChildren
                required property int depth
                required property int row
                required property int column
                required property string display
                required property string toolTip
                required property string path
                required property bool pending
                required property int severity

                readonly property bool selected: path.length > 0 && path === boxes.currentPath
                implicitWidth: 80
                implicitHeight: OvtStyle.minHitTarget
                color: selected ? OvtStyle.highlight
                       : severity >= 2 ? Qt.rgba(0.85, 0.2, 0.2, 0.15)
                       : severity === 1 ? Qt.rgba(0.95, 0.7, 0.1, 0.15) : "transparent"

                Row {
                    anchors.fill: parent
                    anchors.leftMargin: cell.column === 0 ? 4 + cell.depth * 14 : 4
                    spacing: 2

                    Label {
                        width: 14
                        anchors.verticalCenter: parent.verticalCenter
                        visible: cell.column === 0
                        text: cell.hasChildren && !cell.pending ? (cell.expanded ? "▾" : "▸") : ""
                        color: OvtStyle.textMuted
                        TapHandler {
                            onTapped: panel.openBox(cell.row)
                        }
                    }
                    BusyIndicator {
                        objectName: "containerExpandSpinner"
                        width: 14
                        height: 14
                        anchors.verticalCenter: parent.verticalCenter
                        visible: cell.column === 0 && cell.pending
                        running: visible
                    }
                    Label {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - 32
                        elide: Text.ElideRight
                        text: cell.display
                        color: cell.selected ? OvtStyle.highlightedText
                               : cell.column === 5 ? panel.severityColor[Math.max(0, cell.severity)] || OvtStyle.text
                               : OvtStyle.text
                    }
                }
                HoverHandler {
                    id: hover
                }
                ToolTip.visible: hover.hovered && cell.toolTip.length > 0
                ToolTip.delay: 500
                ToolTip.text: cell.toolTip
                TapHandler {
                    onTapped: {
                        boxTree.activeRow = cell.row
                        boxTree.forceActiveFocus()
                        boxes.select(boxTree.modelIndex(Qt.point(0, cell.row)), panel.panelId)
                    }
                    onDoubleTapped: panel.openBox(cell.row)
                }
            }

            // ← / → collapse and expand the active row (§11.4.3: panel-local keys win while the panel has focus); claimed
            // here so that the window shortcut of Next / Previous frame does not take them (WI-1.469).
            Keys.onShortcutOverride: event => {
                if (activeRow >= 0 && event.modifiers === Qt.NoModifier
                        && (event.key === Qt.Key_Left || event.key === Qt.Key_Right))
                    event.accepted = true
            }

            Keys.onPressed: event => {
                if (activeRow < 0)
                    return
                if (event.key === Qt.Key_Left) {
                    collapse(activeRow)
                    event.accepted = true
                } else if (event.key === Qt.Key_Right) {
                    if (!isExpanded(activeRow))
                        panel.openBox(activeRow)
                    event.accepted = true
                }
            }
        }
    }
}
