// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Extract dialog (chapter 11 §11.2.3 File ▸ Extract…, WI-2.492, FR-GUI-028): what to extract (exact units, frames
// with what decodes them, every RAP picture, or the whole track), the selector, minimum CVS and SEI, the temporal-id
// limit, the framing and the path. ExtractActions (C++) resolves the units as `ovt extract` does and runs
// ovt_stream_extract in a job of the file; an existing file is replaced only after the user confirms.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtCore
import OvtStudio

Dialog {
    id: dialog

    palette: OvtStyle.popupPalette

    objectName: "extractDialog"
    property string mode: "frames"
    property string selector: ""
    property string framing: ""
    readonly property string reason: ExtractActions.unavailableReason
    readonly property bool needsSelector: mode === "frames" || mode === "units"
    readonly property bool usesMinCvs: mode === "frames"
    readonly property string problem: reason !== "" ? reason
        : ExtractActions.check(mode, selector, minCvsBox.checked, seiBox.checked, temporalValue(), framing)
    readonly property string message: resultLabel.text
    // True once the user typed a path: a new mode keeps the directory and the typed name.
    property bool pathEdited: false

    title: qsTr("Extract")
    modal: true
    anchors.centerIn: parent
    width: 600
    closePolicy: Popup.CloseOnEscape

    // Opens the dialog on the frame (or unit) selected now.
    function openDialog() {
        mode = "frames"
        selector = ExtractActions.defaultSelector(mode)
        selectorField.text = selector
        framing = ""
        framingBox.currentIndex = 0
        minCvsBox.checked = true
        seiBox.checked = true
        temporalField.text = ""
        pathEdited = false
        resultLabel.text = ""
        refreshPath()
        open()
    }

    function temporalValue() {
        const t = temporalField.text.trim()
        return t === "" ? -1 : (/^\d+$/.test(t) ? parseInt(t) : -2)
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
        pathField.text = directory() + "/" + ExtractActions.defaultFileName(mode, framing)
    }

    function submit() {
        resultLabel.text = ""
        if (ExtractActions.exists(pathField.text))
            replaceDialog.open()
        else
            start(false)
    }

    function start(replace) {
        const error = ExtractActions.start(mode, selector, minCvsBox.checked, seiBox.checked, temporalValue(),
                                           framing, pathField.text, replace)
        if (error !== "")
            resultLabel.text = error
    }

    property Dialog replaceDialog: Dialog {
        palette: OvtStyle.popupPalette
        objectName: "extractReplace"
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

    onModeChanged: {
        selector = ExtractActions.defaultSelector(mode)
        selectorField.text = selector
        refreshPath()
    }
    onFramingChanged: refreshPath()

    property Connections results: Connections {
        target: ExtractActions

        function onFinished(path, ok, message, units, bytes) {
            resultLabel.text = ok ? qsTr("Saved %1 (%2 units, %3 bytes)").arg(path).arg(units).arg(bytes) : message
        }
    }

    footer: DialogButtonBox {
        Button {
            objectName: "extractGo"
            text: qsTr("Extract")
            enabled: dialog.problem === "" && !ExtractActions.busy && pathField.text !== ""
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
            id: modeBox

            popup.palette: OvtStyle.popupPalette

            objectName: "extractMode"
            Layout.fillWidth: true
            implicitHeight: OvtStyle.hitHeight(this)
            textRole: "text"
            valueRole: "value"
            model: ExtractActions.modes()
            currentIndex: indexOfValue(dialog.mode)
            Accessible.name: qsTr("What to extract")
            onActivated: dialog.mode = currentValue
        }

        TextField {
            id: selectorField

            objectName: "extractSelector"
            Layout.fillWidth: true
            visible: dialog.needsSelector
            implicitHeight: OvtStyle.hitHeight(this)
            placeholderText: dialog.mode === "units" ? qsTr("Unit indices, e.g. 12 or 12-15") : qsTr("Frame display indices, e.g. 7 or 0-9/3")
            Accessible.name: dialog.mode === "units" ? qsTr("Unit selector") : qsTr("Frame selector")
            onTextEdited: dialog.selector = text
        }

        Label {
            objectName: "extractHint"
            Layout.fillWidth: true
            visible: dialog.needsSelector
            wrapMode: Text.Wrap
            text: { ExtractActions.unavailableReason; return ExtractActions.rangeHint() }
            color: OvtStyle.textMuted
        }

        CheckBox {
            id: minCvsBox

            objectName: "extractMinCvs"
            visible: dialog.usesMinCvs
            checked: true
            text: qsTr("Minimum coded video sequence: the parameter sets and the decode chain from the preceding RAP")
        }

        CheckBox {
            id: seiBox

            objectName: "extractSei"
            visible: dialog.mode === "frames"
            checked: true
            text: qsTr("Keep SEI / metadata OBUs of the selected frames")
        }

        RowLayout {
            Layout.fillWidth: true

            Label { text: qsTr("Highest temporal id") }
            TextField {
                id: temporalField

                objectName: "extractTemporal"
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: 80
                placeholderText: qsTr("all")
                Accessible.name: qsTr("Highest temporal id to keep")
            }

            Label { text: qsTr("Framing") }
            ComboBox {
                id: framingBox

                popup.palette: OvtStyle.popupPalette

                objectName: "extractFraming"
                Layout.fillWidth: true
                implicitHeight: OvtStyle.hitHeight(this)
                textRole: "text"
                valueRole: "value"
                model: { ExtractActions.unavailableReason; return ExtractActions.framings() }
                Accessible.name: qsTr("Output framing")
                onActivated: dialog.framing = currentValue
            }
        }

        TextField {
            id: pathField

            objectName: "extractPath"
            Layout.fillWidth: true
            implicitHeight: OvtStyle.hitHeight(this)
            placeholderText: qsTr("File")
            Accessible.name: qsTr("File path")
            onTextEdited: dialog.pathEdited = true
            onAccepted: if (dialog.problem === "") dialog.submit()
        }

        Label {
            objectName: "extractProblem"
            Layout.fillWidth: true
            visible: text !== ""
            wrapMode: Text.Wrap
            text: dialog.problem
            color: OvtStyle.textMuted
        }

        Label {
            id: resultLabel

            objectName: "extractResult"
            Layout.fillWidth: true
            visible: text !== ""
            wrapMode: Text.Wrap
        }
    }
}
