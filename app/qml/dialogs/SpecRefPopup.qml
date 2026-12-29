// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Spec reference popup (chapter 11 §11.3.4, §11.3.16, WI-1.467): the Syntax panel's Spec column and *Go to spec ref*,
// the Diagnostics panel's spec-reference click and, later, the Selection Info *Explain* entry (WI-2.482) open it with
// open(specRef, anchorItem). The standards' texts cannot be bundled, so it shows the reference, a Copy button and,
// where SpecRef knows a public landing page of the standard, an Open link (Qt.openUrlExternally, nothing else
// touches the network).

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Popup {
    id: popup

    palette: OvtStyle.popupPalette

    objectName: "specRefPopup"
    // The reference as shown and copied, and its split (SpecRefs.parse).
    property string specRef: ""
    property var parsed: ({"standard": "", "clause": "", "url": "", "text": ""})
    readonly property string url: parsed.url

    // Opens below `anchorItem` (the clicked cell) or, without one, centred in the window. An empty reference opens
    // nothing: a row without a spec_ref has no popup (§11.3.16).
    function open(ref, anchorItem) {
        const text = String(ref === undefined || ref === null ? "" : ref).trim()
        if (text.length === 0)
            return false
        specRef = text
        parsed = SpecRefs.parse(text)
        if (anchorItem) {
            parent = anchorItem
            x = 0
            y = anchorItem.height
        }
        visible = true
        return true
    }

    function copy() {
        copyBuffer.text = specRef
        copyBuffer.selectAll()
        copyBuffer.copy()
    }

    function openLink() {
        if (url.length > 0)
            Qt.openUrlExternally(url)
    }

    padding: OvtStyle.spacing
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    TextEdit {
        id: copyBuffer

        visible: false
    }

    contentItem: ColumnLayout {
        spacing: OvtStyle.spacing

        Label {
            objectName: "specRefText"
            text: popup.specRef
            font.bold: true
            color: OvtStyle.text
            Accessible.name: qsTr("Spec reference")
        }
        Label {
            objectName: "specRefDetail"
            visible: popup.parsed.standard.length > 0 && popup.parsed.clause.length > 0
            text: qsTr("%1, clause %2").arg(popup.parsed.standard).arg(popup.parsed.clause)
            color: OvtStyle.textMuted
        }
        RowLayout {
            spacing: OvtStyle.spacing

            Button {
                objectName: "specRefCopy"
                text: qsTr("Copy")
                onClicked: popup.copy()
            }
            Button {
                objectName: "specRefOpen"
                visible: popup.url.length > 0
                text: qsTr("Open")
                ToolTip.visible: hovered
                ToolTip.text: popup.url
                onClicked: popup.openLink()
            }
        }
    }
}
