// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Export dialog (chapter 11 §11.2.3 File ▸ Export, WI-2.488): the item, its variant (when it has any) and the path;
// ExportActions (C++) runs the core exporter. An item that cannot run stays listed with its reason. An existing file is
// replaced only after the user confirms. For an HDR picture the dialog says the SDR PNG is tone-mapped and offers the
// 16-bit HDR PNG (FR-AND-017).

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtCore
import OvtStudio

Dialog {
    id: dialog

    palette: OvtStyle.popupPalette

    objectName: "exportDialog"
    // The Export ▸ action id shown (file.export.*).
    property string itemId: "file.export.framePng"
    property string option: ExportActions.defaultOption(itemId)
    readonly property string reason: { ExportActions.enabledItems; return ExportActions.unavailableReason(itemId) }
    readonly property string message: resultLabel.text
    // True once the user typed a path: a new item or variant then keeps the directory and the typed name.
    property bool pathEdited: false

    title: qsTr("Export")
    modal: true
    anchors.centerIn: parent
    width: 560
    closePolicy: Popup.CloseOnEscape

    // Opens the dialog on `id` (a file.export.* action), or on the first item that can run for the Export menu key.
    function openFor(id) {
        if (ExportActions.items().indexOf(id) < 0)
            id = ExportActions.enabledItems.length > 0 ? ExportActions.enabledItems[0] : ExportActions.items()[0]
        itemId = id
        option = ExportActions.defaultOption(id)
        pathEdited = false
        resultLabel.text = ""
        refreshPath()
        open()
    }

    function directory() {
        const p = pathField.text
        const slash = p.lastIndexOf("/")
        if (slash >= 0)
            return p.substring(0, slash)
        return decodeURIComponent(StandardPaths.writableLocation(StandardPaths.DocumentsLocation).toString()
                                  .replace(/^file:\/\//, ""))
    }

    function refreshPath() {
        if (pathEdited)
            return
        pathField.text = directory() + "/" + ExportActions.defaultFileName(itemId, option)
    }

    function submit() {
        resultLabel.text = ""
        if (ExportActions.exists(pathField.text))
            replaceDialog.open()
        else
            start(false)
    }

    function start(replace) {
        if (!ExportActions.run(itemId, pathField.text, option, replace))
            resultLabel.text = reason !== "" ? reason : qsTr("The export could not start.")
    }

    property Dialog replaceDialog: Dialog {
        palette: OvtStyle.popupPalette
        objectName: "exportReplace"
        parent: dialog.parent
        anchors.centerIn: parent
        modal: true
        title: qsTr("Replace file?")
        standardButtons: Dialog.Yes | Dialog.No
        onAccepted: dialog.start(true)

        Label {
            width: 420
            wrapMode: Text.Wrap
            text: qsTr("%1 already exists. Replace it?").arg(pathField.text)
        }
    }

    onItemIdChanged: refreshPath()
    onOptionChanged: refreshPath()

    property Connections results: Connections {
        target: ExportActions

        function onFinished(id, path, ok, message) {
            if (id === dialog.itemId)
                resultLabel.text = ok ? qsTr("Saved %1").arg(path) : message
        }
    }

    footer: DialogButtonBox {
        Button {
            objectName: "exportGo"
            text: qsTr("Export")
            enabled: dialog.reason === "" && !ExportActions.busy && pathField.text !== ""
            DialogButtonBox.buttonRole: DialogButtonBox.ApplyRole
            onClicked: dialog.submit()
        }
        Button {
            text: qsTr("Close")
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            onClicked: dialog.close()
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: OvtStyle.spacing

        ComboBox {
            id: itemBox

            popup.palette: OvtStyle.popupPalette

            objectName: "exportItem"
            Layout.fillWidth: true
            implicitHeight: OvtStyle.hitHeight(this)
            model: ExportActions.items()
            displayText: ExportActions.title(dialog.itemId)
            currentIndex: ExportActions.items().indexOf(dialog.itemId)
            delegate: ItemDelegate {
                required property string modelData
                width: itemBox.width
                text: ExportActions.title(modelData)
                // Listed even when it cannot run: the reason shows below once chosen.
                opacity: ExportActions.enabledItems.indexOf(modelData) >= 0 ? 1.0 : 0.6
            }
            Accessible.name: qsTr("What to export")
            onActivated: index => dialog.itemId = ExportActions.items()[index]
        }

        ColumnLayout {
            objectName: "exportOptions"
            visible: ExportActions.options(dialog.itemId).length > 0
            Repeater {
                model: ExportActions.options(dialog.itemId)
                delegate: RadioButton {
                    required property var modelData
                    objectName: "exportOption_" + modelData.value
                    text: modelData.text
                    checked: dialog.option === modelData.value
                    onClicked: dialog.option = modelData.value
                }
            }
        }

        Label {
            objectName: "exportHdrNote"
            Layout.fillWidth: true
            visible: text !== ""
            wrapMode: Text.Wrap
            text: { ExportActions.enabledItems; return ExportActions.hdrNote(dialog.itemId) }
        }

        TextField {
            id: pathField

            objectName: "exportPath"
            Layout.fillWidth: true
            implicitHeight: OvtStyle.hitHeight(this)
            placeholderText: qsTr("File")
            Accessible.name: qsTr("File path")
            onTextEdited: dialog.pathEdited = true
            onAccepted: if (dialog.reason === "") dialog.submit()
        }

        Label {
            objectName: "exportReason"
            Layout.fillWidth: true
            visible: text !== ""
            wrapMode: Text.Wrap
            text: dialog.reason
            color: OvtStyle.textMuted
        }

        Label {
            id: resultLabel

            objectName: "exportResult"
            Layout.fillWidth: true
            visible: text !== ""
            wrapMode: Text.Wrap
        }
    }
}
