// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The FR-HDR-007 badge over the picture region (chapter 10 §10.1, chapter 11 §11.3.2; WI-1.468, `ui-test:ToneMapBadge`):
// a persistent, non-modal label `Tone-mapped (BT.2390, 203 → 100 nit)` while the surface outputs SDR for HDR input, so
// that tone-mapped output is never mistaken for HDR. It names the tone-map function the renderer applies and the
// mapping from HDR reference white (203 cd/m², BT.2408) to the target peak, and hides itself on HDR output (any
// active_encoding() other than Srgb8) and for SDR input.
//
// SPEC-ASSUMPTION(#1096): the badge names the curve the renderer applies, so ToneMap::Auto is "Spline" (§10.3.4 table,
// render_params.cpp; FR-HDR-003's "Auto selects BT.2390" is amended in spec pass 69). The target peak is the HDR panel's
// target peak override when set, the clip threshold for ToneMap::Clip, else the SDR peak of 100 nit.

import QtQuick
import QtQuick.Controls
import OvtStudio

Rectangle {
    id: badge

    objectName: "toneMapBadge"

    // ovt_ColorDescription.transfer of the picture shown (H.273: 16 PQ, 18 HLG); 0 without a picture.
    property int transfer: 0
    // The surface's active_encoding() ("Srgb8", "ScRgbLinear16F", "Pq10", "Hlg10"; "" before the first frame).
    property string encoding: ""
    // ToneMap of §10.2.3 (HdrView.toneMap): 0 Auto, 1 BT.2390, 2 BT.2446a, 3 Spline, 4 Clip, 5 None.
    property int toneMap: 0
    property real targetPeakOverride: 0
    property real clipNits: 1000

    readonly property bool hdrInput: transfer === 16 || transfer === 18
    readonly property string functionName: ["Spline", "BT.2390", "BT.2446a", "Spline", "Clip", "None"][toneMap] || "Spline"
    readonly property real targetPeak: toneMap === 4 ? clipNits : (targetPeakOverride > 0 ? targetPeakOverride : 100)
    readonly property string text: qsTr("Tone-mapped (%1, 203 → %2 nit)").arg(functionName).arg(Math.round(targetPeak))

    visible: hdrInput && encoding === "Srgb8"
    implicitWidth: label.implicitWidth + OvtStyle.spacing * 2
    implicitHeight: label.implicitHeight + OvtStyle.spacing
    radius: OvtStyle.radius
    color: Qt.rgba(0, 0, 0, 0.6)
    border.color: "#ffb300"
    Accessible.role: Accessible.StaticText
    Accessible.name: badge.text

    Label {
        id: label

        anchors.centerIn: parent
        text: badge.text
        color: "#ffffff"
        font.pixelSize: OvtStyle.fontSize
    }
}
