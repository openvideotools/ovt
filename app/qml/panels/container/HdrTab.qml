// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Container panel ▸ HDR (chapter 11 §11.3.7; WI-1.460d): the HDR/colour summary of `track` (classification, colour
// description, mastering display, content light level, HDR10+ and Dolby Vision, each with where the core found it),
// loaded in a job with ovt_container_hdr_metadata. The rows are the HDR panel's own model (§11.3.14), for this track.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

ColumnLayout {
    id: tab

    required property ContainerTreeModel boxes
    property int track: 0
    readonly property alias list: list

    objectName: "containerHdrTab"
    spacing: 0

    function reload() {
        if (visible && boxes.state === "ready" && boxes.hdrTrack !== track)
            boxes.loadHdr(track)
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
        visible: !tab.boxes.hdrLoading && !tab.boxes.hdr.hasMetadata
        text: qsTr("Track %1 has no HDR or colour information.").arg(tab.track)
        color: OvtStyle.textMuted
    }
    BusyIndicator {
        Layout.alignment: Qt.AlignHCenter
        visible: tab.boxes.hdrLoading
        running: visible
    }

    ListView {
        id: list

        objectName: "containerHdrList"
        Layout.fillWidth: true
        Layout.fillHeight: true
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        visible: tab.boxes.hdr.hasMetadata
        model: tab.boxes.hdr
        ScrollBar.vertical: ScrollBar {}

        delegate: RowLayout {
            id: row

            required property string item
            required property string value
            required property string provenance
            required property bool warning

            width: ListView.view.width
            height: OvtStyle.minHitTarget
            spacing: OvtStyle.spacing
            Label {
                Layout.leftMargin: 4
                Layout.preferredWidth: 200
                text: (row.warning ? "⚠ " : "") + row.item
                color: OvtStyle.textMuted
                elide: Text.ElideRight
            }
            Label {
                Layout.fillWidth: true
                text: row.value
                color: OvtStyle.text
                elide: Text.ElideRight
            }
            Label {
                Layout.preferredWidth: 140
                text: row.provenance
                color: OvtStyle.textMuted
                elide: Text.ElideRight
            }
        }
    }
}
