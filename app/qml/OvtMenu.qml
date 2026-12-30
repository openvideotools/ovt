// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A menu built from entries of Actions.menus (WI-1.450). Submenus are OvtMenu again (made from `menuComponent`).

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Menu {
    id: menu

    palette: OvtStyle.popupPalette

    required property var actions
    // The component of a menu, handed down from OvtMenuBar: a menu cannot instantiate its own type (QML rejects
    // the recursion), and the Component needs no recursion when it comes from outside.
    required property Component menuComponent
    property var entries: []

    // Submenus open beside their item and the parent menu stays open, on touch as well (WI-A.453c). Qt turns
    // cascading off where the platform has no separate popup windows (Android), and a non-cascading submenu replaces
    // its parent: on the Pixel Fold a tap on "File" in the compact "Menu" closed the whole menu and opened nothing.
    // The cascading path is the one the desktop menu bar and the test_a11y shell-chrome case run.
    cascade: true

    // Inside the window minus the system bars: Qt moves a menu that would cross a margin back in, and shrinks one
    // taller than the space, whose list then scrolls (Fusion's ListView turns interactive). Without the insets a long
    // submenu (View, Help, Compare) ran under the Fold's navigation bar.
    leftMargin: OvtStyle.safeLeft
    topMargin: OvtStyle.safeTop
    rightMargin: OvtStyle.safeRight
    bottomMargin: OvtStyle.safeBottom

    Component {
        id: itemComponent

        MenuItem {
            id: menuItem

            required property var entry

            implicitHeight: OvtStyle.hitHeight(menuItem)
            // Spec rc126 (#1623): screen readers get the reason of a disabled item too (TalkBack, VoiceOver).
            Accessible.description: menuItem.enabled ? "" : (menu?.actions.disabledReason?.(menuItem.entry.id) ?? "")

            // The label and, right-aligned, the key bound in the Keymap (the Action has no shortcut of its own:
            // the shortcut layer owns the keys, so a rebinding in keymap.json changes both, WI-1.466).
            contentItem: RowLayout {
                spacing: OvtStyle.spacing * 2

                // Room for the check box of a checkable item, which the style draws at the left padding (as the
                // style's own content item does); without it the box covered the first letter.
                Item {
                    readonly property real indicatorWidth: menuItem.checkable && menuItem.indicator
                                                           ? menuItem.indicator.width : 0
                    visible: indicatorWidth > 0
                    Layout.preferredWidth: Math.max(0, indicatorWidth + menuItem.spacing - OvtStyle.spacing * 2)
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 0

                    Label {
                        Layout.fillWidth: true
                        text: menuItem.text
                        color: menuItem.enabled ? OvtStyle.text : OvtStyle.textMuted
                    }
                    // Spec rc126 (#1623): why a disabled item cannot run, as a second line (no hover on touch).
                    Label {
                        readonly property string reason: menuItem.enabled ? ""
                            : (menu?.actions.disabledReason?.(menuItem.entry.id) ?? "")

                        objectName: "menuItemReason"
                        Layout.fillWidth: true
                        visible: reason !== ""
                        text: reason
                        color: OvtStyle.textMuted
                        font.pixelSize: Math.round(menuItem.font.pixelSize * 0.85)
                    }
                }
                Label {
                    readonly property string keys: (Keymap.revision, menu?.actions.shortcutText(menuItem.entry.id) ?? "")

                    text: keys
                    visible: keys !== ""
                    color: OvtStyle.textMuted
                }
            }

            action: Action {
                text: menuItem.entry.text
                checkable: menuItem.entry.checkable
                ActionGroup.group: menuItem.entry.group === "theme" ? menu.actions.themeGroup : null
                // `menu` is null while an Open Recent item is destroyed by a refill.
                enabled: menu?.actions.isEnabled(menuItem.entry.id) ?? false
                checked: menu?.actions.isChecked(menuItem.entry.id) ?? false
                onTriggered: {
                    menu.actions.trigger(menuItem.entry.id)
                    // Clicking a checkable item sets `checked` itself, which breaks the binding; restore it.
                    checked = Qt.binding(() => menu?.actions.isChecked(menuItem.entry.id) ?? false)
                }
            }
        }
    }

    Component {
        id: separatorComponent

        MenuSeparator {}
    }

    // Replaces the items of a menu whose entries change (File ▸ Open Recent, File ▸ Switch File), each time it is about to show.
    function refill(newEntries) {
        while (menu.count > 0)
            menu.removeItem(menu.itemAt(0))
        entries = newEntries
        populate()
    }

    // Called by the creator once createObject() has returned: building the submenus from the component that is
    // still being completed would fail ("Cannot create new component instance before completing the previous").
    // Native menus (the macOS style) have no content item; the objects then just belong to the menu.
    readonly property QtObject menuParent: menu.contentItem ?? menu

    function populate() {
        for (let i = 0; i < entries.length; ++i) {
            const entry = entries[i]
            if (entry.separator === true) {
                menu.addItem(separatorComponent.createObject(menuParent))
            } else if (entry.items !== undefined) {
                const sub = menuComponent.createObject(menuParent, {"title": entry.text, "entries": entry.items, "actions": menu.actions, "menuComponent": menu.menuComponent})
                sub.populate()
                menu.addMenu(sub)
                // The item Menu makes for a submenu is a hit target as well (§11.5.4, WI-A.453c). Not through
                // Menu.delegate: on Qt 6.4 an inline delegate crashed the QML tests when the window was destroyed.
                const subItem = menu.itemAt(menu.count - 1)
                if (subItem)
                    subItem.implicitHeight = Qt.binding(() => OvtStyle.hitHeight(subItem))
                if (entry.recent === true)
                    sub.aboutToShow.connect(() => sub.refill(menu.actions.recentItems()))
                if (entry.switchFiles === true)
                    sub.aboutToShow.connect(() => sub.refill(menu.actions.switchFileItems()))
            } else {
                menu.addItem(itemComponent.createObject(menuParent, {"entry": entry}))
            }
        }
    }
}
