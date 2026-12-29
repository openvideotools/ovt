// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The window-level shortcuts of chapter 11 §11.4.3 (WI-1.466): one Shortcut per window-scope action of the Keymap,
// bound to the keys the user has now (keymap.json). A key press calls `actions.trigger(id)` with the menu id (the
// action id without "action."), exactly once; the Actions object decides whether the action does anything yet.
// Single-letter shortcuts never fire while a text field has focus (the field takes the key first, Qt's
// ShortcutOverride), nothing fires while a modal dialog is open (`blocked`), and the shortcut of an action that
// `actions.isEnabled()` reports as disabled is switched off, so its key reaches the focused item.

import QtQuick
import OvtStudio

Item {
    id: layer

    // Anything with a trigger(id) function: the shell's Actions, or a recorder in tests.
    required property var actions
    property bool blocked: false

    visible: false

    // Play/Pause on a bare Space (WI-1.470, #1419): Space is also the Picture panel's pan modifier, so it is no Shortcut
    // but a tap on release (SpaceTapFilter); a Play/Pause bound to any other key is an ordinary Shortcut below.
    readonly property string playPauseId: "action.navigate.playPause"
    // Reads the keymap revision so that a rebind re-evaluates it. (Why a plain `(Keymap.revision, boundToSpace())` stayed
    // stale on CI once is not known: #1459, #1488.)
    readonly property bool spaceTap: Keymap.revision >= 0 && boundToSpace()

    function boundToSpace() {
        return Keymap.keys(playPauseId).indexOf("Space") >= 0
    }

    SpaceTapFilter {
        window: layer.Window.window
        active: !layer.blocked && layer.spaceTap && (typeof layer.actions.isEnabled !== "function"
                                                     || layer.actions.isEnabled("navigate.playPause"))
        onTapped: {
            if (layer.boundToSpace())  // asked again: the key may have been rebound since `active` was set
                layer.actions.trigger("navigate.playPause")
        }
    }

    Instantiator {
        model: Keymap.windowActionIds

        delegate: Shortcut {
            required property string modelData

            sequences: (Keymap.revision, Keymap.keys(modelData).filter(
                            key => modelData !== layer.playPauseId || key !== "Space"))
            // A disabled action's key stays free for the item that has the focus (the arrows for the Timeline until the
            // step actions existed, WI-1.469). The
            // recorder of the tests has no isEnabled(): every action counts as enabled there.
            // Spec rc126 (#1623): a disabled action with a reason keeps its key, so that pressing it tells why.
            enabled: !layer.blocked && (typeof layer.actions.isEnabled !== "function" || layer.actions.isEnabled(
                                            modelData.substring("action.".length))
                                        || (typeof layer.actions.disabledReason === "function"
                                            && layer.actions.disabledReason(modelData.substring("action.".length)) !== ""))
            context: Qt.WindowShortcut
            onActivated: layer.actions.trigger(modelData.substring("action.".length))
            // #1869: a key the Shortcut did not take reaches the window as a plain key press (ovt.keys); these say why.
            onEnabledChanged: if (Platform.isDebugBuild && modelData === "action.view.hdrOutput")
                                  console.info("OVT: Shortcut view.hdrOutput enabled=" + enabled)
            onActivatedAmbiguously: if (Platform.isDebugBuild)
                                        console.info("OVT: Shortcut " + modelData + " ambiguous")
        }
    }
}
