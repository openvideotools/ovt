// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The colour override badge over the picture region (FR-HDR-005, WI-1.472a): while the picture shown carries the
// user's colour override (PictureHost.colorOverridden), a persistent label `Colour override: <fields>` says that the
// colours on screen are not the file's own signalling, so an override is never mistaken for the file's metadata. It
// shows in the main window and in the HDR monitor window (whose host shows the main window's overridden picture), also
// in compare modes, and adds "Dolby Vision off" when the file has Dolby Vision (any override drops the RPU).

import QtQuick
import QtQuick.Controls
import OvtStudio

Rectangle {
    id: badge

    objectName: "colorOverrideBadge"

    // PictureHost.colorOverridden of the host it sits on.
    property bool overridden: false
    // HdrView.colorOverrideText: "range full, matrix BT.601".
    property string fields: ""
    // PictureHost.fileColor.hasDolbyVision.
    property bool dolbyVision: false

    readonly property string text: qsTr("Colour override: %1").arg(fields)
                                   + (dolbyVision ? qsTr(" · Dolby Vision off") : "")

    visible: overridden
    implicitWidth: label.implicitWidth + OvtStyle.spacing * 2
    implicitHeight: label.implicitHeight + OvtStyle.spacing
    radius: OvtStyle.radius
    color: "#ffb300"
    Accessible.role: Accessible.StaticText
    Accessible.name: badge.text

    Label {
        id: label

        anchors.centerIn: parent
        text: badge.text
        color: "#000000"
        font.pixelSize: OvtStyle.fontSize
        font.bold: true
    }
}
