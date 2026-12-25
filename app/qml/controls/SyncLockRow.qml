// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The padlock row of the Dual view (chapter 11 §11.3.2, FR-GUI-021; WI-2.489): one checkable button per property of the
// sync set {frame, zoom, pan, plane mode, overlay mode} and the arrangement toggle. Checked = locked: input on either
// surface writes both. The state lives in the DualViewController (`dual`), which the panel persists in
// `panel_state.dual.locks`.

import QtQuick
import QtQuick.Controls
import OvtStudio

Row {
    id: row

    objectName: "syncLockRow"
    // The panel's DualViewController.
    property var dual: null

    spacing: OvtStyle.spacing

    Label {
        anchors.verticalCenter: parent.verticalCenter
        text: qsTr("Sync")
        color: OvtStyle.textMuted
    }

    Repeater {
        model: [
            {key: "Frame", label: qsTr("Frame"), tip: qsTr("Lock frame: B follows SelectionB")},
            {key: "Zoom", label: qsTr("Zoom"), tip: qsTr("Lock zoom")},
            {key: "Pan", label: qsTr("Pan"), tip: qsTr("Lock pan")},
            {key: "Plane", label: qsTr("Plane"), tip: qsTr("Lock plane mode")},
            {key: "Overlay", label: qsTr("Overlay"), tip: qsTr("Lock overlay mode")}
        ]

        delegate: Button {
            id: lock

            required property var modelData

            objectName: "lock" + modelData.key
            text: (checked ? "\u25A0 " : "\u25A1 ") + modelData.label  // filled square = locked
            checkable: true
            checked: row.dual ? row.dual["lock" + modelData.key] : true
            flat: !checked
            focusPolicy: Qt.NoFocus
            implicitHeight: OvtStyle.minHitTarget
            implicitWidth: Math.max(OvtStyle.minHitTarget, implicitContentWidth + 12)
            Accessible.name: modelData.tip
            ToolTip.visible: hovered && Platform.hasHover  // no hover on touch (§11.4.4)
            ToolTip.text: modelData.tip
            onClicked: if (row.dual) row.dual["lock" + modelData.key] = checked
        }
    }

    Button {
        objectName: "dualArrangement"
        text: row.dual && row.dual.vertical ? qsTr("Vertical") : qsTr("Horizontal")
        focusPolicy: Qt.NoFocus
        implicitHeight: OvtStyle.minHitTarget
        Accessible.name: qsTr("Arrangement")
        ToolTip.visible: hovered && Platform.hasHover
        ToolTip.text: qsTr("Switch between side-by-side and stacked surfaces")
        onClicked: if (row.dual) row.dual.arrangement = row.dual.vertical ? 0 : 1
    }
}
