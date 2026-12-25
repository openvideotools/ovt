// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// One dock area (chapter 11 §11.2.2; WI-1.451): Left and Right stack their groups vertically, Bottom horizontally.
// The groups come from DockModel; their sizes follow `sizeFraction` and are written back when a splitter drag ends.
//
// The compact layouts of §11.5.2 (WI-A.451) set `mergedPanels`: the area then shows those panels as one tab group of
// its own instead of the model's groups (the Right area as the tabbed area, the Bottom area as the Timeline strip).
// The model's groups are not touched, so the desktop arrangement comes back as it was once the window is wide again.

import QtQuick
import QtQuick.Controls
import OvtStudio

SplitView {
    id: area

    required property string areaName
    required property Item workspace
    // A string, so that the groups are only rebuilt when this area changes (it notifies on a new value only).
    readonly property string groupsJson: JSON.stringify(DockModel.areas[areaName])
    readonly property var groupList: JSON.parse(groupsJson)
    readonly property int groupCount: groupList.length
    readonly property bool horizontal: areaName === "bottom"
    // §11.5.2 compact classes: the panels to show as one group (null: the model's groups), whether that group shows
    // its tab bar, and its current panel (`mergedCurrent`, a panel id; the first panel when it is not among them).
    property var mergedPanels: null
    property bool mergedTabBar: true
    property string mergedCurrent: ""
    signal mergedSelected(string panelId)
    readonly property bool merged: mergedPanels !== null
    // What the area shows: groups, or 1 for a non-empty merged group. The workspace hides an area that shows none.
    readonly property int shownCount: merged ? (mergedPanels.length > 0 ? 1 : 0) : groupCount

    orientation: horizontal ? Qt.Horizontal : Qt.Vertical
    handle: Rectangle {
        implicitWidth: area.workspace.handleSize
        implicitHeight: area.workspace.handleSize
        color: SplitHandle.pressed ? OvtStyle.accent : SplitHandle.hovered ? OvtStyle.border : OvtStyle.window
        TapHandler {
            onDoubleTapped: DockModel.resetSizes()
        }
    }

    onResizingChanged: {
        if (resizing)
            return
        if (merged)
            return
        const sizes = []
        for (let i = 0; i < count; ++i) {
            const item = itemAt(i)
            if (item !== mergedGroup)
                sizes.push(horizontal ? item.width : item.height)
        }
        DockModel.setSizeFractions(areaName, sizes)
    }

    // The merged group (§11.5.2). Kept while the area is not merged, with no panels, so that nothing is re-parented.
    DockGroup {
        id: mergedGroup

        objectName: "dockGroup_" + area.areaName + "_merged"
        visible: area.merged
        workspace: area.workspace
        areaName: area.areaName
        groupIndex: -1
        panelIds: area.merged ? area.mergedPanels : []
        currentIndex: Math.max(0, panelIds.indexOf(area.mergedCurrent))
        showTabBar: area.mergedTabBar
        onSelected: (panelId) => area.mergedSelected(panelId)
    }

    Repeater {
        // No model groups while merged: their panels are shown by the merged group (a panel has one parent).
        model: area.merged ? [] : area.groupList
        delegate: DockGroup {
            required property var modelData
            required property int index

            objectName: "dockGroup_" + area.areaName + "_" + index
            workspace: area.workspace
            areaName: area.areaName
            areaPosition: index
            groupIndex: modelData.group
            panelIds: modelData.panelIds
            currentIndex: modelData.currentIndex
            SplitView.preferredWidth: area.horizontal ? area.width * modelData.sizeFraction : -1
            SplitView.preferredHeight: area.horizontal ? -1 : area.height * modelData.sizeFraction
            SplitView.minimumWidth: 60
            SplitView.minimumHeight: 60
        }
    }
}
