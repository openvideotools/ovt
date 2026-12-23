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
    readonly property bool anyOpen: goToDialog.opened || preferencesDialog.opened || keymapDialog.opened
                                     || exportDialog.opened || fileChooser.visible

    property Connections connections: Connections {
        target: dialogs.actions

        function onActivated(id) {
            if (id === "edit.goTo")
                goToDialog.open()
            else if (id === "edit.preferences")
                preferencesDialog.open()
            else if (id === "help.keyboardMap")
                keymapDialog.open()
            else if (id === "file.open" || id === "file.openReference" || id === "file.openProject") {
                fileChooser.mode = id === "file.open" ? "file" : id === "file.openProject" ? "project" : "reference"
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

        // The window of the shell: the Qt Quick dialog shows in that window's overlay (with several windows, a
        // dialog without a parent window may pick another one).
        parentWindow: dialogs.overlayParent ? dialogs.overlayParent.window : null
    }

    property KeymapDialog keymap: KeymapDialog {
        id: keymapDialog

        parent: dialogs.overlayParent
    }

    property ExportDialog exportDialog: ExportDialog {
        id: exportDialog

        parent: dialogs.overlayParent
    }
}
