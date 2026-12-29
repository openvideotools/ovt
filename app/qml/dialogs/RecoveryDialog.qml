// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The recovery prompt of WI-1.454d (chapter 11 §11.2.6): at start-up, when an autosave of the project is newer than
// the project, Recover loads the autosaved state and Discard deletes the autosave so the prompt does not return.
// Launched with a media file, the untitled autosave is offered and Recover adds that file to it (#1388, reviewer D).
// Nothing autosaves until the prompt closes (Project.setAutosaveSuspended). Escape decides later: the offered autosave
// is set aside (Project.deferRecovery), offered again at the next start, and autosaving resumes (D2 on WI-1.454e). With
// a launch file the choice cannot be dismissed at all.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Dialog {
    id: recoveryDialog

    palette: OvtStyle.popupPalette

    objectName: "recoveryDialog"
    anchors.centerIn: parent
    modal: true
    title: qsTr("Recover unsaved changes?")
    // The media file the app was launched with, or "" (no argument, or a project file).
    property string launchFile: ""
    readonly property string launchName: {
        const parts = decodeURIComponent(launchFile).split(/[\\/]/)
        return parts[parts.length - 1]
    }

    readonly property string message: qsTr("The last session ended without saving. An autosave of this project holds changes that were not saved.")
                                      + (launchFile !== ""
                                         ? " " + qsTr("The file you opened (%1) is added to the recovered project.").arg(launchName)
                                         : "")

    // With a launch file a choice must be made; without one Escape closes the prompt and decides later.
    closePolicy: launchFile !== "" ? Popup.NoAutoClose : Popup.CloseOnEscape
    // Set by choose(); false when the prompt closes any other way (Escape).
    property bool chosen: false

    onOpened: chosen = false

    // Recover loads the autosaved state (keeping the launch file); Discard deletes the autosave.
    function choose(recover) {
        if (recover && launchFile !== "")
            Project.recoverWithLaunchFile(launchFile)
        else if (recover)
            Project.recover()
        else
            Project.discardRecovery()
        chosen = true
        close()
    }

    // However the prompt closes, autosave resumes; dismissed without a choice, the offered autosave is set aside first
    // so the next autosave does not overwrite it.
    onClosed: {
        if (!chosen)
            Project.deferRecovery()
        Project.setAutosaveSuspended(false)
    }

    // CloseOnEscape needs the popup to hold the active focus, which it doesn't get when it opens at start-up: as in
    // OpenAsDialog (#1468), a window shortcut closes it (onClosed then sets the autosave aside). Not with a launch file,
    // where a choice must be made.
    Shortcut {
        sequences: [StandardKey.Cancel]
        context: Qt.WindowShortcut
        enabled: recoveryDialog.opened && recoveryDialog.launchFile === ""
        onActivated: recoveryDialog.close()
    }

    ColumnLayout {
        spacing: OvtStyle.spacing

        Label {
            objectName: "recoveryText"
            text: recoveryDialog.message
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
