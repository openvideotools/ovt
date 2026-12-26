// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The dialogs of WI-1.466 (Go to, Preferences, Keyboard map), the Export dialog (File ▸ Export, WI-2.488) and the actions
// that open them. Declared once in
// Main.qml; the shortcut layer is blocked while one is open.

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
                                     || exportDialog.opened || fileChooser.visible || aboutDialog.opened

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
            else if (id === "file.open" || id === "file.openReference" || id === "file.openProject") {
                fileChooser.mode = id === "file.open" ? "file" : id === "file.openProject" ? "project" : "reference"
                // The dialog shows in this shell's window (Qt 6.8 shows a dialog without a parent window nowhere
                // useful); the overlay's window is known only once the shell is on screen, so it is set here.
                fileChooser.parentWindow = dialogs.window
                fileChooser.open()
            }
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

    // File ▸ Open…, Open Reference… and Open project… (WI-1.454c).
    property FileChooser fileChooser: FileChooser {
        id: fileChooser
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
}
