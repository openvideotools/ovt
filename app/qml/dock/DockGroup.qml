// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A tab group (chapter 11 §11.2.2; WI-1.451): a tab bar over the current panel. The panel items belong to the
// workspace; the group only re-parents the ones it shows, so a panel survives being moved to another group.

import QtQuick
import QtQuick.Controls
import OvtStudio

Rectangle {
    id: group

    required property Item workspace
    required property string areaName
    property int areaPosition: 0
    property int groupIndex: -1
    property var panelIds: []
    property int currentIndex: 0
    // A group of the model has groupIndex >= 0; the merged group of a compact layout (DockArea `mergedPanels`) has -1,
    // keeps its current tab itself (`selected`) and may hide its tab bar (the Timeline strip).
    property bool showTabBar: true
    // The panel shown, and the height around its content that is not for it: the tab bar, the border and the
    // panel's own `chromeHeight` (the Picture's header and status strip, #1616) where it has one.
    property Item currentItem: null
    readonly property real chromeHeight: tabBar.height + 2
        + (currentItem !== null && currentItem.chromeHeight !== undefined ? currentItem.chromeHeight : 0)
    signal selected(string panelId)

    // A tab was tapped.
    function select(index) {
        if (groupIndex >= 0)
            DockModel.setCurrentIndex(groupIndex, index)
        else if (index >= 0 && index < panelIds.length)
            group.selected(panelIds[index])
    }

    color: OvtStyle.panel
    border.color: OvtStyle.border

    function place() {
        currentItem = null
        for (let i = 0; i < panelIds.length; ++i) {
            // The Android player layout holds this panel (DockWorkspace.reservedPanel, WI-A.460): leave it where it is.
            if (panelIds[i] === workspace.reservedPanel)
                continue
            const item = workspace.panelItem(panelIds[i])
            item.parent = content
            item.anchors.fill = content
            item.visible = i === currentIndex
            if (i === currentIndex)
                currentItem = item
        }
    }

    onPanelIdsChanged: place()
    onCurrentIndexChanged: place()
    Component.onCompleted: {
        workspace.registerGroup(group)
        place()
    }
    Component.onDestruction: workspace.unregisterGroup(group)

    DockTabBar {
        id: tabBar

        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        group: group
        visible: group.showTabBar
        height: visible ? implicitHeight : 0
    }

    Item {
        id: content

        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: tabBar.bottom
        anchors.bottom: parent.bottom
        anchors.margins: 1
        clip: true
    }
}
