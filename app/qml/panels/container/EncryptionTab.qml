// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Container panel ▸ Encryption (chapter 11 §11.3.7; WI-1.460d): the protection scheme of `track` (schm / tenc: scheme,
// default KID, IV size, pattern), one group per pssh box (system, version, KIDs, data size) and the core's findings,
// loaded in a job with ovt_container_encryption when the tab is shown or the track changes. A pssh row click makes
// that pssh box current.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

ColumnLayout {
    id: tab

    required property ContainerTreeModel boxes
    required property string panelId
    property int track: 0
    readonly property alias list: list

    objectName: "containerEncryptionTab"
    spacing: 0

    function reload() {
        if (visible && boxes.state === "ready" && boxes.encryption.track !== track)
            boxes.loadEncryption(track)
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
        visible: !tab.boxes.encryption.loading && list.count === 0
        text: qsTr("Track %1 is not encrypted.").arg(tab.track)
        color: OvtStyle.textMuted
    }
    BusyIndicator {
        Layout.alignment: Qt.AlignHCenter
        visible: tab.boxes.encryption.loading
        running: visible
    }

    ListView {
        id: list

        objectName: "containerEncryptionList"
        Layout.fillWidth: true
        Layout.fillHeight: true
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: tab.boxes.encryption
        section.property: "group"
        section.delegate: Label {
            required property string section
            width: ListView.view.width
            topPadding: 6
            leftPadding: 4
            font.bold: true
            text: section
        }
        ScrollBar.vertical: ScrollBar {}

        delegate: Rectangle {
            id: row

            required property string item
            required property string value
            required property var boxOffset
            required property bool warning

            width: ListView.view.width
            implicitHeight: OvtStyle.minHitTarget
            color: boxOffset >= 0 && boxOffset === tab.boxes.currentOffset ? OvtStyle.highlight : "transparent"

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                spacing: OvtStyle.spacing
                Label {
                    Layout.preferredWidth: 160
                    text: (row.warning ? "⚠ " : "") + row.item
                    color: OvtStyle.textMuted
                    elide: Text.ElideRight
                }
                Label {
                    Layout.fillWidth: true
                    text: row.value
                    color: OvtStyle.text
                    elide: Text.ElideMiddle
                }
            }
            TapHandler {
                enabled: row.boxOffset >= 0
                onTapped: tab.boxes.selectBoxAt(row.boxOffset, tab.panelId)
            }
        }
    }
}
