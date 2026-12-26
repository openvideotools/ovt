// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The recovery prompt of WI-1.454d (chapter 11 §11.2.6): at start-up, when an autosave of the project is newer than
// the project, Recover loads the autosaved state and Discard deletes the autosave so the prompt does not return.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Dialog {
    id: recoveryDialog

    objectName: "recoveryDialog"
    anchors.centerIn: parent
    modal: true
    title: qsTr("Recover unsaved changes?")
    // Escape decides nothing: the autosave stays and is offered again next time.
    closePolicy: Popup.CloseOnEscape

    // Recover loads the autosaved state; Discard deletes the autosave.
    function choose(recover) {
        if (recover)
            Project.recover()
        else
            Project.discardRecovery()
        close()
    }

    ColumnLayout {
        spacing: OvtStyle.spacing

        Label {
            text: qsTr("The last session ended without saving. An autosave of this project holds changes that were not saved.")
        }
        RowLayout {
            Layout.alignment: Qt.AlignRight
            spacing: OvtStyle.spacing

            Button {
                objectName: "recoveryRecover"
                text: qsTr("Recover")
                onClicked: recoveryDialog.choose(true)
            }
            Button {
                objectName: "recoveryDiscard"
                text: qsTr("Discard")
                onClicked: recoveryDialog.choose(false)
            }
        }
    }
}
