// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The player's Layers sheet (chapter 11 §11.5.8 item 4, WI-A.462): "Drawn on the picture" chips, which are the
// overlay modes of §11.3.3 (the same `OverlayModes` state as F1 to F12), and "Over the video" rows for the four cards,
// each with a switch and a pin (PlayerCards). PlayerShell loads it as a plain Item of the player root (§11.5.5 items 2
// and 3): no Popup, Menu, ComboBox or ToolTip in here, because any of them would drop the HDR picture to SDR. Every
// chip, switch and pin is a 48 dp target (§11.5.4).

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Rectangle {
    id: sheet

    // Set by PlayerShell's sheet Loader.
    property Item player: null
    readonly property var cards: player !== null ? player.cards : null

    // The size PlayerShell asks for: a side sheet's width at 600 dp and wider, a bottom sheet's height below.
    readonly property real sheetWidth: 344
    readonly property real sheetHeight: 394

    // §11.5.8 item 4 (accepted spec-question #1992): "Off" is F11, Plain picture (no overlay layers), as the chip's name; the chips are Off,
    // then F1 to F10 and F12 by their §11.4.2 names.
    readonly property int offMode: 11
    readonly property var modes: [
        {"key": 11, "text": qsTr("Off")}, {"key": 1, "text": qsTr("Partitions")}, {"key": 2, "text": qsTr("Prediction")},
        {"key": 3, "text": qsTr("Motion")}, {"key": 4, "text": qsTr("Residual")}, {"key": 5, "text": qsTr("QP")},
        {"key": 6, "text": qsTr("Bits")}, {"key": 7, "text": qsTr("References")}, {"key": 8, "text": qsTr("Loop filter")},
        {"key": 9, "text": qsTr("In-loop")}, {"key": 10, "text": qsTr("Metrics")}, {"key": 12, "text": qsTr("HDR colour")}
    ]

    objectName: "layersSheet"
    radius: 16
    clip: true
    color: OvtStyle.dark ? Qt.rgba(0x18 / 255, 0x1d / 255, 0x24 / 255, 0.9)
                         : Qt.rgba(OvtStyle.panel.r, OvtStyle.panel.g, OvtStyle.panel.b, 0.94)
    readonly property color textColor: OvtStyle.dark ? "#e8eaed" : OvtStyle.text
    readonly property color mutedColor: OvtStyle.dark ? "#aab2bf" : OvtStyle.textMuted
    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("Layers")

    // Takes the presses on the sheet, so that none reaches the picture below it.
    MouseArea {
        anchors.fill: parent
        onPressed: if (sheet.player !== null) sheet.player.poke()
    }

    Flickable {
        anchors.fill: parent
        anchors.margins: 12
        contentWidth: width
        contentHeight: column.implicitHeight
        boundsBehavior: Flickable.StopAtBounds
        clip: true

        ColumnLayout {
            id: column

            width: parent.width
            spacing: 8

            Label {
                text: qsTr("Drawn on the picture")
                color: sheet.mutedColor
                font.pixelSize: OvtStyle.fontSize - 1
            }
            Label {
                objectName: "layersModeName"
                Layout.fillWidth: true
                text: OverlayModes.mode === sheet.offMode ? qsTr("Nothing drawn") : OverlayModes.modeName
                color: sheet.textColor
                elide: Text.ElideRight
            }
            Flow {
                Layout.fillWidth: true
                spacing: 6

                Repeater {
                    model: sheet.modes

                    delegate: Button {
                        id: chip

                        required property var modelData

                        objectName: "layersChip_" + chip.modelData.key
                        width: Math.max(implicitWidth, 56)
                        implicitHeight: Math.max(OvtStyle.hitHeight(this), 48)
                        highlighted: OverlayModes.mode === chip.modelData.key
                        text: chip.modelData.text
                        Accessible.name: chip.modelData.key === sheet.offMode ? qsTr("Off")
                                         : qsTr("Overlay mode F%1").arg(chip.modelData.key)
                        onClicked: {
                            OverlayModes.mode = chip.modelData.key
                            if (sheet.player !== null)
                                sheet.player.poke()
                        }
                    }
                }
            }

            Label {
                Layout.topMargin: 8
                text: qsTr("Over the video")
                color: sheet.mutedColor
                font.pixelSize: OvtStyle.fontSize - 1
            }
            Repeater {
                model: sheet.cards !== null ? sheet.cards.names : []

                delegate: RowLayout {
                    id: row

                    required property string modelData

                    Layout.fillWidth: true
                    spacing: 4

                    Switch {
                        id: toggle

                        objectName: "layersSwitch_" + row.modelData
                        Layout.fillWidth: true
                        implicitHeight: 48
                        text: sheet.cards.titles[row.modelData]
                        palette.windowText: sheet.textColor
                        Accessible.name: text
                        onToggled: {
                            sheet.cards.setOn(row.modelData, checked)
                            sheet.player.poke()
                        }
                    }
                    Binding { target: toggle; property: "checked"; value: sheet.cards.isOn(row.modelData) }
                    Button {
                        id: pin

                        objectName: "layersPin_" + row.modelData
                        implicitHeight: 48
                        implicitWidth: 76
                        checkable: true
                        flat: !checked
                        text: checked ? qsTr("Pinned") : qsTr("Pin")
                        Accessible.name: qsTr("Pin %1").arg(sheet.cards.titles[row.modelData])
                        onClicked: {
                            sheet.cards.setPinned(row.modelData, checked)
                            sheet.player.poke()
                        }
                    }
                    Binding { target: pin; property: "checked"; value: sheet.cards.isPinned(row.modelData) }
                }
            }
        }
    }
}
