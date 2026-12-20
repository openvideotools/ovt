// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The "analysis pending" band at the top of the Picture panel (chapter 11 §11.3.2 States, WI-2.480): shown while the
// frame on screen has no FrameAnalysis. It says "Block data not analysed — press A", and while the job runs it shows
// the job's progress (a progress ring when indeterminate) and the ETA. It disappears when the FlatBuffer arrives.
// `store` is the stream's FrameAnalysisStore; the band follows its `pending`, `progress`, `etaSeconds` and `text`.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Rectangle {
    id: band

    objectName: "analysisPendingBand"
    // The FrameAnalysisStore of the stream shown (null: no band).
    property var store: null
    readonly property bool active: store !== null && store.pending
    readonly property bool running: active && store.progress >= 0
    readonly property string etaText: active && store.etaSeconds >= 0
                                      ? qsTr("%1 s left").arg(store.etaSeconds) : ""

    visible: active
    implicitHeight: row.implicitHeight + OvtStyle.spacing * 2
    color: OvtStyle.panel
    border.color: OvtStyle.border
    Accessible.role: Accessible.StaticText
    Accessible.name: label.text

    RowLayout {
        id: row

        anchors.fill: parent
        anchors.margins: OvtStyle.spacing
        spacing: OvtStyle.spacing * 2

        BusyIndicator {
            objectName: "analysisPendingRing"
            visible: band.active && !band.running
            running: visible
            implicitWidth: OvtStyle.minHitTarget
            implicitHeight: OvtStyle.minHitTarget
        }
        ProgressBar {
            objectName: "analysisPendingProgress"
            visible: band.running
            Layout.preferredWidth: 160
            from: 0
            to: 1
            value: band.running ? band.store.progress : 0
        }
        Label {
            id: label

            Layout.fillWidth: true
            text: band.active ? band.store.text : ""
            color: OvtStyle.textMuted
            font.pixelSize: OvtStyle.fontSize
            elide: Text.ElideRight
        }
        Label {
            objectName: "analysisPendingEta"
            visible: text !== ""
            text: band.etaText
            color: OvtStyle.textMuted
            font.pixelSize: OvtStyle.fontSize
        }
    }
}
