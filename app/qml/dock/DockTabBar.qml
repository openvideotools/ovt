// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The tab headers of a group (chapter 11 §11.2.2; WI-1.451). Click selects; dragging a header shows the drop
// targets and moves the panel on release; the context menu has Detach (desktop) and Close (§11.3 rule a). The headers
// scroll sideways when they do not fit (the tabbed area of §11.5.2 holds up to eight panels on a 336 dp wide area).

import QtQuick
import QtQuick.Controls
import OvtStudio

Rectangle {
    id: bar

    required property Item group

    implicitHeight: Math.max(28, OvtStyle.minHitTarget)
    color: OvtStyle.window

    Flickable {
        anchors.fill: parent
        contentWidth: row.width
        contentHeight: height
        flickableDirection: Flickable.HorizontalFlick
        interactive: contentWidth > width
        boundsBehavior: Flickable.StopAtBounds
        clip: true

        Row {
            id: row

            height: parent.height
            spacing: 1

            Repeater {
                model: bar.group.panelIds
                delegate: Rectangle {
                    id: tab

                    required property string modelData
                    required property int index
                    readonly property bool current: index === bar.group.currentIndex

                    objectName: "dockTab_" + modelData
                    width: label.implicitWidth + 2 * OvtStyle.spacing + 4
                    height: bar.height
                    color: current ? OvtStyle.panel : OvtStyle.window
                    opacity: drag.active ? 0.5 : 1
                    Accessible.role: Accessible.PageTab
                    Accessible.name: label.text

                    Label {
                        id: label

                        anchors.centerIn: parent
                        text: DockModel.panelTitle(tab.modelData)
                        color: tab.current ? OvtStyle.text : OvtStyle.textMuted
                        font.bold: tab.current
                    }

                    TapHandler {
                        onTapped: {
                            bar.group.select(tab.index)
                            bar.group.workspace.focusedPanel = tab.modelData
                        }
                    }
                    ContextMenuArea {
                        onRequested: (x, y) => menu.popup()
                    }
                    DragHandler {
                        id: drag

                        target: null
                        // Off below 1200 dp (§11.5.2).
                        enabled: bar.group.workspace !== null && bar.group.workspace.dragEnabled
                        onActiveChanged: {
                            const indicator = bar.group.workspace.dropIndicator
                            if (active)
                                indicator.begin(tab.modelData, centroid.scenePosition)
                            else
                                indicator.finish()
                        }
                        onCentroidChanged: if (active) bar.group.workspace.dropIndicator.move(centroid.scenePosition)
                    }

                    Menu {
                        id: menu

                        palette: OvtStyle.popupPalette

                        objectName: "dockTabMenu_" + tab.modelData
                        MenuItem {
                            text: qsTr("Detach")
                            enabled: DockModel.floatingSupported && tab.modelData !== "picture"
                            onTriggered: DockModel.floatPanel(tab.modelData)
                        }
                        MenuItem {
                            text: qsTr("Close")
                            enabled: tab.modelData !== "picture"
                            onTriggered: DockModel.closePanel(tab.modelData)
                        }
                    }
                }
            }
        }
    }
}
