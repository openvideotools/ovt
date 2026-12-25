// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Container panel ▸ Tracks (chapter 11 §11.3.7; WI-1.460c): one row per track of ContainerTree.tracks. A click makes
// the track's trak box current (tree + Hex) and the Fragments tab follows that track.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

ColumnLayout {
    id: tab

    required property ContainerTreeModel boxes
    required property string panelId
    // The track a row click chose (its TrackInfo.index); the Fragments tab shows it.
    property int track: 0
    readonly property alias table: table
    readonly property var columnWidths: [48, 64, 170, 90, 80, 90, 80, 90, 70]

    objectName: "containerTracksTab"
    spacing: 0

    Row {
        Layout.fillWidth: true
        Repeater {
            model: [qsTr("ID"), qsTr("Handler"), qsTr("Codec"), qsTr("Size"), qsTr("Timescale"), qsTr("Duration"),
                    qsTr("Samples"), qsTr("Bitrate"), qsTr("Language")]
            Label {
                required property string modelData
                required property int index
                width: tab.columnWidths[index]
                leftPadding: 4
                text: modelData
                color: OvtStyle.textMuted
                elide: Text.ElideRight
            }
        }
    }

    TableView {
        id: table

        objectName: "containerTracksTable"
        Layout.fillWidth: true
        Layout.fillHeight: true
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: tab.boxes.tracks
        columnWidthProvider: column => tab.columnWidths[column]
        rowHeightProvider: () => OvtStyle.minHitTarget
        ScrollBar.vertical: ScrollBar {}

        delegate: Rectangle {
            id: cell

            required property int row
            required property string display
            required property var trakOffset
            required property int trackIndex

            implicitWidth: 60
            implicitHeight: OvtStyle.minHitTarget
            color: trackIndex === tab.track ? OvtStyle.highlight : "transparent"

            Label {
                anchors.fill: parent
                leftPadding: 4
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
                text: cell.display
                color: cell.trackIndex === tab.track ? OvtStyle.highlightedText : OvtStyle.text
            }
            TapHandler {
                onTapped: {
                    tab.track = cell.trackIndex
                    tab.boxes.selectBoxAt(cell.trakOffset, tab.panelId)
                }
            }
        }
    }
}
