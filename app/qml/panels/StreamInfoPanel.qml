// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Stream Info panel (chapter 11 §11.3.8, WI-1.461): the Stream, Colour, Container and Analysis groups of the open
// stream as key/value rows, from StreamSummaryModel. The panel computes nothing: every value is a string the model
// built from the index and the container. A value that names something else is a link that opens that panel.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Item {
    id: panel

    // Set by the dock workspace when it creates the panel item (it passes {"panelId": id}).
    property string panelId: "stream_info"
    property alias model: summary
    // Off inside the player's Info sheet (§11.5.8 item 4): no tooltip.
    property bool popups: true

    objectName: "streamInfoPanel"
    implicitWidth: 360
    implicitHeight: 460
    Accessible.role: Accessible.Pane
    Accessible.name: "Stream Info"

    StreamSummaryModel {
        id: summary

        objectName: "streamSummaryModel"
        store: AnalysisHost.store
        Component.onCompleted: bind(StreamSessions)
    }

    EmptyState {
        anchors.centerIn: parent
        width: parent.width - 2 * OvtStyle.spacing
        visible: summary.state !== "ready"
        text: summary.emptyText
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: OvtStyle.spacing
        spacing: OvtStyle.spacing
        visible: summary.state === "ready"

        RowLayout {
            Layout.fillWidth: true

            Item {
                Layout.fillWidth: true
            }
            Button {
                objectName: "copyTextButton"
                text: qsTr("Copy as text")
                implicitHeight: OvtStyle.hitHeight(this)
                onClicked: summary.copyText()
            }
            Button {
                objectName: "copyJsonButton"
                text: qsTr("Copy as JSON")
                implicitHeight: OvtStyle.hitHeight(this)
                onClicked: summary.copyJson()
            }
        }

        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: availableWidth

            ColumnLayout {
                width: parent.width
                spacing: OvtStyle.spacing

                Repeater {
                    model: summary.groups

                    delegate: ColumnLayout {
                        id: group

                        required property var modelData

                        Layout.fillWidth: true
                        spacing: 2

                        Label {
                            text: group.modelData.title
                            font.bold: true
                            color: OvtStyle.text
                            Layout.fillWidth: true
                        }
                        Repeater {
                            model: group.modelData.rows

                            delegate: RowLayout {
                                id: row

                                required property var modelData

                                Layout.fillWidth: true
                                spacing: OvtStyle.spacing

                                Label {
                                    text: row.modelData.key
                                    color: OvtStyle.textMuted
                                    Layout.preferredWidth: 150
                                    elide: Text.ElideRight
                                }
                                Label {
                                    objectName: "value_" + group.modelData.title + "_" + row.modelData.key
                                    text: row.modelData.value
                                    color: row.modelData.link !== "" ? OvtStyle.accent : OvtStyle.text
                                    font.underline: row.modelData.link !== ""
                                    Layout.fillWidth: true
                                    wrapMode: Text.WrapAnywhere
                                    ToolTip.visible: panel.popups && valueHover.hovered && row.modelData.tip !== ""
                                    ToolTip.text: row.modelData.tip
                                    HoverHandler {
                                        id: valueHover
                                    }
                                    TapHandler {
                                        enabled: row.modelData.link !== ""
                                        onTapped: DockModel.openPanel(row.modelData.link)
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the summary the Copy as JSON button copies.
    function copyJson() {
        return CopyAsJson.copyRecord(panelId, summary.json())
    }
}
