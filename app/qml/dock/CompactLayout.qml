// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The layouts by width of chapter 11 §11.5.2 (WI-A.451): hosts the dock workspace and picks its layout class from
// `Platform.widthDp` (smallest-width breakpoints): three-pane at >= 1200 dp (the desktop skeleton unchanged),
// two-pane at 840-1199 dp (picture 60 % + tabbed area, compact timeline, the left area behind the hamburger as a
// drawer), vertical at 600-839 dp (picture on top, 96 dp timeline strip, tabbed area below) and a single pane with
// bottom navigation below 600 dp (Picture, Timeline, Info, More; unsupported but it must not crash).
//
// A switch changes only how the one DockWorkspace arranges its areas. The panel items, Selection, Project and the
// jobs all outlive it, which is the "no state lost on switch" rule of §11.5.2 and §11.5.7 (step 4 of the WI).

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

GridLayout {
    id: root

    // The shell's Actions and the panel components for the workspace (AppShell.qml).
    property var actions: null
    property var panelComponents: ({})
    // Compact layouts apply on Android only; the desktop keeps the three-pane skeleton at every width (§11.5.2 is
    // an Android rule). Tests turn it on to run the breakpoints against a mocked Platform.widthDp.
    property bool active: Platform.isAndroid
    property real widthDp: Platform.widthDp
    readonly property string layoutClass: active ? Platform.layoutClassForWidth(widthDp) : "three"
    readonly property alias workspace: workspace
    // The height the single-pane bottom navigation takes (0 when it is hidden): Android's debug handle sits above it.
    readonly property real bottomNavHeight: nav.visible ? nav.height : 0
    // On a short window (AppShell.shortWindow, #1616) the drawer and Menu buttons stand in a 56 dp rail beside the
    // workspace instead of a 48 dp bar above it: a phone in landscape has width to spare and no height.
    property bool rail: false
    readonly property bool railShown: rail && compactBar.visible

    columns: railShown ? 2 : 1
    rowSpacing: 0
    columnSpacing: 0

    // No onWidthChanged here: on Android an item's width leaves out the system bars, was in device pixels until
    // Platform turned on high-DPI scaling, and stopped following the window after start-up. The width comes from Platform.widthDp, which MainActivity's configuration changes drive
    // (AndroidShell.qml `configurationWidthDp`).

    // Logged for the emulator test (test_android_breakpoints.py): the class, the width it came from and the selected frame.
    // Once per class and width, not once per trigger: the class change and the first layout pass both ask.
    property string lastLogged: ""
    function logLayout() {
        const line = "OVT: layout " + layoutClass + " widthDp=" + Math.round(widthDp) + " frame=" + Selection.frameDecodeIndex
        if (line !== lastLogged) {
            lastLogged = line
            console.log(line)
        }
    }
    onLayoutClassChanged: if (active) logLayout()
    onWidthDpChanged: if (active) logLayout()
    Component.onCompleted: if (active) logLayout()

    Connections {
        target: Selection
        function onChanged() {
            if (root.active)
                root.logLayout()
        }
    }

    // The drawer button of the two-pane and vertical layouts.
    ToolBar {
        id: compactBar

        objectName: "compactBar"
        visible: root.layoutClass === "two" || root.layoutClass === "vertical"
        Layout.fillWidth: !root.railShown
        Layout.fillHeight: root.railShown
        Layout.preferredWidth: root.railShown ? 56 : -1
        implicitHeight: 48

        ToolButton {
            objectName: "drawerButton"
            x: root.railShown ? (parent.width - width) / 2 : 0
            y: root.railShown ? OvtStyle.spacing : (parent.height - height) / 2
            display: AbstractButton.IconOnly
            contentItem: Item {
                MenuIcon {
                    anchors.centerIn: parent
                }
            }
            checkable: true
            checked: workspace.drawerOpen
            onClicked: workspace.drawerOpen = !workspace.drawerOpen
            Accessible.name: qsTr("Panels drawer")
            implicitWidth: 48
            implicitHeight: 48
        }
        // The menu bar's 8 menus as submenus of one menu (WI-A.453c): AndroidShell hides the
        // menu bar in the two-pane and vertical classes, where it does not fit with 48 dp targets.
        ToolButton {
            objectName: "menuButton"
            x: root.railShown ? (parent.width - width) / 2 : 48 + OvtStyle.spacing
            y: root.railShown ? 48 + 2 * OvtStyle.spacing : (parent.height - height) / 2
            visible: root.actions !== null
            text: qsTr("Menu")
            Accessible.name: qsTr("Menu")
            // The ☰ glyph is drawn: Android's fonts have no U+2630 and showed a missing-glyph box on the Pixel Fold.
            // In the rail the label goes under the icon.
            contentItem: GridLayout {
                columns: root.railShown ? 1 : 2
                rowSpacing: 2
                columnSpacing: OvtStyle.spacing

                MenuIcon {
                    Layout.alignment: Qt.AlignHCenter
                }
                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: qsTr("Menu")
                    color: OvtStyle.text
                }
            }
            implicitWidth: root.railShown ? 56 : OvtStyle.hitWidth(this)
            implicitHeight: root.railShown ? 56 : 48
            onClicked: root.openMenu(this)
        }
    }

    // The "☰" of the drawer and Menu buttons: three 2 dp bars in an 18 × 14 dp box, drawn rather than a font glyph.
    component MenuIcon: Column {
        spacing: 4

        Repeater {
            model: 3

            Rectangle {
                width: 18
                height: 2
                radius: 1
                color: OvtStyle.text
            }
        }
    }

    Component {
        id: menuComponent

        OvtMenu {}
    }
    property var mainMenu: null
    function openMenu(button) {
        if (!mainMenu) {
            mainMenu = menuComponent.createObject(button, {"title": qsTr("Menu"), "objectName": "mainMenu",
                                                           "entries": actions.menus, "actions": actions,
                                                           "menuComponent": menuComponent})
            mainMenu.populate()
        }
        mainMenu.popup(button, 0, button.height)
    }

    DockWorkspace {
        id: workspace

        Layout.fillWidth: true
        Layout.fillHeight: true
        actions: root.actions
        panelComponents: root.panelComponents
        layoutClass: root.layoutClass
        shortWindow: root.rail
        // The drawer does not outlive a switch to the three-pane layout, where the left area shows on its own.
        onLayoutClassChanged: if (layoutClass === "three") drawerOpen = false
    }

    // Single pane: bottom navigation, one area full-screen at a time.
    TabBar {
        id: nav

        objectName: "bottomNav"
        visible: root.layoutClass === "single"
        Layout.fillWidth: true
        currentIndex: workspace.singleIndex
        onCurrentIndexChanged: workspace.singleIndex = currentIndex

        Repeater {
            model: [qsTr("Picture"), qsTr("Timeline"), qsTr("Info"), qsTr("More")]
            delegate: TabButton {
                required property string modelData

                text: modelData
                implicitHeight: 48
            }
        }
    }
}
