// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Container panel ▸ Samples (chapter 11 §11.3.7; WI-1.460e): one row per sample of `track` (index, offset, size,
// DTS, CTS, duration, sync, chunk or moof, description index), loaded in a job with ovt_container_sample_table when
// the tab is shown or the track changes. The TableView creates only the visible rows. A click selects the sample
// (Hex, Unit list); the selected sample's row is highlighted.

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
    readonly property var columnWidths: [72, 100, 80, 100, 100, 80, 56, 80, 90]

    objectName: "containerSamplesTab"
    spacing: 0

    function reload() {
        if (visible && boxes.state === "ready" && (boxes.samples.track !== track || boxes.samples.rowCount() === 0))
            boxes.loadSamples(track)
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
        visible: !tab.boxes.samples.loading && table.rows === 0
        text: qsTr("Track %1 has no samples.").arg(tab.track)
        color: OvtStyle.textMuted
    }
    BusyIndicator {
        Layout.alignment: Qt.AlignHCenter
        visible: tab.boxes.samples.loading
        running: visible
    }

    Row {
        Layout.fillWidth: true
        visible: table.rows > 0
        Repeater {
            model: [qsTr("Sample"), qsTr("Offset"), qsTr("Size"), qsTr("DTS"), qsTr("CTS"), qsTr("Duration"),
                    qsTr("Sync"), qsTr("Chunk"), qsTr("Description")]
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

        objectName: "containerSamplesTable"
        Layout.fillWidth: true
        Layout.fillHeight: true
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: tab.boxes.samples
        columnWidthProvider: column => tab.columnWidths[column]
        rowHeightProvider: () => OvtStyle.minHitTarget
        ScrollBar.vertical: ScrollBar {}

        delegate: Rectangle {
            id: cell

            required property string display
            required property int sampleIndex
            required property var sampleOffset
            required property var sampleSize
            readonly property bool current: tab.boxes.selection !== null
                                            && tab.boxes.selection.trackIndex === tab.track
                                            && tab.boxes.selection.sampleIndex === sampleIndex

            implicitWidth: 60
            implicitHeight: OvtStyle.minHitTarget
            color: current ? OvtStyle.highlight : "transparent"

            Label {
                anchors.fill: parent
                leftPadding: 4
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
                text: cell.display
                color: cell.current ? OvtStyle.highlightedText : OvtStyle.text
            }
            TapHandler {
                onTapped: tab.boxes.selectSample(tab.track, cell.sampleIndex, tab.panelId)
            }
        }
    }
}
