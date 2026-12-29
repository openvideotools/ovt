// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Help ▸ About (FR-GEN-010, chapter 13 §13.3.7): the version, the loaded plugins with id, version and licence, and the
// versions of the third-party libraries this build carries. The same lists `ovt --version --format json` prints.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Dialog {
    id: dialog

    palette: OvtStyle.popupPalette

    objectName: "aboutDialog"
    property var plugins: []
    property var thirdParty: []

    title: qsTr("About")
    modal: true
    anchors.centerIn: parent
    width: 520
    height: Math.min(520, parent ? parent.height - 80 : 520)
    standardButtons: Dialog.Close

    onAboutToShow: {
        plugins = AboutInfo.plugins()
        thirdParty = AboutInfo.thirdParty()
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: OvtStyle.spacing

        Label {
            objectName: "aboutVersion"
            text: AboutInfo.versionLine()
            font.bold: true
        }
        Label {
            Layout.fillWidth: true
            text: qsTr("Third-party notices: THIRD_PARTY_NOTICES.md")
            color: OvtStyle.textMuted
            wrapMode: Text.Wrap
        }
        Label {
            text: qsTr("Third-party libraries")
            font.bold: true
        }
        Label {
            Layout.fillWidth: true
            text: qsTr("The libraries this build carries; a plugin loaded at run time reports its own version below.")
            color: OvtStyle.textMuted
            wrapMode: Text.Wrap
        }
        Repeater {
            model: dialog.thirdParty

            delegate: Label {
                required property var modelData
                objectName: "aboutLib_" + modelData.name
                text: modelData.name + " " + modelData.version
                font.family: "monospace"
            }
        }
        Label {
            text: qsTr("Plugins")
            font.bold: true
        }
        Label {
            visible: dialog.plugins.length === 0
            text: qsTr("No plugins loaded")
            color: OvtStyle.textMuted
        }
        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            Column {
                objectName: "aboutPlugins"
                spacing: 2

                Repeater {
                    model: dialog.plugins

                    delegate: Label {
                        required property var modelData
                        objectName: "aboutPlugin_" + modelData.id
                        text: modelData.id + " " + modelData.version + " (" + modelData.license + ")"
                        font.family: "monospace"
                    }
                }
            }
        }
    }
}
