// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The "analysis pending" band at the top of the Picture panel (chapter 11 §11.3.2 States, WI-2.480): shown while the
// frame on screen has no FrameAnalysis. It says "Block data not analysed — press A", and while the job runs it shows
// the job's progress (a progress ring when indeterminate) and the ETA. It disappears when the FlatBuffer arrives.
// `store` is the stream's FrameAnalysisStore; the band follows its `pending`, `progress`, `etaSeconds` and `text`.
// Spec §11.3.2 / §11.7 (GUI-ANA-0001, rc139): when the frame's analysis failed, the band is the §11.7 error badge instead: red,
// "Analysis of frame N failed (CODE)" (`failedText`) and a Details link to Diagnostics; `A` retries.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Rectangle {
    id: band

    objectName: "analysisPendingBand"
    // The FrameAnalysisStore of the stream shown (null: no band).
    property var store: null
    readonly property bool failed: store !== null && store.failedText !== ""
    readonly property bool active: store !== null && store.pending && !failed
    readonly property color onErrorText: OvtStyle.dark ? "#000000" : "#ffffff"
    readonly property bool running: active && store.progress >= 0
    readonly property string etaText: active && store.etaSeconds >= 0
                                      ? qsTr("%1 s left").arg(store.etaSeconds) : ""

    visible: active || failed
    implicitHeight: row.implicitHeight + OvtStyle.spacing * 2
    color: failed ? OvtStyle.error : OvtStyle.panel
    border.color: failed ? OvtStyle.error : OvtStyle.border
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
            objectName: "analysisPendingText"
            text: band.failed ? band.store.failedText : (band.active ? band.store.text : "")
            color: band.failed ? band.onErrorText : OvtStyle.textMuted
            font.pixelSize: OvtStyle.fontSize
            elide: Text.ElideRight
        }
        // A flat button, not a link, so that touch and Tab reach it (§11.4.4).
        ToolButton {
            objectName: "analysisFailedDetails"
            visible: band.failed
            flat: true
            text: qsTr("Details")
            implicitHeight: OvtStyle.hitHeight(this)
            palette.buttonText: band.onErrorText
            font.pixelSize: OvtStyle.fontSize
            font.underline: true
            onClicked: DockModel.openPanel("diagnostics")
            Accessible.name: qsTr("Details")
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
