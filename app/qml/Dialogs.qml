// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The dialogs of WI-1.466 (Go to, Preferences, Keyboard map), the Export dialog (File ▸ Export, WI-2.488), the Extract
// dialog (File ▸ Extract…, WI-2.492), the file chooser and the File menu's project actions with their prompts
// (WI-1.454c/d), and the actions that open them.
// Declared once in Main.qml; the shortcut layer is blocked while one is open.

import QtQuick
import QtQuick.Controls
import OvtStudio

QtObject {
    id: dialogs

    required property var actions
    required property Item overlayParent
    // The shell's window (the file chooser's parent window).
    property var window: null
    readonly property bool anyOpen: goToDialog.opened || preferencesDialog.opened || keymapDialog.opened
                                     || exportDialog.opened || extractDialog.opened
                                     || fileChooser.visible || aboutDialog.opened
                                     || closeConfirmDialog.opened || recoveryDialog.opened

    // WI-1.454d as ruled on #1275 (spec pass 85). The chooser shows in this shell's window (Qt 6.8 shows a
    // dialog without a parent window nowhere useful); the overlay's window is known only once the shell is on screen,
    // so it is set when the chooser opens.
    function openChooser(mode) {
        fileChooser.mode = mode
        fileChooser.parentWindow = dialogs.window
        fileChooser.open()
    }

    // File ▸ Close File (Ctrl+W) closes the active file. Closing the last one closes the project (the Welcome page
    // returns); when the project has unsaved changes that asks first (§11.8 "discard unsaved project").
    function closeActiveFile() {
        if (Project.fileCount === 0)
            return
        if (Project.fileCount > 1)
            Project.removeFile(Project.activeFile)
        else if (Project.dirty)
            closeConfirmDialog.ask(false)
        else
            closeProject()
    }

    // File ▸ Close All Files (Ctrl+Shift+W; WI-1.454e, #1353) closes the project the way closing the last file does,
    // with the same question when it has unsaved changes. Jobs of the files (an index, an analysis, an export) are
    // cancelled by the close: an export then reports that the file was closed and writes nothing.
    function closeAllFiles() {
        if (Project.fileCount === 0)
            return
        if (Project.dirty)
            closeConfirmDialog.ask(true)
        else
            closeProject()
    }

    // Discarding a project also deletes its autosave, so the next start offers no recovery of it (an older autosave
    // the recovery prompt set aside on Escape stays offered).
    function closeProject() {
        Project.discardAutosave()
        Project.closeAll()
    }

    // At start-up (Main.qml, after the file or project given on the command line has opened): an autosave of this
    // project is offered for recovery (§11.2.6). Desktop only; Android restores its own state (WI-A.455). With a media
    // file on the command line the untitled autosave is offered and Recover keeps that file (#1388); autosave is
    // suspended until the prompt is answered, so the autosave on offer is not overwritten meanwhile.
    function offerRecovery(launchFile) {
        if (Qt.platform.os === "android" || !Project.hasRecovery())
            return
        const file = launchFile ?? ""
        recoveryDialog.launchFile = /\.ovtproj$/i.test(file) ? "" : file
        Project.setAutosaveSuspended(true)
        recoveryDialog.open()
    }

    property Connections connections: Connections {
        target: dialogs.actions

        function onActivated(id) {
            if (id === "edit.goTo")
                goToDialog.open()
            else if (id === "edit.preferences")
                preferencesDialog.open()
            else if (id === "help.keyboardMap")
                keymapDialog.open()
            else if (id === "help.about")
                aboutDialog.open()
            else if (id === "file.export.containerJson" && dialogs.actions.exportHandler)
                return  // Android: Actions.trigger runs the Kotlin export (WI-A.452b)
            else if (id === "file.open" && dialogs.actions.openHandler)
                return  // Android: Actions.trigger runs the Storage Access Framework picker (WI-A.452b)
            else if (id === "file.open" || id === "file.openReference" || id === "file.openProject")
                dialogs.openChooser(id === "file.open" ? "file" : id === "file.openProject" ? "project" : "reference")
            else if (id === "file.saveAs" || (id === "file.save" && Project.path === ""))
                dialogs.openChooser("saveAs")  // an untitled project saves through Save As
            else if (id === "file.save")
                Project.save()
            else if (id === "file.close")
                dialogs.closeActiveFile()
            else if (id === "file.closeAll")
                dialogs.closeAllFiles()
            else if (id === "file.extract")
                extractDialog.openDialog()
            else if (id.indexOf("file.export.") === 0)
                exportDialog.openFor(id)  // an Export ▸ item, or the Export menu key (Ctrl+E)
        }
    }

    property GotoDialog goTo: GotoDialog {
        id: goToDialog

        parent: dialogs.overlayParent
        handler: dialogs.actions.goToHandler
    }

    property PreferencesDialog preferences: PreferencesDialog {
        id: preferencesDialog

        parent: dialogs.overlayParent
        onKeymapRequested: keymapDialog.open()
    }

    // File ▸ Open…, Open Reference…, Open project… (WI-1.454c) and Save Project As… (WI-1.454d).
    property FileChooser fileChooser: FileChooser {
        id: fileChooser
    }

    property Dialog closeConfirm: Dialog {
        id: closeConfirmDialog

        palette: OvtStyle.popupPalette

        objectName: "closeConfirmDialog"
        parent: dialogs.overlayParent
        anchors.centerIn: parent
        modal: true
        title: qsTr("Discard unsaved project?")
        standardButtons: Dialog.Discard | Dialog.Cancel
        closePolicy: Popup.CloseOnEscape

        // True when Close All Files asked (WI-1.454e), false for Close File on the last file.
        property bool closingAll: false

        function ask(all) {
            closingAll = all
            open()
        }

        Label {
            text: closeConfirmDialog.closingAll
                  ? qsTr("Closing all files closes the project, and its unsaved changes are lost.")
                  : qsTr("Closing the last file closes the project, and its unsaved changes are lost.")
        }

        onDiscarded: {
            dialogs.closeProject()
            close()
        }
    }

    property RecoveryDialog recovery: RecoveryDialog {
        id: recoveryDialog

        parent: dialogs.overlayParent
    }

    property KeymapDialog keymap: KeymapDialog {
        id: keymapDialog

        parent: dialogs.overlayParent
    }

    property AboutDialog about: AboutDialog {
        id: aboutDialog

        parent: dialogs.overlayParent
    }

    property ExportDialog exportDialog: ExportDialog {
        id: exportDialog

        parent: dialogs.overlayParent
    }

    property ExtractDialog extractDialog: ExtractDialog {
        id: extractDialog

        parent: dialogs.overlayParent
    }
}
