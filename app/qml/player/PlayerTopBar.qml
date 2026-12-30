// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The player layout's top bar (chapter 11 §11.5.8 item 3, WI-A.460): the file name and picture size, then Open and
// the sheet buttons (Layers, Info, More; each shows once its sheet exists, WI-A.461 to WI-A.463). Over the picture it
// draws a scrim; in the letterbox band it draws nothing, the band's own black is behind it. Plain Items only
// (§11.5.5 item 3).

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Item {
    id: bar

    // The PlayerShell.
    required property Item shell
    readonly property bool overPicture: !shell.letterbox && shell.hasFile
    readonly property alias openButton: openButton

    component BarButton: ToolButton {
        implicitWidth: Math.max(OvtStyle.hitWidth(this), 48)
        implicitHeight: Math.max(OvtStyle.hitHeight(this), 48)
        palette.buttonText: "#ffffff"
        palette.windowText: "#ffffff"
        onClicked: bar.shell.poke()
    }

    Rectangle {
        objectName: "playerTopScrim"
        anchors.fill: parent
        visible: bar.overPicture
        gradient: Gradient {
            GradientStop { position: 0.0; color: "#b3000000" }
            GradientStop { position: 1.0; color: "#00000000" }
        }
    }
    // Takes the presses between the buttons, so that they neither toggle the controls nor reach the picture.
    MouseArea {
        anchors.fill: parent
        onPressed: bar.shell.poke()
    }

    RowLayout {
        anchors { fill: parent; topMargin: bar.shell.insetTop; leftMargin: bar.shell.insetLeft + OvtStyle.spacing
                  rightMargin: bar.shell.insetRight + OvtStyle.spacing }
        spacing: 2

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 0

            Label {
                objectName: "playerFileName"
                Layout.fillWidth: true
                readonly property var active: Project.files.find(f => f.id === Project.activeFile) ?? null
                text: Project.fileCount === 0 ? qsTr("No file open")
                      : (active !== null ? active.name : Project.files[0].name)
                color: "#ffffff"
                elide: Text.ElideMiddle
                font.pixelSize: OvtStyle.fontSize + 1
                font.weight: Font.DemiBold
            }
            Label {
                objectName: "playerFileDetail"
                Layout.fillWidth: true
                visible: text.length > 0
                text: bar.shell.host !== null && bar.shell.host.pictureWidth > 0
                      ? bar.shell.host.pictureWidth + " × " + bar.shell.host.pictureHeight : ""
                color: "#ccffffff"
                elide: Text.ElideRight
                font.pixelSize: OvtStyle.fontSize - 1
                font.family: "monospace"
            }
        }
        BarButton {
            id: openButton

            objectName: "playerOpen"
            text: qsTr("Open")
            enabled: bar.shell.actions !== null && bar.shell.actions.isEnabled("file.open")
            onClicked: bar.shell.actions.trigger("file.open")
        }
        BarButton {
            objectName: "playerLayers"
            text: qsTr("Layers")
            visible: bar.shell.sheetComponents["layers"] !== undefined
            checked: bar.shell.openSheet === "layers"
            onClicked: bar.shell.openSheetNamed("layers")
        }
        BarButton {
            objectName: "playerInfo"
            text: qsTr("Info")
            visible: bar.shell.sheetComponents["info"] !== undefined
            checked: bar.shell.openSheet === "info"
            onClicked: bar.shell.openSheetNamed("info")
        }
        BarButton {
            objectName: "playerMore"
            text: qsTr("More")
            visible: bar.shell.sheetComponents["more"] !== undefined
            checked: bar.shell.openSheet === "more"
            onClicked: bar.shell.openSheetNamed("more")
        }
        // Until the More sheet (WI-A.463) carries it: back to the panel layout (§11.2.5 `android.layout`).
        BarButton {
            objectName: "playerPanelLayout"
            text: qsTr("Panels")
            visible: bar.shell.sheetComponents["more"] === undefined
            onClicked: Settings.setValue("android", "layout", "panels")
        }
    }
}
