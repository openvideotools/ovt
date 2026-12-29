// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Jobs popover (chapter 11 §11.3.18, WI-1.453): running, queued and finished jobs with name, progress and ETA,
// a Cancel button per job and "Cancel all". Finished jobs keep their errors for 5 minutes (JobsModel). Opened from the
// toolbar indicator and by Ctrl+J.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Popup {
    id: popup

    palette: OvtStyle.popupPalette

    objectName: "jobsPopover"
    // #1884: the model's own row count. A ListView applies model changes when it next lays out, so rows removed while
    // the popover was closed (cleared, or expired after 5 minutes) left `list.count` stale until a later change.
    property int rows: JobsModel.rowCount()
    Connections {
        target: JobsModel
        function onRowsInserted() { popup.rows = JobsModel.rowCount() }
        function onRowsRemoved() { popup.rows = JobsModel.rowCount() }
        function onModelReset() { popup.rows = JobsModel.rowCount() }
    }
    width: 480
    height: Math.min(360, header.implicitHeight + (popup.rows === 0 ? noJobs.implicitHeight : list.contentHeight)
                     + 2 * padding + OvtStyle.spacing)
    padding: OvtStyle.spacing
    modal: false
    // #1884: CloseOnEscape needs the popup to take the key focus when shown (a Popup does not by default, unlike a
    // Menu or Dialog); without it Escape, and a Back key reaching Qt, did nothing and only a second tap on Jobs closed it.
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

    background: Rectangle {
        color: OvtStyle.panel
        border.color: OvtStyle.border
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: OvtStyle.spacing

        RowLayout {
            id: header

            Layout.fillWidth: true
            Label {
                text: JobsModel.activeCount > 0 ? "Jobs · " + JobsModel.activeCount + " active" : "Jobs"
                font.bold: true
                color: OvtStyle.text
                Layout.fillWidth: true
            }
            Button {
                objectName: "cancelAll"
                text: "Cancel all"
                enabled: JobsModel.activeCount > 0
                onClicked: JobsModel.cancelAll()
            }
        }

        // #1884: a line of the column, not a child of the list: in a ListView it went into the list's content item,
        // 0 px tall, so the 1 px list cut it to the tops of its letters on the Fold.
        Label {
            id: noJobs

            objectName: "jobsEmpty"
            Layout.alignment: Qt.AlignHCenter
            visible: popup.rows === 0
            text: "No jobs"
            color: OvtStyle.textMuted
        }

        ListView {
            id: list

            objectName: "jobsList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: popup.rows > 0
            clip: true
            model: JobsModel
            spacing: OvtStyle.spacing

            delegate: ColumnLayout {
                id: row

                required property var jobId
                required property string name
                required property string state
                required property double progress
                required property string text
                required property string error
                required property bool finished

                width: ListView.view.width
                spacing: 2

                RowLayout {
                    Layout.fillWidth: true
                    Label {
                        text: row.text
                        elide: Text.ElideRight
                        color: row.state === "failed" ? OvtStyle.error : OvtStyle.text
                        Layout.fillWidth: true
                    }
                    Button {
                        text: "Cancel"
                        visible: !row.finished
                        onClicked: JobsModel.cancel(row.jobId)
                        Accessible.name: "Cancel " + row.name
                    }
                }
                ProgressBar {
                    Layout.fillWidth: true
                    visible: !row.finished
                    from: 0
                    to: 1
                    value: row.progress
                    indeterminate: row.progress < 0
                }
            }
        }
    }
}
