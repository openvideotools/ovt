// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Container panel ▸ Edit list (chapter 11 §11.3.7; WI-1.460g): the presentation timeline of `track` as
// ovt_container_edit_list resolves it (chapter 08 §8.4.2), one row per segment (kind, media time, duration, rate,
// presentation span, the samples it covers and the derived "skips N samples"), loaded in a job when the tab is shown
// or the track changes. Above the table: the total presentation duration and implied start offset, then the edit
// list's own findings. A row click selects the segment's first sample (Hex, Unit list).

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
    readonly property var columnWidths: [64, 110, 100, 100, 56, 150, 110, 200]

    objectName: "containerEditListTab"
    spacing: 0

    function reload() {
        if (visible && boxes.state === "ready" && (boxes.editList.track !== track || boxes.editList.rowCount() === 0))
            boxes.loadEditList(track)
    }
    onVisibleChanged: reload()
    onTrackChanged: reload()
    Connections {
        target: tab.boxes
        function onStateChanged() { tab.reload() }
    }

    BusyIndicator {
        Layout.alignment: Qt.AlignHCenter
        visible: tab.boxes.editList.loading
        running: visible
    }
    Label {
        objectName: "containerEditListEmpty"
        Layout.fillWidth: true
        Layout.margins: 4
        visible: !tab.boxes.editList.loading && table.rows === 0
        text: qsTr("Track %1 has no edit list.").arg(tab.track)
        color: OvtStyle.textMuted
    }
    Label {
        objectName: "containerEditListSummary"
        Layout.fillWidth: true
        Layout.margins: 4
        visible: table.rows > 0
        wrapMode: Text.Wrap
        text: tab.boxes.editList.present
              ? tab.boxes.editList.summary
              : qsTr("No elst: the whole track plays once from media time 0.") + "\n" + tab.boxes.editList.summary
        color: OvtStyle.text
    }
    Repeater {
        model: tab.boxes.editList.findings
        Label {
            required property string modelData
            Layout.fillWidth: true
            Layout.leftMargin: 4
            Layout.rightMargin: 4
            wrapMode: Text.Wrap
            text: modelData
            color: OvtStyle.text
        }
    }

    Row {
        Layout.fillWidth: true
        visible: table.rows > 0
        Repeater {
            model: [qsTr("Segment"), qsTr("Kind"), qsTr("Media time"), qsTr("Duration"), qsTr("Rate"),
                    qsTr("Presentation"), qsTr("Samples"), qsTr("Skips")]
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

        objectName: "containerEditListTable"
        Layout.fillWidth: true
        Layout.fillHeight: true
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: tab.boxes.editList
        columnWidthProvider: column => tab.columnWidths[column]
        rowHeightProvider: () => OvtStyle.minHitTarget
        ScrollBar.vertical: ScrollBar {}

        delegate: Rectangle {
            id: cell

            required property string display
            required property var firstSample
            readonly property bool current: firstSample >= 0 && tab.boxes.selection !== null
                                            && tab.boxes.selection.trackIndex === tab.track
                                            && tab.boxes.selection.sampleIndex === firstSample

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
                onTapped: tab.boxes.selectEditSegment(tab.track, cell.firstSample, tab.panelId)
            }
        }
    }
}
