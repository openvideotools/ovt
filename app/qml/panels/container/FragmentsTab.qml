// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Container panel ▸ Fragments (chapter 11 §11.3.7; WI-1.460c): one row per moof of `track` (moof index, sequence
// number, base decode time, sample count, bytes, offset), loaded in a job with ovt_container_fragments when the tab
// is shown or the track changes. A click makes the moof current (tree + Hex).

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

ColumnLayout {
    id: tab

    required property ContainerTreeModel boxes
    required property string panelId
    property int track: 0
    readonly property alias table: table
    readonly property var columnWidths: [56, 80, 140, 80, 100, 110]

    objectName: "containerFragmentsTab"
    spacing: 0

    function reload() {
        if (visible && boxes.state === "ready" && (boxes.fragments.track !== track || boxes.fragments.rowCount() === 0))
            boxes.loadFragments(track)
    }
    onVisibleChanged: reload()
    onTrackChanged: reload()
    Connections {
        target: tab.boxes
        function onStateChanged() { tab.reload() }
    }

    Label {
        Layout.fillWidth: true
        Layout.margins: 4
        visible: !tab.boxes.fragments.loading && table.rows === 0
        text: qsTr("Track %1 has no fragments.").arg(tab.track)
        color: OvtStyle.textMuted
    }
    BusyIndicator {
        Layout.alignment: Qt.AlignHCenter
        visible: tab.boxes.fragments.loading
        running: visible
    }

    Row {
        Layout.fillWidth: true
        visible: table.rows > 0
        Repeater {
            model: [qsTr("moof"), qsTr("Sequence"), qsTr("Base decode time"), qsTr("Samples"), qsTr("Bytes"),
                    qsTr("Offset")]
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

        objectName: "containerFragmentsTable"
        Layout.fillWidth: true
        Layout.fillHeight: true
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: tab.boxes.fragments
        columnWidthProvider: column => tab.columnWidths[column]
        rowHeightProvider: () => OvtStyle.minHitTarget
        ScrollBar.vertical: ScrollBar {}

        delegate: Rectangle {
            id: cell

            required property string display
            required property var moofOffset

            implicitWidth: 60
            implicitHeight: OvtStyle.minHitTarget
            color: moofOffset === tab.boxes.currentOffset ? OvtStyle.highlight : "transparent"

            Label {
                anchors.fill: parent
                leftPadding: 4
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
                text: cell.display
                color: cell.moofOffset === tab.boxes.currentOffset ? OvtStyle.highlightedText : OvtStyle.text
            }
            TapHandler {
                onTapped: tab.boxes.selectBoxAt(cell.moofOffset, tab.panelId)
            }
        }
    }
}
