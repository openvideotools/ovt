// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The menu bar of the main window: one OvtMenu per entry of Actions.menus (chapter 11 §11.2.3, 8 menus).

import QtQuick
import QtQuick.Controls
import OvtStudio

MenuBar {
    id: bar

    required property var actions

    // §11.5.4 (WI-A.453c): menu titles are hit targets too.
    delegate: MenuBarItem {
        implicitWidth: OvtStyle.hitWidth(this)
        implicitHeight: OvtStyle.hitHeight(this)
    }

    Component {
        id: menuComponent

        OvtMenu {}
    }

    Component.onCompleted: {
        for (const entry of actions.menus) {
            const menu = menuComponent.createObject(bar.contentItem ?? bar, {"title": entry.text, "entries": entry.items, "dynamic": entry.dynamic ?? "", "actions": bar.actions, "menuComponent": menuComponent})
            menu.populate()
            bar.addMenu(menu)
        }
    }
}
