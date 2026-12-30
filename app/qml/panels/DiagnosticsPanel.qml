// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Diagnostics / Log panel (chapter 11 §11.3.16, WI-1.453): the Errors tab (severity, code, message, location, spec
// ref; filter by severity, module and text; double-click navigates) and the Log tab (level, module and text filters,
// pause/follow, Save…). The tab badge counts errors. Both tabs show the models' filtered views; nothing is parsed here.

import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Item {
    id: panel

    objectName: "diagnosticsPanel"
    // Set by the dock workspace when it creates the panel item (it passes {"panelId": id}).
    property string panelId: "diagnostics"
    implicitHeight: 220
    Accessible.name: "Diagnostics"

    readonly property var diagnostics: DiagnosticsModel.filtered
    readonly property var log: LogSink.filtered

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        TabBar {
            id: tabs

            Layout.fillWidth: true
            TabButton {
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                objectName: "errorsTab"
                text: "Errors" + (DiagnosticsModel.errorCount > 0 ? " (" + DiagnosticsModel.errorCount + ")" : "")
                // The badge turns red when Errors > 0.
                contentItem: Label {
                    text: parent.text
                    horizontalAlignment: Text.AlignHCenter
                    color: DiagnosticsModel.errorCount > 0 ? "#ff6b6b" : OvtStyle.text
                    font.bold: DiagnosticsModel.errorCount > 0
                }
            }
            TabButton {
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                objectName: "logTab"
                text: "Log"
            }
        }

        StackLayout {
            currentIndex: tabs.currentIndex
            Layout.fillWidth: true
            Layout.fillHeight: true

            // ---- Errors ----
            ColumnLayout {
                spacing: OvtStyle.spacing
                RowLayout {
                    Layout.fillWidth: true
                    ComboBox {
                        popup.palette: OvtStyle.popupPalette
                        implicitHeight: OvtStyle.hitHeight(this)
                        objectName: "severityFilter"
                        model: ["All", "Warnings and errors", "Errors"]
                        onActivated: panel.diagnostics.minSeverity = currentIndex === 0 ? 0 : currentIndex
                        Accessible.name: "Severity filter"
                    }
                    TextField {
                        implicitHeight: OvtStyle.hitHeight(this)
                        objectName: "diagnosticsText"
                        placeholderText: "Filter"
                        Layout.fillWidth: true
                        onTextChanged: panel.diagnostics.text = text
                        Accessible.name: "Diagnostics text filter"
                    }
                    Button {
                        implicitHeight: OvtStyle.hitHeight(this)
                        implicitWidth: OvtStyle.hitWidth(this)
                        text: "Copy all"
                        onClicked: copyBuffer.copy(panel.diagnostics.allText())
                    }
                }
                TextEdit {
                    id: copyBuffer

                    function copy(value) {
                        text = value
                        selectAll()
                        copy()
                    }
                    visible: false
                }
                Label {
                    visible: panel.diagnostics.rowCount === 0
                    text: "No diagnostics"
                    color: OvtStyle.textMuted
                    Layout.alignment: Qt.AlignHCenter
                }
                Label {
                    visible: DiagnosticsModel.droppedCount > 0
                    text: DiagnosticsModel.droppedCount + " more…"
                    color: OvtStyle.textMuted
                }
                ListView {
                    id: errors

                    objectName: "errorsList"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    model: panel.diagnostics
                    keyNavigationEnabled: true
                    activeFocusOnTab: true
                    delegate: ItemDelegate {
                        id: errorRow

                        implicitHeight: OvtStyle.hitHeight(this)
                        implicitWidth: OvtStyle.hitWidth(this)
                        required property int index
                        required property int severity
                        required property string code
                        required property string message
                        required property string location
                        required property string specRef

                        width: ListView.view.width
                        height: 24
                        text: [["Info", "Warning", "Error", "Fatal"][severity], code, message, location]
                                  .filter(s => s.length > 0).join(" · ")
                        onClicked: {
                            errors.currentIndex = index
                            errors.forceActiveFocus()
                        }
                        onDoubleClicked: panel.diagnostics.activate(index)
                        contentItem: RowLayout {
                            spacing: OvtStyle.spacing

                            Label {
                                text: errorRow.text
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                                color: errorRow.severity >= 2 ? "#ff6b6b" : (errorRow.severity === 1 ? "#f2c037" : OvtStyle.text)
                            }
                            // The spec reference opens the spec reference popup (§11.3.16, WI-1.467); a row without
                            // one shows no such label.
                            Label {
                                objectName: "diagnosticSpecRef"
                                visible: errorRow.specRef.length > 0
                                text: errorRow.specRef
                                font.underline: true
                                color: OvtStyle.textMuted
                                TapHandler {
                                    onTapped: specRefPopup.open(errorRow.specRef, parent)
                                }
                            }
                        }
                    }
                }
            }

            // ---- Log ----
            ColumnLayout {
                spacing: OvtStyle.spacing
                RowLayout {
                    Layout.fillWidth: true
                    ComboBox {
                        popup.palette: OvtStyle.popupPalette
                        implicitHeight: OvtStyle.hitHeight(this)
                        objectName: "logLevel"
                        model: ["Trace", "Debug", "Info", "Warn", "Error"]
                        currentIndex: 3
                        onActivated: panel.log.minLevel = currentIndex
                        Component.onCompleted: panel.log.minLevel = currentIndex
                        Accessible.name: "Log level"
                    }
                    TextField {
                        implicitHeight: OvtStyle.hitHeight(this)
                        objectName: "logText"
                        placeholderText: "Search"
                        Layout.fillWidth: true
                        onTextChanged: panel.log.text = text
                        Accessible.name: "Log search"
                    }
                    CheckBox {
                        id: follow

                        implicitHeight: OvtStyle.hitHeight(this)
                        implicitWidth: OvtStyle.hitWidth(this)
                        text: "Follow"
                        checked: true
                    }
                    Button {
                        implicitHeight: OvtStyle.hitHeight(this)
                        implicitWidth: OvtStyle.hitWidth(this)
                        objectName: "pauseLog"
                        text: LogSink.paused ? "Resume" : "Pause"
                        onClicked: LogSink.paused = !LogSink.paused
                    }
                    Button {
                        implicitHeight: OvtStyle.hitHeight(this)
                        implicitWidth: OvtStyle.hitWidth(this)
                        objectName: "saveLog"
                        text: "Save…"
                        onClicked: saveLogPopup.open()
                    }
                }
                ListView {
                    id: logView

                    objectName: "logList"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    model: panel.log
                    onCountChanged: if (follow.checked) positionViewAtEnd()
                    keyNavigationEnabled: true
                    activeFocusOnTab: true
                    delegate: Label {
                        required text
                        required property int index

                        TapHandler {
                            onTapped: {
                                logView.currentIndex = parent.index
                                logView.forceActiveFocus()
                            }
                        }

                        width: ListView.view.width
                        font.family: "monospace"
                        elide: Text.ElideRight
                        color: OvtStyle.text
                    }
                }
            }
        }
    }

    SpecRefPopup {
        id: specRefPopup
    }

    // "Save…" writes the lines the Log filter shows (LogSink::save, format of ovt::log::format_line). A path field
    // instead of a native file dialog keeps the panel free of QtQuick.Dialogs and testable offscreen.
    Popup {
        id: saveLogPopup

        palette: OvtStyle.popupPalette

        objectName: "saveLogPopup"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(480, parent.width - 2 * OvtStyle.spacing)
        modal: true
        padding: OvtStyle.spacing
        onAboutToShow: {
            if (savePath.text === "") {
                const dir = StandardPaths.writableLocation(StandardPaths.DocumentsLocation).toString()
                savePath.text = decodeURIComponent(dir.replace(/^file:\/\//, "")) + "/ovt-log.txt"
            }
            saveResult.text = ""
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: OvtStyle.spacing

            Label {
                text: "Save the log lines shown to"
                color: OvtStyle.text
            }
            TextField {
                id: savePath

                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "savePath"
                Layout.fillWidth: true
                Accessible.name: "Log file path"
                onAccepted: saveConfirm.clicked()
            }
            Label {
                id: saveResult

                objectName: "saveResult"
                visible: text !== ""
                color: OvtStyle.textMuted
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                Button {
                    implicitHeight: OvtStyle.hitHeight(this)
                    implicitWidth: OvtStyle.hitWidth(this)
                    text: "Close"
                    onClicked: saveLogPopup.close()
                }
                Button {
                    id: saveConfirm

                    implicitHeight: OvtStyle.hitHeight(this)
                    implicitWidth: OvtStyle.hitWidth(this)
                    objectName: "saveConfirm"
                    text: "Save"
                    enabled: savePath.text !== ""
                    onClicked: saveResult.text = LogSink.save(savePath.text) ? "Saved " + savePath.text : "Could not write " + savePath.text
                }
            }
        }
    }

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the current row (clicked or reached with the keys, else the first) of
    // the tab that shows. An Errors row is a `Diagnostic` table; a Log row has no schema, so it is copied as a
    // projection only ({"panel", "projection": {"log_row": {...}}}).
    function copyJson() {
        if (tabs.currentIndex === 0)
            return CopyAsJson.copyRecord(panelId, diagnostics.rowJson(Math.max(0, errors.currentIndex)))
        const row = CopyAsJson.rowJson(log, Math.max(0, logView.currentIndex))
        return row !== "" && CopyAsJson.copyProjection(panelId, {"log_row": JSON.parse(row)})
    }
}
